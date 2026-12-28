// Which repeaters can pass on version 2 packets?  Older ones drop them.
// Specification: https://github.com/jasonkresch/meshcore-v2-proposal/blob/main/docs/stage-2.md#when-to-use-native-packets
//
// Two things show it: an advert, in which every repeater states what it can do, and a flood in version 2 that has come through it.
// This can still be wrong, for example after somebody has gone back to an older release.  So it is used only where another attempt
// follows, which is carried inside version 1.
#pragma once
#include "V2Native.h"
#include <helpers/AdvertDataHelpers.h>

namespace mcv2 {

// A repeater has to understand version 2.  One that merely passes on versions it does not know leaves its link out of the route cost
// and the hop list, which makes routes through it look too good.
inline bool readyForNative(uint16_t caps) { return (caps & ADV_CAP_VERSION_MASK) >= 2 && (caps & ADV_CAP_V2_NATIVE_OK); }

// How often the first flood of a message to a contact is sent as version 2: one in 2^level.  It brings back better routes, but gets only
// as far as there are new repeaters.  So the receipts decide: each native flood that is confirmed halves the interval, and each one that
// is not doubles it.
class FloodChoice {
  uint8_t level_ = 0;      // plus one.  0 = nothing known yet
  uint8_t count_ = 0;

public:
  static const int MAX_LEVEL = 5, CAUTIOUS = 3;

  bool isKnown() const { return level_; }
  int level() const { return level_ - 1; }
  void load(uint8_t saved) { level_ = saved <= MAX_LEVEL + 1 ? saved : 0; }
  uint8_t save() const { return level_; }

  // 'most_are_new': of the repeaters that we hear.  With few new ones, seven carried floods go first.
  bool next(bool most_are_new) {
    if (!level_) {
      level_ = 1 + (most_are_new ? 0 : CAUTIOUS);
      count_ = most_are_new ? 0 : 1;
    }
    return count_++ % (1 << level()) == 0;
  }
  void judge(int step) {
    int l = level() + step;
    level_ = 1 + (l < 0 ? 0 : l > MAX_LEVEL ? MAX_LEVEL : l);
  }
};

// Kept in flash as it is, once a day.
class RepeaterTable {
public:
  static const int MAX_REPEATERS = 128, WEEK = 7;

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
  void onAdvert(const uint8_t* pub_key, uint16_t caps) {
    Repeater* r = find(pub_key, ID_SIZE);
    if (!r) return;
    bool ready = readyForNative(caps);
    if ((r->flags & KNOWN) && r->mark != pub_key[ID_SIZE]) {
      if (ready != ((r->flags & READY) != 0)) r->flags |= AMBIGUOUS;        // two repeaters with the same ID that do not agree
    } else {
      r->flags = KNOWN | (ready ? READY : 0) | (r->flags & AMBIGUOUS);
      r->mark = pub_key[ID_SIZE];
    }
  }

  // A flood in version 2 came by this route, so all of them can.  'path' as in ContactInfo
  void onNativeRoute(const uint8_t* path, uint8_t path_len, uint16_t day) {
    if ((path_len >> 6) + 1 != ID_SIZE) return;
    for (int i = 0; i < (path_len & 63); i++) {
      Repeater* r = find(&path[i * ID_SIZE], ID_SIZE);
      if (!r) continue;
      r->seen = day;
      if (!(r->flags & KNOWN)) r->flags |= READY;
    }
  }

  // Returns true once a day.  Then save this object.
  bool poll(uint16_t day) {
    if (day_ == day) return false;
    bool is_later = day_ && day > day_;       // not at first use, or when the clock was set back
    day_ = day;
    return is_later;
  }

  // Repeaters whose ID appeared in the paths of received packets in the past 7 days, and how many of those are ready
  int count(int& ready) const {
    int n = ready = 0;
    for (const Repeater& e : repeaters_) {
      if (!e.id_len || !e.seen || day_ >= e.seen + WEEK || (e.flags & AMBIGUOUS)) continue;
      n++;
      ready += (e.flags & READY) != 0;
    }
    return n;
  }

  void reset() { memset((void *)this, 0, sizeof(*this)); }

  bool isReady(const uint8_t* pub_key) const { return isRouteReady(pub_key, PATH_SIZE_BITS | 1); }

  // Can every repeater on this route pass on version 2?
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
  uint16_t day_ = 0;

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
};

}  // namespace mcv2
