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
        self.log, self.contacts, self.flash, self.keys = [], {}, b"", b""
        self.slow = 0           # its clock, in seconds behind the others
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
            b = C.create_string_buffer(self.fw.node_keys_size(self.h))
            self.fw.node_read_keys(self.h, b)
            self.keys = b.raw
        self.fw.node_free(self.h)
        self.start(firmware or self.fw)
        for key, contact in self.contacts.items():
            self.fw.node_import_contact(self.h, key, contact)
        if self.fw.can_v2 and self.flash:
            self.fw.node_write_flash(self.h, self.flash, len(self.flash))
        if self.fw.can_v2 and self.keys:
            self.fw.node_write_keys(self.h, self.keys)

    def advert(self):
        self.fw.node_advert(self.h, self.name.encode())

    def send(self, to, text, attempt=0, timestamp=None):
        """Returns how it went out (0 failed, 1 flood, 2 direct) and what the app is told to wait for."""
        ack = C.c_uint32()
        self.timestamp = timestamp or self.world.unique_time()
        result = self.fw.node_send(self.h, to.key, self.timestamp, attempt, text.encode(), C.byref(ack))
        return result, "ack %08x" % ack.value

    def path_to(self, other):
        b = C.create_string_buffer(64)
        n = self.fw.node_path_ids(self.h, other.key, b)
        return b.raw[:n].hex()

    def take(self, kind):
        found = [e[len(kind) + 1:] for e in self.log if e.startswith(kind + " ")]
        self.log = [e for e in self.log if not e.startswith(kind + " ")]
        return found

    def texts(self):
        """Messages shown since the last call: (sender, version, text)"""
        return [(m.split(" ", 3)[0], m.split(" ", 3)[1], m.split(" ", 3)[3]) for m in self.take("msg")]

    def stats(self):
        s = (C.c_uint32 * 12)()
        self.fw.node_stats(self.h, s)
        return dict(zip(("sent", "confirmed", "received", "repeats", "refused_v1", "unreadable", "sent_native", "native_floods", "native_floods_ok", "renewals", "started_over", "routes_broken"), s))


class World:
    def __init__(self):
        self.now, self.nodes, self.links, self.air = 0, [], {}, []
        self.signal = {}        # (sender, receiver): dB, else 10
        self.on_air = None      # called for every frame
        self.drop = lambda sender, receiver, frame: False
        self.used_time = self.offset = 0

    def time(self):
        return START + self.offset + self.now // 1000

    def unique_time(self):          # the app never gives two messages the same time
        self.used_time = max(self.used_time + 1, self.time())
        return self.used_time

    def add(self, *nodes):
        self.nodes += nodes

    def chain(self, *nodes):
        for a, b in zip(nodes, nodes[1:]):
            self.links.setdefault(a, set()).add(b)
            self.links.setdefault(b, set()).add(a)

    def run(self, ms, until=None, step=20):
        end = self.now + ms
        buf = C.create_string_buffer(300)
        while self.now < end and not (until and until()):
            self.now += step
            for n in self.nodes:
                n.fw.node_set_time(n.h, self.time() - n.slow)
                n.fw.node_tick(n.h, step)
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

    def fw_queue_empty(self):
        return all(n.fw.node_queue(n.h) == 0 for n in self.nodes)

    def skip(self, seconds):        # only the clocks go on
        self.offset += seconds

    def two_byte_ids(self, *nodes):
        for n in nodes: n.fw.node_set_id_size(n.h, 2)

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
    oldest = Firmware(sys.argv[3], "v1.13.0", False)        # drops packets with IDs of 2 bytes in their path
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
    for i in range(150):
        results.append(a.send(b, "f%d" % i)[0]); w.run(6000)
    n = sum(r != 0 for r in results)
    check(0 < n < 150 and not any(results[n:]), "stops sending when counters can no longer be saved", results)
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
    b.flash = b.keys = b""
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
    def town(outer=new, old_ones=(), seeds={}):
        w = World()
        a = Node(w, new, "alice", 1)
        r = [Node(w, outer if i > 3 else old if i in old_ones else new, "relay%d" % i, seeds.get(i, 100 + i), relay=True) for i in range(6)]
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
            if not n.relay: n.fw.node_add_channel(n.h, 0, b"0123456789abcdef", b"test")
        return people

    w, a, r = town()
    p = with_people(w, r[4], r[5])
    got, order = talk(w, a, *p)
    check(got == [60, 60] and all(len(o) == 6 for o in order), "before there are maps, everybody relays", (got, order[0]))
    w.get_acquainted(r)
    got, order = talk(w, a, *p)
    check(got == [60, 60], "with maps, the outer ones still hear everything", got)
    check(sum(o[0] == "relay0" for o in order) > 40, "the one on the hill mostly goes first", [o[0] for o in order])
    used = sum(map(len, order)) / 60
    check(used < 5.4 and sum(n.fw.node_left_out(n.h) for n in r) > 40, "needless relays are left out", used)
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
    check(sum(o[0] == "relay0" for o in order) < 35, "and with two old ones out of five, nobody waits for a turn", sum(o[0] == "relay0" for o in order))

    print("a repeater of the last release in the middle, whom all others hear")
    w, a, r = town(old_ones=(1,))
    p = with_people(w, r[1], r[4], r[5])
    w.get_acquainted(r)
    got, order = talk(w, a, *p)
    check(got == [60, 60, 60], "everybody hears everything", got)
    check(sum(n.fw.node_left_out(n.h) for n in r if n.fw is new) > 40, "relays are left out nevertheless, as the maps show how well it hears the others", sum(n.fw.node_left_out(n.h) for n in r if n.fw is new))

    print("one that nobody has ever heard an advert of")
    w, a, r = town(outer=old)
    p = with_people(w, r[4], r[5])
    w.get_acquainted(r[:4])
    r[0].fw.node_set_relaying(r[0].h, 0, 1)        # as during the first 15 hours after a start
    talk(w, a, *p, count=5)
    r[0].fw.node_set_relaying(r[0].h, 1, 1)
    got, order = talk(w, a, *p)
    check(got == [60, 60] and all("relay0" in o for o in order), "is noticed by its relays", got)

    print("one that nobody has heard an advert of, and that has the same 1-byte ID as a repeater in the town")
    town_id, probe = town()[2][2].key[0], World()
    twin = next(i for i in range(1000, 3000) if Node(probe, old, "", i, relay=True).key[0] == town_id)
    w, a, r = town(outer=old, seeds={4: twin})
    p = with_people(w, r[4], r[5])
    w.get_acquainted(r[:4] + [r[5]])
    r[0].fw.node_set_relaying(r[0].h, 0, 1)
    talk(w, a, *p, count=5)
    r[0].fw.node_set_relaying(r[0].h, 1, 1)
    w.nodes.remove(r[5]); r[5].fw.node_free(r[5].h); w.links[r[0]].discard(r[5])       # so that only the twin is left to be thought of
    w.run(4 * 86400000, step=60000)                 # and it has not been heard for longer than an old repeater may be silent
    for n in r[:4]: n.fw.node_send_map(n.h); w.run(3000)
    for n in r[:4]: n.fw.node_send_map(n.h); w.run(3000)
    r[0].fw.node_set_relaying(r[0].h, 0, 1)
    talk(w, a, p[0], count=5)
    r[0].fw.node_set_relaying(r[0].h, 1, 1)
    got, order = talk(w, a, p[0])
    check(got == [60] and all("relay0" in o for o in order), "is told apart by the ways that its copies take", (got, sum("relay0" in o for o in order)))

    print("a repeater restarts and has lost the time")
    w, a, r = town()
    w.get_acquainted(r)
    def has_map_of(n, other):
        b = C.create_string_buffer(300); n.fw.node_format_maps(n.h, b)
        return any(line.upper().startswith(other.key[:2].hex().upper()) and "map" in line for line in b.value.decode().splitlines())
    check(has_map_of(r[0], r[1]), "its neighbour has its map")
    r[1].restart(); r[1].slow = 900 * 86400
    w.run(101 * 60000, step=1000)
    for n in r[:4]: n.fw.node_repeater_advert(n.h, n.name.encode()); w.run(3000)
    for _ in range(2):
        for n in r[:4]: n.fw.node_send_map(n.h); w.run(3000)
    check(has_map_of(r[0], r[1]), "and accepts it again after the last one has expired")

    print("receipts of version 1 over repeaters that shorten them")
    for middle in (oldest, old, new):
        w, a, b, *r = setup(old, old, new, middle, new)
        a.send(b, "hello"); w.settle(); a.send(b, "again"); w.settle()
        w.air.clear()
        for i in range(10): a.send(b, "n%d" % i); w.settle()
        sent = [sum(1 for _, s, f in w.air if s == n.name and body(f)[0] in (3, 10)) for n in r]
        check(sent == [10] * 3, "%s: 10 receipts, and nothing is sent again without need" % middle.name, sent)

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
        a.fw.node_add_channel(a.h, 0, secret, b"test")
        if a.fw.node_channel_hash(a.h) == MARKER:
            break
    for n in (b, c):
        n.fw.node_add_channel(n.h, 0, secret, b"test")
    for i in range(200):
        a.fw.node_send_group(a.h, b"alice", b"group text %d" % i)
        a.fw.node_send_group_data(a.h, b"group data %d" % i)
        w.run(8000)
    for n in (b, c):
        check(len(set(n.take("group"))) == 200 and len(set(n.take("data"))) == 200, "%s (%s) reads all of it" % (n.name, n.fw.name))

    print("fresh keys")
    def secrets(x, y):
        out = []
        for p, q in ((x, y), (y, x)):
            d = C.create_string_buffer(32); p.fw.node_secret(p.h, q.key, d); out.append(d.raw)
        return out
    def epochs(x, y): return x.fw.node_epoch(x.h, y.key), y.fw.node_epoch(y.h, x.key)
    def talk_until(w, a, b, epoch, lost=0, most=12):
        """They write to each other until both use the keys of this epoch. Returns the number of messages, or None."""
        for i in range(most):
            x, y = (a, b) if i % 2 == 0 else (b, a)
            if not deliver(w, x, y, "m%d" % i): return None
            w.settle()
            if epochs(a, b) == (epoch, epoch): return i + 1
        return None
    w, a, b, r = setup(new, new, new)
    first = secrets(a, b)
    n = talk_until(w, a, b, 1)
    check(n is not None and n <= 6, "are in use after a few messages", (n, epochs(a, b)))
    s1 = secrets(a, b)
    check(s1[0] == s1[1] != first[0], "both sides have the same ones, and they are new")
    check(a.take("notice") == b.take("notice") == [], "without bothering the user")
    a.texts(), b.texts()
    a.send(b, "x" * 160); w.settle()
    check(b.texts() == [("alice", "v2", "x" * 160)], "long messages, which have no room for a key, still arrive")

    print("  restarts, at every point of the exchange")
    for stop in range(1, 7):
        for who in (0, 1, 2):
            w, a, b, r = setup(new, new, new)
            for i in range(stop):
                x, y = (a, b) if i % 2 == 0 else (b, a)
                deliver(w, x, y, "s%d" % i)
            for x in (a, b):
                x.fw.node_lazy_save(x.h)
            if who != 1: a.restart()
            if who != 0: b.restart()
            n = talk_until(w, a, b, 1)
            sec = secrets(a, b)
            if n is None or sec[0] != sec[1] or a.take("notice") or b.take("notice"):
                check(False, "after %d messages, %s restarted" % (stop, ("alice", "bob", "both")[who]), (n, epochs(a, b)))
    check(True, "18 cases tried")

    print("  power lost before the last changes were saved")
    bad = 0
    for stop in range(1, 7):
        for who in (0, 1):
            w, a, b, r = setup(new, new, new)
            for i in range(stop):
                x, y = (a, b) if i % 2 == 0 else (b, a)
                deliver(w, x, y, "s%d" % i)
            (a, b)[who].restart()        # what was only waiting to be saved is gone
            n = talk_until(w, a, b, 1)
            sec = secrets(a, b)
            bad += n is None or sec[0] != sec[1]
    check(bad == 0, "12 cases tried", bad)

    print("  one frame in three lost")
    results = []
    for seed in range(12):
        w, a, b, *_ = setup(new, new, new, new)
        w.drop = lambda s, r, f: random.random() < 0.33
        confirmed = sum(deliver(w, *((a, b) if i % 2 == 0 else (b, a)), "k%d" % i) for i in range(16))
        w.drop = lambda s, r, f: False
        n = talk_until(w, a, b, 1); sec = secrets(a, b)
        results.append((n is not None and sec[0] == sec[1]) or (n, sec[0] == sec[1], confirmed, epochs(a, b)))
        if not no_counter_used_twice(w): results.append(False)
    check(all(x is True for x in results), "they always end up with the same keys", results)

    print("  one side loses its storage")
    for who_writes in ("the one who lost it", "the other one"):
        w, a, b, r = setup(new, new, new)
        talk_until(w, a, b, 1)
        a.texts(), b.texts(), a.take("notice"), b.take("notice")
        a.flash = a.keys = b""
        a.fw.node_set_flash(a.h, 0)
        a.fw.node_free(a.h); contacts = dict(a.contacts); a.start(new)
        b.advert(); w.settle()
        x, y = (a, b) if who_writes == "the one who lost it" else (b, a)
        ok = deliver(w, x, y, "who are you"); w.settle()
        check(ok and [t for _, _, t in y.texts()] == ["who are you"], "%s writes first: it arrives" % who_writes)
        notices = b.take("notice")
        check(len(notices) == 1 and "started over" in notices[0], "bob is told that alice has started over", notices)
        n = talk_until(w, a, b, 1); sec = secrets(a, b)
        check(n is not None and sec[0] == sec[1] != s1[0], "and they agree on new keys", (n, epochs(a, b)))

    print("  renewed again after 30 days")
    w, a, b, r = setup(new, new, new)
    talk_until(w, a, b, 1)
    for day in (8, 31): w.skip(day * 86400); a.advert(); w.settle(); b.advert(); w.settle(); w.run(700000, step=5000)
    n = talk_until(w, a, b, 2); s2 = secrets(a, b)
    check(n is not None and s2[0] == s2[1] != s1[0], "second renewal", (n, epochs(a, b)))
    recorded = [f for _, s, f in w.air if s == "alice" and body(f)[0] == 6]
    a.texts(), b.texts(), b.take("notice")
    for f in recorded: w.inject(b, f); w.run(40)
    w.settle()
    check(b.texts() == [] and b.take("notice") == [], "recordings from all epochs are ignored, without a false alarm")

    print("a flood that is lost at its start")
    def line(*fws, person=new, other=new):
        """alice - r0 - r1 - ... - bob, who have a group channel in common"""
        w = World()
        a, b = Node(w, person, "alice", 1), Node(w, other, "bob", 2)
        r = [Node(w, f, "relay%d" % i, 100 + i, relay=True) for i, f in enumerate(fws)]
        w.add(a, b, *r); w.chain(a, *r, b)
        for n in (a, b): n.fw.node_add_channel(n.h, 0, b"0123456789abcdef", b"test")
        return w, a, b, r
    def losing(w, sender, receiver, count):
        """The first frames from one to the other get lost"""
        lost = []
        w.drop = lambda s, x, f: s is sender and x is receiver and len(lost) < count and (lost.append(f) or True)
        return lost
    def say(w, a, b, text="hello all"):
        w.air.clear()
        a.fw.node_send_group(a.h, a.name.encode(), text.encode()); w.run(60000)
        return b.take("group"), [s for _, s, _ in w.air]

    for person, middle in ((old, new), (new, new), (new, old)):
        w, a, b, r = line(middle, middle, person=person)
        losing(w, a, r[0], 1)
        got, sent = say(w, a, b)
        if person is old: check(got == [], "from %s: nobody hears of it" % person.name, got)
        else: check(got == ["alice: hello all"] and sent == ["alice", "alice", "relay0", "relay1"], "from new, over %s: is sent once more, and arrives" % middle.name, (got, sent))
    w, a, b, r = line(new, new)
    losing(w, a, r[0], 9)
    got, sent = say(w, a, b)
    check(sent == ["alice"] * 3, "at most twice more", sent)
    times = [t for t, _, _ in w.air]
    check(all(1500 < y - x < 6000 for x, y in zip(times, times[1:])), "after a few seconds", times)
    w, a, b, r = line(new, new)
    got, sent = say(w, a, b)
    check(got == ["alice: hello all"] and sent == ["alice", "relay0", "relay1"], "and not at all if a repeater is heard", (got, sent))
    for second in (new, old):
        w, a, b, r = line(new, second, new)
        losing(w, r[0], r[1], 1)
        got, sent = say(w, a, b)
        check(got == ["alice: hello all"] and sent == ["alice", "relay0", "relay0", "relay1", "relay2"], "the first repeater does the same for %s" % second.name, (got, sent))
    w, a, b, r = line(new, new, new)
    losing(w, r[1], r[2], 1)
    got, sent = say(w, a, b)
    check(got == [] and sent == ["alice", "relay0", "relay1"], "the second one does not", (got, sent))
    w, a, b, r = line(new, new)
    a.fw.node_set_resending(a.h, 0); losing(w, a, r[0], 1)
    got, sent = say(w, a, b)
    check(got == [] and sent == ["alice"], "nor does anybody who has switched it off", (got, sent))
    for other in (new, old, oldest):
        w, a, b, r = line(other=other)
        got, sent = say(w, a, b)
        check(got == ["alice: hello all"] and sent == ["alice"] * 3, "without any repeater, %s shows it once" % other.name, (got, sent))
    for other in (new, old):          # private messages, version 2 and version 1
        w, a, b, r = line(new, new, other=other)
        a.advert(); w.settle(); b.advert(); w.settle()
        lost = losing(w, a, r[0], 1)
        ack = a.send(b, "private")[1]; w.run(20000)
        check(len(lost) == 1 and [t for _, _, t in b.texts()] == ["private"] and ack in a.log, "a private message to %s arrives at the first attempt" % other.name)
        check(w.fw_queue_empty(), "and nothing is left in the queues")

    print("the automatic limit for floods")
    def busy_line(use, floods=60, signals=0, n=12, fw=new):
        w, a, b, r = line(*[fw] * n)
        for x in r:
            if fw is new: x.fw.node_set_channel(x.h, use, signals, floods)
        w.run(400000, step=200)       # until all have measured it
        return w, a, b, r
    def reach(w, kind):
        return max([int(s[5:]) + 1 for _, s, f in w.air if s.startswith("relay") and body(f)[0] in kind] or [0])
    for use, group, advert in ((0, 12, 12), (19, 10, 3), (27, 7, 2), (55, 4, 1), (80, 3, 1)):
        w, a, b, r = busy_line(use)
        measured = [x.fw.node_channel_use(x.h) for x in r]
        check(all(abs(m - use) <= 3 for m in measured), "%d%%: measured" % use, measured)
        w.air.clear(); say(w, a, b); got = reach(w, (5,))
        check(got == group, "%d%%: a group message is relayed by %d repeaters" % (use, group), got)
        w.air.clear(); r[0].fw.node_repeater_flood(r[0].h, b"relay0"); w.run(60000); got = reach(w, (4,)) - 1
        check(got == min(advert, 11), "%d%%: a repeater's advert by %d" % (use, advert), got)
    check(sum(x.fw.node_over_limit(x.h) for x in r) == 2, "both are counted", [x.fw.node_over_limit(x.h) for x in r])
    w, a, b, r = busy_line(55)
    a.advert(); w.run(60000); got = reach(w, (4,))
    check(got == 4, "55%: the advert of a person, who sends it by hand, goes as far as a group message", got)
    w, a, b, r = busy_line(0)
    a.advert(); w.run(60000); b.advert(); w.run(60000)
    for x in r: x.fw.node_set_channel(x.h, 55, 0, 60)
    w.run(400000, step=200); w.air.clear()
    a.send(b, "private"); w.run(60000); got = reach(w, (6,))
    check(got == 10, "55%: a private message by 10", got)
    w, a, b, r = busy_line(90, floods=0)
    say(w, a, b); check(reach(w, (5,)) == 12, "switched off: by all 12", reach(w, (5,)))
    w, a, b, r = busy_line(5, signals=95)
    check(r[0].fw.node_channel_use(r[0].h) in (9, 10, 11), "constant interference counts only as much as the packets", r[0].fw.node_channel_use(r[0].h))
    w, a, b, r = busy_line(40, signals=30)
    check(abs(r[0].fw.node_channel_use(r[0].h) - 70) <= 3, "packets on top of each other count in full", r[0].fw.node_channel_use(r[0].h))
    w.run(3600000, step=60000)        # asleep most of the time
    got = r[0].fw.node_channel_use(r[0].h)
    check(got <= 1, "a device that sleeps, and wakes up once a minute, does not think that the channel is busy", got)

    print("native version 2")
    AUTO, CARRIED, NATIVE = 0, 1, 2         # the first flood of a message
    def native_world(n_relays=4, ready=lambda i: True, floods=NATIVE, fw=lambda i: new):
        w = World()
        a, b = Node(w, new, "alice", 1), Node(w, new, "bob", 2)
        r = [Node(w, fw(i), "relay%d" % i, 100 + i, relay=True) for i in range(n_relays)]
        w.add(a, b, *r)
        for n in (a, b): n.fw.node_set_native(n.h, 1, floods)
        for i, n in enumerate(r):
            if n.fw is new:
                n.fw.node_set_native(n.h, int(ready(i)), 0)
                n.fw.node_set_relaying(n.h, 0, 1)       # leaving out relays has tests of its own, above
        return w, a, b, r
    def natives(w, kind=None): return [(s, f) for _, s, f in w.air if f[0] >> 6 == 1 and kind in (None, f[0] >> 2 & 15)]
    def meet(w, a, b, r):
        w.get_acquainted(r)
        for n in r: n.fw.node_repeater_flood(n.h, n.name.encode()); w.run(6000)
        a.advert(); w.settle(); b.advert(); w.settle()

    w, a, b, r = native_world()
    w.chain(a, *r, b)
    meet(w, a, b, r)
    w.air.clear()
    res, ack = a.send(b, "hello"); w.settle()
    check(b.texts() == [("alice", "v2", "hello")] and ack in a.log and res == 1, "a flood finds the way", (res, a.log[-3:]))
    check(len(natives(w, 0)) == 5 and not carriers(w), "and nothing travels inside version 1", (len(natives(w, 0)), len(carriers(w))))
    check(a.fw.node_path(a.h, b.key) == 0x44 and b.fw.node_path(b.h, a.key) == 0x44, "both know the route, with IDs of 2 bytes")
    w.air.clear()
    res, ack = a.send(b, "along the route"); w.settle()
    check(res == 2 and ack in a.log and len(natives(w, 0)) == 5 and len(natives(w, 2)) == 6 and not carriers(w), "then along the route. Only the receipt is sent twice on its last link", (res, len(natives(w, 0)), len(natives(w, 2))))
    check(natives(w, 6) == [], "without extra packets")
    for hop, (s, x) in enumerate(((a, r[0]), (r[1], r[2]), (r[3], b))):
        lost = []
        w.drop = lambda p, q, f: p is s and q is x and not lost and f[0] >> 6 == 1 and (lost.append(f) or True)
        ack = a.send(b, "loss %d" % hop)[1]; w.settle()
        check(lost and ack in a.log and b.texts()[-1][2] == "loss %d" % hop, "a loss on link %d is repaired" % (2 * hop))
    # the next hop has it, but nobody hears that it has passed it on
    w.air.clear(); lost = []
    w.drop = lambda p, q, f: p is r[1] and q is r[0] and f[0] >> 6 == 1 and f[0] >> 2 & 15 == 0
    ack = a.send(b, "unheard")[1]; w.settle()
    check(len(natives(w, 6)) == 1 and ack in a.log and [t for _, _, t in b.texts()] == ["unheard"], "a repeat that was not needed is answered by a hop receipt", len(natives(w, 6)))
    w.drop = lambda s, r, f: False

    print("  one frame in seven lost")
    results = []
    for floods in (CARRIED, NATIVE):
        w, a, b, r = native_world(floods=floods)
        w.chain(a, *r, b); meet(w, a, b, r)
        w.drop = lambda s, r, f: random.random() < 1 / 7
        confirmed = sum(deliver(w, a, b, "n%d" % i) for i in range(100))
        w.drop = lambda s, r, f: False; w.settle()
        shown = [t for _, _, t in b.texts()]
        check(len(shown) == len(set(shown)) and confirmed <= len(shown), "%s: shown once, %d of 100 arrive, %d confirmed" % ("native" if floods == NATIVE else "inside version 1", len(shown), confirmed))
        check(no_counter_used_twice(w), "no counter used twice")
        results.append(confirmed)
    check(results[1] >= results[0] - 8 and results[1] >= 91, "native does as well", results)

    print("  a repeater dies, and nobody can take its place")
    # alice - r0 - r1 - bob, and alice - r0 - r2 - bob: r2 has weak links, so it is second best. Neighbour maps show no way from r2 to a person
    w, a, b, r = native_world(3)
    w.chain(a, r[0], r[1], b); w.chain(r[0], r[2], b)
    for x, y in ((r[0], r[2]), (r[2], b)): w.signal[x, y] = w.signal[y, x] = -8
    meet(w, a, b, r)
    a.send(b, "hello"); w.settle(); b.texts()
    check(a.path_to(b) == (r[0].key[:2] + r[1].key[:2]).hex(), "the better route is chosen, not the first one", a.path_to(b))
    w.drop = lambda s, x, f: r[1] in (s, x)
    w.air.clear()
    res, ack = a.send(b, "another way"); w.run(60000)
    check([t for _, _, t in b.texts()] == ["another way"] and ack in a.log, "arrives without the app doing anything", a.log[-3:])
    check(len(natives(w, 4)) >= 1 and a.stats()["routes_broken"] == 1, "because the repeater before it reports back", len(natives(w, 4)))
    check(a.path_to(b) == (r[0].key[:2] + r[2].key[:2]).hex() and not any(f[0] & 3 == 1 and s == "alice" for _, s, f in w.air), "over the second best route, without a flood", a.path_to(b))

    print("  a detour changes the route for both")
    w, a, b, r = native_world()
    w.chain(a, r[0], r[1], r[3], b); w.chain(r[0], r[2], r[3])
    for x, y in ((r[0], r[2]), (r[2], r[3])): w.signal[x, y] = w.signal[y, x] = -5
    meet(w, a, b, r)
    a.send(b, "hello"); w.settle(); b.texts()
    w.drop = lambda s, x, f: r[1] in (s, x)
    res, ack = a.send(b, "around"); w.run(60000)
    new_way = (r[0].key[:2] + r[2].key[:2] + r[3].key[:2]).hex()
    check(ack in a.log and a.path_to(b) == new_way and b.path_to(a) == "".join(reversed([new_way[i:i+4] for i in (0, 4, 8)])), "both learn the way that worked", (a.path_to(b), b.path_to(a)))

    print("  a repeater that does not take part in native version 2 is no detour for it")
    for route_in_v1 in (False, True):
        w, a, b, r = native_world(ready=lambda i: i != 2)
        w.chain(a, r[0], r[1], r[3], b); w.chain(r[0], r[2], r[3])
        for x, y in ((r[0], r[2]), (r[2], r[3])): w.signal[x, y] = w.signal[y, x] = -5
        meet(w, a, b, r)
        a.send(b, "hello"); w.settle(); b.texts()
        check(a.path_to(b) == (r[0].key[:2] + r[1].key[:2] + r[3].key[:2]).hex(), "a route without it")
        if route_in_v1: a.fw.node_set_native(a.h, 0, 0)
        w.drop = lambda s, x, f: r[1] in (s, x)
        w.air.clear()
        res, ack = a.send(b, "around"); w.run(60000)
        check([t for _, _, t in b.texts()] == ["around"], "%s: arrives" % ("inside version 1" if route_in_v1 else "native"))
        check(r[0].fw.node_detours(r[0].h) == int(route_in_v1), "%s" % ("over that repeater" if route_in_v1 else "but not by a detour over it"), r[0].fw.node_detours(r[0].h))

    print("  somebody has moved")
    w, a, b, r = native_world(5)
    w.chain(a, r[0], r[1], r[2], b); w.chain(r[2], r[3], r[4])
    meet(w, a, b, r)
    a.send(b, "hello"); w.settle(); b.texts()
    w.links[r[2]].remove(b); w.links[b].remove(r[2]); w.chain(r[4], b)
    w.air.clear()
    res, ack = a.send(b, "found you"); w.run(60000)
    check([t for _, _, t in b.texts()] == ["found you"] and ack in a.log, "is found by a small flood", a.log[-3:])
    check(len(natives(w, 7)) == 3 and not any(f[0] & 3 == 1 and s in ("alice", "relay0", "relay1") for _, s, f in w.air), "that begins where they were last seen", len(natives(w, 7)))
    check(len(a.path_to(b)) == 20, "and alice knows the new route", a.path_to(b))

    print("  routes, one by one, with floods inside version 1")
    for ready, native in ((lambda i: True, True), (lambda i: i != 1, False)):
        w, a, b, r = native_world(3, ready, floods=CARRIED)
        w.chain(a, *r, b)
        w.two_byte_ids(a, b)
        meet(w, a, b, r)
        a.send(b, "hello"); w.settle(); b.texts()
        check(natives(w, 0) == [], "the first message floods inside version 1")
        w.air.clear(); res, ack = a.send(b, "again"); w.settle()
        check([t for _, _, t in b.texts()] == ["again"] and ack in a.log and (natives(w, 0) != []) == native, "every repeater ready: %s, so native: %s" % (native, native))
    w, a, b, r = native_world(3, floods=CARRIED, fw=lambda i: old if i == 1 else new)
    w.chain(a, *r, b); w.two_byte_ids(a, b); meet(w, a, b, r)
    a.send(b, "hello"); w.settle(); a.send(b, "again"); w.settle()
    check([t for _, _, t in b.texts()] == ["hello", "again"] and natives(w, 0) == [], "one of the last release on the way: inside version 1")

    print("  which floods are native: the receipts decide")
    w, a, b, r = native_world(3, floods=AUTO)
    w.chain(a, *r, b); meet(w, a, b, r)
    def flood(w, a, b, text, tries=2):          # how the first flood went, and whether the message arrived
        a.fw.node_forget_path(a.h, b.key); w.air.clear()
        ok = deliver(w, a, b, text, tries=tries)
        return natives(w, 0) != [], ok and [t for _, _, t in b.texts()] == [text]
    check(flood(w, a, b, "first") == (False, True), "the first one to a contact is carried")
    got = [flood(w, a, b, "n%d" % i) for i in range(10)]
    check(got == [(True, True)] * 10, "after that they are native, as there are new repeaters at both ends", got)
    check(a.fw.node_flood_level(a.h, b.key) == 0, "every one of them")
    w.drop = lambda s, x, f: f[0] >> 6 == 1        # they no longer get through
    got = [flood(w, a, b, "o%d" % i) for i in range(60)]
    check(all(ok for _, ok in got), "if they stop getting through, the second attempt arrives")
    check(sum(n for n, _ in got) in (6, 7) and a.fw.node_flood_level(a.h, b.key) == 5, "and fewer and fewer are native", [i for i, (n, _) in enumerate(got) if n])
    a.fw.node_lazy_save(a.h); a.restart(); a.fw.node_set_native(a.h, 1, AUTO)
    check(a.fw.node_flood_level(a.h, b.key) == 5, "which is still known after a restart")
    w.drop = lambda s, x, f: False
    got = [flood(w, a, b, "p%d" % i) for i in range(70)]
    check(all(ok for _, ok in got) and [n for n, _ in got[-5:]] == [True] * 5, "until they do again", [i for i, (n, _) in enumerate(got) if n][:8])
    for mode, native in ((CARRIED, False), (NATIVE, True)):
        for n in (a, b): n.fw.node_set_native(n.h, 1, mode)
        got = [flood(w, a, b, "m%d%d" % (mode, i)) for i in range(5)]
        check(got == [(native, True)] * 5, "set to version %d: always" % (1 + native), got)

    print("  few new repeaters at one end")
    w, a, b, r = native_world(3, floods=AUTO, fw=lambda i: old if i == 2 else new)
    b.fw.node_set_new_around(b.h, 0)
    w.chain(a, *r, b); meet(w, a, b, r)
    got = [flood(w, a, b, "q%d" % i) for i in range(30)]
    check(all(ok for _, ok in got) and [i for i, (n, _) in enumerate(got) if n][:1] == [8] and sum(n for n, _ in got) <= 2, "seven carried ones go first, and few are native", [i for i, (n, _) in enumerate(got) if n])

    print("  a receipt that comes after the next attempt")
    w, a, b, r = native_world(1, floods=AUTO)
    w.chain(a, *r, b); meet(w, a, b, r)
    flood(w, a, b, "hello"); flood(w, a, b, "hello again")
    a.fw.node_forget_path(a.h, b.key)
    held = []
    w.drop = lambda s, x, f: x is a and s is r[0] and f[0] >> 6 == 1 and (f[0] >> 2 & 15) in (2, 3) and not held.append(f)
    res, ack = a.send(b, "slow"); w.run(8000)
    w.drop = lambda s, x, f: False
    late = held[-1]
    res, ack2 = a.send(b, "another"); level = a.fw.node_flood_level(a.h, b.key)
    w.inject(a, late); w.settle()
    check(level == 1 and a.fw.node_flood_level(a.h, b.key) == 0 and ack in a.log, "counts after all", (level, a.fw.node_flood_level(a.h, b.key)))

    print("  a kind of packet that nobody here knows")
    w, a, b, r = native_world(3)
    w.chain(a, *r, b); meet(w, a, b, r)
    w.air.clear(); a.fw.node_send_unknown(a.h); w.settle()
    check([s for s, _ in natives(w, 10)] == ["alice", "relay0", "relay1", "relay2"], "is passed on once by every repeater", [s for s, _ in natives(w, 10)])
    check(b.texts() == [] and b.stats()["unreadable"] == 0, "and ignored by people")

    print("secure groups")
    key = b"fedcba9876543210"
    for name in (b"v2:family", b"v2s:family"):
        for relays in ((new, new), (old, new)):
            w = World()
            a, b, c, x = Node(w, new, "alice", 1), Node(w, new, "bob", 2), Node(w, new, "carol", 3), Node(w, old, "oldie", 4)
            r = [Node(w, f, "relay%d" % i, 100 + i, relay=True) for i, f in enumerate(relays)]
            w.add(a, b, c, x, *r); w.chain(a, r[0], r[1], b); w.chain(r[1], c); w.chain(r[1], x)
            for n in (a, b, c, x): n.fw.node_add_channel(n.h, 0, key, name)
            a.advert(); w.settle()
            for i in range(20): a.fw.node_send_group(a.h, b"alice", b"text %d" % i); w.run(9000)
            want = ["alice: text %d" % i for i in range(20)]
            check(b.take("group") == want and c.take("group") == want, "%s over %s: everybody reads it" % (name.decode(), [n.fw.name for n in r]))
            check(x.take("group") == [], "a member with the last release does not")
            x.fw.node_send_group(x.h, b"alice", b"forged"); w.settle()
            check(b.take("group") == [], "and its version 1 messages are not accepted")
            recorded = [f for _, s, f in w.air if s == "alice" and body(f)[0] == 6]
            b.fw.node_lazy_save(b.h); b.restart(); b.fw.node_add_channel(b.h, 0, key, name)
            for f in recorded: w.inject(b, f); w.run(20)
            w.settle()
            check(len(b.take("group")) <= 7, "recordings are ignored, except perhaps those of the last minute before a restart")
            # carol writes in alice's name: she has the key of the channel, and changes only the sender's ID
            if name.startswith(b"v2s"):
                n = c.fw.node_forge_group(c.h, a.key, b"I am alice"); w.settle()
                got = b.take("group")
                check(got == ["%s (unknown): I am alice" % a.key[:2].hex().upper()], "somebody else in the group cannot write in her name", got)
                too_long = a.fw.node_send_group(a.h, b"alice", b"x" * 102)
                check(too_long == 0 and a.fw.node_send_group(a.h, b"alice", b"y" * 101) == 1, "up to 101 characters"); w.settle()
                check(b.take("group") == ["alice: " + "y" * 101], "arrive")
            a.fw.node_send_group_data(a.h, b"some data"); w.settle()
            check(b.take("data") == ([] if name.startswith(b"v2s") else ["some data"]), "group data", None)

    print("  where private messages are native")
    w, a, b, r = native_world(3)
    w.chain(a, *r, b); meet(w, a, b, r)
    for n in (a, b): n.fw.node_add_channel(n.h, 0, key, b"v2:family")
    w.air.clear()
    for i in range(10): a.fw.node_send_group(a.h, b"alice", b"g%d" % i); w.run(9000)
    check(b.take("group") == ["alice: g%d" % i for i in range(10)] and len(carriers(w, 1)) >= 40 and not natives(w, 1), "they still travel inside version 1", (len(carriers(w, 1)), len(natives(w, 1))))

    print("behind an old repeater that nobody on this side knows about")
    for border in (old, oldest):
        for floods in (AUTO, CARRIED, NATIVE):
            print("  a repeater with %s, and floods %s" % (border.name, ("as learnt", "inside version 1", "native")[floods]))
            w = World()
            a, near, b = Node(w, new, "alice", 1), Node(w, new, "carol", 2), Node(w, new, "bob", 3)
            r = [Node(w, f, "relay%d" % i, 100 + i, relay=True) for i, f in enumerate((new, new, border))]
            w.add(a, near, b, *r)
            w.chain(a, r[0], r[1], r[2], b); w.chain(r[1], near)
            for n in (a, near, b, r[0], r[1]): n.fw.node_set_native(n.h, 1, floods)
            for n in r[:2]: n.fw.node_set_relaying(n.h, 0, 1)
            w.get_acquainted(r[:2])
            for n in r[:2]: n.fw.node_repeater_flood(n.h, n.name.encode()); w.run(6000)
            for n in (a, near, b): n.advert(); w.settle()
            w.skip(8 * 86400); w.settle()           # what came with bob's advert is forgotten
            for n in (a, near, b): n.fw.node_set_native(n.h, 1, floods); n.fw.node_add_channel(n.h, 0, key, b"v2:family")
            w.air.clear()
            for i in range(5): a.fw.node_send_group(a.h, b"alice", b"g%d" % i); w.run(9000)
            want = ["alice: g%d" % i for i in range(5)]
            check(near.take("group") == want and b.take("group") == want, "a group message reaches both sides")
            check(natives(w, 1) == [] and {p[1] >> 6 for p in (body(f) for _, _, f in w.air) if p[0] == 6} == {0}, "inside version 1, with IDs of 1 byte")
            w.air.clear()
            check(deliver(w, a, b, "private", tries=2) and [t for _, _, t in b.texts()] == ["private"], "a private message arrives by the second attempt")
            check((natives(w, 0) != []) == (floods == NATIVE), "the first was %s" % ("native" if floods == NATIVE else "inside version 1"))
            check(deliver(w, b, a, "and back", tries=2) and [t for _, _, t in a.texts()] == ["and back"], "and so does the answer")

    print("\n%s" % ("%d FAILED" % failures if failures else "all passed"))
    return failures > 0


if __name__ == "__main__":
    sys.exit(main())
