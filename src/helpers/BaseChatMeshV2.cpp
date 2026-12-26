#ifdef ENABLE_V2

// Private messages in version 2, carried inside version 1 group data packets so that existing repeaters pass them on.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md
//
// PROTOTYPE.  The cryptography has not been reviewed.  Do not rely on it to protect anything yet.
//
// Who gets version 2: a contact whose signed advert says that it can read it, or that has written to us in version 2 before.
// Everything else (group messages, requests, logins, commands) stays in version 1.

#include <helpers/BaseChatMesh.h>
#include <helpers/UTF8Helpers.h>

#define V2_MAX_BACK           15            // furthest that a repeat can point back to the first attempt

// The cryptography needs a lot of stack, and the main task of nRF52 boards has only 4 KB.  In functions of their own, which must not be
// inlined, these give it back before anything else is called.
#define V2_OWN_FRAME   __attribute__((noinline))

static V2_OWN_FRAME int openV2(const uint8_t* secret, const uint8_t* sender, const uint8_t* recipient, mcv2::Kind kind,
                               const uint8_t* fixed, size_t len, uint32_t& counter, uint8_t* text) {
  mcv2::Keys keys;
  return mcv2::messageKeys(keys, secret, sender, recipient) ? mcv2::open(keys, kind, fixed, len, counter, text) : 0;
}

// 'sender' and 'recipient' are those of the message that is confirmed
static V2_OWN_FRAME void makeV2Receipt(const uint8_t* secret, const uint8_t* sender, const uint8_t* recipient, uint32_t counter, uint8_t* dest) {
  mcv2::Keys keys;
  mcv2::messageKeys(keys, secret, sender, recipient);     // not an invalid key, as a message was sealed or opened with it before
  mcv2::receipt(keys, counter, dest);
}

bool BaseChatMesh::usesV2(const ContactInfo& contact) const {
  return isV2Enabled() && contact.type == ADV_TYPE_CHAT && ((contact.v2.caps & ADV_CAP_V2_IN_V1) || contact.v2.isUsed());
}

void BaseChatMesh::noteV2Caps(ContactInfo& contact, uint16_t caps) {
  bool went_back = contact.v2.isUsed() && !(caps & ADV_CAP_V2_IN_V1);
  if (contact.v2.caps == caps && !went_back) return;

  // Adverts are signed, and older ones than the last are ignored.  So this is the contact's own word that it no longer reads
  // version 2, for example after installing other firmware, and nobody else can bring it about.
  if (went_back) contact.v2.flags &= ~V2_FLAG_USED;
  contact.v2.caps = caps;
  onV2StateChanged();
}

void BaseChatMesh::resetV2Counters() {
  for (int i = 0; i < num_contacts; i++) {
    uint16_t caps = contacts[i].v2.caps;    // a matter of the contact, not of us
    contacts[i].v2 = V2State();
    contacts[i].v2.caps = caps;
  }
}

bool BaseChatMesh::nextV2Counter(ContactInfo& contact, uint32_t& counter) {
  V2State& s = contact.v2;
  if (s.send_limit == 0) {
    // First message to this contact, as far as we know.  Begin at a counter that depends on the time, in case there were earlier
    // ones that we have forgotten, for example because the contact was removed and added again.
    s.send_next = s.send_limit = mcv2::SendCounter::afterLoss(getRTCClock()->getCurrentTime());
  }
  if (s.send_next > 0xFFFFFFFF - 2*mcv2::SAVE_EVERY) return false;    // used up
  if (s.send_next >= s.send_limit) {
    uint32_t old_limit = s.send_limit;
    s.send_limit = s.send_next + mcv2::SAVE_EVERY;
    if (!saveV2States()) {        // using a counter that is not covered in flash could repeat it after a restart
      s.send_limit = old_limit;
      return false;
    }
  }
  counter = s.send_next++;
  return true;
}

mesh::Packet* BaseChatMesh::createV2Packet(ContactInfo& to, mcv2::Kind kind, uint32_t counter, const uint8_t* text, size_t len) {
  mesh::Packet* pkt = obtainNewPacket();
  if (pkt == NULL) return NULL;

  mcv2::Keys keys;
  uint8_t* sealed = &pkt->payload[2];     // sealed in place, as the stack is only 4 KB on some boards
  int sealed_len = 0;
  if (mcv2::messageKeys(keys, to.getSharedSecret(self_id), self_id.pub_key, to.id.pub_key)) {
    sealed_len = mcv2::seal(keys, kind, to.id.pub_key, self_id.pub_key, counter, text, len, sealed);
  }
  if (sealed_len == 0) {
    releasePacket(pkt);
    return NULL;
  }
  pkt->header = PAYLOAD_TYPE_GRP_DATA << PH_TYPE_SHIFT;    // ROUTE_TYPE_* set later
  pkt->payload_len = mcv2::wrapCarrier(kind, sealed, sealed_len, pkt->payload);
  return pkt;
}

int BaseChatMesh::sendV2Message(ContactInfo& to, uint32_t timestamp, uint8_t attempt, const char* text, uint32_t& expected_ack, uint32_t& est_timeout) {
  int text_len = strlen(text);
  if (text_len > MAX_TEXT_LEN) return MSG_SEND_FAILED;

  uint32_t counter;
  if (!nextV2Counter(to, counter)) return MSG_SEND_FAILED;

  // The app repeats a message with the same timestamp and a higher attempt number.  Tell the recipient which one it repeats.
  uint32_t first_counter = counter;
  for (int i = 0; attempt > 0 && i < 8; i++) {
    const V2Pending& p = v2_pending[i];
    if (p.timestamp == timestamp && memcmp(p.contact, to.id.pub_key, sizeof(p.contact)) == 0
      && counter - p.first_counter <= V2_MAX_BACK) first_counter = p.first_counter;
  }

  uint8_t plain[1 + 4 + MAX_TEXT_LEN];
  plain[0] = mcv2::firstByte(mcv2::TIMED_TEXT, counter - first_counter);
  memcpy(&plain[1], &timestamp, 4);
  memcpy(&plain[5], text, text_len);
  mesh::Packet* pkt = createV2Packet(to, mcv2::MESSAGE, counter, plain, 5 + text_len);
  if (pkt == NULL) return MSG_SEND_FAILED;

  // The app knows a message by 4 bytes that it expects in the confirmation.  Use the receipt's tag, which nobody can predict.
  uint8_t receipt[mcv2::RECEIPT_SIZE];
  makeV2Receipt(to.getSharedSecret(self_id), self_id.pub_key, to.id.pub_key, counter, receipt);
  memcpy(&expected_ack, &receipt[4], 4);
  if (expected_ack == 0) expected_ack = 1;    // 0 means "none" to the app

  V2Pending& p = v2_pending[v2_next_pending];
  v2_next_pending = (v2_next_pending + 1) % 8;
  memcpy(p.contact, to.id.pub_key, sizeof(p.contact));
  p.timestamp = timestamp;
  p.counter = counter;
  p.first_counter = first_counter;
  p.ack = expected_ack;
  v2_stats.sent++;

  uint32_t t = _radio->getEstAirtimeFor(pkt->getRawLength());
  uint8_t floods = 1;
#ifdef ADAPTIVE_RETRY
  if (shouldFlood(to, timestamp, attempt, floods)) {
#else
  if (to.out_path_len == OUT_PATH_UNKNOWN) {
#endif
    sendFloodScoped(to, pkt);
    txt_send_timeout = futureMillis(est_timeout = calcFloodTimeoutMillisFor(t) * (floods > 1 ? 2 : 1));
    return MSG_SEND_SENT_FLOOD;
  }
  sendDirect(pkt, to.out_path, to.out_path_len);
  txt_send_timeout = futureMillis(est_timeout = calcDirectTimeoutMillisFor(t, to.out_path_len));
  return MSG_SEND_SENT_DIRECT;
}

void BaseChatMesh::sendV2Receipt(const ContactInfo& to, uint32_t counter) {
  mesh::Packet* pkt = obtainNewPacket();
  if (pkt == NULL) return;

  uint8_t receipt[mcv2::RECEIPT_SIZE];
  makeV2Receipt(to.getSharedSecret(self_id), to.id.pub_key, self_id.pub_key, counter, receipt);
  pkt->header = PAYLOAD_TYPE_GRP_DATA << PH_TYPE_SHIFT;
  pkt->payload_len = mcv2::wrapCarrier(mcv2::RECEIPT, receipt, sizeof(receipt), pkt->payload);

  if (to.out_path_len == OUT_PATH_UNKNOWN) {
    sendFloodScoped(to, pkt, V2_REPLY_DELAY);
  } else {
    sendDirect(pkt, to.out_path, to.out_path_len, V2_REPLY_DELAY);
  }
}

// Tells a contact the route by which it can reach us, or with OUT_PATH_UNKNOWN to keep the one that it has.  'confirms' is the counter
// of the message that this answers.
void BaseChatMesh::sendV2Route(ContactInfo& to, const uint8_t* path, uint8_t path_len, uint32_t confirms, bool as_flood, uint32_t delay_millis) {
  uint8_t plain[1 + 1 + MAX_PATH_SIZE + 1 + 4];
  int len = 0;
  plain[len++] = mcv2::firstByte(mcv2::ROUTES);
  plain[len++] = path_len;                                    // as in the packet header: size and number of the IDs
  if (path_len != OUT_PATH_UNKNOWN) len += mesh::Packet::writePath(&plain[len], path, path_len);
  plain[len++] = 0;                                           // no backup route
  memcpy(&plain[len], &confirms, 4); len += 4;

  uint32_t counter;
  if (!nextV2Counter(to, counter)) return;
  mesh::Packet* pkt = createV2Packet(to, mcv2::ROUTE, counter, plain, len);
  if (pkt == NULL) return;
  if (as_flood || to.out_path_len == OUT_PATH_UNKNOWN) {
    sendFloodScoped(to, pkt, delay_millis);
  } else {
    sendDirect(pkt, to.out_path, to.out_path_len, delay_millis);
  }
}

void BaseChatMesh::confirmV2(ContactInfo& from, uint32_t counter) {
  for (int i = 0; i < 8; i++) {
    V2Pending& p = v2_pending[i];
    if (p.ack == 0 || p.counter != counter || memcmp(p.contact, from.id.pub_key, sizeof(p.contact)) != 0) continue;
    uint8_t ack[4];
    memcpy(ack, &p.ack, 4);
    p.ack = 0;
    v2_stats.confirmed++;
    txt_send_timeout = 0;
    processAck(ack);      // lets the app know
    return;
  }
}

// A receipt names no sender, but only one of the contacts we have written to can have made it.
bool BaseChatMesh::onV2Receipt(mesh::Packet* packet, const uint8_t* receipt) {
  uint32_t counter = 0;
  for (int i = 0; i < 4; i++) counter |= (uint32_t)receipt[i] << 8*i;

  for (int i = 0; i < 8; i++) {
    const V2Pending& p = v2_pending[i];
    if (p.ack == 0 || p.counter != counter) continue;
    ContactInfo* from = lookupContactByPubKey(p.contact, sizeof(p.contact));
    if (from == NULL) continue;

    uint8_t expected[mcv2::RECEIPT_SIZE];
    makeV2Receipt(from->getSharedSecret(self_id), self_id.pub_key, from->id.pub_key, counter, expected);
    if (!secure_compare(expected, receipt, sizeof(expected))) continue;

    confirmV2(*from, counter);
    if (packet->isRouteFlood() && from->out_path_len != OUT_PATH_UNKNOWN) {
      // we know the way, but the contact still floods, so it seems to have missed ours
      sendV2Route(*from, packet->path, packet->path_len, V2_CONFIRMS_NOTHING, false, 3000);
    }
    return true;
  }
  return false;
}

bool BaseChatMesh::onV2CarrierRecv(mesh::Packet* packet, mcv2::Kind kind, const uint8_t* fixed, size_t len) {
  if (!isV2Enabled()) return false;
  if (kind == mcv2::RECEIPT) return len == mcv2::RECEIPT_SIZE && onV2Receipt(packet, fixed);
  if (kind != mcv2::MESSAGE && kind != mcv2::ROUTE) return false;
  if (len <= mcv2::OVERHEAD || memcmp(fixed, self_id.pub_key, 2) != 0) return false;

  // Several contacts can share the 2 bytes that name the sender, so try each of them
  for (int i = 0; i < num_contacts; i++) {
    ContactInfo& from = contacts[i];
    if (from.isEmptySlot() || memcmp(&fixed[2], from.id.pub_key, 2) != 0) continue;

    uint32_t counter;
    uint8_t text[mcv2::MAX_TEXT + 1];
    int text_len = openV2(from.getSharedSecret(self_id), from.id.pub_key, self_id.pub_key, kind, fixed, len, counter, text);
    if (text_len > 0) {
      text[text_len] = 0;
      onV2Opened(from, packet, kind, counter, text, text_len);
      return true;
    }
  }
  return false;
}

void BaseChatMesh::onV2Opened(ContactInfo& from, mesh::Packet* packet, mcv2::Kind kind, uint32_t counter, uint8_t* text, int len) {
  if (!from.v2.window.accept(counter)) {
    MESH_DEBUG_PRINTLN("onV2Opened: counter %u was seen before, or is too old", counter);
    return;
  }
  from.v2.flags |= V2_FLAG_USED;
  from.lastmod = getRTCClock()->getCurrentTime();
  onV2StateChanged();

  mcv2::Content content = mcv2::contentOf(text[0]);
  if (kind == mcv2::MESSAGE && (content == mcv2::TEXT || content == mcv2::TIMED_TEXT)) {
    int start = content == mcv2::TIMED_TEXT ? 5 : 1;
    if (len < start || !mesh::isValidUtf8TextAndPadding(&text[start], len - start)) {
      MESH_DEBUG_PRINTLN("onV2Opened: invalid text");
      return;
    }
    uint32_t timestamp = from.lastmod;
    if (content == mcv2::TIMED_TEXT) memcpy(&timestamp, &text[1], 4);

    if (from.v2.window.firstTime(counter, mcv2::attemptsBack(text[0]))) {
      v2_stats.received++;
      onMessageRecv(from, packet, timestamp, (const char *) &text[start]);
    } else {
      v2_stats.repeats++;     // the sender missed our receipt, so send another, but show the message only once
    }
    if (packet->isRouteFlood()) {
      sendV2Route(from, packet->path, packet->path_len, counter, true, V2_REPLY_DELAY);
    } else {
      sendV2Receipt(from, counter);
    }
  } else if (kind == mcv2::ROUTE && content == mcv2::ROUTES && len >= 2 && (text[1] == OUT_PATH_UNKNOWN || mesh::Packet::isValidPathLen(text[1]))) {
    uint8_t path_len = text[1];
    int next = 2;
    if (path_len != OUT_PATH_UNKNOWN) next += (path_len & 63) * ((path_len >> 6) + 1);
    // then the backup route, not used yet
    if (next >= len || !mesh::Packet::isValidPathLen(text[next])) return;
    next += 1 + (text[next] & 63) * ((text[next] >> 6) + 1);
    if (next + 4 > len) return;
    uint32_t confirms;
    memcpy(&confirms, &text[next], 4);

    if (path_len != OUT_PATH_UNKNOWN) {
      from.out_path_len = mesh::Packet::copyPath(from.out_path, &text[2], path_len);
      onContactPathUpdated(from);
    }
    if (confirms != V2_CONFIRMS_NOTHING) confirmV2(from, confirms);
    if (packet->isRouteFlood()) {     // tell it the way to us in return
      sendV2Route(from, packet->path, packet->path_len, V2_CONFIRMS_NOTHING, false, 500);
    }
  }
}

#endif
