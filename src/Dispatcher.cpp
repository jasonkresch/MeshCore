#include "Dispatcher.h"
#include <helpers/RoutingPolicy.h>

#if MESH_PACKET_LOGGING
  #include <Arduino.h>
#endif

#ifdef MESHCORE_SIMULATOR
  #include "sim_context.h"
#endif

#include <math.h>

namespace mesh {

#define MAX_RX_DELAY_MILLIS        32000  // 32 seconds
#define MIN_TX_BUDGET_RESERVE_MS   100    // min budget (ms) required before allowing next TX
#define MIN_TX_BUDGET_AIRTIME_DIV  2      // require at least 1/N of estimated airtime as budget before TX

// Drop an outbound packet that is still in the TX queue this long after it
// was due (e.g. due to duty-cycle exhaustion). A delay that was planned when
// the packet was queued does not count. Delivering a packet minutes/hours
// after it was due is harmful: time-sensitive payloads (ACK/REQ/RESPONSE)
// are useless, and channel messages show up as if the user typed them long
// ago. Must sit above the worst-case budget-refill wait (~10-20s at 10%).
#ifndef MAX_PACKET_QUEUE_AGE_MS
  #define MAX_PACKET_QUEUE_AGE_MS  60000  // 60 seconds
#endif

#ifndef NOISE_FLOOR_CALIB_INTERVAL
  #define NOISE_FLOOR_CALIB_INTERVAL   2000     // 2 seconds
#endif

void Dispatcher::begin() {
  n_sent_flood = n_sent_direct = 0;
  n_recv_flood = n_recv_direct = 0;
  n_expired = 0;
  n_resent_direct = n_resent_flood = 0;
  _err_flags = 0;
  radio_nonrx_start = _ms->getMillis();
  memset(_resend_feedback, 0, sizeof(_resend_feedback));

  duty_cycle_window_ms = getDutyCycleWindowMs();
  float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
  tx_budget_ms = (unsigned long)(duty_cycle_window_ms * duty_cycle);
  last_budget_update = _ms->getMillis();

  _radio->begin();
  prev_isrecv_mode = _radio->isInRecvMode();
}

float Dispatcher::getAirtimeBudgetFactor() const {
  return 1.0;
}

void Dispatcher::updateTxBudget() {
  unsigned long now = _ms->getMillis();
  unsigned long elapsed = now - last_budget_update;

  float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
  unsigned long max_budget = (unsigned long)(getDutyCycleWindowMs() * duty_cycle);
  float refill = elapsed * duty_cycle + tx_budget_carry;   // keep the fraction, truncating it lost up to 1 ms per call

  if (refill >= 1.0f) {
    tx_budget_ms += (unsigned long)refill;
    tx_budget_carry = refill - (unsigned long)refill;
    if (tx_budget_ms > max_budget) {
      tx_budget_ms = max_budget;
    }
    last_budget_update = now;
  }
}

// A running total of the airtime heard, which fades with a time constant of one minute.  Needs no history of packets.
float Dispatcher::getChannelLoad() const {
  return channel_load * expf(-(float)(_ms->getMillis() - last_load_update) / 60000.0f);
}

void Dispatcher::addChannelLoad(uint32_t air_time) {
  channel_load = getChannelLoad() + air_time / 60000.0f;
  last_load_update = _ms->getMillis();
}

#ifdef AUTO_FLOOD_LIMIT
#ifndef CHANNEL_SENSE_INTERVAL
  #define CHANNEL_SENSE_INTERVAL   200    // millis
#endif

// Listens five times a second.  Counting packets is not enough: on a busy channel, many of them destroy each other.
void Dispatcher::senseChannel() {
  unsigned long now = _ms->getMillis();
  uint32_t elapsed = now - last_sensed;
  if (elapsed < CHANNEL_SENSE_INTERVAL) return;
  last_sensed = now;
  uint8_t found = outbound ? CHANNEL_PACKET : _radio->senseChannel();
  // After a long gap, this device was asleep.  What it has found now says little about that time.
  float fresh = 1.0f - expf(-(float)(elapsed > 5*CHANNEL_SENSE_INTERVAL ? CHANNEL_SENSE_INTERVAL : elapsed) / 60000.0f), keep = expf(-(float)elapsed / 60000.0f);
  use_packets = use_packets * keep + (found == CHANNEL_PACKET ? fresh : 0);
  use_signals = use_signals * keep + (found == CHANNEL_SIGNAL ? fresh : 0);
}

// Signals that are not recognised as LoRa count only as much as those that are.  So on a channel with constant interference, floods do
// not stay here for that reason alone.
float Dispatcher::getChannelUse() const {
  float use = use_packets + (use_signals < use_packets ? use_signals : use_packets), heard = getChannelLoad();
  return heard > use ? heard : use;
}
#endif

int Dispatcher::calcRxDelay(float score, uint32_t air_time) const {
  return (int) ((pow(10, 0.85f - score) - 1.0) * air_time);
}

uint32_t Dispatcher::getCADFailRetryDelay() const {
  return 200;
}
uint32_t Dispatcher::getCADFailMaxDuration() const {
  return 4000;   // 4 seconds
}

void Dispatcher::loop() {
  if (millisHasNowPassed(next_floor_calib_time)) {
    _radio->triggerNoiseFloorCalibrate(getInterferenceThreshold());
    _radio->setCADEnabled(getCADEnabled());
    next_floor_calib_time = futureMillis(NOISE_FLOOR_CALIB_INTERVAL);
  }
  _radio->loop();
#ifdef AUTO_FLOOD_LIMIT
  senseChannel();
#endif

  // check for radio 'stuck' in mode other than Rx
  bool is_recv = _radio->isInRecvMode();
  if (is_recv != prev_isrecv_mode) {
    prev_isrecv_mode = is_recv;
    if (!is_recv) {
      radio_nonrx_start = _ms->getMillis();
    }
  }
  if (!is_recv && _ms->getMillis() - radio_nonrx_start > 8000) {   // radio has not been in Rx mode for 8 seconds!
    _err_flags |= ERR_EVENT_STARTRX_TIMEOUT;
  }

  if (outbound) {  // waiting for outbound send to be completed
    if (_radio->isSendComplete()) {
      long t = _ms->getMillis() - outbound_start;
      total_air_time += t;
      //Serial.print("  airtime="); Serial.println(t);

      MESH_DEBUG_PRINTLN("%s Dispatcher::loop(): TX complete (len=%d, airtime=%ld ms)",
                         getLogDateTime(),
                         2 + outbound->getPathByteLen() + outbound->payload_len,
                         t);

      updateTxBudget();

      if (t > tx_budget_ms) {
        tx_budget_ms = 0;
      } else {
        tx_budget_ms -= t;
      }

      if (tx_budget_ms < MIN_TX_BUDGET_RESERVE_MS) {
        float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
        unsigned long needed = MIN_TX_BUDGET_RESERVE_MS - tx_budget_ms;
        next_tx_time = futureMillis((unsigned long)(needed / duty_cycle));
      } else {
        next_tx_time = _ms->getMillis();
      }

      _radio->onSendFinished();
      logTx(outbound, 2 + outbound->getPathByteLen() + outbound->payload_len);
      if (outbound->isRouteFlood()) {
        n_sent_flood++;
        if (outbound->sending_attempts > 0) n_resent_flood++;
      } else {
        n_sent_direct++;
        if (outbound->sending_attempts > 0) {
          n_resent_direct++;  // resend TX (subset of n_sent_direct)
          noteResendTransmitted(outbound);   // per-next-hop echo feedback
        }
      }
      // allow for possible retransmission for reliability
      if (!resendPacket(outbound)) {
        releasePacket(outbound); // return to pool
      }
      outbound = NULL;
    } else if (millisHasNowPassed(outbound_expiry)) {
      MESH_DEBUG_PRINTLN("%s Dispatcher::loop(): WARNING: outbound packed send timed out!", getLogDateTime());

      _radio->onSendFinished();
      logTxFail(outbound, 2 + outbound->getPathByteLen() + outbound->payload_len);

      releasePacket(outbound);  // return to pool
      outbound = NULL;
    } else {
      return;  // can't do any more radio activity until send is complete or timed out
    }

    // going back into receive mode now...
    next_agc_reset_time = futureMillis(getAGCResetInterval());
  }

  if (getAGCResetInterval() > 0 && millisHasNowPassed(next_agc_reset_time)) {
    _radio->resetAGC();
    next_agc_reset_time = futureMillis(getAGCResetInterval());
  }

  // check inbound (delayed) queue
  {
    Packet* pkt = _mgr->getNextInbound(_ms->getMillis());
    if (pkt) {
      processRecvPacket(pkt);
    }
  }
  checkRecv();
  expireAgedOutbound();   // drop stale packets (frees pool slots before head-of-line)
  checkSend();
}

bool Dispatcher::tryParsePacket(Packet* pkt, const uint8_t* raw, int len) {
  int i = 0;

  pkt->header = raw[i++];
  if (pkt->getPayloadVer() > NEWEST_KNOWN_VER && !isRelayingNewerVersions()) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): unsupported packet version", getLogDateTime());
    return false;
  }

  if (pkt->hasTransportCodes()) {
    memcpy(&pkt->transport_codes[0], &raw[i], 2); i += 2;
    memcpy(&pkt->transport_codes[1], &raw[i], 2); i += 2;
  } else {
    pkt->transport_codes[0] = pkt->transport_codes[1] = 0;
  }

  pkt->path_len = raw[i++];
  uint8_t path_mode = pkt->path_len >> 6;  // upper 2 bits (legacy firmware: 00)
  if (path_mode == 3) {   // Reserved for future
    MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): unsupported path mode: 3", getLogDateTime());
    return false;
  }

  uint8_t path_byte_len = (pkt->path_len & 63) * pkt->getPathHashSize();
  if (path_byte_len > MAX_PATH_SIZE || i + path_byte_len > len) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): partial or corrupt packet received, len=%d", getLogDateTime(), len);
    return false;
  }

  memcpy(pkt->path, &raw[i], path_byte_len); i += path_byte_len;

  pkt->payload_len = len - i;  // payload is remainder
  if (pkt->payload_len > sizeof(pkt->payload)) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): packet payload too big, payload_len=%d", getLogDateTime(), (uint32_t)pkt->payload_len);
    return false;
  }

  memcpy(pkt->payload, &raw[i], pkt->payload_len);

  return true;  // success
}

void Dispatcher::checkRecv() {
  Packet* pkt;
  float score;
  uint32_t air_time;
  {
    uint8_t raw[MAX_TRANS_UNIT+1];
    int len = _radio->recvRaw(raw, MAX_TRANS_UNIT);
    if (len > 0) {
      logRxRaw(_radio->getLastSNR(), _radio->getLastRSSI(), raw, len);

      pkt = _mgr->allocNew();
      if (pkt == NULL) {
        MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(): WARNING: received data, no unused packets available!", getLogDateTime());
      } else {
        if (tryParsePacket(pkt, raw, len)) {
          pkt->_snr = _radio->getLastSNR() * 4.0f;
          score = _radio->packetScore(_radio->getLastSNR(), len);
          air_time = _radio->getEstAirtimeFor(len);
          rx_air_time += air_time;
        } else {
          _mgr->free(pkt);  // put back into pool
          pkt = NULL;
        }
      }
    } else {
      pkt = NULL;
    }
  }
  if (pkt) {
    #if MESH_PACKET_LOGGING
    Serial.print(getLogDateTime());
    Serial.printf(": RX, len=%d (type=%d, route=%s, payload_len=%d) SNR=%d RSSI=%d score=%d time=%d", 
            pkt->getRawLength(), pkt->getPayloadType(), pkt->isRouteDirect() ? "D" : "F", pkt->payload_len,
            (int)pkt->getSNR(), (int)_radio->getLastRSSI(), (int)(score*1000), air_time);

    pkt->calculatePacketHash();
    Serial.print(" hash=");
    mesh::Utils::printHex(Serial, pkt->hash, MAX_HASH_SIZE);

    if (pkt->getPayloadType() == PAYLOAD_TYPE_PATH || pkt->getPayloadType() == PAYLOAD_TYPE_REQ
        || pkt->getPayloadType() == PAYLOAD_TYPE_RESPONSE || pkt->getPayloadType() == PAYLOAD_TYPE_TXT_MSG) {
      Serial.printf(" [%02X -> %02X]\n", (uint32_t)pkt->payload[1], (uint32_t)pkt->payload[0]);
    } else {
      Serial.printf("\n");
    }
    #endif
    logRx(pkt, pkt->getRawLength(), score);   // hook for custom logging
    addChannelLoad(air_time);

    if (pkt->isRouteFlood()) {
      n_recv_flood++;
    #ifdef FLOOD_RESEND
      if (pkt->getPathHashCount() > 0) noteFloodPassedOn(pkt);     // now, and not after the delay below
    #endif

      int _delay = calcRxDelay(score, air_time);
      if (_delay < 50) {
        MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(), score delay below threshold (%d)", getLogDateTime(), _delay);
        processRecvPacket(pkt);   // is below the score delay threshold, so process immediately
      } else {
        MESH_DEBUG_PRINTLN("%s Dispatcher::checkRecv(), score delay is: %d millis", getLogDateTime(), _delay);
        if (_delay > MAX_RX_DELAY_MILLIS) {
          _delay = MAX_RX_DELAY_MILLIS;
        }
        _mgr->queueInbound(pkt, futureMillis(_delay)); // add to delayed inbound queue
      }
    } else {
      n_recv_direct++;
      processRecvPacket(pkt);
    }
  }
}

void Dispatcher::processRecvPacket(Packet* pkt) {
  DispatcherAction action = onRecvPacket(pkt);
  if (action == ACTION_RELEASE) {
    _mgr->free(pkt);
  } else if (action == ACTION_MANUAL_HOLD) {
    // sub-class is wanting to manually hold Packet instance, and call releasePacket() at appropriate time
  } else {   // ACTION_RETRANSMIT*
    uint8_t priority = (action >> 24) - 1;
    uint32_t _delay = action & 0xFFFFFF;

    unsigned long due = futureMillis(_delay);
    pkt->queued_at = due;   // the age limit counts from here, see MAX_PACKET_QUEUE_AGE_MS
  #ifdef NEIGHBOUR_MAPS
    pkt->_priority = priority;
  #endif
    _mgr->queueOutbound(pkt, priority, due);
  }
}

void Dispatcher::checkSend() {
  if (_mgr->getOutboundCount(_ms->getMillis()) == 0) {
    clearCadBusy();   // nothing is due, so nothing is waiting for the channel any more
    return;
  }

  updateTxBudget();
  
  uint32_t est_airtime = _radio->getEstAirtimeFor(MAX_TRANS_UNIT);
  if (tx_budget_ms < est_airtime / MIN_TX_BUDGET_AIRTIME_DIV) {
    float duty_cycle = 1.0f / (1.0f + getAirtimeBudgetFactor());
    unsigned long needed = est_airtime / MIN_TX_BUDGET_AIRTIME_DIV - tx_budget_ms;
    next_tx_time = futureMillis((unsigned long)(needed / duty_cycle));
    return;
  }
  
  if (!millisHasNowPassed(next_tx_time)) return;

  // One clock reading for the whole decision: the packet the channel check is chosen for must be
  // the packet that is then taken off the queue. With two readings, a higher-priority packet that
  // became due in between could be sent through the other packet's channel check.
  const uint32_t now = _ms->getMillis();

  // Pick the channel-busy check by packet kind. Resends (direct, already attempted)
  // use a NON-invasive gate via isResendChannelActive() so the radio stays in RX and
  // can still overhear the downstream forward → resend cancellation. First sends keep
  // the CAD-based carrier sense (collision avoidance worth the momentary deafness).
  Packet* pending = _mgr->peekNextOutbound(now);
  if (pending && settleBeforeSend(pending, now)) return;
  // The count of the busy channel belongs to this one packet. If another packet is at the head
  // now (the earlier one was cancelled while waiting at the gate, or this one is due and comes
  // first), it starts its own count: the time the other one waited is not its own.
  if (pending != cad_busy_pkt) {
    clearCadBusy();
  }
  bool resend_lbt = pending && pending->isRouteDirect() && pending->sending_attempts > 0;
  bool channel_busy = resend_lbt ? isResendChannelActive() : _radio->isReceiving();

  if (channel_busy) {
    if (cad_busy_start == 0) {
      cad_busy_start = now;   // record when CAD busy state started
      cad_busy_pkt = pending;
    }

    if (now - cad_busy_start > getCADFailMaxDuration()) {
      if (resend_lbt) {
        // A redundant resend is never forced onto a busy channel. After the resend gate has reported
        // the channel busy for the maximum duration, the packet gets the check of a first send: if
        // that is clear it is sent, otherwise the resend is dropped. The first send went out, and
        // the application layer can still retry the message.
        if (_radio->isReceiving()) {
          Packet* drop = _mgr->getNextOutbound(now);   // same 'now' as the peek above: this is 'pending'
          MESH_DEBUG_PRINTLN("%s Dispatcher::checkSend(): channel still busy, dropping queued resend",
                             getLogDateTime());
          if (drop) releasePacket(drop);
          clearCadBusy();  // reset busy state
          return;
        }
      } else {
        _err_flags |= ERR_EVENT_CAD_TIMEOUT;

        MESH_DEBUG_PRINTLN("%s Dispatcher::checkSend(): CAD busy max duration reached!", getLogDateTime());
        // channel activity has gone on too long... (Radio might be in a bad state)
        // force the pending transmit below...
      }
    } else {
      if (resend_lbt) {
        // Deterministic per-hop busy-recheck bucket for DIRECT resends (Problem 1: when an
        // interferer clears, deferred resenders that share a re-check cadence fire on the same
        // loop tick and collide). getPathHashCount() decreases by exactly 1 each forwarding hop,
        // so the originator and every relay of the SAME direct packet carry distinct counts
        // (N, N-1, N-2, ...). count%3 therefore assigns mutually-in-range chain neighbours to
        // different re-check cadences: any two nodes <=2 hops apart differ by <=2 in count, hence
        // are always distinct mod 3. The only same-bucket pairs are >=3 hops apart and do not
        // radio-interfere. Same {120,240,360} ms range as the random draw -> no latency inflation,
        // and NOT a quiet-dwell-style window-inflating stagger (the cancel window in
        // resendPacket() is untouched). First sends keep the randomized getCADFailRetryDelay().
        uint32_t pos = pending->getPathHashCount() % 3;
        next_tx_time = futureMillis((pos + 1) * 120);
      } else {
        next_tx_time = futureMillis(getCADFailRetryDelay());
      }
      return;
    }
  }
  clearCadBusy();  // reset busy state

  outbound = _mgr->getNextOutbound(now);   // stale packets already dropped by expireAgedOutbound()
  if (outbound) {
    int len = 0;
    uint8_t raw[MAX_TRANS_UNIT];

    raw[len++] = outbound->header;
    if (outbound->hasTransportCodes()) {
      memcpy(&raw[len], &outbound->transport_codes[0], 2); len += 2;
      memcpy(&raw[len], &outbound->transport_codes[1], 2); len += 2;
    }
    raw[len++] = outbound->path_len;
    len += Packet::writePath(&raw[len], outbound->path, outbound->path_len);

    if (len + outbound->payload_len > MAX_TRANS_UNIT) {
      MESH_DEBUG_PRINTLN("%s Dispatcher::checkSend(): FATAL: Invalid packet queued... too long, len=%d", getLogDateTime(), len + outbound->payload_len);
      _mgr->free(outbound);
      outbound = NULL;
    } else {
      memcpy(&raw[len], outbound->payload, outbound->payload_len); len += outbound->payload_len;

      uint32_t max_airtime = _radio->getEstAirtimeFor(len)*3/2;
      outbound_start = _ms->getMillis();
      bool success = _radio->startSendRaw(raw, len);
      if (!success) {
        MESH_DEBUG_PRINTLN("%s Dispatcher::loop(): ERROR: send start failed!", getLogDateTime());

        logTxFail(outbound, outbound->getRawLength());
  
        releasePacket(outbound);  // return to pool
        outbound = NULL;
        return;
      }
      outbound_expiry = futureMillis(max_airtime);

    #if MESH_PACKET_LOGGING
      Serial.print(getLogDateTime());
      Serial.printf(": TX, len=%d (type=%d, route=%s, payload_len=%d, attempt=%d)", len,
                    outbound->getPayloadType(), outbound->isRouteDirect() ? "D" : "F", outbound->payload_len, outbound->sending_attempts);
      if (outbound->getPayloadType() == PAYLOAD_TYPE_PATH || outbound->getPayloadType() == PAYLOAD_TYPE_REQ
        || outbound->getPayloadType() == PAYLOAD_TYPE_RESPONSE || outbound->getPayloadType() == PAYLOAD_TYPE_TXT_MSG) {
        Serial.printf(" [%02X -> %02X]\n", (uint32_t)outbound->payload[1], (uint32_t)outbound->payload[0]);
      } else {
        Serial.printf("\n");
      }
    #endif
    }
  }
}

// Handles packets at the head of the queue that are not to be sent as they are.  Returns true if 'pending' was one of them.
bool Dispatcher::settleBeforeSend(Packet* pending, uint32_t now) {
  if (pending->_wants_detour) {
    _mgr->getNextOutbound(now);     // same 'now' as the peek: this is 'pending'
    if (pending->_detours < getMaxDetours() && pending->getPathHashCount() > 1 && findDetour(pending)) {      // a new next hop, so everything begins again
      if (pending->getPayloadVer() == PAYLOAD_VER_2) pending->payload[0] |= mcv2::ROUTE_CHANGED;
      pending->_wants_detour = false;
      pending->_detours++;
      pending->sending_attempts = 0;
      _mgr->queueOutbound(pending, 0, now);
    } else {
      onHopFailed(pending);
      releasePacket(pending);
    }
    return true;
  }
#ifdef NEIGHBOUR_MAPS
  // Somebody else has relayed it meanwhile, but not everybody around us has heard that.  Others may reach them too, so wait once more.
  if (pending->_new_copy && !pending->_waited_again && pending->isRouteFlood()) {
    pending->_waited_again = true;
    uint32_t wait = getSecondWait(pending);
    if (wait == 0) return false;
    _mgr->getNextOutbound(now);
    pending->queued_at += wait;     // a planned wait: not part of the age, see MAX_PACKET_QUEUE_AGE_MS
    _mgr->queueOutbound(pending, pending->_priority, now + wait);
    return true;
  }
#endif
  return false;
}

Packet* Dispatcher::obtainNewPacket() {
  auto pkt = _mgr->allocNew();  // TODO: zero out all fields
  if (pkt == NULL) {
    _err_flags |= ERR_EVENT_FULL;
  } else {
    pkt->payload_len = pkt->path_len = 0;
    pkt->_snr = 0;
  }
  return pkt;
}

void Dispatcher::releasePacket(Packet* packet) {
  if (packet == cad_busy_pkt) {
    clearCadBusy();   // a cancelled resend no longer waits for the channel
  }
  _mgr->free(packet);
}

// Drop outbound packets that have sat in the TX queue beyond the max age.
// Frees pool slots before head-of-line (reducing pool exhaustion and dedup
// table rollover) and prevents stale packets from being transmitted.
void Dispatcher::expireAgedOutbound() {
  unsigned long now = _ms->getMillis();
  int n = _mgr->getOutboundTotal();
  for (int i = n - 1; i >= 0; i--) {   // iterate backwards so removal keeps indices valid
    Packet* pkt = _mgr->getOutboundByIdx(i);
    if (pkt == NULL) continue;
    if ((long)(now - pkt->queued_at) > (long)MAX_PACKET_QUEUE_AGE_MS) {
      MESH_DEBUG_PRINTLN("%s Dispatcher::expireAgedOutbound(): packet expired in TX queue (%lu ms late), dropping",
                         getLogDateTime(), (unsigned long)(now - pkt->queued_at));
      _mgr->removeOutboundByIdx(i);   // remove from queue (returns the packet)
      onPacketExpired(pkt);           // let sub-class clear dedup so a later copy gets another chance
      n_expired++;
      _err_flags |= ERR_EVENT_PKT_EXPIRED;
      releasePacket(pkt);
    }
  }
}

void Dispatcher::sendPacket(Packet* packet, uint8_t priority, uint32_t delay_millis) {
  if (!Packet::isValidPathLen(packet->path_len) || packet->payload_len > MAX_PACKET_PAYLOAD) {
    MESH_DEBUG_PRINTLN("%s Dispatcher::sendPacket(): ERROR: invalid packet... path_len=%d, payload_len=%d", getLogDateTime(), (uint32_t) packet->path_len, (uint32_t) packet->payload_len);
    _mgr->free(packet);
  } else {
    unsigned long due = futureMillis(delay_millis);
    packet->queued_at = due;   // the age limit counts from here, see MAX_PACKET_QUEUE_AGE_MS
    _mgr->queueOutbound(packet, priority, due);
  }
}

// Utility function -- handles the case where millis() wraps around back to zero
//   2's complement arithmetic will handle any unsigned subtraction up to HALF the word size (32-bits in this case)
bool Dispatcher::millisHasNowPassed(unsigned long timestamp) const {
  return (long)(_ms->getMillis() - timestamp) > 0;
}

unsigned long Dispatcher::futureMillis(int millis_from_now) const {
  unsigned long wake_time = _ms->getMillis() + millis_from_now;
#ifdef MESHCORE_SIMULATOR // Register wake time with simulator for accurate scheduling
  if (auto *ctx = SIM_CTX()) {
    ctx->wake_registry.registerWakeTime(wake_time);
  }
#endif
  return wake_time;
}

bool Dispatcher::resendPacket(mesh::Packet *packet) {
  if (packet->no_retry) return false;   // e.g. last-hop TRACE: no retransmission from this hop

  // Pool-shedding: under low free-pool pressure, do NOT queue a resend. A resend consumes a
  // pool slot shared with RX (allocNew in checkRecv); under sustained load it would exhaust
  // the pool and deafen this node. The PRIMARY direct forward already transmitted, so shedding
  // here only drops the REDUNDANT retry.
  if (_mgr->getFreeCount() <= POOL_SHED_FREE_THRESHOLD) {
    return false;
  }

#ifdef FLOOD_RESEND
  if (packet->isRouteFlood()) {
    uint32_t wait = packet->_passed_on ? 0 : getFloodResendDelay(packet);
    if (wait == 0) return false;
    packet->sending_attempts++;
    packet->queued_at += wait;      // a planned wait: not part of the age, see MAX_PACKET_QUEUE_AGE_MS
    _mgr->queueOutbound(packet, isUrgentFlood(packet) ? 1 : 3, futureMillis((int)wait));     // see noteFloodPassedOn()
    return true;
  }
#endif

  // prepare error correction via potential retransmit:
  // re-send only direct routed packets that carry at least one relay hash, so that a
  // downstream relay's forward can be overheard to cancel this re-send.
  // The final relay hop (path empty after removeSelfFromPath, flagged via
  // final_hop_ack_resend) is the exception: there is no downstream forward to overhear, but
  // the destination ACKs receipt. Allow exactly one resend there (sending_attempts == 0),
  // cancellable by the returning ACK (see Mesh::cancelPendingFinalHopResend).
  // The limit is the configured one, or just one resend for a next hop that has not echoed for a
  // while (see RESEND_FEEDBACK_*).
  if (packet->isRouteDirect() && packet->sending_attempts < resendAttemptsAllowed(packet) &&
      (packet->getPathHashCount() > 0 ||
       (packet->final_hop_ack_resend && packet->sending_attempts == 0))) {
    packet->sending_attempts++;

    MESH_DEBUG_PRINTLN("Dispatcher::resendPacket %s attempt=%d", packet->getHashHex(),
                       packet->sending_attempts);

    // Resend window: W = C0 + K*airtime + margin + (attempt-1)*jitter. C0 (RESEND_DEFERRAL_FIXED_MS)
    // is a static, SF-independent constant calibrated to the measured fixed forward-latency
    // component; the K*airtime term carries the SF-dependence (airtime comes from getEstAirtimeFor(),
    // i.e. from the configured SF/BW/CR), so the window tracks the spreading factor automatically —
    // no per-regime constant. The K*airtime term already covers the downstream relay's forward TX
    // and its getDirectRetransmitDelay() spread, so the originator's OWN direct-retransmit delay is
    // NOT added on top here — it would only inflate the wait without covering any forward-latency
    // component. getDirectRetransmitDelay() stays in force for actual relaying (see Mesh.cpp).
    uint32_t packet_airtime_ms = _radio->getEstAirtimeFor(packet->getPathByteLen() + packet->payload_len + 2);
    uint32_t cancel_window = resendWindowFor((uint16_t)packet_airtime_ms, packet->sending_attempts);
    packet->queued_at += cancel_window;   // a planned wait: not part of the age, see MAX_PACKET_QUEUE_AGE_MS
    _mgr->queueOutbound(packet, 1, futureMillis((int)cancel_window));
    return true;
  }

  // The last resend has gone out.  Wait once more for the next hop, and then look for a way around it.
  // For version 2, also if there can be none: then the sender will be told.
  bool is_native = packet->getPayloadVer() == PAYLOAD_VER_2;
  if (packet->isRouteDirect() && (packet->getPathHashCount() > 1 || is_native) && packet->sending_attempts > 0
      && (packet->_detours < getMaxDetours() || is_native) && (packet->getPayloadType() != PAYLOAD_TYPE_TRACE || is_native)) {
    uint32_t airtime = _radio->getEstAirtimeFor(packet->getPathByteLen() + packet->payload_len + 2);
    uint32_t wait = resendWindowFor((uint16_t)airtime, packet->sending_attempts);
    packet->_wants_detour = true;
    packet->queued_at += wait;      // a planned wait: not part of the age, see MAX_PACKET_QUEUE_AGE_MS
    _mgr->queueOutbound(packet, 1, futureMillis((int)wait));
    return true;
  }

  return false;
}

#ifdef FLOOD_RESEND
// A repeater has sent this flood.  If it is also one of ours, it has got through, and need not be sent once more.
void Dispatcher::noteFloodPassedOn(const Packet* copy) {
  for (int i = 0; i < _mgr->getOutboundTotal(); i++) {
    Packet* q = _mgr->getOutboundByIdx(i);
    if (!copy->isSameFlood(q)) continue;
    q->_passed_on = true;
    if (q->sending_attempts > 0) releasePacket(_mgr->removeOutboundByIdx(i));
    return;
  }
}
#endif

// The next hop of a direct-routed packet, as a prefix of its public key. Returns false if there is
// none (zero-hop, final hop). path[] holds the remaining relay hashes, except for TRACE: there it
// holds the collected SNRs (one per hop passed) and the route is in the payload.
bool Dispatcher::nextHopKey(const Packet* packet, const uint8_t*& key, uint8_t& key_len) {
  key = NULL;
  key_len = 0;
  if (!packet->isRouteDirect()) return false;

  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE && packet->getPayloadVer() == PAYLOAD_VER_1) {
    if (packet->payload_len < 9) return false;
    const uint8_t sz = (packet->payload[8] & 0x03);    // bytes per route entry: 1 << sz
    const uint32_t ofs = 9 + ((uint32_t)(packet->path_len & 0x3F) << sz);   // entry of the hop after us
    if (ofs + (1u << sz) > packet->payload_len) return false;      // last leg of the route
    key = &packet->payload[ofs];
    key_len = (uint8_t)(1u << sz);
    return key_len <= sizeof(ResendFeedback::key);
  }

  const uint8_t size = packet->getPathHashSize();
  if (packet->getPathHashCount() == 0 || size > sizeof(ResendFeedback::key)) return false;
  key = packet->path;
  key_len = size;
  return true;
}

Dispatcher::ResendFeedback* Dispatcher::findResendFeedback(const uint8_t* key, uint8_t key_len) {
  for (int i = 0; i < RESEND_FEEDBACK_ENTRIES; i++) {
    ResendFeedback& e = _resend_feedback[i];
    if (e.key_len == key_len && memcmp(e.key, key, key_len) == 0) return &e;
  }
  return NULL;
}

void Dispatcher::noteResendTransmitted(const Packet* packet) {
  // One event per packet: the SECOND resend. A first resend that nobody cancelled only means that
  // the first send was lost, which happens on any lossy link. The second one goes out only when the
  // first resend brought no overheard forward either.
  if (packet->sending_attempts != 2) return;

  const uint8_t* key;
  uint8_t key_len;
  if (!nextHopKey(packet, key, key_len)) return;

  ResendFeedback* e = findResendFeedback(key, key_len);
  if (!e) {
    // New entry. If the table is full, reuse the one closest to healthy (fewest misses): a hop
    // that comes back later simply starts over with the full number of resends.
    e = &_resend_feedback[0];
    for (int i = 0; i < RESEND_FEEDBACK_ENTRIES; i++) {
      ResendFeedback& cand = _resend_feedback[i];
      if (cand.key_len == 0) { e = &cand; break; }   // unused entry
      if (cand.misses < e->misses) e = &cand;
    }
    memset(e->key, 0, sizeof(e->key));
    memcpy(e->key, key, key_len);
    e->key_len = key_len;
    e->misses = 0;
  }
  if (e->misses < RESEND_FEEDBACK_MAX_MISSES) {
    e->misses++;
    if (e->misses == RESEND_FEEDBACK_MAX_MISSES) {
      MESH_DEBUG_PRINTLN("Dispatcher: no forward of the next hop overheard for %d packets in a row, "
                         "sending one resend only", (int)e->misses);
    }
  }
}

void Dispatcher::noteResendEcho(const Packet* queued) {
  // A downstream forward of a packet addressed to this next hop was overheard: the hop echoes.
  const uint8_t* key;
  uint8_t key_len;
  if (!nextHopKey(queued, key, key_len)) return;
  ResendFeedback* e = findResendFeedback(key, key_len);
  if (e) e->misses = 0;
}

uint8_t Dispatcher::resendAttemptsAllowed(const Packet* packet) const {
  const uint8_t max_attempts = getMaxResendAttempts();
  const uint8_t* key;
  uint8_t key_len;
  if (max_attempts <= 1 || !nextHopKey(packet, key, key_len)) return max_attempts;

  for (int i = 0; i < RESEND_FEEDBACK_ENTRIES; i++) {
    const ResendFeedback& e = _resend_feedback[i];
    if (e.misses >= RESEND_FEEDBACK_MAX_MISSES && e.key_len == key_len &&
        memcmp(e.key, key, key_len) == 0) {
      return 1;   // this hop has not echoed for a while: keep a single extra copy
    }
  }
  return max_attempts;
}

}