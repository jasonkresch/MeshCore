#include <helpers/Dependents.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/RoutingPolicy.h>

// The person who made a flood packet, as far as it tells: an advert has the public key, and messages between two people a hash of it
static bool originatorOf(const mesh::Packet* p, uint8_t id[2]) {
  if (mesh::isV2Carrier(p, mcv2::MESSAGE) || mesh::isV2Carrier(p, mcv2::ROUTE)) {
    if (p->payload_len < 6) return false;
    memcpy(id, &p->payload[4], 2);
    return true;
  }
  switch (p->getPayloadType()) {
    case PAYLOAD_TYPE_ADVERT:
      if (p->payload_len <= PUB_KEY_SIZE + 4 + SIGNATURE_SIZE) return false;
      memcpy(id, p->payload, 2);
      return (p->payload[PUB_KEY_SIZE + 4 + SIGNATURE_SIZE] & 0x0F) == ADV_TYPE_CHAT;      // not a repeater
    case PAYLOAD_TYPE_TXT_MSG: case PAYLOAD_TYPE_REQ: case PAYLOAD_TYPE_RESPONSE: case PAYLOAD_TYPE_PATH:
      if (p->payload_len < 2) return false;
      id[0] = p->payload[1];
      id[1] = 0;
      return true;
    default:
      return false;           // group messages do not say
  }
}

Dependents::Person* Dependents::find(const uint8_t* id, bool notified) {
  Person* oldest = &_people[0];
  for (Person& p : _people) {
    if (p.at && p.notified == notified && memcmp(p.id, id, 2) == 0) return &p;
    if (p.at < oldest->at) oldest = &p;
  }
  *oldest = Person();
  memcpy(oldest->id, id, 2);
  oldest->notified = notified;
  return oldest;
}

void Dependents::onNotice(const uint8_t* payload, size_t len, const mesh::Identity& self, uint32_t now) {
  // type, sender (2), margin, length of our ID, our ID (1 to 3)
  if (len < 6 || payload[0] != CTL_TYPE_ONLY_HEARS_YOU || payload[4] < 1 || payload[4] > 3 || len < 5u + payload[4]) return;
  if (memcmp(&payload[5], self.pub_key, payload[4]) != 0) return;       // for another repeater
  Person* p = find(&payload[1], true);
  p->margin = (int8_t)payload[3];
  p->at = now + 1;
}

void Dependents::onFloodRecv(const mesh::Packet* packet, const mesh::Identity& self, int margin, uint32_t now) {
  int count = packet->getPathHashCount();
  if (count > 1) return;
  settle(now);

  uint8_t hash[MAX_HASH_SIZE];
  memcpy(hash, packet->calculatePacketHash(), sizeof(hash));
  if (count == 1) {           // from another repeater, that heard the originator itself
    if (self.isHashMatch(packet->path, packet->getPathHashSize())) return;
    for (Pending& w : _pending) if (w.at && memcmp(w.hash, hash, 4) == 0) w.others = true;
    return;
  }
  uint8_t id[2];
  if (!originatorOf(packet, id)) return;
  Pending* free = &_pending[0];
  for (Pending& w : _pending) {
    if (w.at && memcmp(w.hash, hash, 4) == 0) return;
    if (w.at < free->at) free = &w;
  }
  memcpy(free->hash, hash, 4);
  memcpy(free->id, id, 2);
  free->margin = margin > 127 ? 127 : margin;
  free->others = false;
  free->at = now + 1;
}

void Dependents::settle(uint32_t now) {
  for (Pending& w : _pending) {
    if (w.at == 0 || now + 1 - w.at < WAIT_SECS) continue;
    Person* p = find(w.id, false);
    if (p->heard >= 8) { p->heard /= 2; p->alone /= 2; }          // so that recent ones count more
    p->margin = p->heard == 0 || w.margin < p->margin ? w.margin : p->margin + (w.margin - p->margin) / 4;
    p->heard++;
    if (!w.others) p->alone++;
    p->at = now + 1;
    w.at = 0;
  }
}

bool Dependents::counts(const Person& p, uint32_t now) const {
  if (p.at == 0) return false;
  if (p.notified) return now + 1 - p.at < NOTICE_VALID_SECS;
  return p.heard >= 2 && 2*p.alone > p.heard && now + 1 - p.at < LEARNED_VALID_SECS;
}

int Dependents::getSpareDecibels(uint32_t now) const {
  int spare = NOBODY;
  for (const Person& p : _people) {
    if (!counts(p, now)) continue;
    int s = p.margin > RESERVE ? p.margin - RESERVE : 0;
    if (s < spare) spare = s;
  }
  return spare;
}

int Dependents::count(uint32_t now) const {
  int n = 0;
  for (const Person& p : _people) n += counts(p, now);
  return n;
}

void RepeaterCensus::onFloodRecv(const mesh::Packet* packet, int margin) {
  int count = packet->getPathHashCount(), size = packet->getPathHashSize();
  if (count == 0 || size > 3) return;
  const uint8_t* last = &packet->path[(count - 1)*size];
  Heard* h = NULL;
  Heard* least = &_heard[0];
  for (Heard& e : _heard) {
    int common = e.id_len < size ? e.id_len : size;
    if (e.count && memcmp(e.id, last, common) == 0) { h = &e; break; }
    if (e.count < least->count) least = &e;
  }
  if (!h) {
    h = least;
    h->id_len = 0;
    h->count = 0;
    h->margin_x16 = margin*16;
  }
  if (size > h->id_len) { memcpy(h->id, last, size); h->id_len = size; }      // packets differ in the size of IDs
  if (h->count < 0xFFFF) h->count++;
  h->margin_x16 += (margin*16 - h->margin_x16) / 8;
}

int RepeaterCensus::createNotice(const mesh::Identity& self, uint8_t* dest) {
  const Heard* most = &_heard[0];
  uint32_t total = 0;
  for (const Heard& e : _heard) {
    total += e.count;
    if (e.count > most->count) most = &e;
  }
  int len = 0;
  if (total >= 10 && most->count * 10u >= total * 9u) {       // 9 of 10 relays that we hear are its
    int margin = most->margin_x16 / 16;
    dest[len++] = CTL_TYPE_ONLY_HEARS_YOU;
    dest[len++] = self.pub_key[0];
    dest[len++] = self.pub_key[1];
    dest[len++] = (int8_t)(margin > 127 ? 127 : margin < 0 ? 0 : margin);
    dest[len++] = most->id_len;
    memcpy(&dest[len], most->id, most->id_len);
    len += most->id_len;
  }
  if (total >= 200) for (Heard& e : _heard) e.count /= 2;     // so that recent ones count more
  return len;
}
