// Author: Ioannis Brant-Ioannidis

// Finds the timestamp key ("ts", "time", ...) among a record's keys. Used
// by the JSONL, logfmt and CSV parsers: the key that matches fills the
// timestamp, every other key becomes an attribute. Lookup is a small hash
// table built once per parser, so it costs one hash and one compare per key.

#ifndef FBMP_SRC_PARSERS_KEYMAP_H_
#define FBMP_SRC_PARSERS_KEYMAP_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "fbmp/parsers.h"

namespace fbmp::internal {

enum class Slot : uint8_t {
  kNone,  // An attribute.
  kTime,  // The timestamp.
};

// True for the names that mean the timestamp in a mapping ("ts=0").
bool IsTimeName(std::string_view name);

class KeyMap {
 public:
  KeyMap() = default;
  explicit KeyMap(const JsonlOptions& keys);
  void Add(std::string_view key, Slot slot);
  Slot Find(std::string_view key) const {
    if (key.empty()) return Slot::kNone;
    const uint32_t h = Hash(key);
    for (uint32_t i = h;; i = (i + 1) & kMask) {
      const Entry& e = table_[i];
      if (e.slot == Slot::kNone) return Slot::kNone;
      if (e.key == key) return e.slot;
    }
  }

 private:
  static constexpr uint32_t kSize = 128;
  static constexpr uint32_t kMask = kSize - 1;
  static uint32_t Hash(std::string_view k) {
    uint32_t h = static_cast<uint32_t>(k.size()) * 0x9E3779B1u;
    h ^= static_cast<uint8_t>(k[0]) * 0x85EBCA6Bu;
    h ^= static_cast<uint8_t>(k[k.size() - 1]) * 0xC2B2AE35u;
    h ^= static_cast<uint8_t>(k[k.size() / 2]) * 0x27D4EB2Fu;
    return (h ^ (h >> 15)) & kMask;
  }
  struct Entry {
    std::string key;
    Slot slot = Slot::kNone;
  };
  Entry table_[kSize];
  uint32_t count_ = 0;
};

// Splits "a,b,c" into parts (empty input gives no parts).
std::vector<std::string> SplitList(std::string_view text, char sep = ',');

// Applies the "time_keys", "time_format", "date_order" and "time_zone"
// settings of a ParserConfig. kInvalidArgument for an unknown date order.
Status ApplyKeyConfig(const ParserConfig& config, JsonlOptions* keys);

// Applies "time_format", "date_order" and "time_zone".
Status ApplyTimeConfig(const ParserConfig& config, TimeOptions* time);

}  // namespace fbmp::internal

#endif  // FBMP_SRC_PARSERS_KEYMAP_H_
