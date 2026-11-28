// Author: Ioannis Brant-Ioannidis

// Helpers shared by the tests.

#ifndef FBMP_TESTS_TEST_UTIL_H_
#define FBMP_TESTS_TEST_UTIL_H_

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "fbmp/fbmp.h"
#include "fbmp/parsers.h"

namespace fbmp::test {

inline ByteView Bytes(const std::string& s) {
  return ByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// Every part of every record, one record per line, for comparisons.
inline std::string Dump(const Results& r, bool with_position = true) {
  std::ostringstream out;
  for (RecordView v : r) {
    out << v.timestamp_ns() << '|' << v.time_flags() << '|' << int{v.flags()}
        << '|' << v.raw();
    for (const Attribute& a : v.attributes()) {
      out << '|' << v.Text(a.key) << '=' << v.Text(a.value);
    }
    if (with_position) out << '@' << v.byte_offset() << ':' << v.line_number();
    out << '\n';
  }
  return out.str();
}

// A temporary folder removed at the end of the test.
class TempDir {
 public:
  TempDir() {
    std::random_device rd;
    path_ = std::filesystem::temp_directory_path() /
            ("fbmp_test_" + std::to_string(rd()) + std::to_string(rd()));
    std::filesystem::create_directories(path_);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  std::string Write(const std::string& name, const std::string& data) const {
    const std::filesystem::path p = path_ / name;
    std::filesystem::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    return p.string();
  }
  std::string path() const { return path_.string(); }

 private:
  std::filesystem::path path_;
};

// A deterministic pattern-format log with stack traces and some noise.
inline std::string MakePatternLog(size_t lines, uint32_t seed = 1) {
  std::mt19937 rng(seed);
  static const char* const kLevels[] = {"INFO", "DEBUG", "WARN", "ERROR",
                                        "INFO"};
  static const char* const kWords[] = {"connection", "timeout", "user",
                                       "disk",       "request", "refused",
                                       "cache",      "miss"};
  std::string out;
  int64_t sec = 1714566600;
  for (size_t i = 0; i < lines; ++i) {
    sec += rng() % 3;
    const int64_t day = sec / 86400;
    const int64_t rem = sec % 86400;
    char ts[64];
    // 2024-05-01 + days.
    const int d = 1 + static_cast<int>(day - 19844);
    std::snprintf(ts, sizeof(ts), "2024-05-%02dT%02d:%02d:%02d.%03dZ", d,
                  static_cast<int>(rem / 3600), static_cast<int>(rem / 60 % 60),
                  static_cast<int>(rem % 60), static_cast<int>(rng() % 1000));
    out += ts;
    out += " [";
    out += kLevels[rng() % 5];
    out += "] t-";
    out += std::to_string(rng() % 8);
    out += " svc.";
    out += kWords[rng() % 8];
    out += ": ";
    const int n = 3 + static_cast<int>(rng() % 8);
    for (int w = 0; w < n; ++w) {
      out += kWords[rng() % 8];
      out += ' ';
    }
    out += std::to_string(i);
    out += (rng() % 7 == 0) ? "\r\n" : "\n";
    if (rng() % 11 == 0) {
      out += "java.lang.IllegalStateException: boom\n";
      out += "\tat com.example.Foo.bar(Foo.java:42)\n";
      out += "\tat com.example.Main.main(Main.java:7)\n";
    }
  }
  return out;
}

inline constexpr const char* kPattern =
    "%{ts:iso8601} [%{level}] %{thread} %{source}: %{msg}";

}  // namespace fbmp::test

#endif  // FBMP_TESTS_TEST_UTIL_H_
