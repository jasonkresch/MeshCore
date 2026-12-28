// When may a node send version 2 packets as such, instead of inside version 1?
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/stage-2.md#when-an-area-switches-over
//
// Repeaters that do not know version 2 drop such packets.  So each node finds out from what it hears which repeaters are ready, and
// before it floods this way, whether version 2 adverts really arrive.
#pragma once
#include "V2Native.h"
#include <helpers/AdvertDataHelpers.h>

namespace mcv2 {

// Does a repeater count towards version 2 in its area?  It has to understand version 2.  One that merely passes on versions it does
// not know leaves its link out of the route cost and the hop list, which makes routes through it look too good.
inline bool readyForNative(uint16_t caps) { return (caps & ADV_CAP_VERSION_MASK) >= 2 && (caps & ADV_CAP_V2_NATIVE_OK); }

enum class Area : uint8_t { DORMANT, TRIAL, ON };

struct Report {
  int repeaters_seen;        // distinct repeaters whose ID appeared in the paths of received packets, past 7 days
  int repeaters_ready;       // of those, how many are readyForNative()
  int plain_adverts;         // adverts sent as version 1 that arrived, past 28 days
  int native_adverts;        // the same for adverts sent as version 2
};

// During a trial, one repeater advert in four is sent as version 2, so one third as many of those should arrive.
const int NATIVE_ADVERT_EVERY = 4;

// Repeaters send an advert only every 47 hours, so evidence comes in slowly, and chance alone moves the counts a lot.  That is why
// arrivals are judged over 28 days, with a wide gap between turning on and off, and why one bad day changes nothing.
class AreaSwitch {
  Area state_ = Area::DORMANT;
  uint8_t days_ = 0;            // days in a row that spoke for the next change of state
  void enter(Area a) { state_ = a; days_ = 0; }

public:
  static const int DAYS = 7;                                  // for every change of state except to DORMANT
  static const int MIN_REPEATERS = 3, MIN_NATIVE_ADVERTS = 30;
  static const int START_TRIAL = 95, STOP_TRIAL = 90;         // percent of repeaters ready
  static const int TURN_ON = 90, TURN_OFF = 75;               // native arrivals as a percentage of what plain adverts achieve

  Area state() const { return state_; }
  int days() const { return days_; }
  void force(Area a) { enter(a); }      // for tests

  // Call once a day.
  void update(const Report& r) {
    int ready = r.repeaters_seen >= MIN_REPEATERS ? 100L * r.repeaters_ready / r.repeaters_seen : 0;
    if (ready < STOP_TRIAL) { enter(Area::DORMANT); return; }

    // Without plain adverts there is nothing to compare with, so such a day speaks for neither side.
    bool comparable = r.plain_adverts > 0;
    long arriving = comparable ? 100L * r.native_adverts * (NATIVE_ADVERT_EVERY - 1) / r.plain_adverts : 0;
    switch (state_) {
      case Area::DORMANT:
        days_ = ready >= START_TRIAL ? days_ + 1 : 0;
        if (days_ >= DAYS) enter(Area::TRIAL);
        break;
      case Area::TRIAL:
        days_ = comparable && r.native_adverts >= MIN_NATIVE_ADVERTS && arriving >= TURN_ON ? days_ + 1 : 0;
        if (days_ >= DAYS) enter(Area::ON);
        break;
      case Area::ON:
        days_ = comparable && arriving < TURN_OFF ? days_ + 1 : 0;
        if (days_ >= DAYS) enter(Area::TRIAL);
        break;
    }
  }
};

// The repeaters around, as far as their packets reach us.  Kept in flash as it is, once a day.
class AreaWatch {
public:
  static const int MAX_REPEATERS = 128, WEEK = 7, MONTH = 28;

  // Every flood received, also repeats.  'day' is the number of days since 1970.  A repeater gives its own key, to leave itself out.
  void onFlood(const uint8_t* path, int size, int count, uint16_t day, const uint8_t* self) {
    if (size > 3) return;
    for (int i = 0; i < count; i++) {
      if (memcmp(&path[i*size], self, size) == 0) continue;
      Repeater* r = find(&path[i*size], size < ID_SIZE ? size : ID_SIZE);
      if (r) r->seen = day;
    }
  }

  // Every genuine advert of a repeater, once.
  void onAdvert(const uint8_t* pub_key, uint16_t caps, bool is_native, bool relayed, uint16_t day) {
    Repeater* r = find(pub_key, ID_SIZE);
    if (r) {
      bool ready = readyForNative(caps);
      if ((r->flags & KNOWN) && r->mark != pub_key[ID_SIZE]) {
        if (ready != ((r->flags & READY) != 0)) r->flags |= AMBIGUOUS;        // two repeaters with the same ID that do not agree
      } else {
        r->flags = KNOWN | (ready ? READY : 0) | (r->flags & AMBIGUOUS);
        r->mark = pub_key[ID_SIZE];
      }
    }
    if (!relayed) return;         // from next door, it says nothing about the area
    newDay(day);
    uint8_t& n = is_native ? native_[day % MONTH] : plain_[day % MONTH];
    if (n < 255) n++;
  }

  // Returns true once a day.  Then save this object.
  bool poll(uint16_t day) {
    if (day_ == 0 || day < day_) { newDay(day); return false; }      // first use, or the clock was set back
    if (day == day_) return false;
    Report r = report();
    newDay(day);
    area_.update(r);
    return true;
  }

  Report report() const {
    Report r = {};
    for (const Repeater& e : repeaters_) {
      if (!isSeen(e) || (e.flags & AMBIGUOUS)) continue;
      r.repeaters_seen++;
      r.repeaters_ready += (e.flags & READY) != 0;
    }
    for (int i = 0; i < MONTH; i++) { r.plain_adverts += plain_[i]; r.native_adverts += native_[i]; }
    return r;
  }

  Area state() const { return area_.state(); }

  // For group messages, which have no receipts: is the area on, and not one of its repeaters unable to pass on version 2?  A single one
  // could cut off somebody who hears no other.
  bool isSafeForGroups() const {
    for (const Repeater& e : repeaters_) if (isSeen(e) && (!(e.flags & READY) || (e.flags & AMBIGUOUS))) return false;
    return state() == Area::ON;
  }
  int days() const { return area_.days(); }
  void force(Area a) { area_.force(a); }
  void reset() { memset((void *)this, 0, sizeof(*this)); }

  // Can every repeater on this route pass on version 2?  'path' as in ContactInfo
  bool isRouteReady(const uint8_t* path, uint8_t path_len) const {
    int size = (path_len >> 6) + 1, count = path_len & 63;
    if (count == 0) return true;
    if (size < ID_SIZE || count > MAX_HOPS) return false;
    for (int i = 0; i < count; i++) {
      const Repeater* r = NULL;
      for (const Repeater& e : repeaters_) if (e.id_len == ID_SIZE && memcmp(e.id, &path[i*size], ID_SIZE) == 0) r = &e;
      if (!r || !(r->flags & READY) || (r->flags & AMBIGUOUS)) return false;
    }
    return true;
  }

private:
  enum : uint8_t { KNOWN = 1, READY = 2, AMBIGUOUS = 4 };       // KNOWN: we have its advert
  struct Repeater {
    uint8_t id[ID_SIZE], id_len;      // 0 = unused.  1 if only known from short paths
    uint8_t mark;                     // third byte of the public key
    uint8_t flags;
    uint8_t reserved;
    uint16_t seen;                    // day when it was last in a path
  } repeaters_[MAX_REPEATERS] = {};
  uint8_t plain_[MONTH] = {}, native_[MONTH] = {};
  uint16_t day_ = 0;
  AreaSwitch area_;

  bool isSeen(const Repeater& e) const { return e.id_len && e.seen && day_ < e.seen + WEEK; }

  Repeater* find(const uint8_t* id, int len) {
    Repeater *found = NULL, *oldest = &repeaters_[0];
    for (Repeater& e : repeaters_) {
      int common = e.id_len < len ? e.id_len : len;
      if (common && memcmp(e.id, id, common) == 0) {
        if (e.id_len == len) { found = &e; break; }
        if (found && len < ID_SIZE) return NULL;         // a short ID that fits several
        found = &e;
      }
      if (e.id_len == 0 ? oldest->id_len != 0 : oldest->id_len != 0 && e.seen < oldest->seen) oldest = &e;
    }
    if (!found) {
      found = oldest;
      *found = Repeater();
    }
    if (len > found->id_len) { memcpy(found->id, id, len); found->id_len = len; }
    return found;
  }

  void newDay(uint16_t day) {
    if (day_ == 0 || day < day_) day_ = day;
    if (day - day_ >= MONTH) {
      memset(plain_, 0, sizeof(plain_));
      memset(native_, 0, sizeof(native_));
    } else {
      for (uint16_t d = day_ + 1; d <= day; d++) plain_[d % MONTH] = native_[d % MONTH] = 0;
    }
    day_ = day;
  }
};

}  // namespace mcv2
