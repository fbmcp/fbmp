// Author: Ioannis Brant-Ioannidis

// fbmp benchmark harness.
//
// Generates synthetic logs per format (fixed seed), then measures:
//  - the raw newline-count kernel (memory bandwidth reference),
//  - framing only ("lines" parser, nothing projected),
//  - a selective literal filter (under 1% of records match),
//  - an attribute filter, alone and with two match tags,
//  - a full parse of every format, all records kept,
// on one thread and on all performance cores. Each run is timed 3 times;
// the best is reported. `rg -F` and `grep -F` are timed as baselines when
// they are installed.
//
//   fbmp_bench [size_mb] [data_dir]

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "fbmp/fbmp.h"
#include "src/simd/simd.h"

namespace {

using Clock = std::chrono::steady_clock;

double Best(int runs, const std::function<void()>& fn) {
  double best = 1e30;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = Clock::now();
    fn();
    const double s = std::chrono::duration<double>(Clock::now() - t0).count();
    best = std::min(best, s);
  }
  return best;
}

const char* const kWords[] = {"connection", "user",    "disk",   "request",
                              "cache",      "session", "upload", "worker",
                              "queue",      "retry",   "socket", "handler"};
const char* const kLevels[] = {"INFO",  "INFO", "INFO",
                               "DEBUG", "WARN", "ERROR"};

std::string Message(std::mt19937& rng, uint64_t i) {
  std::string m;
  const int n = 4 + static_cast<int>(rng() % 8);
  for (int w = 0; w < n; ++w) {
    m += kWords[rng() % 12];
    m += ' ';
  }
  // About 0.5% of records carry the needle the selective test looks for.
  if (rng() % 200 == 0) m += "deadlock ";
  m += std::to_string(i);
  return m;
}

std::string Iso(int64_t sec, int ms) {
  const int64_t day = sec / 86400;
  const int64_t rem = sec % 86400;
  char buf[40];
  std::snprintf(buf, sizeof(buf), "2024-05-%02dT%02d:%02d:%02d.%03dZ",
                1 + static_cast<int>(day - 19844), static_cast<int>(rem / 3600),
                static_cast<int>(rem / 60 % 60), static_cast<int>(rem % 60),
                ms);
  return buf;
}

std::string Generate(const std::string& format, size_t bytes) {
  std::mt19937 rng(42);
  std::string out;
  out.reserve(bytes + 4096);
  if (format == "csv") out += "time,level,thread,source,message\n";
  int64_t sec = 1714521600;  // 2024-05-01T00:00:00Z.
  for (uint64_t i = 0; out.size() < bytes; ++i) {
    if (rng() % 4 == 0) ++sec;
    const std::string ts = Iso(sec, static_cast<int>(rng() % 1000));
    const char* level = kLevels[rng() % 6];
    const std::string thread = "t-" + std::to_string(rng() % 16);
    const std::string source = std::string("svc.") + kWords[rng() % 12];
    const std::string msg = Message(rng, i);
    if (format == "pattern") {
      out +=
          ts + " [" + level + "] " + thread + " " + source + ": " + msg + "\n";
      if (rng() % 50 == 0) {
        out +=
            "java.lang.RuntimeException: failed\n"
            "\tat com.example.Worker.run(Worker.java:42)\n"
            "\tat java.lang.Thread.run(Thread.java:833)\n";
      }
    } else if (format == "logfmt") {
      out += "ts=" + ts + " level=" + level + " thread=" + thread +
             " logger=" + source + " msg=\"" + msg +
             "\" req=" + std::to_string(rng() % 100000) + "\n";
    } else if (format == "jsonl") {
      out += "{\"time\":\"" + ts + "\",\"level\":\"" + level +
             "\",\"thread\":\"" + thread + "\",\"logger\":\"" + source +
             "\",\"msg\":\"" + msg +
             "\",\"req\":" + std::to_string(rng() % 100000) + "}\n";
    } else if (format == "syslog") {
      out += "<" + std::to_string(rng() % 192) + ">1 " + ts + " host" +
             std::to_string(rng() % 8) + " " + source + " " +
             std::to_string(rng() % 30000) + " ID" +
             std::to_string(rng() % 50) + " - " + msg + "\n";
    } else if (format == "csv") {
      out +=
          ts + "," + level + "," + thread + "," + source + ",\"" + msg + "\"\n";
    }
  }
  return out;
}

fbmp::SessionSpec Spec(const std::string& format) {
  fbmp::SessionSpec spec;
  spec.parser_name = format;
  if (format == "pattern") {
    spec.parser_config = {
        {"pattern", "%{ts:iso8601} [%{level}] %{thread} %{source}: %{msg}"}};
  }
  return spec;
}

struct Row {
  std::string name;
  int threads;
  double seconds;
  uint64_t bytes;
  uint64_t records;
};

void Print(const Row& r) {
  std::printf("%-36s %3d thr  %8.2f GB/s  %8.1f Mrec/s  (%llu rec)\n",
              r.name.c_str(), r.threads, r.bytes / r.seconds / 1e9,
              r.records / r.seconds / 1e6,
              static_cast<unsigned long long>(r.records));
}

// Parses `path` with `spec`, counting matches in callback mode.
Row RunParse(fbmp::Context& ctx, const std::string& name,
             fbmp::SessionSpec spec, const std::string& path, uint64_t bytes) {
  std::atomic<uint64_t> count{0};
  spec.on_batch = [&count](const fbmp::RecordBatch& b) {
    count.fetch_add(b.size(), std::memory_order_relaxed);
    return fbmp::Action::kContinue;
  };
  fbmp::Result<fbmp::Session> s = fbmp::Session::Create(ctx, spec);
  if (!s.ok()) {
    std::fprintf(stderr, "session failed for %s\n", name.c_str());
    std::exit(1);
  }
  uint64_t records = 0;
  const double t = Best(3, [&] {
    count = 0;
    fbmp::Results r = s->Parse(fbmp::Input::File(path));
    if (!r.ok()) {
      std::fprintf(stderr, "parse failed for %s\n", name.c_str());
      std::exit(1);
    }
    records = count.load();
  });
  return Row{name, ctx.threads(), t, bytes, records};
}

void Baseline(const char* tool, const std::string& path, uint64_t bytes) {
  const std::string which =
      std::string("command -v ") + tool + " >/dev/null 2>&1";
  if (std::system(which.c_str()) != 0) return;
  const std::string cmd =
      std::string(tool) + " -c -F deadlock '" + path + "' >/dev/null";
  const double t = Best(3, [&] { (void)std::system(cmd.c_str()); });
  std::printf("%-36s %3s      %8.2f GB/s\n",
              (std::string("baseline: ") + tool + " -c -F deadlock").c_str(),
              "-", bytes / t / 1e9);
}

}  // namespace

int main(int argc, char** argv) {
  const size_t mb = argc > 1 ? static_cast<size_t>(std::atoi(argv[1])) : 256;
  const std::filesystem::path dir =
      argc > 2 ? std::filesystem::path(argv[2])
               : std::filesystem::temp_directory_path() / "fbmp_bench";
  std::filesystem::create_directories(dir);
  const std::vector<std::string> formats = {"pattern", "logfmt", "jsonl",
                                            "syslog", "csv"};
  std::vector<std::string> paths;
  for (const std::string& f : formats) {
    const std::filesystem::path p =
        dir / (f + "_" + std::to_string(mb) + "mb.log");
    if (!std::filesystem::exists(p)) {
      const std::string data = Generate(f, mb << 20);
      std::ofstream(p, std::ios::binary)
          .write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    paths.push_back(p.string());
  }

  fbmp::Context one(fbmp::ContextOptions{1});
  fbmp::Context all;
  std::printf(
      "fbmp %s, simd=%s, performance cores=%d, data=%zu MB per format\n\n",
      std::string(fbmp::Version()).c_str(), std::string(all.simd()).c_str(),
      all.threads(), mb);

  // Raw kernel: newline count over the pattern log in memory.
  {
    std::ifstream in(paths[0], std::ios::binary);
    const std::string data((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    const auto count =
        fbmp::internal::GetCountByte(fbmp::internal::DetectSimdLevel());
    size_t lines = 0;
    const double t = Best(5, [&] {
      lines = count(reinterpret_cast<const uint8_t*>(data.data()), data.size(),
                    '\n');
    });
    Print(Row{"kernel: count newlines (in memory)", 1, t, data.size(), lines});
  }

  for (fbmp::Context* ctx : {&one, &all}) {
    const uint64_t bytes = std::filesystem::file_size(paths[0]);
    // Framing only: every line is found, nothing is extracted or kept.
    fbmp::SessionSpec framing = Spec("lines");
    framing.fields = 0;
    framing.filter = !fbmp::Filter::Exists(fbmp::FieldRef::Raw());
    Print(RunParse(*ctx, "lines: frame + build, keep none", framing, paths[0],
                   bytes));

    fbmp::SessionSpec selective = Spec("pattern");
    selective.filter = fbmp::Filter::Contains("deadlock");
    Print(RunParse(*ctx, "pattern: Contains(\"deadlock\")", selective, paths[0],
                   bytes));

    fbmp::SessionSpec warn = Spec("pattern");
    warn.filter = fbmp::Filter::AttrEquals("level", "ERROR");
    Print(RunParse(*ctx, "pattern: AttrEquals(level, ERROR)", warn, paths[0],
                   bytes));

    // The same filter with two match tags: the cost of tags.
    fbmp::SessionSpec tagged = warn;
    tagged.tags = {fbmp::Filter::Contains("deadlock"),
                   fbmp::Filter::AttrEquals("level", "WARN")};
    Print(RunParse(*ctx, "pattern: ERROR + tags deadlock, WARN", tagged,
                   paths[0], bytes));

    for (size_t i = 0; i < formats.size(); ++i) {
      const uint64_t b = std::filesystem::file_size(paths[i]);
      Print(RunParse(*ctx, formats[i] + ": full parse, keep all",
                     Spec(formats[i]), paths[i], b));
    }
    std::printf("\n");
  }
  const uint64_t bytes = std::filesystem::file_size(paths[0]);
  Baseline("rg", paths[0], bytes);
  Baseline("grep", paths[0], bytes);
  return 0;
}
