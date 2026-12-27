"""Connects nodes that run the real message code, some from the last release and some from this branch, by an imaginary radio.

Usage: python3 network.py <new.so> <old.so>      (run.sh builds both)

The radio is simple: a frame reaches every neighbour unless the test drops it. There are no collisions and no timing problems, so
this shows whether the logic is right, not how well it does on a busy channel.
"""
import ctypes as C
import random
import sys

START = 1_790_000_000   # September 2026
FLOOD_TIMEOUT, DIRECT_TIMEOUT = 25000, 15000
MARKER = 0xF2


class Firmware:
    def __init__(self, path, name, can_v2):
        self.lib, self.name, self.can_v2 = C.CDLL(path), name, can_v2
        self.lib.node_new.restype = C.c_void_p
        if can_v2:
            self.lib.node_next_counter.restype = C.c_uint32

    def __getattr__(self, name):
        f = getattr(self.lib, name)
        return lambda node, *args: f(C.c_void_p(node), *args)


class Node:
    def __init__(self, world, firmware, name, seed, relay=False):
        self.world, self.name, self.seed, self.relay = world, name, seed, relay
        self.log, self.contacts, self.flash = [], {}, b""
        self.start(firmware)

    def start(self, firmware):
        self.fw = firmware
        self.h = firmware.lib.node_new(self.seed, int(self.relay), self.world.time())
        key = C.create_string_buffer(32)
        firmware.node_key(self.h, key)
        self.key, self.sending_until = key.raw, None

    def restart(self, firmware=None):
        """Power off and on again, perhaps with other firmware. Keeps what is in flash: contacts and version 2 counters."""
        for key in {n.key for n in self.world.nodes if n is not self}:
            if self.fw.node_knows(self.h, key):
                b = C.create_string_buffer(102)
                self.fw.node_export_contact(self.h, key, b)
                self.contacts[key] = b.raw
        if self.fw.can_v2:
            b = C.create_string_buffer(max(1, self.fw.node_flash_size(self.h)))
            self.fw.node_read_flash(self.h, b)
            self.flash = b.raw if self.fw.node_flash_size(self.h) else b""
        self.fw.node_free(self.h)
        self.start(firmware or self.fw)
        for key, contact in self.contacts.items():
            self.fw.node_import_contact(self.h, key, contact)
        if self.fw.can_v2 and self.flash:
            self.fw.node_write_flash(self.h, self.flash, len(self.flash))

    def advert(self):
        self.fw.node_advert(self.h, self.name.encode())

    def send(self, to, text, attempt=0, timestamp=None):
        """Returns how it went out (0 failed, 1 flood, 2 direct) and what the app is told to wait for."""
        ack = C.c_uint32()
        self.timestamp = timestamp or self.world.unique_time()
        result = self.fw.node_send(self.h, to.key, self.timestamp, attempt, text.encode(), C.byref(ack))
        return result, "ack %08x" % ack.value

    def take(self, kind):
        found = [e[len(kind) + 1:] for e in self.log if e.startswith(kind + " ")]
        self.log = [e for e in self.log if not e.startswith(kind + " ")]
        return found

    def texts(self):
        """Messages shown since the last call: (sender, version, text)"""
        return [(m.split(" ", 3)[0], m.split(" ", 3)[1], m.split(" ", 3)[3]) for m in self.take("msg")]

    def stats(self):
        s = (C.c_uint32 * 5)()
        self.fw.node_stats(self.h, s)
        return dict(zip(("sent", "confirmed", "received", "repeats", "refused_v1"), s))


class World:
    def __init__(self):
        self.now, self.nodes, self.links, self.air = 0, [], {}, []
        self.signal = {}        # (sender, receiver): dB, else 10
        self.on_air = None      # called for every frame
        self.drop = lambda sender, receiver, frame: False
        self.used_time = 0

    def time(self):
        return START + self.now // 1000

    def unique_time(self):          # the app never gives two messages the same time
        self.used_time = max(self.used_time + 1, self.time())
        return self.used_time

    def add(self, *nodes):
        self.nodes += nodes

    def chain(self, *nodes):
        for a, b in zip(nodes, nodes[1:]):
            self.links.setdefault(a, set()).add(b)
            self.links.setdefault(b, set()).add(a)

    def run(self, ms, until=None):
        end = self.now + ms
        buf = C.create_string_buffer(300)
        while self.now < end and not (until and until()):
            self.now += 20
            for n in self.nodes:
                n.fw.node_set_time(n.h, self.time())
                n.fw.node_tick(n.h, 20)
                length = n.fw.node_sending(n.h, buf)
                if length and n.sending_until is None:
                    n.sending_until = self.now + 60 + 4 * length
                elif length and self.now >= n.sending_until:
                    frame, n.sending_until = buf.raw[:length], None
                    self.air.append((self.now, n.name, frame))
                    for other in self.links.get(n, ()):
                        if not self.drop(n, other, frame):
                            self.inject(other, frame, self.signal.get((n, other), 10))
                    if self.on_air: self.on_air(n, frame)
                    n.fw.node_sent(n.h)
                while n.fw.node_event(n.h, buf):
                    n.log.append(buf.value.decode())
        return until() if until else True

    def settle(self):
        self.run(20000)

    def inject(self, node, frame, signal=10):
        node.fw.node_receive(node.h, frame, len(frame), C.c_float(signal))

    def get_acquainted(self, repeaters):
        for n in repeaters:
            n.fw.node_repeater_advert(n.h, n.name.encode()); self.run(3000)
        for _ in range(2):          # the second maps say how well each hears the others
            for n in repeaters:
                if n.fw.can_v2: n.fw.node_send_map(n.h); self.run(3000)


def body(frame):
    """Payload type, path length byte, path and payload of a version 1 frame"""
    at = 1 + (4 if frame[0] & 3 in (0, 3) else 0)
    path = (frame[at] & 63) * ((frame[at] >> 6) + 1)
    return frame[0] >> 2 & 15, frame[at], frame[at + 1:at + 1 + path], frame[at + 1 + path:]


def repeater_advert(frame):
    t, _, _, payload = body(frame)
    return t == 4 and payload[100] & 15 == 2


def carriers(world, kind=None):
    out = []
    for when, sender, frame in world.air:
        t, _, _, payload = body(frame)
        if t == 6 and payload[0] == MARKER and payload[1] >> 6 == 1 and kind in (None, payload[1] >> 2 & 15):
            out.append((sender, payload))
    return out


def deliver(world, sender, to, text, tries=5):
    """What the phone app does: repeat with the same timestamp until confirmed, and forget the route for the last tries."""
    waiting, stamp = set(), None
    for attempt in range(tries):
        if attempt == 3:
            sender.fw.node_forget_path(sender.h, to.key)
        result, ack = sender.send(to, text, attempt, stamp)
        stamp = sender.timestamp
        if result == 0:
            return False
        waiting.add(ack)
        if world.run(FLOOD_TIMEOUT if result == 1 else DIRECT_TIMEOUT, until=lambda: waiting & set(sender.log)):
            return True
    return False


failures = 0


def check(ok, what, detail=None):
    global failures
    print("  %s  %s%s" % ("ok  " if ok else "FAIL", what, "" if ok or detail is None else "   got: %r" % (detail,)))
    failures += not ok


def no_counter_used_twice(world):
    """The one thing that must never happen: two different texts sealed under the same counter in the same direction."""
    seen = {}
    for _, p in carriers(world):
        if p[1] >> 2 & 15 in (0, 3) and seen.setdefault(bytes(p[2:10]), p) != p:
            return False
    return True


def setup(fw_a, fw_b, *relays, seeds=(1, 2)):
    w = World()
    a, b = Node(w, fw_a, "alice", seeds[0]), Node(w, fw_b, "bob", seeds[1])
    r = [Node(w, f, "relay%d" % i, 100 + i, relay=True) for i, f in enumerate(relays)]
    w.add(a, b, *r)
    w.chain(a, *r, b)
    a.advert(); w.settle()
    b.advert(); w.settle()
    return (w, a, b, *r)


def main():
    new, old = Firmware(sys.argv[1], "new", True), Firmware(sys.argv[2], "v1.19.0", False)
    random.seed(1)
    ver = lambda f: "v2" if f is new else "v1"

    for relays in ((), (new,), (old,), (new, old, new), (old, old, old)):
        for fa, fb in ((new, new), (new, old), (old, new), (old, old)):
            w, a, b, *_ = setup(fa, fb, *relays)
            expect = "v2" if fa is new and fb is new else "v1"
            print("%s to %s over %s" % (fa.name, fb.name, [r.name for r in relays] or "no repeater"))
            first, ack1 = a.send(b, "hello bob")
            w.settle()
            back, ack2 = b.send(a, "hello alice")
            w.settle()
            again, ack3 = a.send(b, "x" * 160)
            w.settle()
            got = b.texts(), a.texts()
            check(got == ([("alice", expect, "hello bob"), ("alice", expect, "x" * 160)], [("bob", expect, "hello alice")]), "all arrive once, in " + expect, got)
            check((first, back, again) == (1, 2, 2), "first by flood, then along the route", (first, back, again))
            check(ack1 in a.log and ack2 in b.log and ack3 in a.log, "all confirmed to the app", (a.log, b.log))
            check(bool(carriers(w)) == (expect == "v2"), "version 2 on the air only between two new nodes")
            check(no_counter_used_twice(w), "no counter used twice")

    print("one frame in three lost, 60 messages each way, three repeaters of both kinds")
    for relays in ((new, new, new), (old, old, old), (new, old, new)):
        w, a, b, *_ = setup(new, new, *relays)
        w.drop = lambda s, r, f: random.random() < 0.33
        sent, confirmed = {a: [], b: []}, 0
        for i in range(60):
            for x, y in ((a, b), (b, a)):
                text = "message %d" % i
                sent[x].append(text)
                confirmed += deliver(w, x, y, text)
        w.drop = lambda s, r, f: False
        w.settle()
        shown = {x: [t for _, _, t in x.texts()] for x in (a, b)}
        check(all(len(s) == len(set(s)) for s in shown.values()), "repeats are shown only once")
        check(confirmed <= len(shown[a]) + len(shown[b]), "nothing is confirmed that did not arrive")
        check(no_counter_used_twice(w), "no counter used twice")
        print("        %s: confirmed %d of 120, arrived %d, repeats recognised %d" % (
            [r.name for r in relays], confirmed, len(shown[a]) + len(shown[b]), a.stats()["repeats"] + b.stats()["repeats"]))

    print("a repeat arrives before a delayed first attempt")
    w, a, b = setup(new, new)
    held = []
    w.drop = lambda s, r, f: s is a and (held.append(f) or True)
    a.send(b, "late")
    w.run(3000)
    stamp = a.timestamp
    w.drop = lambda s, r, f: False
    a.send(b, "late", 1, stamp)
    w.settle()
    for f in held:
        w.inject(b, f)
    w.settle()
    check([t for _, _, t in b.texts()] == ["late"], "shown only once")

    print("restarts")
    w, a, b, r = setup(new, new, new)
    for i in range(70):         # past the first saved limit
        a.send(b, "m%d" % i); w.run(6000)
    check(len(b.texts()) == 70 and a.fw.node_saves(a.h) <= 4, "70 messages, few writes to flash", a.fw.node_saves(a.h))
    recorded = [f for _, s, f in w.air if s == "alice" and body(f)[0] == 6]
    b.fw.node_lazy_save(b.h)
    a.restart(); b.restart(); r.restart()
    for f in recorded:
        w.inject(b, f); w.run(40)
    w.settle()
    check(b.texts() == [], "recordings from before a restart are not shown again")
    a.send(b, "after restart"); w.settle()
    b.send(a, "me too"); w.settle()
    got = b.texts(), a.texts()
    check(got == ([("alice", "v2", "after restart")], [("bob", "v2", "me too")]), "still in version 2, without new adverts", got)
    check(no_counter_used_twice(w), "no counter used twice")

    print("flash full or broken")
    a.fw.node_set_flash(a.h, 0)
    results = []
    air_before = len(w.air)
    for i in range(70):
        results.append(a.send(b, "f%d" % i)[0]); w.run(6000)
    n = sum(r != 0 for r in results)
    check(0 < n < 70 and not any(results[n:]), "stops sending when counters can no longer be saved", results)
    check(all(body(f)[0] != 2 for _, _, f in w.air[air_before:]), "does not fall back to version 1")
    a.fw.node_set_flash(a.h, 1)
    check(a.send(b, "fine again")[0] != 0, "continues when flash works again")
    w.settle(); b.texts()

    print("everything lost")
    a.fw.node_forget_contact(a.h, b.key)
    b.advert(); w.settle()
    check(a.send(b, "do I know you")[0] == 1, "contact removed and added again")
    w.settle()
    check(b.texts() == [("alice", "v2", "do I know you")], "its counters are ahead of the forgotten ones")
    check(no_counter_used_twice(w), "no counter used twice")

    print("bob forgets that alice reads version 2")
    for path_known in (True, False):
        c = C.create_string_buffer(102)
        b.fw.node_export_contact(b.h, a.key, c)
        b.fw.node_forget_contact(b.h, a.key)
        b.fw.node_import_contact(b.h, a.key, c)       # as the phone app does when it adds a contact, so without her abilities
        if not path_known:
            b.fw.node_forget_path(b.h, a.key)
        ok = deliver(w, b, a, "hello again", tries=2)
        got = a.texts()
        check(ok and got == [("bob", "v2", "hello again")], "his second try goes out in version 2, route %sknown" % ("" if path_known else "un"), got)
    w.settle()

    print("nobody knows a route when alice reminds bob")
    b.fw.node_export_contact(b.h, a.key, c)
    b.fw.node_forget_contact(b.h, a.key)
    b.fw.node_import_contact(b.h, a.key, c)
    a.fw.node_forget_path(a.h, b.key)
    b.send(a, "hello once more")
    w.run(400)
    b.fw.node_forget_path(b.h, a.key)
    w.settle()
    check(all(body(f)[1] >> 6 != 3 for _, _, f in w.air), "no packet with an impossible route")
    check(a.fw.node_path(a.h, b.key) != 0xFF and b.fw.node_path(b.h, a.key) != 0xFF, "both learn one")
    check(deliver(w, b, a, "and again", tries=2) and a.texts()[-1:] == [("bob", "v2", "and again")], "and the next message arrives in version 2")
    w.settle()
    refused = a.stats()["refused_v1"]

    print("bob goes back to the last release")
    b.restart(old)
    a.send(b, "can you read this"); w.settle()
    b.send(a, "is this safe"); w.settle()
    check(b.texts() == [] and a.texts() == [] and a.stats()["refused_v1"] == refused + 1, "nothing in version 1 is accepted in his name yet", a.stats())
    b.advert(); w.settle()
    a.send(b, "now you can"); w.settle()
    b.send(a, "yes"); w.settle()
    got = b.texts(), a.texts()
    check(got == ([("alice", "v1", "now you can")], [("bob", "v1", "yes")]), "his next signed advert settles it", got)
    b.flash = b""
    b.restart(new)
    b.advert(); w.settle()
    a.send(b, "welcome back"); w.settle()
    b.send(a, "thanks"); w.settle()
    got = b.texts(), a.texts()
    check(got == ([("alice", "v2", "welcome back")], [("bob", "v2", "thanks")]), "and back to version 2, though he forgot his counters", got)
    check(no_counter_used_twice(w), "no counter used twice")

    print("version 2 switched off by command")
    b.fw.node_set_v2(b.h, 0)
    b.advert(); w.settle()
    a.send(b, "plain"); w.settle()
    b.send(a, "old style"); w.settle()
    got = b.texts(), a.texts()
    check(got == ([("alice", "v1", "plain")], [("bob", "v1", "old style")]), "both use version 1", got)

    print("tampering")
    w, a, b = setup(new, new)
    a.send(b, "original"); w.settle()
    b.texts()
    a.send(b, "second"); w.run(20)
    b_before = b.stats()
    frame = next(f for _, s, f in reversed(w.air) if s == "alice" and body(f)[0] == 6)
    head = len(frame) - len(body(frame)[3])
    for bit in range(8 * (head + 2), 8 * len(frame)):
        f = bytearray(frame)
        f[bit // 8] ^= 1 << bit % 8
        w.inject(b, bytes(f)); w.run(20)
    w.settle()
    check([t for _, _, t in b.texts()] == ["second"], "no frame with a changed bit is accepted")

    print("two contacts with the same first two bytes of their keys")
    keys, w = {}, World()
    for seed in range(1000, 4000):
        n = Node(w, new, "x", seed)
        if n.key[:2] in keys:
            pair = keys[n.key[:2]], seed
            break
        keys[n.key[:2]] = seed
    w = World()
    a, b, c = Node(w, new, "alice", 1), Node(w, new, "bob", pair[0]), Node(w, new, "carol", pair[1])
    w.add(a, b, c); w.chain(b, a, c)
    for n in (a, b, c):
        n.advert(); w.settle()
    b.send(a, "from bob"); w.settle()
    c.send(a, "from carol"); w.settle()
    a.send(b, "to bob"); w.settle()
    a.send(c, "to carol"); w.settle()
    got = a.texts(), b.texts(), c.texts()
    check(got == ([("bob", "v2", "from bob"), ("carol", "v2", "from carol")], [("alice", "v2", "to bob")], [("alice", "v2", "to carol")]), "not mixed up", got)

    print("hop retries of MeshCore pull request 2670")
    w, a, b, r1, r2 = setup(new, new, new, new)
    a.send(b, "find the way"); w.settle()
    w.air.clear()
    a.send(b, "quiet channel"); w.settle()
    check(len(carriers(w, 0)) == 3 and len(carriers(w, 2)) == 3, "nothing is repeated when nothing is lost", (len(carriers(w, 0)), len(carriers(w, 2))))
    for hop, (s, r) in (("first", (a, r1)), ("middle", (r1, r2)), ("last", (r2, b))):
        lost = []
        w.drop = lambda x, y, f: x is s and y is r and not lost and body(f)[0] == 6 and (lost.append(f) or True)
        b.texts()
        ack = a.send(b, "loss on the %s hop" % hop)[1]; w.settle()
        check(len(lost) == 1 and [t for _, _, t in b.texts()] == ["loss on the %s hop" % hop] and ack in a.log, "loss on the %s hop is repaired without the app" % hop)
    w.drop = lambda s, r, f: False

    b.texts()
    b.fw.node_forget_path(b.h, a.key)
    w.air.clear()
    a.send(b, "no way back"); w.settle()
    sent = [s for s, _ in carriers(w, 0)]
    check(sent == ["alice", "relay0", "relay1"], "a receipt that has to be flooded stops them too", sent)

    print("a repeater dies on the way")
    # alice - r1 - r2 - r4 - bob, and r3 can take the place of r2
    for others in (new, old):
        w = World()
        a, b = Node(w, new, "alice", 1), Node(w, new, "bob", 2)
        r = [Node(w, f, "relay%d" % i, 100 + i, relay=True) for i, f in enumerate((new, others, new, others), 1)]
        w.add(a, b, *r)
        w.chain(a, r[0], r[1], r[3], b)
        w.chain(r[0], r[2], r[3])
        w.drop = lambda s, x, f: r[2] in (s, x) and body(f)[0] != 11 and not repeater_advert(f)       # at first only r2's route is found
        w.get_acquainted(r)
        a.advert(); w.settle(); b.advert(); w.settle()
        a.send(b, "first"); w.settle(); b.send(a, "back"); w.settle()
        a.texts(), b.texts()
        w.drop = lambda s, x, f: r[1] in (s, x)
        w.air.clear()
        result, ack = a.send(b, "around it")
        w.run(40000)
        got = b.texts()
        floods = sum(1 for _, s, f in w.air if f[0] & 3 == 1 and s == "alice")
        check(result == 2 and got == [("alice", "v2", "around it")] and floods == 0, "with %s behind it: arrives by a detour, without a flood" % others.name, (result, got, floods))
        check(r[0].fw.node_detours(r[0].h) == 1, "one detour was taken", r[0].fw.node_detours(r[0].h))
        if others is new:
            check(ack in a.log, "and so does the receipt")

    print("forged and repeated maps")
    recorded = [f for _, s, f in w.air if body(f)[0] == 11]
    buf = C.create_string_buffer(300)
    r[0].fw.node_format_maps(r[0].h, buf)
    before = buf.value
    r[2].fw.node_send_map(r[2].h); w.run(3000)
    genuine = next(f for _, s, f in reversed(w.air) if body(f)[0] == 11)
    forged = 0
    for at in range(len(genuine) - len(body(genuine)[3]) + 8, len(genuine)):
        f = bytearray(genuine); f[at] ^= 0x10; f[len(genuine) - len(body(genuine)[3]) + 4] ^= 1       # with another time, so that it is not just old
        w.inject(r[0], bytes(f)); w.run(20)
    r[0].fw.node_format_maps(r[0].h, buf)
    check(buf.value.count(b"map") == before.count(b"map"), "a map with a changed byte is not used", (before, buf.value))

    print("a group channel in a town with a hub")
    # Four repeaters hear each other and alice.  relay0 is on a hill and also reaches relay4 and relay5, who hear nobody else.
    def town(outer=new, old_ones=()):
        w = World()
        a = Node(w, new, "alice", 1)
        r = [Node(w, outer if i > 3 else old if i in old_ones else new, "relay%d" % i, 100 + i, relay=True) for i in range(6)]
        w.add(a, *r)
        for i in range(4):
            w.chain(a, r[i])
            for j in range(i): w.chain(r[i], r[j])
        w.chain(r[0], r[4]); w.chain(r[0], r[5])
        for n in r:
            if n.fw is new: n.fw.node_set_relaying(n.h, 1, 1)
        return w, a, r

    def talk(w, a, *listeners, count=60, before=lambda: None):
        """Sends group messages.  Returns how many each listener got, and for each message, who relayed it in which order."""
        for n in listeners: n.take("group")
        order = []
        for i in range(count):
            w.air.clear(); before()
            a.fw.node_send_group(a.h, b"alice", b"%f" % random.random()); w.run(12000)
            order.append([s for _, s, f in w.air if body(f)[0] == 5 and s != a.name])
        return [len(set(n.take("group"))) for n in listeners], order

    def with_people(w, *at, fw=new):
        people = [Node(w, fw, "person%d" % i, 50 + i) for i in range(len(at))]
        w.add(*people)
        for p, r in zip(people, at): w.chain(p, r)
        for n in w.nodes:
            if not n.relay: n.fw.node_add_channel(n.h, 0, b"0123456789abcdef")
        return people

    w, a, r = town()
    p = with_people(w, r[4], r[5])
    got, order = talk(w, a, *p)
    check(got == [60, 60] and all(len(o) == 6 for o in order), "before there are maps, everybody relays", (got, order[0]))
    w.get_acquainted(r)
    got, order = talk(w, a, *p)
    check(got == [60, 60], "with maps, the outer ones still hear everything", got)
    check(all(o[0] == "relay0" for o in order), "the one on the hill goes first", [o[0] for o in order])
    used = sum(map(len, order)) / 60
    check(used < 5 and sum(n.fw.node_left_out(n.h) for n in r) > 60, "needless relays are left out", used)
    p[0].fw.node_set_time(p[0].h, w.time())
    check(p[0].fw.node_send_notice(p[0].h) == 1, "a person who hears one repeater tells it"); w.settle()
    check([n.fw.node_dependents(n.h) for n in r] == [0, 0, 0, 0, 1, 0], "and only that one takes note", [n.fw.node_dependents(n.h) for n in r])
    check(p[0].fw.node_most_new(p[0].h) == 1, "the person sees that the repeater is new")

    print("somebody who hears one repeater in the middle of the town")
    for fw in (new, old):
        w, a, r = town()
        p = with_people(w, r[2], fw=fw)
        w.get_acquainted(r)
        got, order = talk(w, a, *p)
        check(got[0] < 60, "%s: misses some while nobody knows" % fw.name, got)
        if fw is new:
            check(p[0].fw.node_send_notice(p[0].h) == 1 and a.fw.node_send_notice(a.h) == 0, "tells its home repeater. Alice, who hears four, does not"); w.settle()
        else:
            p[0].advert(); w.run(70000); a.advert(); w.run(70000); a.advert(); w.run(70000)
        check([n.fw.node_dependents(n.h) for n in r] == [0, 0, 1, 0, 0, 0], "only that one takes care", [n.fw.node_dependents(n.h) for n in r])
        got, order = talk(w, a, *p)
        check(got == [60], "and from then on, nothing is missed", got)

    print("repeaters of the last release at the edge, which send no maps")
    w, a, r = town(outer=old)
    p = with_people(w, r[4], r[5])
    w.get_acquainted(r)
    got, order = talk(w, a, *p)
    check(got == [60, 60] and all("relay0" in o for o in order), "are not forgotten", got)

    print("one that nobody has ever heard an advert of")
    w, a, r = town(outer=old)
    p = with_people(w, r[4], r[5])
    w.get_acquainted(r[:4])
    r[0].fw.node_set_relaying(r[0].h, 0, 1)        # as during the first 15 hours after a start
    talk(w, a, *p, count=5)
    r[0].fw.node_set_relaying(r[0].h, 1, 1)
    got, order = talk(w, a, *p)
    check(got == [60, 60] and all("relay0" in o for o in order), "is noticed by its relays", got)

    print("somebody forges copies, to silence the repeater on the hill")
    for signal, harmed in ((30, False), (10, True)):
        w, a, r = town()
        p = with_people(w, r[4], r[5])
        w.get_acquainted(r)
        everybody = b"".join(n.key[:2] for n in r)
        w.on_air = lambda s, f: s is a and body(f)[0] == 5 and w.inject(r[0], bytes([f[0], 0x40 | 6]) + everybody[2:] + r[3].key[:2] + body(f)[3], signal)
        got, order = talk(w, a, *p)
        w.on_air = None
        if not harmed: check(got == [60, 60], "in vain, if the signal does not fit", got)
        else: print("        if the signal fits, too, %s of 60 arrive (known limit: paths are not signed)" % got)

    print("version 1 messages, requests and adverts are floods too")
    w, a, r = town()
    w.get_acquainted(r)
    b = Node(w, old, "bob", 2); w.add(b); w.chain(b, r[4])
    a.advert(); w.settle(); b.advert(); w.settle()
    check(deliver(w, b, a, "hello") and a.texts() == [("bob", "v1", "hello")], "a private message from the edge arrives")

    print("a group channel whose hash is the marker")
    w = World()
    a, b, c = Node(w, new, "alice", 1), Node(w, new, "bob", 2), Node(w, old, "carol", 3)
    r = Node(w, new, "relay", 100, relay=True)
    w.add(a, b, c, r)
    for n in (a, b, c):
        w.chain(n, r)
    for i in range(100000):
        secret = random.randbytes(16)
        a.fw.node_add_channel(a.h, 0, secret)
        if a.fw.node_channel_hash(a.h) == MARKER:
            break
    for n in (b, c):
        n.fw.node_add_channel(n.h, 0, secret)
    for i in range(200):
        a.fw.node_send_group(a.h, b"alice", b"group text %d" % i)
        a.fw.node_send_group_data(a.h, b"group data %d" % i)
        w.run(8000)
    for n in (b, c):
        check(len(set(n.take("group"))) == 200 and len(set(n.take("data"))) == 200, "%s (%s) reads all of it" % (n.name, n.fw.name))

    print("\n%s" % ("%d FAILED" % failures if failures else "all passed"))
    return failures > 0


if __name__ == "__main__":
    sys.exit(main())
