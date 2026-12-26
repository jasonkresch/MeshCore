#pragma once

#include <Packet.h>
#include <helpers/v2/V2Carrier.h>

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
  if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT && hops >= flood_max_advert) return true;
  return false;
}

/**
 * \param  num_neighbours  repeaters recently heard directly
 * \returns  copies of a flood to hear before dropping our own queued relay (0 = always relay).
 *           Nodes with few neighbours may be the only link, so they always relay.
 */
inline uint8_t relayCancelCopies(int num_neighbours) {
  if (num_neighbours <= 5) return 0;
  return num_neighbours <= 10 ? 3 : 2;
}

/**
 * \param  window  the fixed relay window (millis), as set by txdelay
 * \returns  the window to use, widened so that neighbours have time to hear each other
 */
inline uint32_t relayWindow(uint32_t window, uint32_t airtime, int num_neighbours) {
  uint32_t scaled = airtime * 6 * num_neighbours / 10;
  return scaled > window ? scaled : window;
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
 * \returns  true for a version 2 packet of the given kind that travels inside a version 1 group data packet
 */
inline bool isV2Carrier(const Packet* packet, mcv2::Kind kind) {
  return packet->getPayloadType() == PAYLOAD_TYPE_GRP_DATA && packet->getPayloadVer() == PAYLOAD_VER_1 && packet->payload_len > 2
    && packet->payload[0] == mcv2::CARRIER_MARKER && packet->payload[1] == (mcv2::VERSION_BITS | kind << 2);
}

/**
 * \returns  true if 'receipt' may be the answer to 'message'.  Both show the message's counter, so unlike in version 1 a repeater
 *           can tell which message was confirmed.  It cannot check the receipt, but only a resend depends on this.
 */
inline bool isV2ReceiptFor(const Packet* receipt, const Packet* message) {
  return isV2Carrier(receipt, mcv2::RECEIPT) && isV2Carrier(message, mcv2::MESSAGE)
    && receipt->payload_len >= 6 && message->payload_len >= 10 && memcmp(&receipt->payload[2], &message->payload[6], 4) == 0;
}

// The type numbers below are those of version 1.  A later version may use the same number for something else.
inline bool isGroupFlood(const Packet* packet) {
  uint8_t type = packet->getPayloadType();
  return packet->isRouteFlood() && packet->getPayloadVer() == PAYLOAD_VER_1
    && (type == PAYLOAD_TYPE_GRP_TXT || type == PAYLOAD_TYPE_GRP_DATA)
    && !isV2Carrier(packet, mcv2::MESSAGE) && !isV2Carrier(packet, mcv2::RECEIPT) && !isV2Carrier(packet, mcv2::ROUTE);
}

/**
 * \returns  true if somebody is waiting for this flood: a direct message, request, receipt or route.
 *           Group messages, adverts and anything unknown can wait.
 */
inline bool isUrgentFlood(const Packet* packet) {
  return packet->getPayloadVer() == PAYLOAD_VER_1 && packet->getPayloadType() != PAYLOAD_TYPE_ADVERT && !isGroupFlood(packet);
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
