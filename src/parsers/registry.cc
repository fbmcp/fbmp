// The parser registry and the built-in "lines" parser.

#include <algorithm>
#include <map>
#include <mutex>
#include <string>

#include "fbmp/parsers.h"
#include "src/parsers/builtin.h"

namespace fbmp {

namespace {

class LinesParser final : public LineParser<LinesParser> {
 public:
  std::string_view name() const override { return "lines"; }
  bool ParseRecord(const RecordText& r, const Block&, RecordSink& sink) const {
    if (!r.first_line.empty() && sink.wants_attributes()) {
      sink.AddAttributeFixedKey("msg", r.first_line, false);
    }
    return true;
  }
};

}  // namespace

std::unique_ptr<Parser> MakeLinesParser() {
  return std::make_unique<LinesParser>();
}

std::string_view ConfigValue(const ParserConfig& config, std::string_view key,
                             std::string_view fallback) {
  for (const auto& [k, v] : config) {
    if (k == key) return v;
  }
  return fallback;
}

struct Registry::Impl {
  mutable std::mutex mu;
  std::map<std::string, ParserFactory, std::less<>> factories;
};

Registry::Registry() : impl_(std::make_unique<Impl>()) {
  impl_->factories["lines"] =
      [](const ParserConfig&) -> Result<std::unique_ptr<Parser>> {
    return MakeLinesParser();
  };
  impl_->factories["pattern"] = &internal::CreatePatternParser;
  impl_->factories["jsonl"] = &internal::CreateJsonlParser;
  impl_->factories["syslog"] = &internal::CreateSyslogParser;
  impl_->factories["logfmt"] = &internal::CreateLogfmtParser;
  impl_->factories["csv"] = &internal::CreateCsvParser;
}

Registry::~Registry() = default;

Registry& Registry::Global() {
  static Registry* registry = new Registry();  // Never destroyed.
  return *registry;
}

Status Registry::Register(std::string_view name, ParserFactory factory) {
  if (name.empty() || factory == nullptr) {
    return Status(StatusCode::kInvalidArgument);
  }
  std::lock_guard<std::mutex> lock(impl_->mu);
  const auto [it, inserted] =
      impl_->factories.emplace(std::string(name), factory);
  (void)it;
  return inserted ? Status::Ok() : Status(StatusCode::kInvalidArgument);
}

Result<std::unique_ptr<Parser>> Registry::Create(
    std::string_view name, const ParserConfig& config) const {
  ParserFactory factory = nullptr;
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    const auto it = impl_->factories.find(name);
    if (it == impl_->factories.end()) return Status(StatusCode::kNotFound);
    factory = it->second;
  }
  return factory(config);
}

std::vector<std::string> Registry::Names() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  std::vector<std::string> names;
  for (const auto& [name, f] : impl_->factories) names.push_back(name);
  return names;
}

}  // namespace fbmp
