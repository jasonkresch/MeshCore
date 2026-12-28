#pragma once

#include <Arduino.h>   // needed for PlatformIO
#include <Mesh.h>
#include <helpers/AdvertDataHelpers.h>
#include <helpers/TxtDataHelpers.h>

#define MAX_TEXT_LEN    (10*CIPHER_BLOCK_SIZE)  // must be LESS than (MAX_PACKET_PAYLOAD - 4 - CIPHER_MAC_SIZE - 1)

#include "ContactInfo.h"
#ifdef V2_NATIVE
#endif

#define MAX_SEARCH_RESULTS   24

#define MSG_SEND_FAILED       0
#define MSG_SEND_SENT_FLOOD   1
#define MSG_SEND_SENT_DIRECT  2

#define REQ_TYPE_GET_STATUS      0x01   // same as _GET_STATS
#define REQ_TYPE_KEEP_ALIVE      0x02

#define RESP_SERVER_LOGIN_OK      0   // response to ANON_REQ

class ContactVisitor {
public:
  virtual void onContactVisit(const ContactInfo& contact) = 0;
};

class BaseChatMesh;

class ContactsIterator {
  int next_idx;
public:
  ContactsIterator(int start) { next_idx = start; }
  bool hasNext(const BaseChatMesh* mesh, ContactInfo& dest);
};

#ifndef MAX_CONTACTS
  #define MAX_CONTACTS  32
#endif

#define MAX_ANON_CONTACTS  8

#ifndef MAX_CONNECTIONS
  #define MAX_CONNECTIONS  16
#endif

struct ConnectionInfo {
  mesh::Identity server_id;
  unsigned long next_ping;
  uint32_t last_activity;
  uint32_t keep_alive_millis;
  uint32_t expected_ack;
};

#include "ChannelDetails.h"

/**
 *  \brief  abstract Mesh class for common 'chat' client
 */
class BaseChatMesh : public mesh::Mesh {

  friend class ContactsIterator;

  ContactInfo contacts[MAX_CONTACTS+MAX_ANON_CONTACTS];
  int num_contacts;
  int sort_array[MAX_CONTACTS+MAX_ANON_CONTACTS];
  int matching_peer_indexes[MAX_SEARCH_RESULTS];
  unsigned long txt_send_timeout;
#ifdef MAX_GROUP_CHANNELS
  ChannelDetails channels[MAX_GROUP_CHANNELS];
  int num_channels;  // only for addChannel()
#endif
  mesh::Packet* _pendingLoopback;
  uint8_t temp_buf[MAX_TRANS_UNIT];
  ConnectionInfo connections[MAX_CONNECTIONS];

#ifdef ENABLE_V2
  static const int V2_MAX_BACKUP = 32;                // bytes of path
  static const uint32_t V2_GROUP_MAX_AGE = 3600;      // seconds, for the first message that we get from a member
  static const uint32_t V2_CLOCK_IS_SET = 1735689600; // 2025.  Without a battery, the clock starts at some earlier date

  struct V2Path {
    const uint8_t* ids;
    uint8_t len;                                      // as in the packet header, or OUT_PATH_UNKNOWN
    V2Path(const uint8_t* ids = NULL, uint8_t len = OUT_PATH_UNKNOWN) : ids(ids), len(len) { }
  };
  // Messages sent as version 2 whose receipt we may still get, newest overwriting oldest
  struct V2Pending {
    uint8_t contact[6];       // prefix of public key
    uint8_t epoch;            // of the keys that it was sealed with
    uint8_t receipt_tag[4];   // what the receipt must have
    uint8_t tag[4];           // start of the packet's tag, by which repeaters report a broken route
    uint8_t native_flood;     // 0 = it was none, 1 = waiting for an answer, 2 = taken for lost
    uint32_t counter;
    uint32_t ack;             // what the app was told to expect.  0 = free, or confirmed
  } v2_pending[8] = {};
  int v2_next_pending = 0;
  struct V2LastMessage {
    uint8_t contact[6], floods, len;
    uint32_t timestamp, ack;
    char text[MAX_TEXT_LEN];
  } v2_last = {};
  struct V2Backup { uint8_t contact[4], path_len, path[V2_MAX_BACKUP]; } v2_backups[8] = {};       // second best routes
  int v2_next_backup = 0;
  struct V2Recent { uint8_t sender[4]; uint32_t hash; } v2_recent[16] = {};     // messages shown lately
  int v2_next_recent = 0;
  struct V2Choice {           // a flooded message that we have not answered yet, as a better route may turn up
    uint8_t contact[6], tag[4], cost[2], len[2];
    bool flood_answer;
    uint32_t counter;
    unsigned long due;        // 0 = none
    uint8_t ids[2][MAX_PATH_SIZE];
  } v2_choice = {};
  uint8_t v2_reversed[MAX_PATH_SIZE];
  uint8_t v2_random[32];
  bool v2_random_seeded = false;
  unsigned long v2_next_check = 0, v2_next_reminder = 0;

  bool getV2Random(uint8_t dest[32]);
  V2Keyring* findV2Keyring(const ContactInfo& contact);
  V2Keyring* addV2Keyring(const ContactInfo& contact);
  bool saveV2Keyring(V2Keyring* k);
  void useNextV2Keys(ContactInfo& contact, V2Keyring& k);
  bool nextV2Counter(ContactInfo& contact, uint32_t& counter);
  bool canGoNative(const ContactInfo& to, const uint8_t* path, uint8_t path_len) const;
  mesh::Packet* beginV2Packet(mcv2::Kind kind, bool as_native, uint8_t*& dest);
  mesh::Packet* finishV2Packet(mesh::Packet* pkt, mcv2::Kind kind, int sealed_len);
  mesh::Packet* createV2Packet(ContactInfo& to, mcv2::Kind kind, bool as_native, bool first_try, uint32_t counter, uint8_t* plain, size_t len, uint8_t& epoch);
  void sendV2Direct(mesh::Packet* pkt, const uint8_t* path, uint8_t path_len, uint32_t delay_millis);
  int  sendV2Message(ContactInfo& to, uint32_t timestamp, uint8_t attempt, const char* text, uint32_t& expected_ack, uint32_t& est_timeout);
  bool shouldFloodNative(ContactInfo& to);
  void judgeNativeFlood(ContactInfo& to, V2Pending& w, bool arrived);
  bool sendV2Attempt(ContactInfo& to, uint32_t timestamp, bool first_try, uint8_t flood, bool new_route, const char* text, int text_len, uint32_t& ack, uint32_t& airtime, bool& native);
  void sendV2Receipt(const ContactInfo& to, const uint8_t* receipt, bool as_native, const uint8_t* path, uint8_t path_len);
  V2Path reverseV2Path(const uint8_t* ids, uint8_t len);
  void sendV2Route(ContactInfo& to, V2Path route, V2Path backup, V2Path back, uint32_t confirms, bool as_native, uint32_t delay_millis);
  void sendV2Choice();
  void confirmV2(ContactInfo& from, V2Pending& w);
  bool onV2Receipt(mesh::Packet* packet, const uint8_t* receipt);
  void onV2Opened(ContactInfo& from, mesh::Packet* packet, mcv2::Kind kind, uint32_t counter, uint8_t* text, int len,
                  mcv2::Renewal::Which which, const uint8_t* receipt, const uint8_t* tag);
  void onV2Unreadable(ContactInfo& from, mesh::Packet* packet);
  bool isV2Repeat(const uint8_t* sender, uint32_t hash);
  void keepV2Backup(const ContactInfo& contact, const uint8_t* path, uint8_t path_len);
  void noteV2Caps(ContactInfo& contact, uint16_t caps);
  void loopV2();

#ifdef MAX_GROUP_CHANNELS
  struct V2Hint { uint8_t mark[4], hint[2]; bool valid; } v2_hints[MAX_GROUP_CHANNELS] = {};
  struct V2GroupSender { uint8_t channel, from[2]; mcv2::ReplayWindow window; } v2_group_senders[16] = {};
  bool sendV2Group(int idx, uint8_t content, const uint8_t* head, size_t head_len, const uint8_t* data, size_t len);
  const uint8_t* getV2Hint(int idx);
  void onV2Group(mesh::Packet* packet, const uint8_t* fixed, size_t len);
  bool acceptV2Group(int idx, const uint8_t* from, uint32_t counter);
  void showV2Group(mesh::Packet* packet, int idx, int type, const uint8_t* fixed, uint32_t counter, uint8_t* text, int len);
  void showV2Line(mesh::Packet* packet, const mesh::GroupChannel& channel, const ContactInfo* author, bool is_signed, const uint8_t* id, uint32_t timestamp, const char* text);
#endif
#endif

#ifdef ADAPTIVE_RETRY
  // The latest messages, to recognise further attempts at them
  struct RecentSend {
    uint8_t contact[4];
    uint32_t timestamp;       // as given by the app, which repeats it for every attempt
    uint16_t route;           // checksum of the route that was last tried, 0 = none
    uint8_t floods;
    bool flooded_last;
  } recent_sends[4] = {};
  int next_recent_send = 0;
  bool shouldFlood(const ContactInfo& to, uint32_t timestamp, uint8_t attempt, uint8_t& floods);
#endif

  mesh::Packet* composeMsgPacket(const ContactInfo& recipient, uint32_t timestamp, uint8_t attempt, const char *text, uint32_t& expected_ack);
  void sendAckTo(const ContactInfo& dest, const uint8_t* ack_hash, uint8_t ack_len=4);

protected:
  BaseChatMesh(mesh::Radio& radio, mesh::MillisecondClock& ms, mesh::RNG& rng, mesh::RTCClock& rtc, mesh::PacketManager& mgr, mesh::MeshTables& tables)
      : mesh::Mesh(radio, ms, rng, rtc, mgr, tables)
  {
    resetContacts();

  #ifdef MAX_GROUP_CHANNELS
    memset(channels, 0, sizeof(channels));
    num_channels = 0;
  #endif
    txt_send_timeout = 0;
    _pendingLoopback = NULL;
    memset(connections, 0, sizeof(connections));
  }

  void bootstrapRTCfromContacts();

  void resetContacts() {
    memset(contacts, 0, sizeof(contacts[0])*MAX_ANON_CONTACTS);   // set all to have type = ADV_TYPE_NONE(0)
    num_contacts = MAX_ANON_CONTACTS;  // seed the first contacts for anon requests
  }
  void populateContactFromAdvert(ContactInfo& ci, const mesh::Identity& id, const AdvertDataParser& parser, uint32_t timestamp);
  ContactInfo* allocateContactSlot(bool transient_only=false); // helper to find slot for new contact

  // 'UI' concepts, for sub-classes to implement
  virtual bool isAutoAddEnabled() const { return true; }
  virtual bool shouldAutoAddContactType(uint8_t type) const { return true; }
  virtual void onContactsFull() {};
  virtual bool shouldOverwriteWhenFull() const { return false; }
  virtual uint8_t getAutoAddMaxHops() const { return 0; }  // 0 = no limit, 1 = direct (0 hops), N = up to N-1 hops
  virtual void onContactOverwrite(const uint8_t* pub_key) {};
  virtual void onDiscoveredContact(ContactInfo& contact, bool is_new, uint8_t path_len, const uint8_t* path) = 0;
  virtual ContactInfo* processAck(const uint8_t *data) = 0;
  virtual void onContactPathUpdated(const ContactInfo& contact) = 0;
  virtual bool onContactPathRecv(ContactInfo& from, uint8_t* in_path, uint8_t in_path_len, uint8_t* out_path, uint8_t out_path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len);
  virtual void onMessageRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char *text) = 0;
  virtual void onCommandDataRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char *text) = 0;
  virtual void onCLICommandRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const char *text, char* reply) = 0;
  virtual void onSignedMessageRecv(const ContactInfo& contact, mesh::Packet* pkt, uint32_t sender_timestamp, const uint8_t *sender_prefix, const char *text) = 0;
  virtual uint32_t calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const = 0;
  virtual uint32_t calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t path_len) const = 0;
  virtual void onSendTimeout() = 0;
  virtual void onChannelMessageRecv(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t timestamp, const char *text) = 0;
  virtual void onChannelDataRecv(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint16_t data_type,
                                 const uint8_t* data, size_t data_len) {}
  virtual uint8_t onContactRequest(const ContactInfo& contact, uint32_t sender_timestamp, const uint8_t* data, uint8_t len, uint8_t* reply) = 0;
  virtual void onContactResponse(const ContactInfo& contact, const uint8_t* data, uint8_t len) = 0;
  virtual void handleReturnPathRetry(const ContactInfo& contact, const uint8_t* path, uint8_t path_len);

  virtual void sendFloodScoped(const ContactInfo& recipient, mesh::Packet* pkt, uint32_t delay_millis=0);
  virtual void sendFloodScoped(const mesh::GroupChannel& channel, mesh::Packet* pkt, uint32_t delay_millis=0);

#if defined(ADAPTIVE_RETRY) || defined(ENABLE_V2)
  /**
   * \returns  true if most repeaters around us repeat what gets lost on the way.  Only then does it help to wait longer before trying
   *           again, and to look for another route early.
   */
  virtual bool isEveryHopRetried() const { return true; }
#endif

#ifdef ENABLE_V2
  V2Stats v2_stats = {};
  virtual bool isV2Enabled() const { return true; }
  bool usesV2(const ContactInfo& contact) const;      // true if private messages to it go out in version 2
  const ContactInfo* getContactSlot(int i) const { return &contacts[i]; }     // i < getTotalContactSlots()

  /**
   * \brief  Write the V2State of all contacts to flash before returning.  Called before a counter is used that the last save does
   *         not cover, so the message is not sent if this fails.
   */
  virtual bool saveV2States() { return false; }

  /**
   * \brief  Forget all counters, because this node has a new identity.
   */
  void resetV2Counters();

  /**
   * \brief  Something changed that should be saved within a few seconds.
   */
  virtual void onV2StateChanged() { }

  // Renewed keys and the counter for groups, kept in flash together
  V2Keyring v2_keyrings[MAX_V2_RENEWALS] = {};
  mcv2::SendCounter v2_group_sent;
  uint32_t v2_group_highest = 0, v2_group_floor = 0;

  /**
   * \brief  Write v2_keyrings, v2_group_sent.limit() and v2_group_highest to flash before returning.  New keys are not used if this fails.
   */
  virtual bool saveV2Keys() { return false; }

  /**
   * \brief  Call once after start, with noise that nobody else knows.  Without it, keys are never renewed.
   */
  void seedV2Random(const uint8_t* noise, size_t len);

  /**
   * \brief  Forget the renewed keys of a contact and begin anew with the long-term ones, for when nothing gets through any more.
   */
  void restartV2(const ContactInfo& contact) { if (V2Keyring* k = findV2Keyring(contact)) { k->renewal.clear(); saveV2Keys(); } }
  int getV2Epoch(const ContactInfo& contact) { V2Keyring* k = findV2Keyring(contact); return k ? k->renewal.epoch() : 0; }

  /**
   * \brief  Something that the user should know about a contact
   */
  virtual void onV2Notice(const ContactInfo& contact, const char* text) { }

  int getV2ChannelType(int idx) const;        // mcv2::ChannelType
  uint16_t getV2Caps() const;                 // for our adverts

  bool onV2Recv(mesh::Packet* packet, mcv2::Kind kind, const uint8_t* fixed, size_t len) override;
  bool isForUsV2(mcv2::Kind kind, const uint8_t* fixed) const override;
  void onV2FloodCopy(const mesh::Packet* packet, const uint8_t* tag, uint8_t cost) override;

#ifdef V2_NATIVE
  mcv2::RepeaterTable v2_repeaters;
  virtual bool isV2NativeAllowed() const { return true; }
  virtual void saveV2Repeaters() { }       // once a day

  /**
   * \brief  How to send the first flood of a message to a contact that knows version 2.  A native flood brings back a better route, and a
   *         second one, but older repeaters do not pass it on.  Any further flood is carried inside version 1.
   */
  enum V2Floods : uint8_t { V2_FLOODS_AUTO, V2_FLOODS_CARRIED, V2_FLOODS_NATIVE };
  virtual V2Floods getV2Floods() const { return V2_FLOODS_AUTO; }

  /**
   * \returns  false if this node hears repeaters, but none that passes on version 2
   */
  virtual bool canV2FloodLeave() const { return true; }
  mesh::DispatcherAction onRecvPacket(mesh::Packet* pkt) override;
  void onRouteBroken(const uint8_t* tag) override;
#else
  void onRouteBroken(const uint8_t* tag);
#endif
#endif

  // storage concepts, for sub-classes to override/implement
  virtual int  getBlobByKey(const uint8_t key[], int key_len, uint8_t dest_buf[]) { return 0; }  // not implemented
  virtual bool putBlobByKey(const uint8_t key[], int key_len, const uint8_t src_buf[], int len) { return false; }

  // Mesh overrides
  void onAdvertRecv(mesh::Packet* packet, const mesh::Identity& id, uint32_t timestamp, const uint8_t* app_data, size_t app_data_len) override;
  int searchPeersByHash(const uint8_t* hash) override;
  void getPeerSharedSecret(uint8_t* dest_secret, int peer_idx) override;
  void onPeerDataRecv(mesh::Packet* packet, uint8_t type, int sender_idx, const uint8_t* secret, uint8_t* data, size_t len) override;
  bool onPeerPathRecv(mesh::Packet* packet, int sender_idx, const uint8_t* secret, uint8_t* path, uint8_t path_len, uint8_t extra_type, uint8_t* extra, uint8_t extra_len) override;
  void onAckRecv(mesh::Packet* packet, uint32_t ack_crc) override;
#ifdef MAX_GROUP_CHANNELS
  int searchChannelsByHash(const uint8_t* hash, mesh::GroupChannel channels[], int max_matches) override;
#endif
  void onGroupDataRecv(mesh::Packet* packet, uint8_t type, const mesh::GroupChannel& channel, uint8_t* data, size_t len) override;

  // Connections
  bool startConnection(const ContactInfo& contact, uint16_t keep_alive_secs);
  void stopConnection(const uint8_t* pub_key);
  bool hasConnectionTo(const uint8_t* pub_key);
  void markConnectionActive(const ContactInfo& contact);
  ContactInfo* checkConnectionsAck(const uint8_t* data);
  void checkConnections();

public:
  mesh::Packet* createSelfAdvert(const char* name);
  mesh::Packet* createSelfAdvert(const char* name, double lat, double lon);
  int  sendMessage(const ContactInfo& recipient, uint32_t timestamp, uint8_t attempt, const char* text, uint32_t& expected_ack, uint32_t& est_timeout);
  int  sendCommandData(const ContactInfo& recipient, uint32_t timestamp, uint8_t attempt, uint8_t txt_type, const char* text, uint32_t& est_timeout);
  bool sendGroupMessage(uint32_t timestamp, mesh::GroupChannel& channel, const char* sender_name, const char* text, int text_len);
  bool sendGroupData(mesh::GroupChannel& channel, uint8_t* path, uint8_t path_len, uint16_t data_type, const uint8_t* data, int data_len);
  int  sendLogin(const ContactInfo& recipient, const char* password, uint32_t& est_timeout);
  int  sendAnonReq(const ContactInfo& recipient, const uint8_t* data, uint8_t len, uint32_t& tag, uint32_t& est_timeout);
  int  sendRequest(const ContactInfo& recipient, uint8_t req_type, uint32_t& tag, uint32_t& est_timeout);
  int  sendRequest(const ContactInfo& recipient, const uint8_t* req_data, uint8_t data_len, uint32_t& tag, uint32_t& est_timeout);
  bool shareContactZeroHop(const ContactInfo& contact);
  uint8_t exportContact(const ContactInfo& contact, uint8_t dest_buf[]);
  bool importContact(const uint8_t src_buf[], uint8_t len);
  void resetPathTo(ContactInfo& recipient);
  void scanRecentContacts(int last_n, ContactVisitor* visitor);
  ContactInfo* searchContactsByPrefix(const char* name_prefix);
  ContactInfo* lookupContactByPubKey(const uint8_t* pub_key, int prefix_len);
  bool  removeContact(ContactInfo& contact);
  bool  addContact(const ContactInfo& contact);
  int getTotalContactSlots() const { return num_contacts; }
  int getNumContacts() const { return num_contacts - MAX_ANON_CONTACTS; }  // don't include the reserved slots at start
  bool getContactByIdx(uint32_t idx, ContactInfo& contact);
  ContactsIterator startContactsIterator();
  ChannelDetails* addChannel(const char* name, const char* psk_base64);
  bool getChannel(int idx, ChannelDetails& dest);
  bool setChannel(int idx, const ChannelDetails& src);
  int findChannelIdx(const mesh::GroupChannel& ch);

  virtual void savePrefs() { }
  virtual void enterCLIRescue() { }

  void loop();
};
