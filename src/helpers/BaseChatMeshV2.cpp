#ifdef ENABLE_V2

// Private and group messages in version 2.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md
//
// PROTOTYPE.  The cryptography has not been reviewed.  Do not rely on it to protect anything yet.
//
// Who gets version 2: a contact whose signed advert says that it can read it, or that has written to us in version 2 before, and
// channels whose name begins with "v2:" or "v2s:".  Everything else (requests, logins, commands) stays in version 1.
//
// How it travels: as such if every repeater on the way is ready for it, and else inside a version 1 group data packet, which existing
// repeaters pass on.

#include <helpers/BaseChatMesh.h>
#include <helpers/RoutingPolicy.h>
#include <helpers/UTF8Helpers.h>
#include <helpers/v2/V2Group.h>

// The cryptography needs a lot of stack, and the main task of nRF52 boards has only 4 KB.  In functions of their own, which must not be
// inlined, these give it back before anything else is called.
#define V2_OWN_FRAME   __attribute__((noinline))

static V2_OWN_FRAME int openV2(const uint8_t* secret, const uint8_t* sender, const uint8_t* recipient, mcv2::Kind kind,
                               const uint8_t* fixed, size_t len, uint32_t& counter, uint8_t* text) {
  mcv2::Keys keys;
  return mcv2::messageKeys(keys, secret, sender, recipient) ? mcv2::open(keys, kind, fixed, len, counter, text) : 0;
}

static V2_OWN_FRAME int sealV2(const uint8_t* secret, const uint8_t* sender, const uint8_t* recipient, mcv2::Kind kind, uint32_t counter,
                               const uint8_t* text, size_t len, uint8_t* dest) {
  mcv2::Keys keys;
  return mcv2::messageKeys(keys, secret, sender, recipient) ? mcv2::seal(keys, kind, recipient, sender, counter, text, len, dest) : 0;
}

// 'sender' and 'recipient' are those of the message that is confirmed
static V2_OWN_FRAME void makeV2Receipt(const uint8_t* secret, const uint8_t* sender, const uint8_t* recipient, uint32_t counter, uint8_t* dest) {
  mcv2::Keys keys;
  mcv2::messageKeys(keys, secret, sender, recipient);     // not an invalid key, as a message was sealed or opened with it before
  mcv2::receipt(keys, counter, dest);
}

static V2_OWN_FRAME int openV2Group(const uint8_t* secret, const uint8_t* fixed, size_t len, uint32_t& counter, uint8_t* text) {
  mcv2::Keys keys;
  mcv2::groupKeys(keys, secret);
  return mcv2::open(keys, mcv2::GROUP, fixed, len, counter, text);
}

static V2_OWN_FRAME int sealV2Group(const uint8_t* secret, const uint8_t* sender, uint32_t counter, const uint8_t* text, size_t len, uint8_t* dest) {
  mcv2::Keys keys;
  mcv2::groupKeys(keys, secret);
  return mcv2::seal(keys, mcv2::GROUP, keys.third, sender, counter, text, len, dest);
}

static bool isSamePath(const uint8_t* a, uint8_t a_len, const uint8_t* b, uint8_t b_len) {
  return a_len == b_len && memcmp(a, b, (a_len & 63) * ((a_len >> 6) + 1)) == 0;
}

// The way back.  Valid until the next call.
BaseChatMesh::V2Path BaseChatMesh::reverseV2Path(const uint8_t* ids, uint8_t len) {
  int size = (len >> 6) + 1, count = len & 63;
  for (int i = 0; i < count; i++) memcpy(&v2_reversed[i * size], &ids[(count - 1 - i) * size], size);
  return V2Path(v2_reversed, len);
}

// Tells two messages apart, or recognises another attempt at the same one
static uint32_t hashOfText(uint32_t timestamp, const uint8_t* text, size_t len) {
  uint32_t h = 2166136261u ^ timestamp;
  while (len--) h = (h ^ *text++) * 16777619u;
  return h ? h : 1;
}

// ---- who, and with which keys ----

bool BaseChatMesh::usesV2(const ContactInfo& contact) const {
  return isV2Enabled() && contact.type == ADV_TYPE_CHAT && ((contact.v2.caps & ADV_CAP_V2_IN_V1) || contact.v2.isUsed());
}

void BaseChatMesh::noteV2Caps(ContactInfo& contact, uint16_t caps) {
  bool went_back = contact.v2.isUsed() && !(caps & ADV_CAP_V2_IN_V1);
  if (contact.v2.caps == caps && !went_back) return;

  // Adverts are signed, and older ones than the last are ignored.  So this is the contact's own word that it no longer reads
  // version 2, for example after installing other firmware, and nobody else can bring it about.
  if (went_back) {
    contact.v2.flags &= ~V2_FLAG_USED;
    if (V2Keyring* k = findV2Keyring(contact)) k->renewal.clear();
    saveV2Keys();
    onV2Notice(contact, "This contact has gone back to older firmware. Messages are no longer protected by version 2.");
  }
  contact.v2.caps = caps;
  onV2StateChanged();
}

void BaseChatMesh::resetV2Counters() {
  for (int i = 0; i < num_contacts; i++) {
    uint16_t caps = contacts[i].v2.caps;    // a matter of the contact, not of us
    contacts[i].v2 = V2State();
    contacts[i].v2.caps = caps;
  }
  for (V2Keyring& k : v2_keyrings) k.renewal.clear();
}

V2Keyring* BaseChatMesh::findV2Keyring(const ContactInfo& contact) {
  for (V2Keyring& k : v2_keyrings) if (!k.isFree() && memcmp(k.contact, contact.id.pub_key, sizeof(k.contact)) == 0) return &k;
  return NULL;
}

// For a contact that has none yet.  Returns NULL if all are taken: then the long-term keys stay in use.
V2Keyring* BaseChatMesh::addV2Keyring(const ContactInfo& contact) {
  V2Keyring* free = NULL;
  for (V2Keyring& k : v2_keyrings) {
    if (!k.isFree() && lookupContactByPubKey(k.contact, sizeof(k.contact)) == NULL) k.renewal.clear();       // the contact has been removed
    if (k.isFree()) free = &k;
  }
  if (free) memcpy(free->contact, contact.id.pub_key, sizeof(free->contact));
  return free;
}

// Random numbers for keys.  Radio noise goes in at the start, and what has come out cannot be worked out from what is left.
V2_OWN_FRAME bool BaseChatMesh::getV2Random(uint8_t dest[32]) {
  if (!v2_random_seeded) return false;
  uint8_t more[12];
  uint32_t now = _ms->getMillis();
  getRNG()->random(more, 8);
  memcpy(&more[8], &now, 4);
  for (uint8_t step = 0; step < 2; step++) {
    SHA256 sha;
    sha.update(v2_random, 32);
    sha.update(more, sizeof(more));
    sha.update(&step, 1);
    sha.finalize(step == 0 ? dest : v2_random, 32);
  }
  return true;
}

void BaseChatMesh::seedV2Random(const uint8_t* noise, size_t len) {
  SHA256 sha;
  sha.update(noise, len);
  sha.update(self_id.pub_key, PUB_KEY_SIZE);
  sha.finalize(v2_random, 32);
  v2_random_seeded = true;
}

bool BaseChatMesh::saveV2Keyring(V2Keyring* k) {
  if (!k->renewal.has(mcv2::Renewal::UNSAVED)) return true;
  if (!saveV2Keys()) return false;
  for (V2Keyring& each : v2_keyrings) each.renewal.saved();
  return true;
}

bool BaseChatMesh::nextV2Counter(ContactInfo& contact, uint32_t& counter) {
  mcv2::SendCounter& sent = contact.v2.sent;
  counter = sent.peek(getRTCClock()->getCurrentTime());
  if (counter == 0) return false;    // used up
  if (counter >= sent.limit()) {
    uint32_t old_limit = sent.limit();
    sent.raiseLimit(counter);
    if (!saveV2States()) {        // using a counter that is not covered in flash could repeat it after a restart
      sent.setLimit(old_limit);
      return false;
    }
  }
  sent.use(counter);
  return true;
}

// ---- sending ----

// The packet with everything but the route.  'dest' is where the sealed part goes: in place, as the stack is only 4 KB on some boards.
mesh::Packet* BaseChatMesh::beginV2Packet(mcv2::Kind kind, bool as_native, uint8_t*& dest) {
  mesh::Packet* pkt = obtainNewPacket();
  if (pkt == NULL) return NULL;
  if (as_native) {
    pkt->header = PAYLOAD_VER_2 << PH_VER_SHIFT | kind << PH_TYPE_SHIFT;    // ROUTE_TYPE_* set later
    pkt->payload[0] = 0;                                                    // hop field: no cost yet, or no hops passed
    dest = &pkt->payload[1];
  } else {
    pkt->header = PAYLOAD_TYPE_GRP_DATA << PH_TYPE_SHIFT;
    dest = &pkt->payload[2];
  }
  return pkt;
}

mesh::Packet* BaseChatMesh::finishV2Packet(mesh::Packet* pkt, mcv2::Kind kind, int sealed_len) {
  if (sealed_len == 0) {
    releasePacket(pkt);
    return NULL;
  }
  pkt->payload_len = pkt->getPayloadVer() == PAYLOAD_VER_2 ? 1 + sealed_len : mcv2::wrapCarrier(kind, &pkt->payload[2], sealed_len, pkt->payload);
  return pkt;
}

// 'plain' has mcv2::OFFER_SIZE bytes of room in front of the text, for a new key.  'epoch' tells which keys were used.
mesh::Packet* BaseChatMesh::createV2Packet(ContactInfo& to, mcv2::Kind kind, bool as_native, bool first_try, uint32_t counter, uint8_t* plain, size_t len, uint8_t& epoch) {
  const uint8_t* long_term = to.getSharedSecret(self_id);
  const uint8_t* secret = long_term;
  const uint8_t* text = &plain[mcv2::OFFER_SIZE];
  epoch = 0;

  V2Keyring* k = findV2Keyring(to);
  if (k == NULL && kind == mcv2::MESSAGE && to.v2.isUsed()) k = addV2Keyring(to);
  if (k) {
    mcv2::Renewal& r = k->renewal;
    uint8_t random[32];
    if (to.v2.isUsed() && r.isDue(getRTCClock()->getCurrentTime()) && getV2Random(random)) {
      r.begin(random);
      clean(random, sizeof(random));
    }
    bool wants = r.wantsToOffer(first_try) && len + mcv2::OFFER_SIZE <= mcv2::MAX_TEXT;
    // Neither a new key nor what follows from it may be used before it is in flash, or a restart at the wrong moment could leave
    // the two sides with different keys
    bool is_saved = saveV2Keyring(k);
    secret = r.forSending(long_term, is_saved && first_try && kind == mcv2::MESSAGE);
    epoch = secret == r.present(long_term) ? r.epoch() : r.nextEpoch();
    if (is_saved && wants) {
      r.writeOffer(plain);
      text = plain;
      len += mcv2::OFFER_SIZE;
    }
    r.onMessage();
  }
  uint8_t* dest;
  mesh::Packet* pkt = beginV2Packet(kind, as_native, dest);
  if (pkt == NULL) return NULL;
  return finishV2Packet(pkt, kind, sealV2(secret, self_id.pub_key, to.id.pub_key, kind, counter, text, len, dest));
}

bool BaseChatMesh::canGoNative(const ContactInfo& to, const uint8_t* path, uint8_t path_len) const {
#ifdef V2_NATIVE
  return isV2NativeAllowed() && (to.v2.caps & ADV_CAP_VERSION_MASK) >= 2 && path_len != OUT_PATH_UNKNOWN && v2_repeaters.isRouteReady(path, path_len);
#else
  return false;
#endif
}

// See mcv2::FloodChoice.  It begins only when the contact has written to us, and with that told whether there are new repeaters around it.
bool BaseChatMesh::shouldFloodNative(ContactInfo& to) {
#ifdef V2_NATIVE
  if (!isV2NativeAllowed() || (to.v2.caps & ADV_CAP_VERSION_MASK) < 2 || getV2Floods() == V2_FLOODS_CARRIED) return false;
  if (getV2Floods() == V2_FLOODS_NATIVE) return true;
  return to.v2.isUsed() && canV2FloodLeave() && to.v2.floods.next((to.v2.flags & V2_FLAG_NEW_AROUND) && isEveryHopRetried());
#else
  return false;
#endif
}

void BaseChatMesh::judgeNativeFlood(ContactInfo& to, V2Pending& w, bool arrived) {
  if (w.native_flood == 0 || (w.native_flood == 2 && !arrived)) return;
  if (arrived) v2_stats.native_floods_ok++;
  to.v2.floods.judge(!arrived ? 1 : w.native_flood == 2 ? -2 : -1);        // -2: we had given up on it too early
  w.native_flood = arrived ? 0 : 2;
}

void BaseChatMesh::sendV2Direct(mesh::Packet* pkt, const uint8_t* path, uint8_t path_len, uint32_t delay_millis) {
  uint8_t ids[MAX_PATH_SIZE];
  int size = (path_len >> 6) + 1, count = path_len & 63;
  if (pkt->getPayloadVer() == PAYLOAD_VER_2 && size > mcv2::ID_SIZE) {      // IDs have 2 bytes there
    for (int i = 0; i < count; i++) memcpy(&ids[i * mcv2::ID_SIZE], &path[i * size], mcv2::ID_SIZE);
    path = ids;
    path_len = mcv2::PATH_SIZE_BITS | count;
  }
  if (pkt->getPayloadVer() == PAYLOAD_VER_2 && count == 0) path_len = 0;
  sendDirect(pkt, path, path_len, delay_millis);
}

int BaseChatMesh::sendV2Message(ContactInfo& to, uint32_t timestamp, uint8_t attempt, const char* text, uint32_t& expected_ack, uint32_t& est_timeout) {
  int text_len = strlen(text);
  if (text_len > MAX_TEXT_LEN) return MSG_SEND_FAILED;

  uint8_t floods = 1;
#ifdef ADAPTIVE_RETRY
  bool flood = shouldFlood(to, timestamp, attempt, floods);
#else
  bool flood = to.out_path_len == OUT_PATH_UNKNOWN;
#endif
  // The app knows a message by 4 bytes that it expects in the confirmation.  Nobody can predict them.
  expected_ack = 0;
  uint32_t airtime = 0;
  bool native = false;
  // Of the floods of one message, only the first may be native
  uint8_t n = !flood ? 0 : attempt == 0 || isEveryHopRetried() ? floods : 2;
  if (!sendV2Attempt(to, timestamp, attempt == 0, n, false, text, text_len, expected_ack, airtime, native)) return MSG_SEND_FAILED;

  // Kept for one more try, in case a repeater reports that the route is broken
  V2LastMessage& m = v2_last;
  memcpy(m.contact, to.id.pub_key, sizeof(m.contact));
  m.timestamp = timestamp;
  m.ack = expected_ack;
  m.len = text_len;
  m.floods = floods;
  memcpy(m.text, text, text_len);

  if (flood) {
    est_timeout = calcFloodTimeoutMillisFor(airtime) * (floods > 1 ? 2 : 1);
  } else {
    // Of a version 2 packet, every hop is tried up to three times and then around
    est_timeout = calcDirectTimeoutMillisFor(native ? airtime * 10 / 7 : airtime, to.out_path_len);
  }
  txt_send_timeout = futureMillis(est_timeout);
  return flood ? MSG_SEND_SENT_FLOOD : MSG_SEND_SENT_DIRECT;
}

// 'flood': 0 = by the known route, 1 = the first flood of this message, 2 = a further one.  'ack' is what the app was told to expect, or 0
// if this makes it.  With 'new_route', the contact should answer by the way this comes.
bool BaseChatMesh::sendV2Attempt(ContactInfo& to, uint32_t timestamp, bool first_try, uint8_t flood, bool new_route, const char* text, int text_len, uint32_t& ack, uint32_t& airtime, bool& native) {
  uint32_t counter;
  if (!nextV2Counter(to, counter)) return false;

  uint8_t plain[mcv2::OFFER_SIZE + 5 + MAX_TEXT_LEN];
  uint8_t* p = &plain[mcv2::OFFER_SIZE];
  p[0] = mcv2::TIMED_TEXT | (isEveryHopRetried() ? mcv2::NEW_AROUND : 0);
  memcpy(&p[1], &timestamp, 4);
  memcpy(&p[5], text, text_len);
  // This contact has not answered to the last native flood, or we would not be here
  for (V2Pending& w : v2_pending) if (w.ack && memcmp(w.contact, to.id.pub_key, sizeof(w.contact)) == 0) judgeNativeFlood(to, w, false);
  native = flood ? flood == 1 && shouldFloodNative(to) : (first_try || new_route) && canGoNative(to, to.out_path, to.out_path_len);
  uint8_t epoch;
  mesh::Packet* pkt = createV2Packet(to, mcv2::MESSAGE, native, first_try, counter, plain, 5 + text_len, epoch);
  if (pkt == NULL) return false;

  uint8_t receipt[mcv2::RECEIPT_SIZE];
  const uint8_t* long_term = to.getSharedSecret(self_id);
  V2Keyring* k = findV2Keyring(to);
  const uint8_t* secret = !k ? long_term : epoch == k->renewal.epoch() ? k->renewal.present(long_term) : k->renewal.forSending(long_term, true);
  makeV2Receipt(secret, self_id.pub_key, to.id.pub_key, counter, receipt);

  V2Pending& w = v2_pending[v2_next_pending];
  ContactInfo* old = w.ack && w.native_flood ? lookupContactByPubKey(w.contact, sizeof(w.contact)) : NULL;
  if (old) judgeNativeFlood(*old, w, false);
  v2_next_pending = (v2_next_pending + 1) % 8;
  memcpy(w.contact, to.id.pub_key, sizeof(w.contact));
  w.counter = counter;
  memcpy(w.receipt_tag, &receipt[4], 4);
  if (ack == 0) memcpy(&ack, &receipt[4], 4);
  if (ack == 0) ack = 1;    // 0 means "none" to the app
  w.ack = ack;
  w.epoch = epoch;
  w.native_flood = native && flood;
  mcv2::Kind kind;
  size_t len;
  const uint8_t* fixed = mesh::viewV2(pkt, kind, len);
  memcpy(w.tag, &fixed[len - mcv2::TAG_AT_END], 4);
  v2_stats.sent++;
  if (native) v2_stats.sent_native++;
  if (w.native_flood) v2_stats.native_floods++;
  if (native && new_route) pkt->payload[0] = mcv2::ROUTE_CHANGED;

  airtime = _radio->getEstAirtimeFor(pkt->getRawLength());
  if (flood) sendFloodScoped(to, pkt); else sendV2Direct(pkt, to.out_path, to.out_path_len, 0);
  return true;
}

// A repeater says that it cannot pass on a message of ours, or we have found out ourselves.  Nobody has signed this, so all it can do
// is make us try another way sooner.  'tag' has 4 bytes.
void BaseChatMesh::onRouteBroken(const uint8_t* tag) {
  V2LastMessage& m = v2_last;
  for (V2Pending& w : v2_pending) {
    if (w.ack == 0 || memcmp(w.tag, tag, 4) != 0) continue;
    memset(w.tag, 0, 4);          // only once
    ContactInfo* to = lookupContactByPubKey(w.contact, sizeof(w.contact));
    if (to == NULL) return;
    v2_stats.routes_broken++;

    bool flood = true;
    for (V2Backup& b : v2_backups) {
      if (b.path_len == OUT_PATH_UNKNOWN || memcmp(b.contact, to->id.pub_key, sizeof(b.contact)) != 0) continue;
      flood = isSamePath(b.path, b.path_len, to->out_path, to->out_path_len);
      if (!flood) to->out_path_len = mesh::Packet::copyPath(to->out_path, b.path, b.path_len);
      b.path_len = OUT_PATH_UNKNOWN;
    }
    if (flood) to->out_path_len = OUT_PATH_UNKNOWN;
    onContactPathUpdated(*to);

    if (m.ack != w.ack || memcmp(m.contact, w.contact, sizeof(m.contact)) != 0 || (flood && m.floods >= 2)) return;
    uint8_t n = flood ? ++m.floods : 0;
    uint32_t ack = m.ack, airtime;
    bool native;
    sendV2Attempt(*to, m.timestamp, false, n, !flood, m.text, m.len, ack, airtime, native);
    return;
  }
}

void BaseChatMesh::sendV2Receipt(const ContactInfo& to, const uint8_t* receipt, bool as_native, const uint8_t* path, uint8_t path_len) {
  uint8_t* dest;
  as_native = as_native && canGoNative(to, path, path_len);
  mesh::Packet* pkt = beginV2Packet(mcv2::RECEIPT, as_native, dest);
  if (pkt == NULL) return;
  memcpy(dest, receipt, mcv2::RECEIPT_SIZE);
  finishV2Packet(pkt, mcv2::RECEIPT, mcv2::RECEIPT_SIZE);

  if (path_len == OUT_PATH_UNKNOWN) {
    sendFloodScoped(to, pkt, V2_REPLY_DELAY);
  } else {
    sendV2Direct(pkt, path, path_len, V2_REPLY_DELAY);
  }
}

// Tells a contact the route by which it can reach us, or with OUT_PATH_UNKNOWN to keep the one that it has.  'back' is the way that this
// packet takes, OUT_PATH_UNKNOWN for a flood.  'confirms' is the counter of the message that this answers.
void BaseChatMesh::sendV2Route(ContactInfo& to, V2Path route, V2Path backup, V2Path back, uint32_t confirms, bool as_native, uint32_t delay_millis) {
  uint8_t plain[mcv2::OFFER_SIZE + 1 + 1 + MAX_PATH_SIZE + 1 + V2_MAX_BACKUP + 4];
  uint8_t* p = &plain[mcv2::OFFER_SIZE];
  int len = 0;
  p[len++] = mcv2::ROUTES | (isEveryHopRetried() ? mcv2::NEW_AROUND : 0);
  p[len++] = route.len;                                       // as in the packet header: size and number of the IDs
  if (route.len != OUT_PATH_UNKNOWN) len += mesh::Packet::writePath(&p[len], route.ids, route.len);
  bool has_backup = backup.len != OUT_PATH_UNKNOWN && (backup.len & 63) * ((backup.len >> 6) + 1) <= V2_MAX_BACKUP;
  p[len++] = has_backup ? backup.len : 0;
  if (has_backup) len += mesh::Packet::writePath(&p[len], backup.ids, backup.len);
  memcpy(&p[len], &confirms, 4); len += 4;

  uint32_t counter;
  uint8_t epoch;
  if (!nextV2Counter(to, counter)) return;
  mesh::Packet* pkt = createV2Packet(to, mcv2::ROUTE, as_native && canGoNative(to, back.ids, back.len), true, counter, plain, len, epoch);
  if (pkt == NULL) return;
  if (back.len == OUT_PATH_UNKNOWN) {
    sendFloodScoped(to, pkt, delay_millis);
  } else {
    sendV2Direct(pkt, back.ids, back.len, delay_millis);
  }
}

// ---- receiving ----

void BaseChatMesh::confirmV2(ContactInfo& from, V2Pending& w) {
  uint8_t ack[4];
  memcpy(ack, &w.ack, 4);
  uint32_t confirmed = w.ack;
  judgeNativeFlood(from, w, true);
  for (V2Pending& each : v2_pending) if (each.ack == confirmed) each.ack = 0;     // all attempts at this message
  if (v2_last.ack == confirmed) v2_last.ack = 0;
  v2_stats.confirmed++;
  txt_send_timeout = 0;
  // The message was sealed with the next keys, so the contact has them
  V2Keyring* k = findV2Keyring(from);
  if (k && k->renewal.has(mcv2::Renewal::COMPUTED) && w.epoch == k->renewal.nextEpoch()) useNextV2Keys(from, *k);
  processAck(ack);      // lets the app know
}

void BaseChatMesh::useNextV2Keys(ContactInfo& contact, V2Keyring& k) {
  k.renewal.onNextKeysUsed(contact.getSharedSecret(self_id), getRTCClock()->getCurrentTime());
  v2_stats.renewals++;
  saveV2Keyring(&k);
}

// A receipt names no sender, but only one of the contacts we have written to can have made it.
bool BaseChatMesh::onV2Receipt(mesh::Packet* packet, const uint8_t* receipt) {
  uint32_t counter = 0;
  for (int i = 0; i < 4; i++) counter |= (uint32_t)receipt[i] << 8*i;

  for (V2Pending& w : v2_pending) {
    if (w.ack == 0 || w.counter != counter || !secure_compare(w.receipt_tag, &receipt[4], 4)) continue;
    ContactInfo* from = lookupContactByPubKey(w.contact, sizeof(w.contact));
    if (from == NULL) continue;
    confirmV2(*from, w);
    if (packet->isRouteFlood() && from->out_path_len != OUT_PATH_UNKNOWN) {
      // we know the way, but the contact still floods, so it seems to have missed ours
      sendV2Route(*from, V2Path(packet->path, packet->path_len), V2Path(), V2Path(from->out_path, from->out_path_len), V2_CONFIRMS_NOTHING,
        packet->getPayloadVer() == PAYLOAD_VER_2, 3000);
    }
    return true;
  }
  return false;
}

bool BaseChatMesh::isForUsV2(mcv2::Kind kind, const uint8_t* fixed) const {
  return (kind == mcv2::MESSAGE || kind == mcv2::ROUTE || kind == mcv2::LOCAL) && memcmp(fixed, self_id.pub_key, 2) == 0;
}

// Of a version 2 flood, several copies may come by different ways.  The first one opens the message, and then we wait for better ones.
void BaseChatMesh::onV2FloodCopy(const mesh::Packet* packet, const uint8_t* tag, uint8_t cost) {
  V2Choice& c = v2_choice;
  if (c.due == 0 || memcmp(c.tag, tag, 4) != 0) return;
  if (cost < c.cost[0]) {
    if (!isSamePath(c.ids[0], c.len[0], packet->path, packet->path_len)) {
      memcpy(c.ids[1], c.ids[0], MAX_PATH_SIZE);
      c.len[1] = c.len[0];
      c.cost[1] = c.cost[0];
    }
    c.len[0] = mesh::Packet::copyPath(c.ids[0], packet->path, packet->path_len);
    c.cost[0] = cost;
  } else if (cost < c.cost[1] && !isSamePath(c.ids[0], c.len[0], packet->path, packet->path_len)) {
    c.len[1] = mesh::Packet::copyPath(c.ids[1], packet->path, packet->path_len);
    c.cost[1] = cost;
  }
}

// The waiting is over: answer with the best route and the next best
void BaseChatMesh::sendV2Choice() {
  V2Choice& c = v2_choice;
  c.due = 0;
  ContactInfo* from = lookupContactByPubKey(c.contact, sizeof(c.contact));
  if (from == NULL) return;
  V2Path back;
  if (!c.flood_answer) back = reverseV2Path(c.ids[0], c.len[0]);
  if (from->out_path_len == OUT_PATH_UNKNOWN && back.len != OUT_PATH_UNKNOWN) {
    from->out_path_len = mesh::Packet::copyPath(from->out_path, back.ids, back.len);
    onContactPathUpdated(*from);
  }
  sendV2Route(*from, V2Path(c.ids[0], c.len[0]), c.cost[1] == 255 ? V2Path() : V2Path(c.ids[1], c.len[1]), back, c.counter, true, 0);
}

bool BaseChatMesh::onV2Recv(mesh::Packet* packet, mcv2::Kind kind, const uint8_t* fixed, size_t len) {
  if (!isV2Enabled() || kind == mcv2::ADVERT || kind > mcv2::LOCAL) return false;
  if ((kind == mcv2::BROKEN || kind == mcv2::LOCAL) && packet->getPayloadVer() != PAYLOAD_VER_2) return false;      // never inside version 1
  if (kind == mcv2::RECEIPT) return len == mcv2::RECEIPT_SIZE && onV2Receipt(packet, fixed);
  if (kind == mcv2::GROUP) {
    if (len > mcv2::OVERHEAD) onV2Group(packet, fixed, len);
    return false;          // for others as well
  }
  if (kind == mcv2::BROKEN) {
    if (len == mcv2::BROKEN_SIZE) onRouteBroken(&fixed[4]);
    return true;
  }
  if (!isForUsV2(kind, fixed) || len <= mcv2::OVERHEAD) return false;
  mcv2::Kind sealed_as = kind == mcv2::LOCAL ? mcv2::MESSAGE : kind;

  // Several contacts can share the 2 bytes that name the sender, and each may have several keys, so try all of them
  ContactInfo* seems_from = NULL;
  uint8_t text[mcv2::MAX_TEXT + 1];
  for (int i = 0; i < num_contacts; i++) {
    ContactInfo& from = contacts[i];
    if (from.isEmptySlot() || memcmp(&fixed[2], from.id.pub_key, 2) != 0) continue;
    seems_from = &from;
    const uint8_t* long_term = from.getSharedSecret(self_id);
    V2Keyring* k = findV2Keyring(from);
    mcv2::Renewal::Which which = mcv2::Renewal::PRESENT;
    for (int n = 0; which != mcv2::Renewal::END; n++) {
      const uint8_t* secret = k ? k->renewal.candidate(n, long_term, which) : long_term;
      if (secret == NULL) continue;
      uint32_t counter;
      int text_len = openV2(secret, from.id.pub_key, self_id.pub_key, sealed_as, fixed, len, counter, text);
      if (text_len > 0) {
        text[text_len] = 0;
        // The receipt depends on the keys of this message, which may be about to change
        uint8_t receipt[mcv2::RECEIPT_SIZE];
        makeV2Receipt(secret, from.id.pub_key, self_id.pub_key, counter, receipt);
        onV2Opened(from, packet, sealed_as, counter, text, text_len, which, receipt, &fixed[len - mcv2::TAG_AT_END]);
        return true;
      }
      if (k == NULL) break;
    }
  }
  if (seems_from) onV2Unreadable(*seems_from, packet);
  return false;
}

// Perhaps we have lost our storage, and with it the keys that this contact uses now.  Then only we can put that right, by writing with
// the long-term key.  Anybody can send something that cannot be read, so answer rarely.
void BaseChatMesh::onV2Unreadable(ContactInfo& from, mesh::Packet* packet) {
  v2_stats.unreadable++;
  if (findV2Keyring(from) || (v2_next_reminder && !millisHasNowPassed(v2_next_reminder))) return;
  v2_next_reminder = futureMillis(10*60*1000);
  V2Keyring* k = addV2Keyring(from);
  uint8_t random[32];
  if (k == NULL || !getV2Random(random)) return;
  k->renewal.begin(random);
  clean(random, sizeof(random));
  bool flood = packet->isRouteFlood();
  sendV2Route(from, flood ? V2Path(packet->path, packet->path_len) : V2Path(), V2Path(), flood ? V2Path() : V2Path(from.out_path, from.out_path_len),
    V2_CONFIRMS_NOTHING, false, V2_REPLY_DELAY);
}

// Returns true if this message was seen before, sealed anew for another attempt
bool BaseChatMesh::isV2Repeat(const uint8_t* sender, uint32_t hash) {
  for (V2Recent& r : v2_recent) if (r.hash == hash && memcmp(r.sender, sender, 4) == 0) return true;
  V2Recent& r = v2_recent[v2_next_recent];
  v2_next_recent = (v2_next_recent + 1) % 16;
  memcpy(r.sender, sender, 4);
  r.hash = hash;
  return false;
}

void BaseChatMesh::onV2Opened(ContactInfo& from, mesh::Packet* packet, mcv2::Kind kind, uint32_t counter, uint8_t* text, int len,
                              mcv2::Renewal::Which which, const uint8_t* receipt, const uint8_t* tag) {
  if (!from.v2.window.accept(counter)) {
    MESH_DEBUG_PRINTLN("onV2Opened: counter %u was seen before, or is too old", counter);
    return;
  }
  from.v2.flags |= V2_FLAG_USED;
  from.lastmod = getRTCClock()->getCurrentTime();
  onV2StateChanged();

  V2Keyring* k = findV2Keyring(from);
  bool started_over = k && which == mcv2::Renewal::LONG_TERM;
  if (k && which == mcv2::Renewal::OTHER && k->renewal.has(mcv2::Renewal::COMPUTED)) useNextV2Keys(from, *k);
  if (k) k->renewal.onMessage();

  if ((text[0] & 0x0F) == mcv2::RENEWAL && len > mcv2::OFFER_SIZE) {
    if (started_over) k->renewal.clear();
    if (!k || k->isFree()) k = addV2Keyring(from);
    for (int i = 0; k && i < 2; i++) {
      auto result = k->renewal.onOffer(text, which, from.getSharedSecret(self_id));
      uint8_t random[32];
      if (result == mcv2::Renewal::STARTED_OVER) {
        started_over = true;
        k->renewal.clear();
        k = addV2Keyring(from);
        i = -1;
        which = mcv2::Renewal::PRESENT;
      } else if (result == mcv2::Renewal::NEEDS_KEY_PAIR && getV2Random(random)) {
        k->renewal.begin(random);
        clean(random, sizeof(random));
      } else {
        break;
      }
    }
    text += mcv2::OFFER_SIZE;
    len -= mcv2::OFFER_SIZE;
  } else if (started_over) {
    k->renewal.clear();
  }
  if (k) onV2StateChanged();
  if (started_over) {
    v2_stats.started_over++;
    onV2Notice(from, "This contact's radio has started over with new keys, for example after its storage was erased. If you did not expect that, ask by another way.");
  }

  bool is_native = packet->getPayloadVer() == PAYLOAD_VER_2;
  uint8_t content = text[0] & 0x0F;
  from.v2.flags = (from.v2.flags & ~V2_FLAG_NEW_AROUND) | (text[0] & mcv2::NEW_AROUND ? V2_FLAG_NEW_AROUND : 0);
#ifdef V2_NATIVE
  if (is_native && packet->isRouteFlood()) v2_repeaters.onNativeRoute(packet->path, packet->path_len, getRTCClock()->getCurrentTime() / 86400);
#endif
  if (kind == mcv2::MESSAGE && (content == mcv2::TEXT || content == mcv2::TIMED_TEXT)) {
    int start = content == mcv2::TIMED_TEXT ? 5 : 1;
    if (len < start || !mesh::isValidUtf8TextAndPadding(&text[start], len - start)) {
      MESH_DEBUG_PRINTLN("onV2Opened: invalid text");
      return;
    }
    uint32_t timestamp = counter + mcv2::EPOCH_2024;
    if (content == mcv2::TIMED_TEXT) memcpy(&timestamp, &text[1], 4);

    // Every attempt at a message has another counter, but the same time and text
    bool is_repeat = content == mcv2::TIMED_TEXT && isV2Repeat(from.id.pub_key, hashOfText(timestamp, &text[start], len - start));
    if (is_repeat) {
      v2_stats.repeats++;     // the sender missed our receipt, so send another, but show the message only once
    } else {
      v2_stats.received++;
      onMessageRecv(from, packet, timestamp, (const char *) &text[start]);
    }

    if (packet->isRouteFlood() && is_native) {        // wait for better copies, then answer all at once
      V2Choice& c = v2_choice;
      if (c.due) sendV2Choice();
      memcpy(c.contact, from.id.pub_key, sizeof(c.contact));
      memcpy(c.tag, tag, 4);
      c.counter = counter;
      c.len[0] = mesh::Packet::copyPath(c.ids[0], packet->path, packet->path_len);
      c.cost[0] = packet->payload[0];
      c.cost[1] = 255;
      c.flood_answer = is_repeat;       // our first answer seems to have got lost on its way
      c.due = futureMillis(600 + 2*_radio->getEstAirtimeFor(packet->getRawLength()));
      if (c.due == 0) c.due = 1;
    } else if (packet->isRouteFlood()) {
      sendV2Route(from, V2Path(packet->path, packet->path_len), V2Path(), V2Path(), counter, false, V2_REPLY_DELAY);
    } else {
      mcv2::Native hops;
      V2Path passed, back(from.out_path, from.out_path_len);
      if (is_native && hops.parse(packet->getPayloadType(), false, packet->payload, packet->payload_len)) {
        passed = V2Path(hops.passedIds(), mcv2::PATH_SIZE_BITS | hops.passed());
        if (hops.isRouteChanged() || back.len == OUT_PATH_UNKNOWN) back = reverseV2Path(passed.ids, passed.len);
        if (hops.isRouteChanged()) {      // somebody on the way has found a better one, so both of us use that from now on
          from.out_path_len = mesh::Packet::copyPath(from.out_path, back.ids, back.len);
          onContactPathUpdated(from);
          sendV2Route(from, passed, V2Path(), back, counter, true, V2_REPLY_DELAY);
          return;
        }
      }
      sendV2Receipt(from, receipt, is_native, back.ids, back.len);
    }
  } else if (kind == mcv2::ROUTE && content == mcv2::ROUTES && len >= 2 && (text[1] == OUT_PATH_UNKNOWN || mesh::Packet::isValidPathLen(text[1]))) {
    uint8_t path_len = text[1];
    int next = 2;
    if (path_len != OUT_PATH_UNKNOWN) next += (path_len & 63) * ((path_len >> 6) + 1);
    if (next >= len || !mesh::Packet::isValidPathLen(text[next])) return;
    uint8_t backup_len = text[next++];
    const uint8_t* backup = &text[next];
    next += (backup_len & 63) * ((backup_len >> 6) + 1);
    if (next + 4 > len) return;
    uint32_t confirms;
    memcpy(&confirms, &text[next], 4);

    if (path_len != OUT_PATH_UNKNOWN) {
      from.out_path_len = mesh::Packet::copyPath(from.out_path, &text[2], path_len);
      onContactPathUpdated(from);
    }
    if (backup_len & 63) keepV2Backup(from, backup, backup_len);
    if (confirms != V2_CONFIRMS_NOTHING) {
      for (V2Pending& w : v2_pending) {
        if (w.ack == 0 || w.counter != confirms || memcmp(w.contact, from.id.pub_key, sizeof(w.contact)) != 0) continue;
      #ifdef V2_NATIVE
        if (w.native_flood && path_len != OUT_PATH_UNKNOWN) {
          uint16_t day = getRTCClock()->getCurrentTime() / 86400;
          v2_repeaters.onNativeRoute(from.out_path, from.out_path_len, day);
          if (backup_len & 63) v2_repeaters.onNativeRoute(backup, backup_len, day);
        }
      #endif
        confirmV2(from, w);
        break;
      }
    }
    if (packet->isRouteFlood()) {     // tell it the way to us in return
      sendV2Route(from, V2Path(packet->path, packet->path_len), V2Path(), V2Path(from.out_path, from.out_path_len), V2_CONFIRMS_NOTHING, is_native, 500);
    }
  }
}

void BaseChatMesh::keepV2Backup(const ContactInfo& contact, const uint8_t* path, uint8_t path_len) {
  if ((path_len & 63) * ((path_len >> 6) + 1) > V2_MAX_BACKUP) return;
  V2Backup* b = NULL;
  for (V2Backup& each : v2_backups) if (memcmp(each.contact, contact.id.pub_key, sizeof(each.contact)) == 0) b = &each;
  if (b == NULL) {
    b = &v2_backups[v2_next_backup];
    v2_next_backup = (v2_next_backup + 1) % 8;
  }
  memcpy(b->contact, contact.id.pub_key, sizeof(b->contact));
  b->path_len = mesh::Packet::copyPath(b->path, path, path_len);
}

// ---- groups ----

int BaseChatMesh::getV2ChannelType(int idx) const {
#ifdef MAX_GROUP_CHANNELS
  return idx >= 0 && idx < MAX_GROUP_CHANNELS && isV2Enabled() ? mcv2::channelType(channels[idx].name) : mcv2::CHANNEL_V1;
#else
  return mcv2::CHANNEL_V1;
#endif
}

#ifdef MAX_GROUP_CHANNELS
bool BaseChatMesh::sendV2Group(int idx, uint8_t content, const uint8_t* head, size_t head_len, const uint8_t* data, size_t len) {
  uint8_t plain[mcv2::MAX_TEXT];
  bool is_signed = getV2ChannelType(idx) == mcv2::CHANNEL_SIGNED;
  size_t start = 1 + (is_signed ? SIGNATURE_SIZE : 0);
  if (start + head_len + len > sizeof(plain) || (is_signed && content != mcv2::TEXT)) return false;
  plain[0] = is_signed ? mcv2::SIGNED_TEXT : content;
  if (head_len) memcpy(&plain[start], head, head_len);
  memcpy(&plain[start + head_len], data, len);

  uint32_t counter = v2_group_sent.peek(getRTCClock()->getCurrentTime());
  if (counter == 0) return false;
  if (counter >= v2_group_sent.limit()) {
    uint32_t old_limit = v2_group_sent.limit();
    v2_group_sent.raiseLimit(counter);
    if (!saveV2Keys()) {
      v2_group_sent.setLimit(old_limit);
      return false;
    }
  }
  v2_group_sent.use(counter);

  const uint8_t* secret = channels[idx].channel.secret;
  if (is_signed) mcv2::GroupSignature::sign(self_id, getV2Hint(idx), counter, plain, start + head_len + len);
  uint8_t* dest;
  // Always inside version 1.  There are no receipts, so nobody would notice if an old repeater, perhaps far away, had dropped it
  mesh::Packet* pkt = beginV2Packet(mcv2::GROUP, false, dest);
  if (pkt) pkt = finishV2Packet(pkt, mcv2::GROUP, sealV2Group(secret, self_id.pub_key, counter, plain, start + head_len + len, dest));
  if (pkt == NULL) return false;
  sendFloodScoped(channels[idx].channel, pkt);
  return true;
}

const uint8_t* BaseChatMesh::getV2Hint(int idx) {
  V2Hint& h = v2_hints[idx];
  if (!h.valid || memcmp(h.mark, channels[idx].channel.secret, sizeof(h.mark)) != 0) {
    mcv2::groupHint(h.hint, channels[idx].channel.secret);
    memcpy(h.mark, channels[idx].channel.secret, sizeof(h.mark));
    h.valid = true;
  }
  return h.hint;
}

void BaseChatMesh::onV2Group(mesh::Packet* packet, const uint8_t* fixed, size_t len) {
  for (int idx = 0; idx < MAX_GROUP_CHANNELS; idx++) {
    int type = getV2ChannelType(idx);
    if (type == mcv2::CHANNEL_V1 || memcmp(fixed, getV2Hint(idx), 2) != 0) continue;
    uint32_t counter;
    uint8_t text[mcv2::MAX_TEXT + 1];
    int text_len = openV2Group(channels[idx].channel.secret, fixed, len, counter, text);
    if (text_len <= 0) continue;
    text[text_len] = 0;
    if (memcmp(&fixed[2], self_id.pub_key, 2) == 0 && counter < v2_group_sent.next() && v2_group_sent.next() - counter < 600) return;    // our own, back again
    if (acceptV2Group(idx, &fixed[2], counter)) showV2Group(packet, idx, type, fixed, counter, text, text_len);
    return;
  }
}

// Each member counts for itself.  Counters follow the clock, so of somebody not heard since our start, anything recent is accepted.
bool BaseChatMesh::acceptV2Group(int idx, const uint8_t* from, uint32_t counter) {
  V2GroupSender *s = NULL, *oldest = &v2_group_senders[0];
  for (V2GroupSender& each : v2_group_senders) {
    if (each.window.highest() && each.channel == idx && memcmp(each.from, from, 2) == 0) s = &each;
    if (each.window.highest() < oldest->window.highest()) oldest = &each;
  }
  if (s == NULL) {
    // It may be a recording, from longer ago or from before our last start
    if (counter <= v2_group_floor || (v2_group_highest > V2_GROUP_MAX_AGE && counter < v2_group_highest - V2_GROUP_MAX_AGE)) return false;
    s = oldest;
    s->channel = idx;
    memcpy(s->from, from, 2);
    s->window = mcv2::ReplayWindow(counter - 1);
  }
  if (!s->window.accept(counter)) return false;
  uint32_t now = getRTCClock()->getCurrentTime();
  // Somebody whose clock is far ahead must not shut the others out
  if (counter > v2_group_highest && now > mcv2::EPOCH_2024 && counter <= now - mcv2::EPOCH_2024 + V2_GROUP_MAX_AGE) v2_group_highest = counter;
  return true;
}

void BaseChatMesh::showV2Group(mesh::Packet* packet, int idx, int type, const uint8_t* fixed, uint32_t counter, uint8_t* text, int len) {
  const mesh::GroupChannel& channel = channels[idx].channel;
  uint8_t content = text[0];
  if (type != mcv2::CHANNEL_SIGNED && content == mcv2::GROUP_DATA && len >= 3) {
    onChannelDataRecv(channel, packet, text[1] | text[2] << 8, &text[3], len - 3);
    return;
  }
  int start = content == mcv2::SIGNED_TEXT ? 1 + SIGNATURE_SIZE : 1;
  if (content != (type == mcv2::CHANNEL_SIGNED ? mcv2::SIGNED_TEXT : mcv2::TEXT) || len < start
    || !mesh::isValidUtf8TextAndPadding(&text[start], len - start)) return;

  // The packet has 2 bytes of the author's key.  Contacts tell the name, and with a signature, whether it was really that one.
  mcv2::GroupSignature signature;
  if (type == mcv2::CHANNEL_SIGNED) signature.take(fixed, counter, text);
  const ContactInfo* author = NULL;
  for (int i = 0; i < num_contacts && !author; i++) {
    const ContactInfo& c = contacts[i];
    if (c.isEmptySlot() || memcmp(&fixed[2], c.id.pub_key, 2) != 0) continue;
    if (type != mcv2::CHANNEL_SIGNED || signature.isBy(c.id, text, len)) author = &c;
  }
  showV2Line(packet, channel, author, type == mcv2::CHANNEL_SIGNED, &fixed[2], counter + mcv2::EPOCH_2024, (const char *) &text[start]);
}

V2_OWN_FRAME void BaseChatMesh::showV2Line(mesh::Packet* packet, const mesh::GroupChannel& channel, const ContactInfo* author, bool is_signed, const uint8_t* id, uint32_t timestamp, const char* text) {
  char line[40 + mcv2::MAX_TEXT];
  if (author) snprintf(line, sizeof(line), "%s: %s", author->name, text);
  else snprintf(line, sizeof(line), is_signed ? "%02X%02X (unknown): %s" : "%02X%02X: %s", id[0], id[1], text);
  onChannelMessageRecv(channel, packet, timestamp, line);
}
#endif

// ---- now and then ----

void BaseChatMesh::loopV2() {
  if (v2_choice.due && millisHasNowPassed(v2_choice.due)) sendV2Choice();

  if (v2_next_check && !millisHasNowPassed(v2_next_check)) return;
  v2_next_check = futureMillis(10*60*1000);
  uint32_t now = getRTCClock()->getCurrentTime();
  for (V2Keyring& k : v2_keyrings) {
    if (k.isFree()) continue;
    k.renewal.forgetOldKeys(now);
    if (k.renewal.has(mcv2::Renewal::UNSAVED)) onV2StateChanged();
  }
#ifdef V2_NATIVE
  if (now > V2_CLOCK_IS_SET && v2_repeaters.poll(now / 86400)) saveV2Repeaters();
#endif
}

#ifdef V2_NATIVE
mesh::DispatcherAction BaseChatMesh::onRecvPacket(mesh::Packet* pkt) {
  uint32_t now = getRTCClock()->getCurrentTime();
  if (pkt->isRouteFlood() && now > V2_CLOCK_IS_SET) v2_repeaters.onFlood(pkt->path, pkt->getPathHashSize(), pkt->getPathHashCount(), now / 86400, self_id.pub_key);
  return Mesh::onRecvPacket(pkt);
}
#endif

#endif
