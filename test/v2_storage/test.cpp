// Version 2 counters in flash, with the companion's own DataStore, when power fails at any moment or the flash is full.
#include "../../examples/companion_radio/DataStore.h"
#include <vector>

namespace mesh {
Identity::Identity() { memset(pub_key, 0, PUB_KEY_SIZE); }
}
bool IdentityStore::load(const char*, mesh::LocalIdentity&) { return false; }
bool IdentityStore::save(const char*, const mesh::LocalIdentity&) { return false; }

struct Host : DataStoreHost {
  std::vector<V2SavedState> states;
  bool onContactLoaded(const ContactInfo&) override { return true; }
  bool getContactForSave(uint32_t, ContactInfo&) override { return false; }
  bool onChannelLoaded(uint8_t, const ChannelDetails&) override { return true; }
  bool getChannelForSave(uint8_t, ChannelDetails&) override { return false; }
  void onV2StateLoaded(const V2SavedState& s) override { states.push_back(s); }
  bool getV2StateForSave(uint32_t& idx, V2SavedState& s) override {
    if (idx >= states.size()) return false;
    s = states[idx++];
    return true;
  }
  static Host with(int contacts, uint32_t limit) {
    Host h;
    for (int i = 0; i < contacts; i++) {
      V2SavedState s = {};
      s.pub_key[0] = i;
      s.send_limit = limit + i;
      h.states.push_back(s);
    }
    return h;
  }
};

struct Clock : mesh::RTCClock {
  uint32_t getCurrentTime() override { return 0; }
  void setCurrentTime(uint32_t) override {}
} rtc;

static int failures = 0;
static void check(bool ok, const char* what) {
  printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
  if (!ok) failures++;
}

// Returns the generation (100 or 200) that all 'contacts' states belong to, or -1 for a mixture
static int loaded(DataStore& store, int contacts) {
  Host h;
  store.loadV2States(&h);
  if ((int)h.states.size() != contacts) return -1;
  uint32_t limit = h.states[0].send_limit;
  for (int i = 0; i < contacts; i++) if (h.states[i].pub_key[0] != i || h.states[i].send_limit != limit + i) return -1;
  return limit;
}

int main() {
  const int N = 13;      // so that some of it is only written on closing
  Host first = Host::with(N, 100), second = Host::with(N, 200);

  bool good = true, ever_new = false;
  int cuts = 0;
  for (bool done = false; !done; cuts++) {
    fs::FS disk;
    DataStore store(disk, rtc);
    store.saveV2States(&first);
    disk.disk.steps_left = cuts;                  // power fails after this many changes to flash
    done = store.saveV2States(&second);
    disk.disk.steps_left = 1 << 30;               // and comes back
    int found = loaded(store, N);
    // Saying "saved" means that counters up to the new limit may be used, so then the new limits have to be there
    good = good && (found == 200 || (found == 100 && !done));
    ever_new = ever_new || (found == 200 && !done);
    good = good && store.saveV2States(&second) && loaded(store, N) == 200;    // leftovers do not get in the way
  }
  check(good && cuts > 5, "power lost at any step: the old or the new states, never a mixture, never none");
  check(ever_new, "the last steps were among those tested");

  fs::FS disk;
  DataStore store(disk, rtc);
  store.saveV2States(&first);
  bool reported = true;
  size_t used = disk.disk.used();
  for (size_t room = 0; room < N * sizeof(V2SavedState); room += 7) {
    disk.disk.capacity = used + room;
    reported = reported && !store.saveV2States(&second) && loaded(store, N) == 100;
  }
  check(reported, "flash full, at any point: reported, old states kept");
  check(disk.disk.files.size() == 1, "and nothing left behind");

  // Renewed keys: one block that must be the old or the new one
  good = true;
  cuts = 0;
  for (bool done = false; !done; cuts++) {
    fs::FS disk;
    DataStore store(disk, rtc);
    uint8_t before[500], after[500], found[500];
    memset(before, 1, sizeof(before));
    memset(after, 2, sizeof(after));
    store.saveV2Blob("/v2keys", 1, before, sizeof(before));
    disk.disk.steps_left = cuts;
    done = store.saveV2Blob("/v2keys", 1, after, sizeof(after));
    disk.disk.steps_left = 1 << 30;
    bool any = store.loadV2Blob("/v2keys", 1, found, sizeof(found));
    good = good && any && (!memcmp(found, after, sizeof(found)) || (!memcmp(found, before, sizeof(found)) && !done));
    good = good && !store.loadV2Blob("/v2keys", 2, found, sizeof(found)) && !store.loadV2Blob("/v2keys", 1, found, 499);
  }
  check(good && cuts >= 5, "keys, power lost at any step: the old or the new ones, and never those of another layout");

  fs::FS empty;
  DataStore fresh(empty, rtc);
  Host none;
  fresh.loadV2States(&none);
  check(none.states.empty(), "first start: nothing to load");

  printf("%s\n", failures ? "FAILED" : "all passed");
  return failures > 0;
}
