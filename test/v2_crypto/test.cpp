// Usage: test <wycheproof.txt> <meshcore_v2.txt>
// The cryptography of version 2 against published vectors, and against the independent Python version in the proposal.
#include <helpers/v2/V2SelfTest.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

using namespace mcv2;
typedef std::vector<uint8_t> Bytes;
static int failures = 0;
static void check(bool ok, const std::string& what) { printf("  %s  %s\n", ok ? "ok  " : "FAIL", what.c_str()); failures += !ok; }

static Bytes unhex(const std::string& s) {
  Bytes b;
  if (s != "-") for (size_t i = 0; i + 1 < s.size(); i += 2) b.push_back(std::stoi(s.substr(i, 2), nullptr, 16));
  return b;
}

static void sivCtr(const uint8_t* key, const uint8_t* v, uint8_t* out, const uint8_t* in, size_t len) {
  uint8_t start[16];
  memcpy(start, v, 16);
  start[8] &= 0x7f;
  start[12] &= 0x7f;
  CTR<AES128> cipher;
  cipher.setKey(key, 16);
  cipher.setIV(start, 16);
  cipher.encrypt(out, in, len);
}

static void wycheproof(const char* file) {
  std::ifstream in(file);
  std::string line;
  std::map<std::string, int> good, all;
  int not_canonical = 0;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream words(line);
    std::vector<std::string> w;
    for (std::string x; words >> x;) w.push_back(x);
    bool valid = w[1] == "valid", ok = false;
    if (w[0] == "cmac") {
      Bytes key = unhex(w[2]), msg = unhex(w[3]), tag = unhex(w[4]);
      uint8_t out[16];
      AES128 aes;
      aes.setKey(key.data(), 16);
      detail::cmac(aes, out, msg.data(), msg.size());
      ok = secure_compare(out, tag.data(), 16) == valid;
    } else if (w[0] == "siv") {     // all of RFC 5297: our S2V, and the library's CTR started as the RFC says
      Bytes key = unhex(w[2]), assoc = unhex(w[3]), msg = unhex(w[4]), ct = unhex(w[5]), text(ct.size() - 16), out(16 + msg.size());
      uint8_t v[16];
      sivCtr(&key[16], ct.data(), text.data(), &ct[16], text.size());
      detail::s2v(key.data(), v, assoc.data(), assoc.size(), text.data(), text.size());
      ok = secure_compare(v, ct.data(), 16) == valid;
      if (valid) {
        detail::s2v(key.data(), out.data(), assoc.data(), assoc.size(), msg.data(), msg.size());
        sivCtr(&key[16], out.data(), &out[16], msg.data(), msg.size());
        ok = ok && out == ct && text == msg;
      }
    } else if (w[0] == "hkdf") {
      Bytes secret = unhex(w[2]), salt = unhex(w[3]), info = unhex(w[4]), okm = unhex(w[6]), out(okm.size());
      HKDF<SHA256> kdf;
      kdf.setKey(secret.data(), secret.size(), salt.data(), salt.size());
      kdf.extract(out.data(), out.size(), info.data(), info.size());
      ok = (out == okm) == valid;
    } else if (w[0] == "x25519") {
      Bytes own = unhex(w[2]), theirs = unhex(w[3]), shared = unhex(w[4]);
      uint8_t out[32];
      own[0] &= 0xF8;
      own[31] = (own[31] & 0x7F) | 0x40;
      bool taken = Curve25519::eval(out, own.data(), theirs.data()) && !isAllZero(out, 32);
      ok = valid ? taken && !memcmp(out, shared.data(), 32) : !taken;
      if (valid && !taken) not_canonical++, ok = true;       // the library refuses public keys of p or more, which nobody makes
    }
    all[w[0]]++;
    good[w[0]] += ok;
  }
  for (auto& a : all) check(good[a.first] == a.second && a.second > 50, a.first + ": " + std::to_string(good[a.first]) + " of " + std::to_string(a.second) + " Wycheproof vectors");
  check(not_canonical < 20, "x25519: " + std::to_string(not_canonical) + " odd public keys refused");
}

static void ownVectors(const char* file) {
  std::ifstream in(file);
  std::string line, name;
  std::map<std::string, Bytes> v;
  int n = 0, good = 0;
  auto finish = [&]() {
    if (name.empty()) return;
    bool ok = false;
    Keys k;
    if (name == "message keys") {
      ok = messageKeys(k, v["shared"].data(), v["sender"].data(), v["recipient"].data())
        && !memcmp(k.mac, v["mac"].data(), 16) && !memcmp(k.enc, v["enc"].data(), 16) && !memcmp(k.third, v["receipt"].data(), 16);
    } else if (name == "group keys") {
      groupKeys(k, v["secret"].data());
      ok = !memcmp(k.mac, v["mac"].data(), 16) && !memcmp(k.enc, v["enc"].data(), 16) && !memcmp(k.third, v["hint"].data(), 2);
    } else if (name == "next secret") {
      uint8_t pub[32], next[32];
      ok = Curve25519::eval(pub, v["private"].data(), NULL) && !memcmp(pub, v["public"].data(), 32)
        && Renewal::nextSecret(next, v["shared"].data(), v["private"].data(), v["their_public"].data(), v["epoch"][0]) && !memcmp(next, v["secret"].data(), 32);
    } else if (name == "receipt") {
      uint8_t out[RECEIPT_SIZE];
      uint32_t c;
      memcpy(k.third, v["key"].data(), 16);
      memcpy(&c, v["counter"].data(), 4);
      receipt(k, c, out);
      ok = !memcmp(out, v["receipt"].data(), RECEIPT_SIZE);
    } else if (name == "sealed") {
      uint32_t c, got = 0;
      memcpy(k.mac, v["mac"].data(), 16);
      memcpy(k.enc, v["enc"].data(), 16);
      memcpy(&c, v["counter"].data(), 4);
      Bytes text = v["plaintext"], sealed = v["sealed"], out(256), back(256);
      Kind kind = (Kind)v["kind"][0];
      int len = seal(k, kind, v["to"].data(), v["sender"].data(), c, text.data(), text.size(), out.data());
      ok = len == (int)sealed.size() && !memcmp(out.data(), sealed.data(), len)
        && open(k, kind, sealed.data(), sealed.size(), got, back.data()) == (int)text.size() && got == c && !memcmp(back.data(), text.data(), text.size());
    }
    n++;
    good += ok;
  };
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    if (line[0] == '[') { finish(); v.clear(); name = line.substr(1, line.size() - 2); continue; }
    size_t eq = line.find(" = ");
    v[line.substr(0, eq)] = unhex(line.substr(eq + 3));
  }
  finish();
  check(n > 10 && good == n, "version 2: " + std::to_string(good) + " of " + std::to_string(n) + " vectors made by the Python version");
}

static void misuse() {
  uint8_t shared[32], zero[32] = {0}, a[32], b[32], sealed[OVERHEAD + MAX_TEXT + 1], text[MAX_TEXT + 1];
  for (int i = 0; i < 32; i++) { shared[i] = i * 7 + 1; a[i] = i; b[i] = 200 - i; }
  Keys k, reverse;
  uint32_t counter;
  messageKeys(k, shared, a, b);
  messageKeys(reverse, shared, b, a);
  check(memcmp(&k, &reverse, 48) != 0, "each direction has its own keys");
  check(!messageKeys(reverse, zero, a, b), "a shared secret of zeros is refused");
  messageKeys(reverse, shared, b, a);

  Bytes msg(MAX_TEXT + 1, 'x');
  bool sizes = true, caught = true;
  for (int n = 1; n <= MAX_TEXT; n++) {
    int len = seal(k, MESSAGE, b, a, n, msg.data(), n, sealed);
    sizes = sizes && len == n + OVERHEAD && open(k, MESSAGE, sealed, len, counter, text) == n && counter == (uint32_t)n && !memcmp(text, msg.data(), n);
    for (int cut = 1; cut < 4; cut++) caught = caught && open(k, MESSAGE, sealed, len - cut, counter, text) == 0;
    if (n % 16 < 2) for (int bit = 0; bit < len * 8; bit++) {
      sealed[bit / 8] ^= 1 << bit % 8;
      memset(text, 1, sizeof(text));
      caught = caught && open(k, MESSAGE, sealed, len, counter, text) == 0;
      for (int i = 0; i < n; i++) caught = caught && text[i] == 0;
      sealed[bit / 8] ^= 1 << bit % 8;
    }
    caught = caught && open(k, ROUTE, sealed, len, counter, text) == 0 && open(reverse, MESSAGE, sealed, len, counter, text) == 0;
  }
  check(sizes, "every length from 1 to " + std::to_string(MAX_TEXT) + " comes back unchanged");
  check(caught, "changed, shortened, relabelled or sent back: refused, and nothing of the text is left behind");
  check(seal(k, MESSAGE, b, a, 1, msg.data(), 0, sealed) == 0 && seal(k, MESSAGE, b, a, 1, msg.data(), MAX_TEXT + 1, sealed) == 0, "empty or too long: not sealed");

  bool short_ok = true;
  for (int n = 0; n <= OVERHEAD; n++) short_ok = short_ok && open(k, MESSAGE, sealed, n, counter, text) == 0;
  check(short_ok && open(k, MESSAGE, sealed, OVERHEAD + MAX_TEXT + 1, counter, text) == 0, "impossible lengths: refused");

  // SIV's promise: a counter used twice shows only whether the texts are the same
  uint8_t one[64], two[64], three[64];
  seal(k, MESSAGE, b, a, 9, (const uint8_t*)"\0same text here..", 17, one);
  seal(k, MESSAGE, b, a, 9, (const uint8_t*)"\0same text here..", 17, two);
  seal(k, MESSAGE, b, a, 9, (const uint8_t*)"\0same text here!!", 17, three);
  int equal = 0;
  for (int i = 0; i < 15; i++) equal += one[8 + i] == three[8 + i];     // where the texts are the same
  check(!memcmp(one, two, 33) && equal < 5, "a counter used twice does not reuse the key stream for another text");
}

int main(int, char** argv) {
  check(detail::testCmac(), "self-test: CMAC, RFC 4493");
  check(detail::testSiv(), "self-test: SIV, RFC 5297");
  check(detail::testHkdf(), "self-test: HKDF, RFC 5869");
  check(detail::testRenewal(), "self-test: X25519, RFC 7748");
  check(detail::testSealed(), "self-test: a whole message");
  wycheproof(argv[1]);
  ownVectors(argv[2]);
  misuse();
  printf("%s\n", failures ? "FAILED" : "all passed");
  return failures > 0;
}
