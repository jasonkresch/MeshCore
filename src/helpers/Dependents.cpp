#include <helpers/Dependents.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/NeighbourMaps.h>
#include <helpers/RoutingPolicy.h>

// The person who made a flood packet, as far as it tells: an advert has the public key, and messages between two people a hash of it.
// Returns false if it comes from a repeater, or from firmware that can tell its home repeater itself.
static bool originatorOf(const mesh::Packet* p, uint8_t id[2]) {
  if (p->getPayloadVer() > PAYLOAD_VER_1 || (p->getPayloadType() == PAYLOAD_TYPE_GRP_DATA && p->payload_len > 1 && p->payload[0] == mcv2::CARRIER_MARKER
    && p->payload[1] >> 6 == mcv2::VERSION_BITS >> 6)) return false;
  switch (p->getPayloadType()) {
    case PAYLOAD_TYPE_ADVERT: {
      const int head = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;
      if (p->payload_len <= head) return false;
      memcpy(id, p->payload, 2);
      AdvertDataParser parser(&p->payload[head], p->payload_len - head);
      return parser.isValid() && parser.getType() != ADV_TYPE_REPEATER && (parser.getFeat1() & ADV_CAP_VERSION_MASK) == 0;
    }
    case PAYLOAD_TYPE_TXT_MSG: case PAYLOAD_TYPE_REQ: case PAYLOAD_TYPE_RESPONSE: case PAYLOAD_TYPE_PATH:
      if (p->payload_len < 2) return false;
      id[0] = p->payload[1];
      id[1] = 0;
      return true;
    default:      // group messages do not say, but it is somebody
      id[0] = id[1] = 0;
      return true;
  }
}

bool Dependents::isRollCall(const mesh::Packet* packet) {
  uint8_t id[2];
  if (!originatorOf(packet, id)) return false;
  return packet->getPayloadType() == PAYLOAD_TYPE_ADVERT || (packet->calculatePacketHash()[0] & 3) == 0;     // else one in four
}

void Dependents::note(const uint8_t* id, bool notified, uint32_t now) {
  Person* p = &_people[0];
  for (Person& q : _people) {
    if (q.at && q.notified == notified && memcmp(q.id, id, 2) == 0) { p = &q; break; }
    if (q.at < p->at) p = &q;
  }
  memcpy(p->id, id, 2);
  p->notified = notified;
  p->at = now + 1;
}

void Dependents::onNotice(const uint8_t* payload, size_t len, const mesh::Identity& self, uint32_t now) {
  // type, sender (2), margin, length of our ID, our ID (1 to 3)
  if (len < 6 || payload[0] != CTL_TYPE_HOME_REPEATER || payload[4] < 1 || payload[4] > 3 || len < 5u + payload[4]) return;
  if (memcmp(&payload[5], self.pub_key, payload[4]) == 0) note(&payload[1], true, now);      // else for another repeater
}

void Dependents::onFloodRecv(const mesh::Packet* packet, const mesh::Identity& self, uint32_t now) {
  int count = packet->getPathHashCount();
  if (count > 1) return;
  settle(now);

  uint8_t hash[MAX_HASH_SIZE];
  memcpy(hash, packet->calculatePacketHash(), sizeof(hash));
  if (count == 1) {           // from another repeater, that heard the originator itself
    if (self.isHashMatch(packet->path, packet->getPathHashSize())) return;
    for (Pending& w : _pending) if (w.at && memcmp(w.hash, hash, 4) == 0 && w.others < 255) w.others++;
    return;
  }
  uint8_t id[2];
  if (!isRollCall(packet) || !originatorOf(packet, id)) return;
  Pending* free = &_pending[0];
  for (Pending& w : _pending) {
    if (w.at && memcmp(w.hash, hash, 4) == 0) return;
    if (w.at < free->at) free = &w;
  }
  memcpy(free->hash, hash, 4);
  memcpy(free->id, id, 2);
  free->others = 0;
  free->at = now + 1;
}

void Dependents::settle(uint32_t now) {
  for (Pending& w : _pending) {
    if (w.at == 0 || now + 1 - w.at < WAIT_SECS) continue;
    if (w.others < FEW) note(w.id, false, now);      // with us, no more than FEW
    w.at = 0;
  }
}

int Dependents::count(uint32_t now) const {
  int n = 0;
  for (const Person& p : _people) n += p.at && now + 1 - p.at < (p.notified ? NOTICE_VALID_SECS : LEARNED_VALID_SECS);
  return n;
}

void RepeaterCensus::onRecv(const mesh::Packet* packet, int margin, uint32_t now) {
  const uint8_t* id;
  int size;
  bool is_map = packet->isRouteDirect() && packet->getPayloadType() == PAYLOAD_TYPE_CONTROL && packet->payload_len > NeighbourMaps::HEAD_SIZE
    && packet->payload[0] == CTL_TYPE_NEIGHBOUR_MAP;
  if (is_map) {
    id = &packet->payload[2];
    size = 2;
  } else {
    int count = packet->getPathHashCount();
    size = packet->getPathHashSize();
    if (!packet->isRouteFlood() || count == 0 || size > 3) return;
    id = &packet->path[(count - 1)*size];
  }

  Heard *h = NULL, *oldest = &_heard[0];
  for (Heard& e : _heard) {
    int common = e.id_len < size ? e.id_len : size;
    if (common && memcmp(e.id, id, common) == 0) { h = &e; break; }
    if (e.at < oldest->at) oldest = &e;
  }
  if (!h || !isValid(*h, now)) {
    if (!h) h = oldest;
    *h = Heard();
    h->margin_x16 = margin*16;
  }
  if (size > h->id_len) { memcpy(h->id, id, size); h->id_len = size; }      // packets differ in the size of IDs
  h->margin_x16 += (margin*16 - h->margin_x16) / 8;
  if (h->times < 0xFFFF) h->times++;
  h->at = now + 1;
  if (is_map) h->map_at = now + 1;
}

int RepeaterCensus::poll(mesh::RNG& rng, uint8_t* dest, uint32_t now) {
  if (_next == 0) {
    rng.random(_random_id, 2);
    _next = now + 10*60;
  }
  if ((int32_t)(now - _next) < 0 && _next - now <= 14*60*60) return 0;     // more than that: the clock has wrapped around
  int len = createNotice(_random_id, dest, now);
  _next = now + (len ? rng.nextInt(10*60*60, 14*60*60) : 10*60);
  return len;
}

int RepeaterCensus::createNotice(const uint8_t random_id[2], uint8_t* dest, uint32_t now) const {
  const Heard* best = NULL;
  int good = 0;
  uint32_t times = 0;
  for (const Heard& h : _heard) {
    if (!isValid(h, now)) continue;
    times += h.times;
    good += h.margin_x16 >= GOOD_MARGIN*16;
    if (!best || h.margin_x16 > best->margin_x16) best = &h;
  }
  if (times < 10 || good > Dependents::FEW) return 0;
  int len = 0, margin = best->margin_x16 / 16;
  dest[len++] = CTL_TYPE_HOME_REPEATER;
  dest[len++] = random_id[0];
  dest[len++] = random_id[1];
  dest[len++] = (int8_t)(margin > 127 ? 127 : margin < -127 ? -127 : margin);
  dest[len++] = best->id_len;
  memcpy(&dest[len], best->id, best->id_len);
  return len + best->id_len;
}

int RepeaterCensus::count(uint32_t now) const {
  int n = 0;
  for (const Heard& h : _heard) n += isValid(h, now);
  return n;
}

int RepeaterCensus::countNew(uint32_t now) const {
  int n = 0;
  for (const Heard& h : _heard) n += isValid(h, now) && h.map_at && now + 1 - h.map_at < NeighbourMaps::GONE_SECS;
  return n;
}

bool RepeaterCensus::areMostRepeatersNew(uint32_t now) const {
  int n = count(now);
  return n > 0 && 2*countNew(now) >= n;
}
