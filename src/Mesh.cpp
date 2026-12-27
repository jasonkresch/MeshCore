#include "Mesh.h"
#include <helpers/RoutingPolicy.h>
//#include <Arduino.h>

namespace mesh {

void Mesh::begin() {
  Dispatcher::begin();
}

void Mesh::loop() {
  Dispatcher::loop();
}

bool Mesh::allowPacketForward(const mesh::Packet* packet) { 
  return false;  // by default, Transport NOT enabled
}
uint32_t Mesh::getRetransmitDelay(const mesh::Packet* packet) { 
  uint32_t t = (_radio->getEstAirtimeFor(packet->getRawLength()) * 52 / 50) / 2;

  return _rng->nextInt(0, 5)*t;
}
uint32_t Mesh::getDirectRetransmitDelay(const Packet* packet) {
  return 0;  // by default, no delay
}
uint8_t Mesh::getExtraAckTransmitCount() const {
  return 0;
}

uint32_t Mesh::getCADFailRetryDelay() const {
  return _rng->nextInt(1, 4)*120;
}
#ifdef CHANNEL_BACKOFF
uint32_t Mesh::getChannelBusyDelay(uint8_t tries) {
  return _rng->nextInt(20, 270 << (tries < 2 ? tries : 2));     // up to a quarter, half, and then a whole second
}
#endif

int Mesh::searchPeersByHash(const uint8_t* hash) {
  return 0;  // not found
}

int Mesh::searchChannelsByHash(const uint8_t* hash, GroupChannel channels[], int max_matches) {
  return 0;  // not found
}

void Mesh::onPacketExpired(Packet* pkt) {
  // Packet was dropped from the TX queue (e.g. after sitting past the max age due
  // to duty-cycle exhaustion). Clear it from the dedup table so that if a fresh
  // copy arrives later (still being relayed via another path) it gets another
  // chance to be forwarded, rather than being suppressed.
  if (_tables) _tables->clear(pkt);
}

DispatcherAction Mesh::relayNewerVersion(Packet* pkt) {
  // Nobody can tell what these are, so they may only take a tenth of the airtime
  uint32_t now = _ms->getMillis();
  unknown_load *= expf(-(float)(now - last_unknown) / 60000.0f);
  last_unknown = now;
  if (unknown_load > 0.1f) return ACTION_RELEASE;
  // Uses only the route, which keeps the same layout in every version.  Repeats are recognised by the last 8 bytes, see
  // Packet::getIdBytes(): a node that does know the version may have updated what comes before them.
  if (pkt->isRouteFlood()) {
    if (filterRecvFloodPacket(pkt)) return ACTION_RELEASE;
    cancelRedundantRelay(pkt);
    if (_tables->wasSeen(pkt)) return ACTION_RELEASE;
    _tables->markSeen(pkt);
    unknown_load += _radio->getEstAirtimeFor(pkt->getRawLength()) / 60000.0f;
    return routeRecvPacket(pkt);
  }
  // no hops left: meant for whoever hears it, so not ours to pass on
  if (pkt->getPathHashCount() == 0 || !self_id.isHashMatch(pkt->path, pkt->getPathHashSize())
    || !allowPacketForward(pkt) || _tables->wasSeen(pkt)) return ACTION_RELEASE;
  _tables->markSeen(pkt);
  unknown_load += _radio->getEstAirtimeFor(pkt->getRawLength()) / 60000.0f;
  removeSelfFromPath(pkt);
  return ACTION_RETRANSMIT_DELAYED(0, getDirectRetransmitDelay(pkt));
}

#ifdef V2_NATIVE
Packet* Mesh::createNativeAdvert(const LocalIdentity& id, const uint8_t* app_data, size_t app_data_len) {
  if (app_data_len == 0 || app_data_len > MAX_ADVERT_DATA_SIZE) return NULL;
  Packet* pkt = obtainNewPacket();
  if (pkt == NULL) return NULL;
  pkt->header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::ADVERT << PH_TYPE_SHIFT;
  uint8_t* fixed = &pkt->payload[1];
  uint32_t timestamp = _rtc->getCurrentTime();
  pkt->payload[0] = 0;       // cost
  memcpy(fixed, id.pub_key, PUB_KEY_SIZE);
  memcpy(&fixed[PUB_KEY_SIZE], &timestamp, 4);
  memcpy(&fixed[PUB_KEY_SIZE + 4], app_data, app_data_len);
  int signed_len = PUB_KEY_SIZE + 4 + app_data_len;
  id.sign(&fixed[signed_len], fixed, signed_len);
  pkt->payload_len = 1 + signed_len + SIGNATURE_SIZE;
  return pkt;
}

bool Mesh::onNativeAdvertRecv(Packet* pkt, const uint8_t* fixed, size_t len) {
  int signed_len = len - SIGNATURE_SIZE, data_len = signed_len - PUB_KEY_SIZE - 4;
  Identity id(fixed);
  if (data_len > MAX_ADVERT_DATA_SIZE || self_id.matches(id.pub_key) || !id.verify(&fixed[signed_len], fixed, signed_len)) return false;
  uint32_t timestamp;
  uint8_t data[MAX_ADVERT_DATA_SIZE];
  memcpy(&timestamp, &fixed[PUB_KEY_SIZE], 4);
  memcpy(data, &fixed[PUB_KEY_SIZE + 4], data_len);
  onAdvertRecv(pkt, id, timestamp, data, data_len);
  return true;
}

// The rules are in https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/v2-spec.md#8-delivery
DispatcherAction Mesh::onRecvNative(Packet* pkt) {
  mcv2::Native v2;
  if (!v2.parse(pkt->getPayloadType(), pkt->isRouteFlood(), pkt->payload, pkt->payload_len)) return ACTION_RELEASE;
  int count = pkt->getPathHashCount();
  if (count > 0 && pkt->getPathHashSize() != mcv2::ID_SIZE) return ACTION_RELEASE;

  if (pkt->isRouteFlood()) {
    if (filterRecvFloodPacket(pkt)) return ACTION_RELEASE;
    uint8_t cost = mcv2::addCost(v2.cost(), mcv2::linkCost(getMargin(pkt)));
    cancelRedundantRelay(pkt, cost);
  #ifdef ENABLE_V2
    onV2FloodCopy(pkt, v2.tag(), cost);
  #endif
    if (_tables->wasSeen(pkt)) return ACTION_RELEASE;
    _tables->markSeen(pkt);
    pkt->payload[0] = cost;
    for (int i = 0; i < count; i++) if (self_id.isHashMatch(&pkt->path[i * mcv2::ID_SIZE], mcv2::ID_SIZE)) return ACTION_RELEASE;     // has been here
    if (v2.kind == mcv2::ADVERT) {
      if (!onNativeAdvertRecv(pkt, v2.fixed, v2.fixed_len)) return ACTION_RELEASE;
    }
  #ifdef ENABLE_V2
    else if (onV2Recv(pkt, v2.kind, v2.fixed, v2.fixed_len)) return ACTION_RELEASE;     // for us, so not passed on
  #endif
    if (v2.kind == mcv2::RECEIPT) cancelPendingFinalHopResend(pkt);
    if (v2.kind == mcv2::LOCAL && pkt->payload[1]-- == 0) return ACTION_RELEASE;
    return routeRecvPacket(pkt);
  }

  if (v2.kind == mcv2::HOP_RECEIPT) {      // the next hop has the packet already, so it will not be heard passing it on
    for (int i = 0; count == 0 && i < _mgr->getOutboundTotal(); i++) {
      Packet* q = _mgr->getOutboundByIdx(i);
      mcv2::Native sent;
      if (q->sending_attempts == 0 || !q->isRouteDirect() || q->getPayloadVer() != PAYLOAD_VER_2) continue;
      if (!sent.parse(q->getPayloadType(), false, q->payload, q->payload_len) || memcmp(sent.tag(), v2.fixed, 4) != 0) continue;
      noteResendEcho(q);
      releasePacket(_mgr->removeOutboundByIdx(i));
      break;
    }
    return ACTION_RELEASE;
  }

  bool is_next_hop = count > 0 && self_id.isHashMatch(pkt->path, mcv2::ID_SIZE);
  if (!is_next_hop) {        // is this the next hop passing on what we have sent?
    for (int i = 0; i < _mgr->getOutboundTotal(); i++) {
      Packet* q = _mgr->getOutboundByIdx(i);
      if (q->sending_attempts == 0 || !pkt->isRetryMatch(q)) continue;
      noteResendEcho(q);
      releasePacket(_mgr->removeOutboundByIdx(i));
      return ACTION_RELEASE;
    }
    if (v2.kind == mcv2::RECEIPT) cancelPendingFinalHopResend(pkt);
    if (count > 0) return ACTION_RELEASE;
  }
  if (is_next_hop && !allowPacketForward(pkt)) return ACTION_RELEASE;
  if (_tables->wasSeen(pkt)) {
  #ifdef ENABLE_V2
    if (count == 0 && !isForUsV2(v2.kind, v2.fixed)) return ACTION_RELEASE;
  #else
    if (count == 0) return ACTION_RELEASE;
  #endif
    sendHopReceipt(v2);      // whoever sent it to us does not know that we have it
    return ACTION_RELEASE;
  }
  _tables->markSeen(pkt);

  if (count == 0) {
  #ifdef ENABLE_V2
    onV2Recv(pkt, v2.kind, v2.fixed, v2.fixed_len);
  #endif
    return ACTION_RELEASE;
  }
  if (v2.kind == mcv2::RECEIPT) cancelPendingFinalHopResend(pkt);     // it comes from where we have sent the message

  // Our ID moves from the hops to come to those passed
  if (v2.passed() >= mcv2::MAX_HOPS || pkt->payload_len + mcv2::ID_SIZE > MAX_PACKET_PAYLOAD) return ACTION_RELEASE;
  uint8_t* end_of_hops = &pkt->payload[v2.hops_len];
  memmove(end_of_hops + mcv2::ID_SIZE, end_of_hops, v2.fixed_len);
  self_id.copyHashTo(end_of_hops, mcv2::ID_SIZE);
  pkt->payload[0]++;
  pkt->payload_len += mcv2::ID_SIZE;
  removeSelfFromPath(pkt);
  // On the last link, a message is answered by a receipt, which will be heard.  A receipt is not, so it is simply sent twice.
  pkt->final_hop_ack_resend = count == 1 && (v2.kind == mcv2::MESSAGE || v2.kind == mcv2::RECEIPT);
  uint32_t airtime = _radio->getEstAirtimeFor(pkt->getRawLength());
  return ACTION_RETRANSMIT_DELAYED(0, _rng->nextInt(20, 21 + airtime * 3 / 10));
}

void Mesh::sendHopReceipt(const mcv2::Native& received) {
  Packet* pkt = obtainNewPacket();
  if (pkt == NULL) return;
  pkt->header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::HOP_RECEIPT << PH_TYPE_SHIFT;
  pkt->payload[0] = 0;
  memcpy(&pkt->payload[1], received.tag(), 4);
  pkt->payload[5] = 0;       // status: has it
  pkt->payload_len = 1 + mcv2::HOP_RECEIPT_SIZE;
  sendZeroHop(pkt, _rng->nextInt(0, 100));
}

// The next hop has stayed silent after all tries, and there is no way around it
void Mesh::onHopFailed(Packet* pkt) {
  mcv2::Native v2;
  if (pkt->getPayloadVer() != PAYLOAD_VER_2 || !v2.parse(pkt->getPayloadType(), false, pkt->payload, pkt->payload_len)) return;
  bool is_ours = v2.passed() == 0;      // else the last of those passed is ourselves
  if (is_ours) {
    onRouteBroken(v2.tag());
    return;
  }
  if (pkt->getPathHashCount() == 0) {
    if (v2.kind != mcv2::MESSAGE) return;
    // The person is not where they were.  Look for them nearby.
    Packet* local = obtainNewPacket();
    if (local == NULL) return;
    local->header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::LOCAL << PH_TYPE_SHIFT;
    local->payload[0] = mcv2::addCost(0, mcv2::LOWEST_COST * v2.passed());
    local->payload[1] = mcv2::LOCAL_RELAYS;
    memcpy(&local->payload[2], v2.fixed, v2.fixed_len);
    local->payload_len = 2 + v2.fixed_len;
    local->header |= ROUTE_TYPE_FLOOD;
    local->path_len = Packet::copyPath(local->path, v2.passedIds(), mcv2::PATH_SIZE_BITS | v2.passed());     // the way so far
    _tables->markSeen(local);
    sendPacket(local, 1);
    return;
  }
  // Tell the sender, back along the hops passed.  If this gets lost, the sender's own timer will do.
  if (v2.kind != mcv2::MESSAGE && v2.kind != mcv2::ROUTE) return;
  Packet* report = obtainNewPacket();
  if (report == NULL) return;
  report->header = PAYLOAD_VER_2 << PH_VER_SHIFT | mcv2::BROKEN << PH_TYPE_SHIFT;
  report->payload[0] = 0;
  self_id.copyHashTo(&report->payload[1], 2);
  memcpy(&report->payload[3], pkt->path, 2);
  memcpy(&report->payload[5], v2.tag(), 4);
  report->payload_len = 1 + mcv2::BROKEN_SIZE;
  uint8_t back[mcv2::MAX_HOPS * mcv2::ID_SIZE];
  int n = v2.passed() - 1;
  for (int i = 0; i < n; i++) memcpy(&back[i * mcv2::ID_SIZE], v2.passedIds() + (n - 1 - i) * mcv2::ID_SIZE, mcv2::ID_SIZE);
  sendDirect(report, back, mcv2::PATH_SIZE_BITS | n);
}
#endif

DispatcherAction Mesh::onRecvPacket(Packet* pkt) {
#ifdef V2_NATIVE
  if (pkt->getPayloadVer() == PAYLOAD_VER_2) return onRecvNative(pkt);
#endif
  if (pkt->getPayloadVer() > PAYLOAD_VER_1) return relayNewerVersion(pkt);

  if (pkt->isRouteDirect() && pkt->getPayloadType() == PAYLOAD_TYPE_TRACE) {
    if (pkt->path_len < MAX_PATH_SIZE && pkt->payload_len >= 9) {
      // The generic resend-cancel block further down is never reached for TRACE (this branch always
      // returns). Do the same here: when a later hop's forward of a TRACE we already sent is overheard
      // (isRetryMatch: same payload, longer SNR list with ours as prefix), drop our queued resend.
      // Only for well-formed TRACE (plain SNR count, whole route entries, no more SNRs than hops) and
      // only for non-terminal legs (a terminal-leg resend is never queued, see below).
      // The received packet is processed normally afterwards.
      if ((pkt->path_len & 0xC0) == 0 && pkt->payload_len >= 9 && _mgr->getOutboundTotal() > 0) {
        uint8_t sz = pkt->payload[8] & 0x03;
        uint16_t route_len = pkt->payload_len - 9;
        if ((route_len % (1u << sz)) == 0 && ((uint16_t)pkt->path_len << sz) <= route_len) {
          for (int qi = _mgr->getOutboundTotal() - 1; qi >= 0; qi--) {
            Packet *q = _mgr->getOutboundByIdx(qi);
            if (!q || q->sending_attempts == 0 || !q->isRouteDirect()) continue;
            if (q->getPayloadType() != PAYLOAD_TYPE_TRACE || q->payload_len < 9) continue;
            uint8_t qsz = q->payload[8] & 0x03;
            if (((uint16_t)(q->path_len & 0x3F) << qsz) >= (uint16_t)(q->payload_len - 9)) continue;   // terminal leg
            if (pkt->isRetryMatch(q)) {
              noteResendEcho(q);   // the next hop echoes: per-next-hop echo feedback
              Packet *removed = _mgr->removeOutboundByIdx(qi);
              if (removed) {
                MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): downstream forwarded queued TRACE resend, canceling",
                                   getLogDateTime());
                releasePacket(removed);
              }
              break;
            }
          }
        }
      }
      uint8_t i = 0;
      uint32_t trace_tag;
      memcpy(&trace_tag, &pkt->payload[i], 4); i += 4;
      uint32_t auth_code;
      memcpy(&auth_code, &pkt->payload[i], 4); i += 4;
      uint8_t flags = pkt->payload[i++];
      uint8_t path_sz = flags & 0x03;  // NEW v1.11+: lower 2 bits is path hash size
      uint8_t hash_sz = (uint8_t)(1 << path_sz);

      uint8_t len = pkt->payload_len - i;
      // path_len*entry_size can exceed 255 (path_len up to 63, entry_size up to 8);
      // a uint8_t offset would wrap and steer the isHashMatch() read to the wrong place.
      uint16_t offset = (uint16_t)pkt->path_len << path_sz;
      if (offset >= len) {   // TRACE has reached end of given path
        onTraceRecv(pkt, trace_tag, auth_code, flags, pkt->path, &pkt->payload[i], len);
      } else if (offset + hash_sz <= len && self_id.isHashMatch(&pkt->payload[i + offset], hash_sz) && allowPacketForward(pkt) && !_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        // append SNR (Not hash!)
        pkt->path[pkt->path_len++] = (int8_t) (pkt->getSNR()*4);

        // Last forwarding hop before the TRACE destination: the destination does not forward,
        // so a retry could never be cancelled by overhearing a downstream forward. To avoid
        // flooding the destination, send it once without retransmissions from this hop.
        // Higher layers or the sender must retry the entire TRACE if needed.
        // no_retry instead of pre-setting sending_attempts = max: a pre-set counter made the
        // first send look like a resend, so it went through the resend LBT gate (IRQ or RSSI
        // margin over the noise floor) instead of the normal one and was counted as a resend.
        if (offset + (1 << path_sz) >= len) {
          pkt->no_retry = true;
        }

        uint32_t d = getDirectRetransmitDelay(pkt);
        return ACTION_RETRANSMIT_DELAYED(5, d);  // schedule with priority 5 (for now), maybe make configurable?
      }
    }
    return ACTION_RELEASE;
  }

  if (pkt->isRouteDirect() && pkt->getPayloadType() == PAYLOAD_TYPE_CONTROL && pkt->payload_len > 0 && (pkt->payload[0] & 0x80) != 0) {
    if (pkt->getPathHashCount() == 0) {
      onControlDataRecv(pkt);
    }
    // just zero-hop control packets allowed (for this subset of payloads)
    return ACTION_RELEASE;
  }

  if (pkt->isRouteDirect()) {
    const bool is_next_hop = (pkt->getPathHashCount() > 0) && self_id.isHashMatch(pkt->path, pkt->getPathHashSize());

    // Only do this when the packet is NOT addressed to us as next hop to avoid dropping fresh packets.
    if (!is_next_hop) {
      // Check if the received packet is a downstream forward of one we recently sent;
      // if yes, our hop was received, so remove our scheduled retransmit from the outbound queue.
      // This runs for ANY path_len (including 0 = downstream relay forwarding to final destination),
      // so that we cancel pending retries as soon as we overhear a relay forwarding our packet.
      // Only QUEUED resends are examined: Dispatcher::loop() processes received packets only while
      // no send is in progress, so there is no 'current outbound' packet to look at here.
      //
      // For TRACE packets we cannot use the packet hash, because TRACE appends SNR bytes
      // and increments path_len per hop, which changes the hash. Packet::isRetryMatch()
      // handles this by comparing payload and SNR prefix for TRACE, and hash for all others.
      // A copy from UPSTREAM (the originator's or an earlier relay's resend) is the same message
      // but must not cancel anything: isRetryMatch() only accepts a copy that is further down
      // the path than our own.

      if (_mgr->getOutboundTotal() > 0) {
        for (int i = _mgr->getOutboundTotal() - 1; i >= 0; i--) {
          Packet *queued_pkt = _mgr->getOutboundByIdx(i);
          if (queued_pkt && queued_pkt->sending_attempts > 0 && queued_pkt->isRouteDirect()) {
            if (pkt->isRetryMatch(queued_pkt)) {
              noteResendEcho(queued_pkt);   // the next hop echoes: per-next-hop echo feedback
              MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): downstream forwarded packet detected, canceling "
                                 "retransmit (attempt=%d)",
                                 getLogDateTime(), queued_pkt->sending_attempts);
              Packet *removed = _mgr->removeOutboundByIdx(i);
              if (removed) releasePacket(removed);
              return ACTION_RELEASE; // don't process further: confirmed successful forwarding
            }
          }
        }
      }

    }

    // For direct packets with no relay hashes (zero-hop, addressed straight to us),
    // no further path-based processing applies. A zero-hop ACK is handled where the flood ACKs
    // are handled, in the switch below.
    if (pkt->getPathHashCount() == 0) goto direct_path_done;

    // check for 'early received' ACK
    if (pkt->getPayloadType() == PAYLOAD_TYPE_ACK) {
      int i = 0;
      uint32_t ack_crc;
      memcpy(&ack_crc, &pkt->payload[i], 4); i += 4;
      if (i <= pkt->payload_len) {
        onAckRecv(pkt, ack_crc);
      }
    }

    if (is_next_hop && allowPacketForward(pkt)) {
      uint32_t d = getDirectRetransmitDelay(pkt);
      if (pkt->getPayloadType() == PAYLOAD_TYPE_MULTIPART) {
        return forwardMultipartDirect(pkt, d);
      } else if (pkt->getPayloadType() == PAYLOAD_TYPE_ACK) {
        if (!_tables->wasSeen(pkt)) {  // don't retransmit!
          _tables->markSeen(pkt);
          // This ACK travels back along the return path with us as the next hop, i.e. it passes
          // through the relay that delivered the message: proof that the destination received it.
          // Cancel one pending final-hop resend, so that it is not sent needlessly. Only for the
          // first copy: a repeated one must not cancel a second resend.
          cancelPendingFinalHopResend();
          removeSelfFromPath(pkt);
          routeDirectRecvAcks(pkt, d);
        }
        return ACTION_RELEASE;
      }

      if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        if (isV2(pkt, mcv2::RECEIPT)) cancelPendingFinalHopResend(pkt);   // proof of arrival, like an ACK above

        // Detect the final relay hop: only our own hash remained in the path, so after
        // removeSelfFromPath() the destination is reached implicitly (it lives in the payload
        // dest_hash, not as a relay hash) and getPathHashCount() becomes 0. The normal resend
        // guard (getPathHashCount() > 0) would then suppress any retransmit, leaving a lost
        // final-hop TX unrecoverable at the relay layer. TXT_MSG destinations ACK receipt, so
        // mark this packet to allow exactly one ACK-cancellable resend (see resendPacket() and
        // cancelPendingFinalHopResend()): the resend self-cancels on the returning ACK, so the
        // destination is not flooded.
        if (pkt->getPathHashCount() == 1 && (pkt->getPayloadType() == PAYLOAD_TYPE_TXT_MSG || isV2(pkt, mcv2::MESSAGE))) {
          pkt->final_hop_ack_resend = true;
        }

        removeSelfFromPath(pkt);

        MESH_DEBUG_PRINTLN("Mesh::onRecvPacket(): prepare to repeat packet %s", pkt->getHashHex());

        return ACTION_RETRANSMIT_DELAYED(0, d);  // Routed traffic is HIGHEST priority
      }
    }
    return ACTION_RELEASE;   // this node is NOT the next hop (OR this packet has already been forwarded), so discard.
  }

direct_path_done:
  if (pkt->isRouteFlood() && filterRecvFloodPacket(pkt)) return ACTION_RELEASE;
  if (pkt->isRouteFlood()) cancelRedundantRelay(pkt);

  DispatcherAction action = ACTION_RELEASE;

  switch (pkt->getPayloadType()) {
    case PAYLOAD_TYPE_ACK: {
      int i = 0;
      uint32_t ack_crc;
      memcpy(&ack_crc, &pkt->payload[i], 4); i += 4;
      if (i > pkt->payload_len) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): incomplete ACK packet", getLogDateTime());
      } else if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        // An ACK heard straight from a neighbour, with no relay hashes yet. A destination that
        // has no return path to the originator sends its ACK as a flood, so it arrives here and
        // not in the direct branch above. It proves that a message we delivered as the final
        // relay hop has arrived: cancel the pending final-hop resend. Checked here, before
        // routeRecvPacket() appends this node's hash, and only for the first copy of the ACK.
        if (pkt->getPathHashCount() == 0) {
          cancelPendingFinalHopResend();
        }
        onAckRecv(pkt, ack_crc);
        action = routeRecvPacket(pkt);
      }
      break;
    }
    case PAYLOAD_TYPE_PATH:
    case PAYLOAD_TYPE_REQ:
    case PAYLOAD_TYPE_RESPONSE:
    case PAYLOAD_TYPE_TXT_MSG: {
      int i = 0;
      uint8_t dest_hash = pkt->payload[i++];
      uint8_t src_hash = pkt->payload[i++];

      uint8_t* macAndData = &pkt->payload[i];   // MAC + encrypted data 
      if (i + CIPHER_MAC_SIZE >= pkt->payload_len) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): incomplete data packet", getLogDateTime());
      } else if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        // NOTE: this is a 'first packet wins' impl. When receiving from multiple paths, the first to arrive wins.
        //       For flood mode, the path may not be the 'best' in terms of hops.
        // FUTURE: could send back multiple paths, using createPathReturn(), and let sender choose which to use(?)

        if (self_id.isHashMatch(&dest_hash)) {
          // scan contacts DB, for all matching hashes of 'src_hash' (max 4 matches supported ATM)
          int num = searchPeersByHash(&src_hash);
          // for each matching contact, try to decrypt data
          bool found = false;
          for (int j = 0; j < num; j++) {
            uint8_t secret[PUB_KEY_SIZE];
            getPeerSharedSecret(secret, j);

            // decrypt, checking MAC is valid
            uint8_t data[MAX_PACKET_PAYLOAD];
            int len = Utils::MACThenDecrypt(secret, data, macAndData, pkt->payload_len - i);
            if (len > 0) {  // success!
              if (pkt->getPayloadType() == PAYLOAD_TYPE_PATH) {
                int k = 0;
                uint8_t path_len = data[k++];
                if (!Packet::isValidPathLen(path_len)) {
                  MESH_DEBUG_PRINTLN("%s PAYLOAD_TYPE_PATH, bad path_len: %u", getLogDateTime(), (uint32_t)path_len);
                  break;   // reject bad encoding
                }
                uint8_t hash_size = (path_len >> 6) + 1;
                uint8_t hash_count = path_len & 63;
                if (k + hash_size*hash_count + 1 > len) {  // bounds check: need path bytes + extra_type byte
                  MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): bad PATH payload format, path_len=%d len=%d", getLogDateTime(), (int)path_len, (int)len);
                  break;
                }
                uint8_t* path = &data[k]; k += hash_size*hash_count;
                uint8_t extra_type = data[k++] & 0x0F;   // upper 4 bits reserved for future use
                uint8_t* extra = &data[k];
                uint8_t extra_len = len - k;   // remainder of packet (may be padded with zeroes!)
                if (onPeerPathRecv(pkt, j, secret, path, path_len, extra_type, extra, extra_len)) {
                  if (pkt->isRouteFlood()) {
                    // send a reciprocal return path to sender, but send DIRECTLY!
                    mesh::Packet* rpath = createPathReturn(&src_hash, secret, pkt->path, pkt->path_len, 0, NULL, 0);
                    if (rpath) sendDirect(rpath, path, path_len, 500);
                  }
                }
              } else {
                onPeerDataRecv(pkt, pkt->getPayloadType(), j, secret, data, len);
              }
              found = true;
              break;
            }
          }
          if (found) {
            pkt->markDoNotRetransmit();  // packet was for this node, so don't retransmit
          } else {
            MESH_DEBUG_PRINTLN("%s recv matches no peers, src_hash=%02X", getLogDateTime(), (uint32_t)src_hash);
          }
        }
        action = routeRecvPacket(pkt);
      }
      break;
    }
    case PAYLOAD_TYPE_ANON_REQ: {
      int i = 0;
      uint8_t dest_hash = pkt->payload[i++];
      uint8_t* sender_pub_key = &pkt->payload[i]; i += PUB_KEY_SIZE;

      uint8_t* macAndData = &pkt->payload[i];   // MAC + encrypted data 
      if (i + 2 >= pkt->payload_len) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): incomplete data packet", getLogDateTime());
      } else if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        if (self_id.isHashMatch(&dest_hash)) {
          Identity sender(sender_pub_key);

          uint8_t secret[PUB_KEY_SIZE];
          self_id.calcSharedSecret(secret, sender);

          // decrypt, checking MAC is valid
          uint8_t data[MAX_PACKET_PAYLOAD];
          int len = Utils::MACThenDecrypt(secret, data, macAndData, pkt->payload_len - i);
          if (len > 0) {  // success!
            onAnonDataRecv(pkt, secret, sender, data, len);
            pkt->markDoNotRetransmit();
          }
        }
        action = routeRecvPacket(pkt);
      }
      break;
    }
    case PAYLOAD_TYPE_GRP_DATA: 
    case PAYLOAD_TYPE_GRP_TXT: {
      int i = 0;
      uint8_t channel_hash = pkt->payload[i++];

      uint8_t* macAndData = &pkt->payload[i];   // MAC + encrypted data 
      if (i + 2 >= pkt->payload_len) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): incomplete data packet", getLogDateTime());
      } else if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
      #ifdef ENABLE_V2
        // The marker can also be the hash of an ordinary channel, so go on below if this is not a version 2 packet for us
        mcv2::Kind kind;
        size_t fixed_len;
        const uint8_t* fixed = viewV2(pkt, kind, fixed_len);
        if (fixed && onV2Recv(pkt, kind, fixed, fixed_len)) break;   // for us, so not passed on
      #endif
        if (isV2(pkt, mcv2::RECEIPT)) cancelPendingFinalHopResend(pkt);   // flooded, as the destination knows no way back
        // scan channels DB, for all matching hashes of 'channel_hash' (max 4 matches supported ATM)
        GroupChannel channels[4];
        int num = searchChannelsByHash(&channel_hash, channels, 4);
        // for each matching channel, try to decrypt data
        for (int j = 0; j < num; j++) {
          // decrypt, checking MAC is valid
          uint8_t data[MAX_PACKET_PAYLOAD];
          int len = Utils::MACThenDecrypt(channels[j].secret, data, macAndData, pkt->payload_len - i);
          if (len > 0) {  // success!
            onGroupDataRecv(pkt, pkt->getPayloadType(), channels[j], data, len);
            break;
          }
        }
        action = routeRecvPacket(pkt);
      }
      break;
    }
    case PAYLOAD_TYPE_ADVERT: {
      int i = 0;
      Identity id;
      memcpy(id.pub_key, &pkt->payload[i], PUB_KEY_SIZE); i += PUB_KEY_SIZE;

      uint32_t timestamp;
      memcpy(&timestamp, &pkt->payload[i], 4); i += 4;
      const uint8_t* signature = &pkt->payload[i]; i += SIGNATURE_SIZE;

      if (i > pkt->payload_len) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): incomplete advertisement packet", getLogDateTime());
      } else if (self_id.matches(id.pub_key)) {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): receiving SELF advert packet", getLogDateTime());
      } else if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        uint8_t* app_data = &pkt->payload[i];
        int app_data_len = pkt->payload_len - i;
        if (app_data_len > MAX_ADVERT_DATA_SIZE) { app_data_len = MAX_ADVERT_DATA_SIZE; }

        // check that signature is valid
        bool is_ok;
        {
          uint8_t message[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE];
          int msg_len = 0;
          memcpy(&message[msg_len], id.pub_key, PUB_KEY_SIZE); msg_len += PUB_KEY_SIZE;
          memcpy(&message[msg_len], &timestamp, 4); msg_len += 4;
          memcpy(&message[msg_len], app_data, app_data_len); msg_len += app_data_len;

          is_ok = id.verify(signature, message, msg_len);
        }
        if (is_ok) {
          MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): valid advertisement received!", getLogDateTime());
          onAdvertRecv(pkt, id, timestamp, app_data, app_data_len);
          action = routeRecvPacket(pkt);
        } else {
          MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): received advertisement with forged signature! (app_data_len=%d)", getLogDateTime(), app_data_len);
        }
      }
      break;
    }
    case PAYLOAD_TYPE_RAW_CUSTOM: {
      if (pkt->isRouteDirect() && !_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        onRawDataRecv(pkt);
        //action = routeRecvPacket(pkt);    don't flood route these (yet)
      }
      break;
    }
    case PAYLOAD_TYPE_MULTIPART:
      if (pkt->payload_len > 2) {
        uint8_t remaining = pkt->payload[0] >> 4;  // num of packets in this multipart sequence still to be sent
        uint8_t type = pkt->payload[0] & 0x0F;

        if (type == PAYLOAD_TYPE_ACK && pkt->payload_len >= 5) {    // a multipart ACK
          Packet tmp;
          tmp.header = (pkt->header & ~(PH_TYPE_MASK << PH_TYPE_SHIFT)) | (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT); // hash as the logical ACK
          tmp.path_len = Packet::copyPath(tmp.path, pkt->path, pkt->path_len);
          tmp.payload_len = pkt->payload_len - 1;
          memcpy(tmp.payload, &pkt->payload[1], tmp.payload_len);

          if (!_tables->wasSeen(&tmp)) {
            _tables->markSeen(&tmp);
            uint32_t ack_crc;
            memcpy(&ack_crc, tmp.payload, 4);

            onAckRecv(&tmp, ack_crc);
            //action = routeRecvPacket(&tmp);  // NOTE: currently not needed, as multipart ACKs not sent Flood
          }
        } else {
          // FUTURE: other multipart types??
        }
      }
      break;

    default:
      MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): unknown payload type, header: %d", getLogDateTime(), (int) pkt->header);
      // Don't flood route unknown packet types!   action = routeRecvPacket(pkt);
      break;
  }
  return action;
}

// Another copy of a flood that we are still waiting to relay.  Perhaps everybody around has now heard it from someone else.
// Works before the duplicate check, which would discard this copy.
void Mesh::cancelRedundantRelay(const Packet* pkt, int native_cost) {
#ifdef NEIGHBOUR_MAPS
  uint16_t len, q_len;
  const uint8_t* id = pkt->getIdBytes(len);
  for (int i = 0; i < _mgr->getOutboundTotal(); i++) {
    Packet* q = _mgr->getOutboundByIdx(i);
    if (!q->isRouteFlood() || q->getPathHashCount() == 0) continue;   // direct, or sent by this node
    const uint8_t* q_id = q->getIdBytes(q_len);
    if (q->getPayloadType() != pkt->getPayloadType() || q->getPayloadVer() != pkt->getPayloadVer() || q_len != len || memcmp(q_id, id, len) != 0) continue;

    noteSenders(q, pkt);
    q->_new_copy = true;
  #ifdef V2_NATIVE
    // Of a version 2 flood, pass on the copy that has come the better way
    if (native_cost < 256 && native_cost < q->payload[0] && pkt->getPathHashCount() < mcv2::MAX_HOPS) {
      q->path_len = Packet::copyPath(q->path, pkt->path, pkt->path_len);
      int n = q->getPathHashCount();
      self_id.copyHashTo(&q->path[n * mcv2::ID_SIZE], mcv2::ID_SIZE);
      q->setPathHashCount(n + 1);
      q->payload[0] = native_cost;
    }
  #endif
    if (!isRelayNeeded(q)) {
      _mgr->removeOutboundByIdx(i);
      onRelayLeftOut(q);
      releasePacket(q);
    }
    return;
  }
#endif
}

void Mesh::removeSelfFromPath(Packet* pkt) {
  // remove our hash from 'path'
  pkt->setPathHashCount(pkt->getPathHashCount() - 1);  // decrement the count

  uint8_t sz = pkt->getPathHashSize();
  for (int k = 0; k < pkt->getPathHashCount()*sz; k += sz) {  // shuffle path by 1 'entry'
    memcpy(&pkt->path[k], &pkt->path[k + sz], sz);
  }
}

void Mesh::cancelPendingFinalHopResend(const Packet* v2_receipt) {
  // A destination has ACKed receipt. ACKs are produced in delivery order, so the OLDEST pending
  // final-hop resend is taken as the one for the message this ACK acknowledges (FIFO). Cancel
  // exactly one — the earliest still-queued resend. Called when an ACK is heard straight from a
  // neighbour (no relay hashes yet: the flood ACK of a destination without a return path, or a
  // zero-hop direct ACK) and when an ACK travels back along the return path with us as next hop.
  // The message is encrypted for the relay, so the ACK cannot be matched to it: an ACK for
  // another message, or of another neighbour, can cancel this resend instead.
  // A version 2 receipt names the message, so there only the right one is cancelled.
  //
  // The sending_attempts > 0 guard is essential: it selects only actual resends (the attempt
  // counter is bumped in resendPacket() before re-queueing) and never the original final-hop
  // forward, which is also flagged final_hop_ack_resend while it sits in the queue waiting to
  // be TXed. Without it, an ACK arriving in that brief pre-TX window would cancel the delivery
  // itself. (send_queue.add() appends, so index 0 is the oldest entry.)
  //
  // An in-flight resend (the 'outbound' packet, already on-air) is deliberately NOT touched:
  // aborting a mid-TX send risks radio state, and the duplicate it delivers is harmless (the
  // destination dedups via wasSeen). Only queued, not-yet-sent resends are cancelled.
  for (int i = 0; i < _mgr->getOutboundTotal(); i++) {
    Packet* queued = _mgr->getOutboundByIdx(i);
    if (queued && queued->final_hop_ack_resend && queued->sending_attempts > 0 &&
        queued->isRouteDirect() && (v2_receipt ? isV2ReceiptFor(v2_receipt, queued) : queued->getPayloadType() == PAYLOAD_TYPE_TXT_MSG && queued->getPayloadVer() == PAYLOAD_VER_1)) {
      MESH_DEBUG_PRINTLN("%s Mesh::cancelPendingFinalHopResend(): ACK heard, canceling oldest "
                         "final-hop resend (queued) %s", getLogDateTime(), queued->getHashHex());
      Packet* removed = _mgr->removeOutboundByIdx(i);
      if (removed) releasePacket(removed);
      return;
    }
  }
}

DispatcherAction Mesh::routeRecvPacket(Packet* packet) {
  uint8_t n = packet->getPathHashCount();
  if (packet->isRouteFlood() && !packet->isMarkedDoNotRetransmit()
    && n < 63 && (n + 1)*packet->getPathHashSize() <= MAX_PATH_SIZE   // count field is 6 bits: 64 would spill into hash size
    && allowPacketForward(packet)) {
    // append this node's hash to 'path'
  #ifdef NEIGHBOUR_MAPS
    noteSenders(packet, packet);
  #endif
    self_id.copyHashTo(&packet->path[n * packet->getPathHashSize()], packet->getPathHashSize());
    packet->setPathHashCount(n + 1);

    if (isThinningGroupFloods()) {
    #ifdef NEIGHBOUR_MAPS
      // n == 0: we heard the sender itself, and may be the only repeater that did, so never thin those out
      if (n > 0 && isGroupFlood(packet) && _rng->nextInt(0, 1000) < groupRelayDropPerMille(getChannelLoad()) && !isRelayNeeded(packet)) {
        onRelayLeftOut(packet);
        return ACTION_RELEASE;
      }
    #endif
      return ACTION_RETRANSMIT_DELAYED(isUrgentFlood(packet) ? 1 : 10 + n, getRetransmitDelay(packet));
    }

    uint32_t d = getRetransmitDelay(packet);
    // as this propagates outwards, give it lower and lower priority
    return ACTION_RETRANSMIT_DELAYED(packet->getPathHashCount(), d);   // give priority to closer sources, than ones further away
  }
  return ACTION_RELEASE;
}

DispatcherAction Mesh::forwardMultipartDirect(Packet* pkt, uint32_t delay_millis) {
  uint8_t remaining = pkt->payload[0] >> 4;  // num of packets in this multipart sequence still to be sent
  uint8_t type = pkt->payload[0] & 0x0F;

  if (type == PAYLOAD_TYPE_ACK && pkt->payload_len >= 5) {    // a multipart ACK
    Packet tmp;
    tmp.header = (pkt->header & ~(PH_TYPE_MASK << PH_TYPE_SHIFT)) | (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT); // hash as the logical ACK
    tmp.path_len = Packet::copyPath(tmp.path, pkt->path, pkt->path_len);
    tmp.payload_len = pkt->payload_len - 1;
    memcpy(tmp.payload, &pkt->payload[1], tmp.payload_len);

    if (!_tables->wasSeen(&tmp)) {   // don't retransmit!
      _tables->markSeen(&tmp);
      cancelPendingFinalHopResend();   // the same ACK as a plain one, see above: the first of the two copies cancels
      removeSelfFromPath(&tmp);
      routeDirectRecvAcks(&tmp, delay_millis + ((uint32_t)remaining + 1) * 300);  // expect multipart ACKs 300ms apart (x2)
    }
  }
  return ACTION_RELEASE;
}

void Mesh::routeDirectRecvAcks(Packet* packet, uint32_t delay_millis) {
  if (!packet->isMarkedDoNotRetransmit()) {
    uint8_t extra = getExtraAckTransmitCount();
    while (extra > 0) {
      auto a1 = createMultiAck(packet->payload, packet->payload_len, extra);
      if (a1) {
        a1->path_len = Packet::copyPath(a1->path, packet->path, packet->path_len);
        a1->header &= ~PH_ROUTE_MASK;
        a1->header |= ROUTE_TYPE_DIRECT;
        sendPacket(a1, 0, delay_millis);
        delay_millis += 300;
      }
      extra--;
    }

    auto a2 = createAck(packet->payload, packet->payload_len);
    if (a2) {
      a2->path_len = Packet::copyPath(a2->path, packet->path, packet->path_len);
      a2->header &= ~PH_ROUTE_MASK;
      a2->header |= ROUTE_TYPE_DIRECT;
      sendPacket(a2, 0, delay_millis);
    }
  }
}

Packet* Mesh::createAdvert(const LocalIdentity& id, const uint8_t* app_data, size_t app_data_len) {
  if (app_data_len > MAX_ADVERT_DATA_SIZE) return NULL;

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createAdvert(): error, packet pool empty", getLogDateTime());
    return NULL;
  }

  packet->header = (PAYLOAD_TYPE_ADVERT << PH_TYPE_SHIFT);  // ROUTE_TYPE_* is set later

  int len = 0;
  memcpy(&packet->payload[len], id.pub_key, PUB_KEY_SIZE); len += PUB_KEY_SIZE;

  uint32_t emitted_timestamp = _rtc->getCurrentTime();
  memcpy(&packet->payload[len], &emitted_timestamp, 4); len += 4;

  uint8_t* signature = &packet->payload[len]; len += SIGNATURE_SIZE;  // will fill this in later

  memcpy(&packet->payload[len], app_data, app_data_len); len += app_data_len;

  packet->payload_len = len;

  {
    uint8_t message[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE];
    int msg_len = 0;
    memcpy(&message[msg_len], id.pub_key, PUB_KEY_SIZE); msg_len += PUB_KEY_SIZE;
    memcpy(&message[msg_len], &emitted_timestamp, 4); msg_len += 4;
    memcpy(&message[msg_len], app_data, app_data_len); msg_len += app_data_len;

    id.sign(signature, message, msg_len);
  }

  return packet;
}

#define MAX_COMBINED_PATH  (MAX_PACKET_PAYLOAD - 2 - CIPHER_BLOCK_SIZE)

Packet* Mesh::createPathReturn(const Identity& dest, const uint8_t* secret, const uint8_t* path, uint8_t path_len, uint8_t extra_type, const uint8_t*extra, size_t extra_len) {
  uint8_t dest_hash[PATH_HASH_SIZE];
  dest.copyHashTo(dest_hash);
  return createPathReturn(dest_hash, secret, path, path_len, extra_type, extra, extra_len);
}

Packet* Mesh::createPathReturn(const uint8_t* dest_hash, const uint8_t* secret, const uint8_t* path, uint8_t path_len, uint8_t extra_type, const uint8_t*extra, size_t extra_len) {
  uint8_t path_hash_size = (path_len >> 6) + 1;
  uint8_t path_hash_count = path_len & 63;

  if (path_hash_count*path_hash_size + extra_len + 5 > MAX_COMBINED_PATH) return NULL;  // too long!!

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createPathReturn(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_PATH << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  int len = 0;
  memcpy(&packet->payload[len], dest_hash, PATH_HASH_SIZE); len += PATH_HASH_SIZE;  // dest hash
  len += self_id.copyHashTo(&packet->payload[len]);  // src hash

  {
    int data_len = 0;
    uint8_t data[MAX_PACKET_PAYLOAD];

    data[data_len++] = path_len;
    memcpy(&data[data_len], path, path_hash_count*path_hash_size); data_len += path_hash_count*path_hash_size;
    if (extra_len > 0) {
      data[data_len++] = extra_type;
      memcpy(&data[data_len], extra, extra_len); data_len += extra_len;
    } else {
      // append a timestamp, or random blob (to make packet_hash unique)
      data[data_len++] = 0xFF;  // dummy payload type
      getRNG()->random(&data[data_len], 4); data_len += 4;
    }

    len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);
  }

  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createDatagram(uint8_t type, const Identity& dest, const uint8_t* secret, const uint8_t* data, size_t data_len) {
  if (type == PAYLOAD_TYPE_TXT_MSG || type == PAYLOAD_TYPE_REQ || type == PAYLOAD_TYPE_RESPONSE) {
    if (data_len + CIPHER_MAC_SIZE + CIPHER_BLOCK_SIZE-1 > MAX_PACKET_PAYLOAD) return NULL;
  } else {
    return NULL;  // invalid type
  }

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createDatagram(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  int len = 0;
  len += dest.copyHashTo(&packet->payload[len]);  // dest hash
  len += self_id.copyHashTo(&packet->payload[len]);  // src hash
  len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);

  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createAnonDatagram(uint8_t type, const LocalIdentity& sender, const Identity& dest, const uint8_t* secret, const uint8_t* data, size_t data_len) {
  if (type == PAYLOAD_TYPE_ANON_REQ) {
    if (data_len + 1 + PUB_KEY_SIZE + CIPHER_BLOCK_SIZE-1 > MAX_PACKET_PAYLOAD) return NULL;
  } else {
    return NULL;  // invalid type
  }

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createAnonDatagram(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  int len = 0;
  if (type == PAYLOAD_TYPE_ANON_REQ) {
    len += dest.copyHashTo(&packet->payload[len]);  // dest hash
    memcpy(&packet->payload[len], sender.pub_key, PUB_KEY_SIZE); len += PUB_KEY_SIZE;  // sender pub_key
  } else {
    // FUTURE:
  }
  len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);

  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createGroupDatagram(uint8_t type, const GroupChannel& channel, const uint8_t* data, size_t data_len) {
  if (!(type == PAYLOAD_TYPE_GRP_TXT || type == PAYLOAD_TYPE_GRP_DATA)) return NULL;   // invalid type
  if (data_len + 1 + CIPHER_BLOCK_SIZE-1 > MAX_PACKET_PAYLOAD) return NULL; // too long

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createGroupDatagram(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  int len = 0;
  memcpy(&packet->payload[len], channel.hash, PATH_HASH_SIZE); len += PATH_HASH_SIZE;
  len += Utils::encryptThenMAC(channel.secret, &packet->payload[len], data, data_len);

  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createAck(const uint8_t* ack, uint8_t len) {
  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createAck(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  memcpy(packet->payload, ack, len);
  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createMultiAck(const uint8_t* ack, uint8_t len, uint8_t remaining) {
  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createMultiAck(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_MULTIPART << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  packet->payload[0] = (remaining << 4) | PAYLOAD_TYPE_ACK;
  memcpy(&packet->payload[1], ack, len);
  packet->payload_len = 1 + len;

  return packet;
}

Packet* Mesh::createRawData(const uint8_t* data, size_t len) {
  if (len > sizeof(Packet::payload)) return NULL;  // invalid arg

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createRawData(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_RAW_CUSTOM << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  memcpy(packet->payload, data, len);
  packet->payload_len = len;

  return packet;
}

Packet* Mesh::createTrace(uint32_t tag, uint32_t auth_code, uint8_t flags) {
  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createTrace(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_TRACE << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  memcpy(packet->payload, &tag, 4);
  memcpy(&packet->payload[4], &auth_code, 4);
  packet->payload[8] = flags;
  packet->payload_len = 9;  // NOTE: path will be appended to payload[] later

  return packet;
}

Packet* Mesh::createControlData(const uint8_t* data, size_t len) {
  if (len > sizeof(Packet::payload)) return NULL;  // invalid arg

  Packet* packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createControlData(): error, packet pool empty", getLogDateTime());
    return NULL;
  }
  packet->header = (PAYLOAD_TYPE_CONTROL << PH_TYPE_SHIFT);  // ROUTE_TYPE_* set later

  memcpy(packet->payload, data, len);
  packet->payload_len = len;

  return packet;
}

void Mesh::sendFlood(Packet* packet, uint32_t delay_millis, uint8_t path_hash_size) {
  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE) {
    MESH_DEBUG_PRINTLN("%s Mesh::sendFlood(): TRACE type not suspported", getLogDateTime());
    releasePacket(packet);   // the caller has handed the packet over, so return it to the pool
    return;
  }
  path_hash_size = packet->getPayloadVer() == PAYLOAD_VER_2 ? mcv2::ID_SIZE : getFloodIdSize(packet, path_hash_size);
  if (path_hash_size == 0 || path_hash_size > 3) {
    MESH_DEBUG_PRINTLN("%s Mesh::sendFlood(): invalid path_hash_size", getLogDateTime());
    releasePacket(packet);
    return;
  }

  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_FLOOD;
  packet->setPathHashSizeAndCount(path_hash_size, 0);

  _tables->markSeen(packet); // mark this packet as already sent in case it is rebroadcast back to us

  uint8_t pri;
  if (packet->getPayloadVer() == PAYLOAD_VER_2) {
    pri = packet->getPayloadType() == mcv2::ADVERT ? 3 : 1;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
    pri = 2;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    pri = 3;   // de-prioritie these
  } else {
    pri = 1;
  }
  sendPacket(packet, pri, delay_millis);
}

void Mesh::sendFlood(Packet* packet, uint16_t* transport_codes, uint32_t delay_millis, uint8_t path_hash_size) {
  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE) {
    MESH_DEBUG_PRINTLN("%s Mesh::sendFlood(): TRACE type not suspported", getLogDateTime());
    releasePacket(packet);   // the caller has handed the packet over, so return it to the pool
    return;
  }
  path_hash_size = packet->getPayloadVer() == PAYLOAD_VER_2 ? mcv2::ID_SIZE : getFloodIdSize(packet, path_hash_size);
  if (path_hash_size == 0 || path_hash_size > 3) {
    MESH_DEBUG_PRINTLN("%s Mesh::sendFlood(): invalid path_hash_size", getLogDateTime());
    releasePacket(packet);
    return;
  }

  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_TRANSPORT_FLOOD;
  packet->transport_codes[0] = transport_codes[0];
  packet->transport_codes[1] = transport_codes[1];
  packet->setPathHashSizeAndCount(path_hash_size, 0);

  _tables->markSeen(packet); // mark this packet as already sent in case it is rebroadcast back to us

  uint8_t pri;
  if (packet->getPayloadVer() == PAYLOAD_VER_2) {
    pri = packet->getPayloadType() == mcv2::ADVERT ? 3 : 1;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
    pri = 2;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    pri = 3;   // de-prioritie these
  } else {
    pri = 1;
  }
  sendPacket(packet, pri, delay_millis);
}

void Mesh::sendDirect(Packet* packet, const uint8_t* path, uint8_t path_len, uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_DIRECT;

  uint8_t pri;
  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE) {   // TRACE packets are different
    // for TRACE packets, path is appended to end of PAYLOAD. (path is used for SNR's)
    memcpy(&packet->payload[packet->payload_len], path, path_len);  // NOTE: path_len here can be > 64, and NOT in the new scheme
    packet->payload_len += path_len;

    packet->path_len = 0;
    pri = 5;   // maybe make this configurable
  } else {
    packet->path_len = Packet::copyPath(packet->path, path, path_len);
    if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
      pri = 1;   // slightly less priority
    } else {
      pri = 0;
    }
  }
  _tables->markSeen(packet); // mark this packet as already sent in case it is rebroadcast back to us
  sendPacket(packet, pri, delay_millis);
}

void Mesh::sendZeroHop(Packet* packet, uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_DIRECT;

  packet->path_len = 0;  // path_len of zero means Zero Hop

  _tables->markSeen(packet); // mark this packet as already sent in case it is rebroadcast back to us

  sendPacket(packet, 0, delay_millis);
}

void Mesh::sendZeroHop(Packet* packet, uint16_t* transport_codes, uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_TRANSPORT_DIRECT;
  packet->transport_codes[0] = transport_codes[0];
  packet->transport_codes[1] = transport_codes[1];

  packet->path_len = 0;  // path_len of zero means Zero Hop

  _tables->markSeen(packet); // mark this packet as already sent in case it is rebroadcast back to us

  sendPacket(packet, 0, delay_millis);
}

}