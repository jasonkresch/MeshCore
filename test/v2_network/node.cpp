// A MeshCore node with a fake radio, clock and flash.  Compiled into a shared library, once from this source tree and once from the
// last release, so that network.py can connect both kinds.  Everything between the edges is the real firmware code.
#include <Arduino.h>
#include <helpers/BaseChatMesh.h>
#ifdef NEIGHBOUR_MAPS
  #include <helpers/Dependents.h>
  #include <helpers/NeighbourMaps.h>
  #include <helpers/RoutingPolicy.h>
#endif
#include <helpers/SimpleMeshTables.h>
#include <helpers/StaticPoolPacketManager.h>

#ifdef ENABLE_V2
  #include <helpers/v2/V2Group.h>
#endif

#include <map>
#include <string>
#include <vector>

#define API extern "C" __attribute__((visibility("default")))
using Bytes = std::vector<uint8_t>;

struct Edges {
  struct : mesh::Radio {
    std::vector<std::pair<Bytes, float>> incoming;      // with the signal in dB
    Bytes sending;
    bool busy = false;
    int recvRaw(uint8_t* dest, int) override {
      if (incoming.empty()) return 0;
      Bytes b = incoming.front().first;
      snr = incoming.front().second;
      incoming.erase(incoming.begin());
      memcpy(dest, b.data(), b.size());
      return b.size();
    }
    uint32_t getEstAirtimeFor(int len) override { return 60 + 4*len; }
    float packetScore(float, int) override { return 1; }
    bool startSendRaw(const uint8_t* b, int len) override { sending.assign(b, b + len); busy = true; return true; }
    float snr = 0;
    float getLastSNR() const override { return snr; }
    bool isSendComplete() override { return !busy; }
    void onSendFinished() override {}
    bool isInRecvMode() const override { return !busy; }
  #ifdef AUTO_FLOOD_LIMIT
    int packets = 0, signals = 0, sensed = 0;         // percent of the time that others use the channel
    uint8_t senseChannel() override {
      int at = sensed++ * 37 % 100;
      return at < packets ? CHANNEL_PACKET : at < packets + signals ? CHANNEL_SIGNAL : CHANNEL_QUIET;
    }
  #endif
  } radio;
  struct : mesh::MillisecondClock {
    unsigned long now = 1000;
    unsigned long getMillis() override { return now; }
  } ms;
  struct : mesh::RTCClock {
    uint32_t now = 0;
    uint32_t getCurrentTime() override { return now; }
    void setCurrentTime(uint32_t t) override { now = t; }
  } rtc;
  struct : mesh::RNG {
    uint64_t state = 1;
    void random(uint8_t* dest, size_t len) override {
      while (len--) { state = state * 6364136223846793005ULL + 1442695040888963407ULL; *dest++ = state >> 56; }
    }
  } rng;
  SimpleMeshTables tables;
  StaticPoolPacketManager pool{16};
};

struct Node : Edges, BaseChatMesh {
  bool relay;
  std::vector<std::string> events;
  int id_size = 1, max_detours = 2;
  bool v2_on = true, flash_ok = true;
  int saves = 0;

  Node(uint32_t seed, bool relay, uint32_t unix_time) : BaseChatMesh(Edges::radio, Edges::ms, Edges::rng, Edges::rtc, Edges::pool, Edges::tables), relay(relay) {
    Edges::rtc.now = unix_time;
    Edges::rng.state = seed;
    uint8_t key[32];
    Edges::rng.random(key, 32);
    self_id = mesh::LocalIdentity(&(Edges::rng));
    Edges::rng.state = seed * 7919 + unix_time;
  #ifdef ENABLE_V2
    uint8_t noise[32];
    Edges::rng.random(noise, 32);
    seedV2Random(noise, 32);
  #endif
    begin();
  }
  void event(const char* kind, const std::string& what) { events.push_back(std::string(kind) + " " + what); }

  bool allowPacketForward(const mesh::Packet*) override { return relay; }
  void onDiscoveredContact(ContactInfo&, bool, uint8_t, const uint8_t*) override {}
  void onContactPathUpdated(const ContactInfo& c) override { event("path", std::string(c.name) + " " + std::to_string(c.out_path_len & 63)); }
  ContactInfo* processAck(const uint8_t* data) override {
    char hex[9];
    sprintf(hex, "%02x%02x%02x%02x", data[3], data[2], data[1], data[0]);
    event("ack", hex);
    return NULL;
  }
  void onMessageRecv(const ContactInfo& c, mesh::Packet* p, uint32_t ts, const char* text) override {
    event("msg", std::string(c.name) + " " + (p->getPayloadType() == PAYLOAD_TYPE_GRP_DATA || p->getPayloadVer() > PAYLOAD_VER_1 ? "v2 " : "v1 ") + std::to_string(ts) + " " + text);
  }
  void onCommandDataRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*) override {}
#ifdef BEFORE_1_14
  #define OUT_PATH_UNKNOWN   -1
  #define getOutboundTotal() getOutboundCount(0xFFFFFFFF)
#else
  void onCLICommandRecv(const ContactInfo&, mesh::Packet*, uint32_t, const char*, char*) override {}
  void onChannelDataRecv(const mesh::GroupChannel&, mesh::Packet*, uint16_t, const uint8_t* data, size_t len) override { event("data", std::string((const char *)data, len)); }
#endif
  void onSignedMessageRecv(const ContactInfo&, mesh::Packet*, uint32_t, const uint8_t*, const char*) override {}
  uint32_t calcFloodTimeoutMillisFor(uint32_t t) const override { return 500 + 16*t; }
  uint32_t calcDirectTimeoutMillisFor(uint32_t t, uint8_t path_len) const override { return 500 + (6*t + 250) * ((path_len & 63) + 1); }
  void onSendTimeout() override { event("timeout", ""); }
  void onChannelMessageRecv(const mesh::GroupChannel&, mesh::Packet*, uint32_t, const char* text) override { event("group", text); }
  uint8_t onContactRequest(const ContactInfo&, uint32_t, const uint8_t*, uint8_t, uint8_t*) override { return 0; }
  void onContactResponse(const ContactInfo&, const uint8_t*, uint8_t) override {}
#ifndef NEIGHBOUR_MAPS
  uint32_t getRetransmitDelay(const mesh::Packet* p) override { return getRNG()->nextInt(0, 6) * 200; }
#endif
  uint32_t getDirectRetransmitDelay(const mesh::Packet* p) override { return 200; }

  ContactInfo* find(const uint8_t* key) { return lookupContactByPubKey(key, PUB_KEY_SIZE); }
#ifdef FLOOD_RESEND
  bool resending = true;
  bool isResendingFloods() const override { return resending; }
#endif
#ifdef AUTO_FLOOD_LIMIT
  int flood_busy = 0;
  uint8_t getFloodBusy() const override { return flood_busy; }
  using Mesh::n_over_limit;
#endif

#ifdef NEIGHBOUR_MAPS
  // as in examples/simple_repeater
  NeighbourMaps maps;
  int detours = 0;
  bool map_sender_unknown = false;
  uint32_t uptimeSecs() { return Edges::ms.now / 1000; }
  uint8_t getMaxDetours() const override { return relay ? max_detours : 0; }
  bool isThinningGroupFloods() const override { return relay; }
  bool cancel = false, in_turn = false;
  int left_out = 0;
  Dependents dependents;
  RepeaterCensus census;
  bool mayLeaveOutRelays() { return cancel && dependents.count(uptimeSecs()) == 0; }
  void noteSenders(mesh::Packet* relay, const mesh::Packet* copy) override { maps.noteSenders(relay, copy, 8); }
  bool isRelayNeeded(const mesh::Packet* relay) override {
    return !mayLeaveOutRelays() || !maps.isEverybodyCovered(relay, uptimeSecs()) || (relay->getPathHashCount() == 1 && Dependents::isRollCall(relay));
  }
  void onRelayLeftOut(mesh::Packet*) override { left_out++; }
  uint32_t getSecondWait(const mesh::Packet* relay) override { return mayLeaveOutRelays() && maps.isTakingTurns(uptimeSecs()) ? getRetransmitDelay(relay) : 0; }
  uint32_t getRetransmitDelay(const mesh::Packet* p) override {
    int turn = in_turn && p->getPathHashCount() > 0 ? maps.getTurn(self_id, p, uptimeSecs()) : -1;
    if (turn < 0) return getRNG()->nextInt(0, 6) * 200;
    uint32_t t = Edges::radio.getEstAirtimeFor(p->getRawLength());
    return t * turn / 2 + getRNG()->nextInt(0, t + 1) + mesh::weakCopyDelay(p, (int)p->getSNR() + 10, t);
  }
  mesh::DispatcherAction onRecvPacket(mesh::Packet* p) override {
    if (relay && p->isRouteFlood()) maps.heardFlood(p, 8, uptimeSecs());
    if (relay && p->isRouteFlood()) dependents.onFloodRecv(p, self_id, uptimeSecs());
    if (!relay) census.onRecv(p, (int)(p->getSNR() + 10), uptimeSecs());
    return BaseChatMesh::onRecvPacket(p);
  }
  bool sendNotice() {
    uint8_t data[RepeaterCensus::NOTICE_SIZE];
    int len = census.createNotice(&self_id.pub_key[9], data, uptimeSecs());
    mesh::Packet* pkt = len ? createControlData(data, len) : NULL;
    if (pkt) sendZeroHop(pkt);
    return pkt;
  }
  static bool isReadyForNative(const uint8_t* pub_key, const void* table) { return ((const mcv2::RepeaterTable *)table)->isReady(pub_key); }
  bool findDetour(mesh::Packet* packet) override {
    bool is_newer = packet->getPayloadVer() != PAYLOAD_VER_1;
    if (!maps.findDetour(self_id, packet, uptimeSecs(), is_newer ? isReadyForNative : NULL, &v2_repeaters)) return false;
    detours++;
    return true;
  }
  void sendMap() {
    uint8_t data[NeighbourMaps::MAX_SIZE];
    int len = maps.createMap(self_id, getRTCClock()->getCurrentTimeUnique(), uptimeSecs(), data);
    mesh::Packet* pkt = len ? createControlData(data, len) : NULL;
    if (pkt) sendZeroHop(pkt);
  }
  void onControlDataRecv(mesh::Packet* p) override {
    if (relay) dependents.onNotice(p->payload, p->payload_len, self_id, uptimeSecs());
    if (!relay || p->payload[0] != CTL_TYPE_NEIGHBOUR_MAP) return;
    auto result = maps.onMapRecv(self_id, p->payload, p->payload_len, p->getSNR(), 8, uptimeSecs());
    if (result == NeighbourMaps::UNKNOWN_SENDER) map_sender_unknown = true;
  }
  void onAdvertRecv(mesh::Packet* p, const mesh::Identity& id, uint32_t ts, const uint8_t* data, size_t len) override {
    if (relay && p->getPathHashCount() == 0) {
      AdvertDataParser parser(data, len);
      if (parser.isValid() && parser.getType() == ADV_TYPE_REPEATER) maps.heard(id.pub_key, p->getSNR(), 8, uptimeSecs());
    }
    BaseChatMesh::onAdvertRecv(p, id, ts, data, len);
  }
#endif
#ifdef ENABLE_V2
  using BaseChatMesh::v2_stats;
  using BaseChatMesh::usesV2;
  uint8_t getMaxResendAttempts() const override { return 2; }
  bool isV2Enabled() const override { return v2_on; }

  // Flash: states as last saved, by key
  std::map<Bytes, V2SavedState> flash;
  struct Keys { V2Keyring rings[MAX_V2_RENEWALS]; uint32_t group_limit, group_highest; } flash_keys = {};
  bool dirty = false;
  bool saveV2Keys() override {
    if (!flash_ok) return false;
    memcpy(flash_keys.rings, v2_keyrings, sizeof(v2_keyrings));
    flash_keys.group_limit = v2_group_sent.limit();
    flash_keys.group_highest = v2_group_highest;
    saves++;
    return true;
  }
  void loadV2Keys() {
    memcpy(v2_keyrings, flash_keys.rings, sizeof(v2_keyrings));
    v2_group_sent = mcv2::SendCounter(flash_keys.group_limit);
    v2_group_highest = flash_keys.group_highest;
    v2_group_floor = v2_group_highest > 60 ? v2_group_highest - 60 : 0;
  }
  void onV2Notice(const ContactInfo& c, const char* text) override { event("notice", std::string(c.name) + " " + text); }
  using BaseChatMesh::getV2Epoch;
  using BaseChatMesh::v2_repeaters;
  using BaseChatMesh::v2_keyrings;
  bool native_ok = false;
  V2Floods v2_floods = V2_FLOODS_AUTO;
  bool new_around = true;
  void sendFloodScoped(const ContactInfo&, mesh::Packet* pkt, uint32_t delay) override { sendFlood(pkt, delay, id_size); }
  void sendFloodScoped(const mesh::GroupChannel&, mesh::Packet* pkt, uint32_t delay) override { sendFlood(pkt, delay, id_size); }
  bool isV2NativeAllowed() const override { return native_ok; }
  V2Floods getV2Floods() const override { return v2_floods; }
  void setV2Floods(int f) { v2_floods = (V2Floods)f; }
  bool isEveryHopRetried() const override { return new_around; }
  bool saveV2States() override {
    if (!flash_ok) return false;
    flash.clear();
    for (int i = 0; i < getTotalContactSlots(); i++) {
      const ContactInfo* c = getContactSlot(i);
      if (c->isEmptySlot() || !c->v2.isWorthSaving()) continue;
      flash[Bytes(c->id.pub_key, c->id.pub_key + PUB_KEY_SIZE)].from(c->id.pub_key, c->v2);
    }
    dirty = false;
    saves++;
    return true;
  }
  void onV2StateChanged() override { dirty = true; }
#endif
};

API Node* node_new(uint32_t seed, int relay, uint32_t unix_time) { return new Node(seed, relay, unix_time); }
API void node_free(Node* n) { delete n; }
API void node_key(Node* n, uint8_t* dest) { memcpy(dest, n->self_id.pub_key, PUB_KEY_SIZE); }
API void node_tick(Node* n, int ms) { n->Edges::ms.now += ms; n->loop(); }
API void node_set_time(Node* n, uint32_t t) { n->Edges::rtc.now = t; }
API void node_receive(Node* n, const uint8_t* b, int len, float snr) { n->Edges::radio.incoming.push_back({Bytes(b, b + len), snr}); }
// The frame on the air, or 0
API int node_sending(Node* n, uint8_t* dest) {
  if (!n->Edges::radio.busy) return 0;
  memcpy(dest, n->Edges::radio.sending.data(), n->Edges::radio.sending.size());
  return n->Edges::radio.sending.size();
}
API void node_sent(Node* n) { n->Edges::radio.busy = false; }
API int node_queue(Node* n) { return n->Edges::pool.getOutboundTotal(); }
API void node_advert(Node* n, const char* name) { n->sendFlood(n->createSelfAdvert(name)); }
API void node_repeater_advert(Node* n, const char* name) {
  uint8_t data[MAX_ADVERT_DATA_SIZE];
  AdvertDataBuilder builder(ADV_TYPE_REPEATER, name);
#ifdef ENABLE_V2
  builder.setFeat1(n->native_ok ? ADV_CAPABILITIES | ADV_CAP_V2_NATIVE_OK : ADV_CAPABILITIES & ~ADV_CAP_V2_NATIVE_OK);
  if (n->self_id.pub_key[0] & 1) builder.setFeat2(AdvertAntenna::aboveSea(250) | AdvertAntenna::encodeGain(6));      // some state their antenna
#endif
  uint8_t len = builder.encodeTo(data);
  n->sendZeroHop(n->createAdvert(n->self_id, data, len));
}
#ifdef NEIGHBOUR_MAPS
API void node_set_relaying(Node* n, int cancel, int in_turn) { n->cancel = cancel; n->in_turn = in_turn; }
API int node_left_out(Node* n) { return n->left_out; }
API int node_dependents(Node* n) { return n->dependents.count(n->uptimeSecs()); }
API int node_most_new(Node* n) { return n->census.areMostRepeatersNew(n->uptimeSecs()); }
API int node_send_notice(Node* n) { return n->sendNotice(); }
API void node_send_map(Node* n) { n->sendMap(); }
API int node_detours(Node* n) { return n->detours; }
API void node_format_maps(Node* n, char* dest) { n->maps.format(dest, 250, n->uptimeSecs()); }
#endif
#ifdef ENABLE_V2
API void node_repeater_flood(Node* n, const char* name) {
  uint8_t data[MAX_ADVERT_DATA_SIZE];
  AdvertDataBuilder builder(ADV_TYPE_REPEATER, name);
  builder.setFeat1(n->native_ok ? ADV_CAPABILITIES | ADV_CAP_V2_NATIVE_OK : ADV_CAPABILITIES & ~ADV_CAP_V2_NATIVE_OK);
  if (n->self_id.pub_key[0] & 1) builder.setFeat2(AdvertAntenna::aboveSea(250) | AdvertAntenna::encodeGain(6));      // some state their antenna
  uint8_t len = builder.encodeTo(data);
  n->sendFlood(n->createAdvert(n->self_id, data, len), (uint32_t)0, n->id_size);
}
#else
API void node_repeater_flood(Node* n, const char* name) {
  uint8_t data[MAX_ADVERT_DATA_SIZE];
  AdvertDataBuilder builder(ADV_TYPE_REPEATER, name);
  uint8_t len = builder.encodeTo(data);
  n->sendFlood(n->createAdvert(n->self_id, data, len), (uint32_t)0, 2);
}
#endif
#ifdef FLOOD_RESEND
API void node_set_resending(Node* n, int on) { n->resending = on; }
API int node_resent(Node* n) { return n->getNumResentFlood(); }
#endif
#ifdef AUTO_FLOOD_LIMIT
API void node_set_channel(Node* n, int packets, int signals, int flood_busy) { n->Edges::radio.packets = packets; n->Edges::radio.signals = signals; n->flood_busy = flood_busy; }
API int node_channel_use(Node* n) { return (int)(n->getChannelUse() * 100 + .5f); }
API int node_over_limit(Node* n) { return n->n_over_limit; }
#endif
API int node_event(Node* n, char* dest) {
  if (n->events.empty()) return 0;
  strcpy(dest, n->events.front().c_str());
  n->events.erase(n->events.begin());
  return 1;
}
API int node_send(Node* n, const uint8_t* to, uint32_t ts, int attempt, const char* text, uint32_t* ack) {
  ContactInfo* c = n->find(to);
  uint32_t timeout;
  if (!c) return -1;
  ContactInfo copy = *c;    // as some callers do
  return n->sendMessage(copy, ts, attempt, text, *ack, timeout);
}
API int node_knows(Node* n, const uint8_t* key) { return n->find(key) != NULL; }
API int node_path(Node* n, const uint8_t* key) { return n->find(key)->out_path_len; }
API void node_forget_path(Node* n, const uint8_t* key) { n->find(key)->out_path_len = OUT_PATH_UNKNOWN; }
API void node_forget_contact(Node* n, const uint8_t* key) { n->removeContact(*n->find(key)); }
// Contacts as other firmware keeps them, so without anything about version 2
API int node_export_contact(Node* n, const uint8_t* key, uint8_t* dest) {
  ContactInfo* c = n->find(key);
  memcpy(dest, c->name, 32);
  dest[32] = c->type;
  dest[33] = c->out_path_len;
  memcpy(&dest[34], c->out_path, 64);
  memcpy(&dest[98], &c->last_advert_timestamp, 4);
  return 102;
}
API void node_import_contact(Node* n, const uint8_t* key, const uint8_t* src) {
  ContactInfo c;
  c.id = mesh::Identity(key);
  c.flags = 0; c.lastmod = 0; c.gps_lat = c.gps_lon = 0; c.sync_since = 0;
  memcpy(c.name, src, 32);
  c.type = src[32];
  c.out_path_len = src[33];
  memcpy(c.out_path, &src[34], 64);
  memcpy(&c.last_advert_timestamp, &src[98], 4);
  n->addContact(c);
}
API void node_add_channel(Node* n, uint8_t hash, const uint8_t* secret, const char* name) {
  ChannelDetails ch;
  memset(&ch, 0, sizeof(ch));
  strcpy(ch.name, name);
  memcpy(ch.channel.secret, secret, 16);
  int idx = 0;
  n->setChannel(idx, ch);
}
API int node_channel_hash(Node* n) { ChannelDetails ch; n->getChannel(0, ch); return ch.channel.hash[0]; }
API int node_send_group(Node* n, const char* name, const char* text) {
  ChannelDetails ch;
  n->getChannel(0, ch);
  return n->sendGroupMessage(n->Edges::rtc.now, ch.channel, name, text, strlen(text));
}
#ifndef BEFORE_1_14
API void node_send_group_data(Node* n, const char* data) {
  ChannelDetails ch;
  n->getChannel(0, ch);
  n->sendGroupData(ch.channel, NULL, OUT_PATH_UNKNOWN, 0xFF00, (const uint8_t *)data, strlen(data));
}
#endif
#ifdef ENABLE_V2
API void node_set_v2(Node* n, int on) { n->v2_on = on; }
API void node_set_flash(Node* n, int ok) { n->flash_ok = ok; }
API int node_saves(Node* n) { return n->saves; }
API void node_lazy_save(Node* n) { if (n->dirty) { n->saveV2States(); n->saveV2Keys(); } }
API int node_keys_size(Node* n) { return sizeof(n->flash_keys); }
API void node_read_keys(Node* n, uint8_t* dest) { memcpy(dest, &n->flash_keys, sizeof(n->flash_keys)); }
API void node_write_keys(Node* n, const uint8_t* src) { memcpy(&n->flash_keys, src, sizeof(n->flash_keys)); n->loadV2Keys(); }
API int node_epoch(Node* n, const uint8_t* key) { return n->getV2Epoch(*n->find(key)); }
API void node_secret(Node* n, const uint8_t* key, uint8_t* dest) {
  const uint8_t* long_term = n->find(key)->getSharedSecret(n->self_id);
  memcpy(dest, long_term, 32);
  for (V2Keyring& k : n->v2_keyrings) if (!k.isFree() && memcmp(k.contact, key, 8) == 0) memcpy(dest, k.renewal.present(long_term), 32);
}
// 'floods' as in V2Floods: 0 = whatever works, 1 = inside version 1, 2 = native
API void node_set_native(Node* n, int allowed, int floods) { n->native_ok = allowed; n->setV2Floods(floods); }
API void node_set_new_around(Node* n, int on) { n->new_around = on; }
API int node_flood_level(Node* n, const uint8_t* key) { return n->find(key)->v2.floods.level(); }
// A later kind of version 2 packet, which nobody here knows
API void node_send_unknown(Node* n) {
  mesh::Packet* pkt = n->obtainNewPacket();
  pkt->header = PAYLOAD_VER_2 << PH_VER_SHIFT | 10 << PH_TYPE_SHIFT;
  pkt->payload_len = 40;
  for (int i = 0; i < 40; i++) pkt->payload[i] = i;
  pkt->payload[0] = 0;
  n->sendFlood(pkt, (uint32_t)0, 2);
}
API void node_no_detours(Node* n) { n->max_detours = 0; }
API void node_set_id_size(Node* n, int size) { n->id_size = size; }
API int node_path_ids(Node* n, const uint8_t* key, uint8_t* dest) {
  ContactInfo* c = n->find(key);
  if (c->out_path_len == OUT_PATH_UNKNOWN) return 0;
  int len = (c->out_path_len & 63) * ((c->out_path_len >> 6) + 1);
  memcpy(dest, c->out_path, len);
  return len;
}
// A signed text with somebody else's ID, by a member who has only its own key
API int node_forge_group(Node* n, const uint8_t* as, const char* text) {
  ChannelDetails ch;
  n->getChannel(0, ch);
  mcv2::Keys keys;
  mcv2::groupKeys(keys, ch.channel.secret);
  uint8_t plain[mcv2::MAX_TEXT], sealed[200];
  int len = 65 + strlen(text);
  uint32_t counter = n->Edges::rtc.now - mcv2::EPOCH_2024;
  plain[0] = mcv2::SIGNED_TEXT;
  strcpy((char *)&plain[65], text);
  mcv2::GroupSignature::sign(n->self_id, keys.third, counter, plain, len);
  int sealed_len = mcv2::seal(keys, mcv2::GROUP, keys.third, as, counter, plain, len, sealed);
  mesh::Packet* pkt = n->obtainNewPacket();
  pkt->header = PAYLOAD_TYPE_GRP_DATA << PH_TYPE_SHIFT;
  pkt->payload_len = mcv2::wrapCarrier(mcv2::GROUP, sealed, sealed_len, pkt->payload);
  n->sendFlood(pkt);
  return 1;
}
API int node_flash_size(Node* n) { return n->flash.size() * sizeof(V2SavedState); }
API void node_read_flash(Node* n, uint8_t* dest) { for (auto& f : n->flash) { memcpy(dest, &f.second, sizeof(V2SavedState)); dest += sizeof(V2SavedState); } }
API void node_write_flash(Node* n, const uint8_t* src, int len) {
  for (; len >= (int)sizeof(V2SavedState); src += sizeof(V2SavedState), len -= sizeof(V2SavedState)) {
    V2SavedState s;
    memcpy(&s, src, sizeof(s));
    ContactInfo* c = n->find(s.pub_key);
    if (c) s.to(c->v2);
  }
  n->saveV2States();
}
API void node_stats(Node* n, uint32_t* dest) { memcpy(dest, &n->v2_stats, sizeof(V2Stats)); }
API int node_uses_v2(Node* n, const uint8_t* key) { return n->usesV2(*n->find(key)); }
API uint32_t node_next_counter(Node* n, const uint8_t* key) { return n->find(key)->v2.sent.next(); }
#endif
