#pragma once

#include <Packet.h>
#include <helpers/v2/V2Native.h>

namespace mesh {

/**
 * \brief  Test a flood packet against the configured hop limits.
 * \param  packet  inbound flood packet (caller has already checked isRouteFlood())
 * \param  flood_max            max hops for any flood packet
 * \param  flood_max_unscoped   max hops for ROUTE_TYPE_FLOOD (ie. un-scoped) packets
 * \param  flood_max_advert     max hops for ADVERT packets
 * \returns  true if the packet has exceeded a limit, and must not be forwarded
 */
inline bool isFloodHopLimitExceeded(const Packet* packet, uint8_t flood_max,
                                    uint8_t flood_max_unscoped, uint8_t flood_max_advert) {
  uint8_t hops = packet->getPathHashCount();
  if (hops >= flood_max) return true;
  if (packet->getRouteType() == ROUTE_TYPE_FLOOD && hops >= flood_max_unscoped) return true;
  if (packet->getRouteType() == ROUTE_TYPE_TRANSPORT_FLOOD && packet->transport_codes[0] == 0 && hops >= flood_max_unscoped) return true;  // scope 0, treat as unscoped
  uint8_t advert_type = packet->getPayloadVer() == PAYLOAD_VER_2 ? (uint8_t)mcv2::ADVERT : PAYLOAD_TYPE_ADVERT;
  if (packet->getPayloadType() == advert_type && hops >= flood_max_advert) return true;
  return false;
}

/**
 * \param  load  share of the last minute filled by packets heard, 0..1
 * \returns  the time stretched for a busy channel, up to 2.6 times
 */
inline uint32_t stretchForLoad(uint32_t millis, float load) {
  return millis * (1.0f + 2.0f * (load > 0.8f ? 0.8f : load));
}

/**
 * \brief  A version 2 flood collects the cost of its way.  So weak copies wait longer, to let better ones go first.
 * \param  margin  how far the packet was above the weakest signal that can be decoded, in dB
 */
inline uint32_t weakCopyDelay(const Packet* packet, int margin, uint32_t airtime) {
  if (packet->getPayloadVer() != PAYLOAD_VER_2 || margin >= 6) return 0;
  return airtime * 3 * (margin < 0 ? 6 : 6 - margin) / 12;      // up to 1.5 times the airtime
}

/**
 * \brief  How a server routes a reply back to the requesting client.
 */
enum ReplyRoute : uint8_t {
  REPLY_ROUTE_PATH_RETURN,       // request arrived by flood: reply with a PATH return, flooded back
  REPLY_ROUTE_DIRECT_SUPPLIED,   // reply DIRECT, along the return path supplied in the request
  REPLY_ROUTE_DIRECT_OUT_PATH,   // reply DIRECT, along the out_path already stored for this client
  REPLY_ROUTE_FLOOD,             // no return path known: flood the reply
};

/**
 * \param  inbound_is_flood    the request arrived as a flood packet
 * \param  have_supplied_path  the request payload carried an explicit reply path
 * \param  have_out_path       this server already has a stored out_path for the client
 */
inline ReplyRoute chooseReplyRoute(bool inbound_is_flood, bool have_supplied_path, bool have_out_path) {
  if (inbound_is_flood) return REPLY_ROUTE_PATH_RETURN;
  if (have_supplied_path) return REPLY_ROUTE_DIRECT_SUPPLIED;
  if (have_out_path) return REPLY_ROUTE_DIRECT_OUT_PATH;
  return REPLY_ROUTE_FLOOD;
}

/**
 * \brief  Looks at a version 2 packet, whether it is sent as such or inside a version 1 group data packet.
 * \returns  the part that never changes on the way, or NULL if this is not one
 */
inline const uint8_t* viewV2(const Packet* packet, mcv2::Kind& kind, size_t& len) {
  if (packet->getPayloadVer() == PAYLOAD_VER_1) {
    return packet->getPayloadType() == PAYLOAD_TYPE_GRP_DATA ? mcv2::unwrapCarrier(packet->payload, packet->payload_len, kind, len) : NULL;
  }
  mcv2::Native native;
  if (packet->getPayloadVer() != PAYLOAD_VER_2 || !native.parse(packet->getPayloadType(), packet->isRouteFlood(), packet->payload, packet->payload_len)) return NULL;
  kind = native.kind;
  len = native.fixed_len;
  return native.fixed;
}
inline bool isV2(const Packet* packet, mcv2::Kind kind) {
  mcv2::Kind k;
  size_t len;
  return viewV2(packet, k, len) && k == kind;
}

/**
 * \returns  true if 'receipt' may be the answer to 'message'.  Both show the message's counter, so unlike in version 1 a repeater
 *           can tell which message was confirmed.  It cannot check the receipt, but only a resend depends on this.
 */
inline bool isV2ReceiptFor(const Packet* receipt, const Packet* message) {
  mcv2::Kind r, m;
  size_t r_len, m_len;
  const uint8_t *r_fixed = viewV2(receipt, r, r_len), *m_fixed = viewV2(message, m, m_len);
  return r_fixed && m_fixed && r == mcv2::RECEIPT && m == mcv2::MESSAGE && r_len >= 4 && m_len >= 8 && memcmp(r_fixed, &m_fixed[4], 4) == 0;
}

inline bool isGroupFlood(const Packet* packet) {
  if (!packet->isRouteFlood()) return false;
  mcv2::Kind kind;
  size_t len;
  if (viewV2(packet, kind, len) && kind <= mcv2::LOCAL) return kind == mcv2::GROUP;
  uint8_t type = packet->getPayloadType();
  return packet->getPayloadVer() == PAYLOAD_VER_1 && (type == PAYLOAD_TYPE_GRP_TXT || type == PAYLOAD_TYPE_GRP_DATA);
}

/**
 * \returns  true if somebody is waiting for this flood: a direct message, request, receipt or route.
 *           Group messages, adverts and anything unknown can wait.
 */
inline bool isUrgentFlood(const Packet* packet) {
  if (isGroupFlood(packet)) return false;
  if (packet->getPayloadVer() == PAYLOAD_VER_1) return packet->getPayloadType() != PAYLOAD_TYPE_ADVERT;
  return packet->getPayloadVer() == PAYLOAD_VER_2 && packet->getPayloadType() != mcv2::ADVERT;
}

/**
 * \param  load  share of the last minute filled by packets heard, 0..1
 * \returns  chance (out of 1000) of not relaying a group flood: none up to 5% load, then rising to all of them at 68%
 */
inline uint32_t groupRelayDropPerMille(float load) {
  if (load <= 0.05f) return 0;
  uint32_t p = (uint32_t)((load - 0.05f) / 0.95f * 1500.0f);
  return p > 1000 ? 1000 : p;
}

/**
 * \brief  The automatic limit for floods: the busier the channel, the fewer repeaters a flood may have crossed.
 * \param  use           share of the last minute in which the channel was in use, 0..1
 * \param  busy_percent  the use at which a group message may have crossed 3 repeaters
 * \returns  the number for group messages
 */
inline float floodReach(float use, uint8_t busy_percent) {
  float reach = use > 0 ? 3 * (busy_percent / 100.0f) / use : 64;
  return reach < 1 ? 1 : reach > 64 ? 64 : reach;
}

/**
 * \returns  true if this flood has come from so far away that it should not be passed on
 */
inline bool isTooFarForLoad(const Packet* packet, float use, uint8_t busy_percent) {
  uint8_t hops = packet->getPathHashCount();
  if (busy_percent == 0 || hops == 0 || isV2(packet, mcv2::LOCAL)) return false;     // nobody else may have heard the sender.  Local floods have a limit of their own
  float reach = floodReach(use, busy_percent);
  if (isUrgentFlood(packet)) {      // once it has arrived, others can take the same route.  If it does not, it is sent again
    bool request = packet->getPayloadVer() == PAYLOAD_VER_1 && (packet->getPayloadType() == PAYLOAD_TYPE_REQ || packet->getPayloadType() == PAYLOAD_TYPE_ANON_REQ);
    reach *= request ? 2 : 3;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT && packet->getPayloadVer() == PAYLOAD_VER_1) {
    const int at = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;
    bool person = packet->payload_len > at && (packet->payload[at] & 0x0F) == 1;     // ADV_TYPE_CHAT.  They are sent by hand
    if (!person) reach /= 4;
  }
  return hops > reach;
}

/**
 * \brief  Which transport scope a flooded reply should be sent with.
 */
enum ReplyScope : uint8_t {
  REPLY_SCOPE_REQUEST,   // re-use the scope the request arrived on
  REPLY_SCOPE_DEFAULT,   // fall back to this node's default region scope
  REPLY_SCOPE_NONE,      // send un-scoped (ROUTE_TYPE_FLOOD)
};

/**
 * \param  request_scope_known         request arrived scoped, and we resolved its Region's key
 * \param  request_was_unscoped_flood  request arrived as an un-scoped flood
 * \param  default_scope_known         this node has a default Region with a usable transport key
 */
inline ReplyScope chooseReplyScope(bool request_scope_known, bool request_was_unscoped_flood,
                                   bool default_scope_known) {
  if (request_scope_known) return REPLY_SCOPE_REQUEST;
  if (request_was_unscoped_flood) return REPLY_SCOPE_NONE;  // requester chose un-scoped, so mirror it
  if (default_scope_known) return REPLY_SCOPE_DEFAULT;      // scope unknowable: DIRECT, or unresolved Region
  return REPLY_SCOPE_NONE;
}

}
