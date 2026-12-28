#ifdef NEIGHBOUR_MAPS

#include <helpers/NeighbourMaps.h>
#include <stdio.h>

// Weakest signal that can be decoded: -7.5 dB at SF7, and 2.5 dB less for each step up
static float marginOf(float snr, uint8_t sf) { return snr + 2.5f*(sf - 4); }

void NeighbourMaps::read(Entry& e, float snr, uint8_t sf, uint32_t now) {
  int margin = (int)(marginOf(snr, sf) * 16);
  e.in_x16 = e.heard_at ? e.in_x16 + (margin - e.in_x16) / 8 : margin;
  e.heard_at = now ? now : 1;
}

// An empty entry.  If there is none left, the repeater not heard for longest makes room.
NeighbourMaps::Entry* NeighbourMaps::findRoom(uint32_t now) {
  Entry* e = &_entries[0];
  if (_num < MAX_ENTRIES) {
    e = &_entries[_num++];
  } else {
    for (int i = 1; i < _num; i++) if (_entries[i].heard_at < e->heard_at) e = &_entries[i];
    if (now - e->heard_at < MAX_AGE_SECS) _dropped_at = now;     // so there is somebody whom we could forget
  }
  memset(e, 0, sizeof(*e));
  e->out = NOT_REPORTED;
  return e;
}

void NeighbourMaps::heard(const uint8_t* pub_key, float snr, uint8_t sf, uint32_t now) {
  Entry *e = NULL, *stranger = NULL;
  for (int i = 0; i < _num && !e; i++) {
    if (memcmp(_entries[i].pub_key, pub_key, _entries[i].key_len) != 0) continue;
    if (_entries[i].key_len == PUB_KEY_SIZE) e = &_entries[i]; else stranger = &_entries[i];
  }
  if (!e) {
    e = stranger ? stranger : findRoom(now);
    memcpy(e->pub_key, pub_key, PUB_KEY_SIZE);
    e->key_len = PUB_KEY_SIZE;
  }
  read(*e, snr, sf, now);
}

// Which of our neighbours sent this copy of a flood?  Returns -1 if we know none that it can be, or -2 if it could be several.
int NeighbourMaps::findLastHop(const mesh::Packet* packet) const {
  int size = packet->getPathHashSize(), count = packet->getPathHashCount(), found = -1;
  const uint8_t* id = &packet->path[(count - 1)*size];
  for (int i = 0; i < _num; i++) {
    int common = _entries[i].key_len < size ? _entries[i].key_len : size;
    if (memcmp(_entries[i].pub_key, id, common) != 0) continue;
    if (found >= 0) return -2;
    found = i;
  }
  return found;
}

// Every repeater relays a flood once.  So if two copies come from the same ID of 1 byte by different ways, two repeaters share that ID.
bool NeighbourMaps::isFromNamesake(const mesh::Packet* packet) {
  int count = packet->getPathHashCount();
  const uint8_t* hash = packet->calculatePacketHash();
  Copy c = {{hash[0], hash[1]}, packet->path[count - 1], (uint8_t)count};
  for (int i = 0; i < count - 1; i++) c.way = c.way*31 + packet->path[i];
  for (const Copy& o : _copies) if (memcmp(o.hash, c.hash, 2) == 0 && o.id == c.id) return o.way != c.way;
  _copies[_next_copy] = c;
  _next_copy = (_next_copy + 1) % 8;
  return false;
}

void NeighbourMaps::heardFlood(const mesh::Packet* packet, uint8_t sf, uint32_t now) {
  int size = packet->getPathHashSize(), count = packet->getPathHashCount();
  if (count == 0 || size > 3) return;
  int i = findLastHop(packet);
  if (size == 1 && i != -1 && isFromNamesake(packet)) {
    // Neither may be forgotten when a relay is left out.  One of them can be an older repeater whose adverts are rare or do not reach us
    if (i >= 0) {
      Entry* e = findRoom(now);
      e->pub_key[0] = packet->path[count - 1];
      e->key_len = 1;
      read(*e, packet->getSNR(), sf, now);
      return;
    }
    for (int k = 0; k < _num; k++) if (_entries[k].key_len && _entries[k].pub_key[0] == packet->path[count - 1]) _entries[k].heard_at = now ? now : 1;
  }
  if (i == -2) return;
  Entry& e = i >= 0 ? _entries[i] : *findRoom(now);
  if (size > e.key_len) {
    memcpy(e.pub_key, &packet->path[(count - 1)*size], size);
    e.key_len = size;
  }
  // The path is not signed, so an odd signal must not spoil the average.  Adverts and maps, which are signed, always count.
  int difference = (int)marginOf(packet->getSNR(), sf) - e.in_x16 / 16;
  if (e.heard_at == 0 || abs(difference) <= ODD_SIGNAL) read(e, packet->getSNR(), sf, now);
}

int NeighbourMaps::createMap(const mesh::LocalIdentity& self, uint32_t timestamp, uint32_t now, uint8_t* dest) const {
  int len = HEAD_SIZE, count = 0;
  bool listed[MAX_ENTRIES] = {};
  while (count < MAX_LINKS) {               // the best links first
    int best = -1;
    for (int i = 0; i < _num; i++) {
      if (!listed[i] && _entries[i].key_len >= 2 && now - _entries[i].heard_at < MAX_AGE_SECS && (best < 0 || _entries[i].in_x16 > _entries[best].in_x16)) best = i;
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
    if (e.key_len < PUB_KEY_SIZE || memcmp(e.pub_key, &data[2], 2) != 0) continue;
    uint32_t timestamp;
    memcpy(&timestamp, &data[4], 4);
    // Heard before?  But if its last map is too old to be used, it may have restarted and lost the time
    if (isCurrent(e, now) && (int32_t)(timestamp - e.map_timestamp) <= 0) { result = REFUSED; continue; }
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

bool NeighbourMaps::findDetour(const mesh::Identity& self, mesh::Packet* packet, uint32_t now,
                               bool (*mayUse)(const uint8_t* pub_key, const void* arg), const void* arg) {
  int size = packet->getPathHashSize(), count = packet->getPathHashCount();
  if (!packet->isRouteDirect() || count < 2) return false;     // after the last repeater comes a person, who is on no map
  int id_len = size < 2 ? size : 2;
  const uint8_t *silent = packet->path, *next = &packet->path[size];

  int best = -1, best_margin = MIN_MARGIN;
  for (int i = 0; i < _num; i++) {
    Entry& e = _entries[i];
    if (e.key_len < PUB_KEY_SIZE) continue;
    if (memcmp(e.pub_key, silent, size) == 0) { e.map_at = 0; continue; }      // no longer a candidate itself, until its next map
    if (!isCurrent(e, now) || self.matches(e.pub_key)) continue;
    bool on_route = false;
    for (int k = 1; k < count; k++) on_route |= memcmp(e.pub_key, &packet->path[k*size], size) == 0;
    if (on_route || (mayUse && !mayUse(e.pub_key, arg))) continue;
    int margin = marginThrough(e, self, next, id_len);
    if (margin > best_margin) { best_margin = margin; best = i; }
  }
  if (best < 0) return false;
  memcpy(packet->path, _entries[best].pub_key, size);
  return true;
}

static bool sameId(const uint8_t* a, const uint8_t* b) { return a[0] == b[0] && a[1] == b[1]; }

static bool mayBeSender(const mesh::Packet* relay, const uint8_t* id) {
  return memchr(relay->_maybe_senders, id[0], relay->_num_maybe_senders) != NULL;
}
static bool isSender(const mesh::Packet* relay, const uint8_t* id) {
  for (int i = 0; i < relay->_num_senders; i++) if (sameId(relay->_senders[i], id)) return true;
  return false;
}

void NeighbourMaps::noteSenders(mesh::Packet* relay, const mesh::Packet* copy, uint8_t sf) const {
  if (relay == copy) {
    relay->_num_senders = relay->_num_maybe_senders = 0;
    relay->_from_known = false;
  }
  int size = copy->getPathHashSize(), count = copy->getPathHashCount();
  if (count == 0 || size > 3) return;        // straight from a person

  // Anybody could write such a path, so go by it only if it fits a repeater that we know, and its usual signal
  int last = findLastHop(copy);
  if (last == -1) return;
  if (size == 1) {
    for (int i = 0; i < count && relay->_num_maybe_senders < MAX_FLOOD_SENDERS; i++) {
      if (!mayBeSender(relay, &copy->path[i])) relay->_maybe_senders[relay->_num_maybe_senders++] = copy->path[i];
    }
  }
  if (last < 0 || _entries[last].key_len < 2) return;
  int difference = (int)marginOf(copy->getSNR(), sf) - _entries[last].in_x16 / 16;
  if (abs(difference) > ODD_SIGNAL) return;

  if (relay == copy) {
    memcpy(relay->_from, _entries[last].pub_key, 2);
    relay->_from_known = true;
  }
  for (int i = size >= 2 ? 0 : count - 1; i < count && relay->_num_senders < MAX_FLOOD_SENDERS; i++) {
    const uint8_t* id = i == count - 1 ? _entries[last].pub_key : &copy->path[i*size];
    if (!isSender(relay, id)) memcpy(relay->_senders[relay->_num_senders++], id, 2);
  }
}

// Chance (out of 256) that a packet does NOT get across a link: fading of 3.9 dB, and one in ten is lost in collisions
static uint32_t lossAt(int margin) {
  static const uint8_t loss[] = {251, 248, 242, 233, 221, 205, 186, 164, 141, 117, 96, 76, 61, 49, 40, 34, 30};      // -8..8 dB
  return margin < -8 ? 256 : loss[margin > 8 ? 16 : margin + 8];
}

// Does this neighbour hear us?  Known from its map.  An older one cannot tell, so go by the opposite direction with an allowance.
bool NeighbourMaps::hearsUs(const Entry& e, bool has_map) {
  if (has_map) return e.out != NOT_REPORTED ? e.out >= 0 : e.num_links == MAX_LINKS;      // a full list may have left us out
  return e.in_x16 / 16 >= ONE_WAY_ALLOWANCE;
}

bool NeighbourMaps::isEverybodyCovered(const mesh::Packet* relay, uint32_t now) const {
  if ((_dropped_at && now - _dropped_at < MAX_AGE_SECS) || (relay->_num_senders == 0 && relay->_num_maybe_senders == 0)) return false;
  for (int i = 0; i < _num; i++) {
    const Entry& e = _entries[i];
    bool has_map = isCurrent(e, now);
    if (!isThere(e, now) || !hearsUs(e, has_map)) continue;
    if (e.key_len >= 2 && isSender(relay, e.pub_key)) continue;       // has it already
    uint32_t missed = mayBeSender(relay, e.pub_key) ? (1 << 16) * (100 - TRUST_IN_1_BYTE) / 100 : 1 << 16;
    if (!has_map) {
      // An older one.  How well it hears the senders is known only from their maps, and only if it is in there.
      for (int k = 0; k < _num && e.key_len >= 2; k++) {
        const Entry& sender = _entries[k];
        bool is_sender = isCurrent(sender, now) && isSender(relay, sender.pub_key);
        if (!is_sender && !(isCurrent(sender, now) && mayBeSender(relay, sender.pub_key))) continue;
        for (int l = 0; l < sender.num_links; l++) {
          const Link& link = sender.links[l];
          if (!sameId(link.id, e.pub_key)) continue;
          uint32_t loss = lossAt(link.out != NOT_REPORTED ? link.out : link.in - ONE_WAY_ALLOWANCE);
          missed = missed * (is_sender ? loss : 256 - (256 - loss) * TRUST_IN_1_BYTE / 100) / 256;
          break;
        }
      }
      if (missed > (1 << 16) * MAX_OLD_MISSED / 100) return false;
      continue;
    }

    // The fewer links it has, the less it can be left to chance: 5% for each, up to 50%
    uint32_t limit = (e.num_links < 10 ? e.num_links : 10) * (1 << 16) / 20;
    for (int k = 0; k < e.num_links && missed > limit; k++) {
      uint32_t loss = 256;
      if (isSender(relay, e.links[k].id)) loss = lossAt(e.links[k].in);
      else if (mayBeSender(relay, e.links[k].id)) loss = 256 - (256 - lossAt(e.links[k].in)) * TRUST_IN_1_BYTE / 100;
      missed = missed * loss / 256;
    }
    if (missed > limit) return false;
  }
  return true;
}

// Going by the map of 'from', do its packets reach this one?
bool NeighbourMaps::isReached(const Entry& from, const uint8_t* id) {
  for (int k = 0; k < from.num_links; k++) {
    const Link& link = from.links[k];
    if (sameId(link.id, id)) return link.out != NOT_REPORTED ? link.out >= 0 : link.in >= ONE_WAY_ALLOWANCE;
  }
  return false;
}

bool NeighbourMaps::isTakingTurns(uint32_t now) const {
  int n = 0, with_map = 0;
  for (int i = 0; i < _num; i++) {
    if (!isThere(_entries[i], now) || _entries[i].in_x16 < 16) continue;
    n++;
    if (isCurrent(_entries[i], now)) with_map++;
  }
  return with_map > 0 && with_map * 100 >= n * TURNS_FROM;
}

int NeighbourMaps::getTurn(const mesh::Identity& self, const mesh::Packet* relay, uint32_t now) const {
  // The last one in the path is ourselves.  Without another, the packet came straight from a person.
  if (!isTakingTurns(now) || (relay->getPathHashCount() > 1 && !relay->_from_known)) return -1;

  const Entry* from = NULL;      // who sent the first copy.  Without its map, assume that everybody has heard it, and that it reaches nobody else
  for (int i = 0; relay->_from_known && i < _num && !from; i++) {
    if (sameId(_entries[i].pub_key, relay->_from) && isCurrent(_entries[i], now)) from = &_entries[i];
  }
  // How many repeaters would our relay reach that the first copy did not?
  int ours = 0;
  for (int i = 0; i < _num; i++) {
    const Entry& e = _entries[i];
    if (!isThere(e, now) || !hearsUs(e, isCurrent(e, now)) || (e.key_len >= 2 && isSender(relay, e.pub_key))) continue;
    ours += !from || !isReached(*from, e.pub_key);
  }
  // Which of those who have heard it, and whom we would hear, can do better?  If one is as good, the lower ID goes first.
  int turn = 0;
  for (int i = 0; i < _num && turn < MAX_TURN; i++) {
    const Entry& e = _entries[i];
    if (!isCurrent(e, now) || e.in_x16 < 16 || isSender(relay, e.pub_key)) continue;
    if (from && !isReached(*from, e.pub_key)) continue;
    int theirs = 0;
    for (int k = 0; k < e.num_links; k++) {
      const Link& link = e.links[k];
      if ((link.out != NOT_REPORTED ? link.out < 0 : link.in < ONE_WAY_ALLOWANCE) || isSender(relay, link.id)) continue;
      theirs += !from || !isReached(*from, link.id);
    }
    if (theirs > ours || (theirs == ours && memcmp(e.pub_key, self.pub_key, PUB_KEY_SIZE) < 0)) turn++;
  }
  return relay->getPathHashCount() > 1 ? 2*turn : turn;       // who else has heard a person is a guess
}

int NeighbourMaps::count(uint32_t now, int& with_map) const {
  int n = with_map = 0;
  for (int i = 0; i < _num; i++) {
    if (!isThere(_entries[i], now)) continue;
    n++;
    if (isCurrent(_entries[i], now)) with_map++;
  }
  return n;
}

void NeighbourMaps::format(char* dest, int max_len, uint32_t now) const {
  int len = 0;
  dest[0] = 0;
  for (int i = 0; i < _num && len < max_len - 24; i++) {
    const Entry& e = _entries[i];
    if (now - e.heard_at >= MAX_AGE_SECS) continue;
    len += e.key_len < 2 ? sprintf(&dest[len], "%02X", e.pub_key[0]) : sprintf(&dest[len], "%02X%02X", e.pub_key[0], e.pub_key[1]);
    len += sprintf(&dest[len], " in %d", e.in_x16 / 16);
    if (isCurrent(e, now) && e.out != NOT_REPORTED) len += sprintf(&dest[len], " out %d", e.out);
    if (isCurrent(e, now)) len += sprintf(&dest[len], " map %d", e.num_links);
    len += sprintf(&dest[len], "\n");
  }
  if (len) dest[len - 1] = 0; else strcpy(dest, "none");
}

#endif
