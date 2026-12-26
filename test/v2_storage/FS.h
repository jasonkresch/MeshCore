// A small file system in memory that can lose power: after 'steps_left' changes nothing more is written
#pragma once
#include <Stream.h>
#include <map>
#include <memory>
#include <string>

struct FSInfo { size_t usedBytes, totalBytes; };

namespace fs {
struct Disk {
  std::map<std::string, std::string> files;
  int steps_left = 1 << 30;
  size_t capacity = 1 << 20;
  bool step() { return steps_left > 0 && steps_left-- > 0; }
  size_t used() const { size_t n = 0; for (auto& f : files) n += f.second.size(); return n; }
};

class File : public Stream {
  Disk* disk = NULL;
  std::string name;
  size_t at = 0;
  std::string cached;     // like LittleFS, holds the last part back until close()
public:
  File() {}
  File(Disk* d, const std::string& n) : disk(d), name(n) {}
  operator bool() const { return disk; }
  int read() override { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
  size_t read(uint8_t* dest, size_t len) {
    std::string part = at < disk->files[name].size() ? disk->files[name].substr(at, len) : "";
    memcpy(dest, part.data(), part.size());
    at += part.size();
    return part.size();
  }
  using Print::write;
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* src, size_t len) override {
    cached.append((const char *)src, len);
    return cached.size() < 128 || commit() ? len : 0;
  }
  size_t size() { return disk->files[name].size(); }
  bool seek(size_t to) { at = to; return true; }
  bool commit() {
    bool ok = disk->used() + cached.size() <= disk->capacity && disk->step();
    if (ok) disk->files[name] += cached;
    cached.clear();
    return ok;
  }
  void close() {
    if (!cached.empty()) commit();     // and does not say whether that worked
    disk = NULL;
  }
};

class FS {
public:
  Disk disk;
  File open(const char* name, const char* mode = "r", bool = false) {
    if (*mode == 'w') { if (!disk.step()) return File(); disk.files[name] = ""; }
    return disk.files.count(name) ? File(&disk, name) : File();
  }
  bool exists(const char* name) { return disk.files.count(name); }
  bool remove(const char* name) { return disk.step() && disk.files.erase(name); }
  bool rename(const char* from, const char* to) {
    if (!disk.files.count(from) || disk.files.count(to) || !disk.step()) return false;   // like SPIFFS, does not replace
    disk.files[to] = disk.files[from];
    disk.files.erase(from);
    return true;
  }
  void info(FSInfo&) {}
  bool mkdir(const char*) { return true; }
  bool format() { disk.files.clear(); return true; }
};
}
using fs::File;
