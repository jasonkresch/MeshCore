#include <helpers/NeighbourMaps.h>
#include <stdio.h>

// Weakest signal that can be decoded: -7.5 dB at SF7, and 2.5 dB less for each step up
static float marginOf(float snr, uint8_t sf) { return snr + 2.5f*(sf - 4); }

void NeighbourMaps::read(Entry& e, float snr, uint8_t sf, uint32_t now) {
  int margin = (int)(marginOf(snr, sf) * 16);
  e.in_x16 = e.heard_at ? e.in_x16 + (margin - e.in_x16) / 8 : margin;
  e.heard_at = now ? now : 1;
}

void NeighbourMaps::heard(const uint8_t* pub_key, float snr, uint8_t sf, uint32_t now) {
  Entry* e = NULL;
  for (int i = 0; i < _num && !e; i++) {
    if (memcmp(_entries[i].pub_key, pub_key, PUB_KEY_SIZE) == 0) e = &_entries[i];
  }
  if (!e) {
    if (_num < MAX_ENTRIES) {
      e = &_entries[_num++];
    } else {        // full: replace the one not heard for longest
      e = &_entries[0];
      for (int i = 1; i < _num; i++) if (_entries[i].heard_at < e->heard_at) e = &_entries[i];
    }
    memset(e, 0, sizeof(*e));
    memcpy(e->pub_key, pub_key, PUB_KEY_SIZE);
    e->out = NOT_REPORTED;
  }
  read(*e, snr, sf, now);
}

void NeighbourMaps::heardFlood(const mesh::Packet* packet, uint8_t sf, uint32_t now) {
  int size = packet->getPathHashSize(), count = packet->getPathHashCount();
  if (size < 2 || count == 0) return;       // with 1 byte, it would too often be another repeater
  for (int i = 0; i < _num; i++) {
    if (memcmp(_entries[i].pub_key, &packet->path[(count - 1)*size], size) == 0) { read(_entries[i], packet->getSNR(), sf, now); return; }
  }
}

int NeighbourMaps::createMap(const mesh::LocalIdentity& self, uint32_t timestamp, uint32_t now, uint8_t* dest) const {
  int len = HEAD_SIZE, count = 0;
  bool listed[MAX_ENTRIES] = {};
  while (count < MAX_LINKS) {               // the best links first
    int best = -1;
    for (int i = 0; i < _num; i++) {
      if (!listed[i] && now - _entries[i].heard_at < MAX_AGE_SECS && (best < 0 || _entries[i].in_x16 > _entries[best].in_x16)) best = i;
    }
    if (best < 0) break;
    const Entry& e = _entries[best];
    int in = e.in_x16 / 16;
    listed[best] = true;
    memcpy(&dest[len], e.pub_key, 2);
    dest[len + 2] = (int8_t)(in > 127 ? 127 : in < -127 ? -127 : in);
    dest[len + 3] = isCurrent(e, now) ? e.out : (int8_t)NOT_REPORTED;
    len += LINK_SIZE;
    count++;
  }
  if (count == 0) return 0;
  dest[0] = CTL_TYPE_NEIGHBOUR_MAP;
  dest[1] = count;
  memcpy(&dest[2], self.pub_key, 2);
  memcpy(&dest[4], &timestamp, 4);
  self.sign(&dest[len], dest, len);
  return len + SIGNATURE_SIZE;
}

NeighbourMaps::Result NeighbourMaps::onMapRecv(const mesh::Identity& self, const uint8_t* data, size_t len, float snr, uint8_t sf, uint32_t now) {
  if (len < HEAD_SIZE + SIGNATURE_SIZE || data[0] != CTL_TYPE_NEIGHBOUR_MAP || data[1] > MAX_LINKS) return REFUSED;
  size_t body_len = HEAD_SIZE + data[1]*LINK_SIZE;
  if (len != body_len + SIGNATURE_SIZE) return REFUSED;

  Result result = UNKNOWN_SENDER;
  for (int i = 0; i < _num; i++) {
    Entry& e = _entries[i];
    if (memcmp(e.pub_key, &data[2], 2) != 0) continue;
    uint32_t timestamp;
    memcpy(&timestamp, &data[4], 4);
    if (e.map_timestamp && (int32_t)(timestamp - e.map_timestamp) <= 0) { result = REFUSED; continue; }     // heard before
    if (!mesh::Identity(e.pub_key).verify(&data[body_len], data, body_len)) { result = REFUSED; continue; }

    e.map_timestamp = timestamp;
    e.map_at = now ? now : 1;
    e.num_links = data[1];
    e.out = NOT_REPORTED;
    memcpy(e.links, &data[HEAD_SIZE], data[1]*LINK_SIZE);
    for (int k = 0; k < e.num_links; k++) {
      if (memcmp(e.links[k].id, self.pub_key, 2) == 0) e.out = e.links[k].in;
    }
    read(e, snr, sf, now);
    return ACCEPTED;
  }
  return result;
}

// The weaker of the two links on the way self -> via -> next, going by the map of 'via' alone.  NOT_REPORTED if one is missing.
int NeighbourMaps::marginThrough(const Entry& via, const mesh::Identity& self, const uint8_t* next, int id_len) {
  int first = NOT_REPORTED, second = NOT_REPORTED;
  for (int k = 0; k < via.num_links; k++) {
    const Link& link = via.links[k];
    if (memcmp(link.id, self.pub_key, 2) == 0) first = link.in;
    if (memcmp(link.id, next, id_len) == 0) {
      // An older repeater never says how well it hears others.  Go by the opposite direction then, with an allowance.
      int margin = link.out != NOT_REPORTED ? link.out : link.in - ONE_WAY_ALLOWANCE;
      if (second == NOT_REPORTED || margin < second) second = margin;      // with short IDs, 'next' could be any of several
    }
  }
  return first < second ? first : second;
}

bool NeighbourMaps::findDetour(const mesh::Identity& self, mesh::Packet* packet, uint32_t now) {
  int size = packet->getPathHashSize(), count = packet->getPathHashCount();
  if (!packet->isRouteDirect() || count < 2) return false;     // after the last repeater comes a person, who is on no map
  int id_len = size < 2 ? size : 2;
  const uint8_t *silent = packet->path, *next = &packet->path[size];

  int best = -1, best_margin = MIN_MARGIN;
  for (int i = 0; i < _num; i++) {
    Entry& e = _entries[i];
    if (memcmp(e.pub_key, silent, size) == 0) { e.map_at = 0; continue; }      // no longer a candidate itself, until its next map
    if (!isCurrent(e, now) || self.matches(e.pub_key)) continue;
    bool on_route = false;
    for (int k = 1; k < count; k++) on_route |= memcmp(e.pub_key, &packet->path[k*size], size) == 0;
    if (on_route) continue;
    int margin = marginThrough(e, self, next, id_len);
    if (margin > best_margin) { best_margin = margin; best = i; }
  }
  if (best < 0) return false;
  memcpy(packet->path, _entries[best].pub_key, size);
  return true;
}

void NeighbourMaps::format(char* dest, int max_len, uint32_t now) const {
  int len = 0;
  dest[0] = 0;
  for (int i = 0; i < _num && len < max_len - 24; i++) {
    const Entry& e = _entries[i];
    if (now - e.heard_at >= MAX_AGE_SECS) continue;
    len += sprintf(&dest[len], "%02X%02X in %d", e.pub_key[0], e.pub_key[1], e.in_x16 / 16);
    if (isCurrent(e, now) && e.out != NOT_REPORTED) len += sprintf(&dest[len], " out %d", e.out);
    if (isCurrent(e, now)) len += sprintf(&dest[len], " map %d", e.num_links);
    len += sprintf(&dest[len], "\n");
  }
  if (len) dest[len - 1] = 0; else strcpy(dest, "none");
}
