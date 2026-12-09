// Author: Ioannis Brant-Ioannidis

#include "src/parsers/keymap.h"

namespace fbmp::internal {

bool IsTimeName(std::string_view n) {
  return n == "ts" || n == "time" || n == "timestamp";
}

KeyMap::KeyMap(const JsonlOptions& k) {
  for (const std::string& key : k.time_keys) Add(key, Slot::kTime);
}

void KeyMap::Add(std::string_view key, Slot slot) {
  if (key.empty() || slot == Slot::kNone || count_ + 1 >= kSize / 2) return;
  const uint32_t h = Hash(key);
  for (uint32_t i = h;; i = (i + 1) & kMask) {
    Entry& e = table_[i];
    if (e.slot == Slot::kNone) {
      e.key = std::string(key);
      e.slot = slot;
      ++count_;
      return;
    }
    if (e.key == key) return;  // First mapping wins.
  }
}

std::vector<std::string> SplitList(std::string_view text, char sep) {
  std::vector<std::string> out;
  while (!text.empty()) {
    const size_t p = text.find(sep);
    std::string_view part = text.substr(0, p);
    while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
    while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
    if (!part.empty()) out.emplace_back(part);
    if (p == std::string_view::npos) break;
    text.remove_prefix(p + 1);
  }
  return out;
}

Status ApplyKeyConfig(const ParserConfig& config, JsonlOptions* k) {
  for (const auto& [key, value] : config) {
    if (key == "time_keys") k->time_keys = SplitList(value);
  }
  return ApplyTimeConfig(config, &k->time);
}

Status ApplyTimeConfig(const ParserConfig& config, TimeOptions* t) {
  for (const auto& [key, value] : config) {
    if (key == "time_format") {
      t->format = value;
    } else if (key == "date_order") {
      if (!DateOrderFromName(value, &t->order)) {
        return Status(StatusCode::kInvalidArgument);
      }
    } else if (key == "time_zone") {
      t->zone = value;
    }
  }
  return Status::Ok();
}

}  // namespace fbmp::internal
