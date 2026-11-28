// Author: Ioannis Brant-Ioannidis

// The parser registry: names to parser providers.

#include <map>
#include <mutex>
#include <string>
#include <utility>

#include "fbmp/parser.h"
#include "src/parsers/builtin.h"
#include "src/plugin/c_parser.h"

namespace fbmp {

namespace {

// Adapts a plain factory function to the provider interface.
class FunctionProvider final : public ParserProvider {
 public:
  explicit FunctionProvider(ParserFactory factory) : factory_(factory) {}
  Result<std::unique_ptr<Parser>> Create(
      const ParserConfig& config) const override {
    return factory_(config);
  }

 private:
  ParserFactory factory_;
};

}  // namespace

std::string_view ConfigValue(const ParserConfig& config, std::string_view key,
                             std::string_view fallback) {
  for (const auto& [k, v] : config) {
    if (k == key) return v;
  }
  return fallback;
}

struct Registry::Impl {
  mutable std::mutex mu;
  std::map<std::string, std::shared_ptr<const ParserProvider>, std::less<>>
      providers;
};

Registry::Registry(Builtins builtins) : impl_(std::make_unique<Impl>()) {
  if (builtins == Builtins::kExclude) return;
  for (const internal::BuiltinParser& p : internal::BuiltinParsers()) {
    impl_->providers.emplace(std::string(p.name),
                             std::make_shared<FunctionProvider>(p.factory));
  }
}

Registry::~Registry() = default;

Registry& Registry::Global() {
  static Registry* registry = new Registry();  // Never destroyed.
  return *registry;
}

Status Registry::Register(std::string_view name, ParserFactory factory) {
  if (factory == nullptr) return Status(StatusCode::kInvalidArgument);
  return Register(name, std::make_shared<FunctionProvider>(factory));
}

Status Registry::Register(std::string_view name,
                          std::shared_ptr<const ParserProvider> provider) {
  std::vector<Entry> entries;
  entries.emplace_back(std::string(name), std::move(provider));
  return RegisterAll(std::move(entries));
}

Status Registry::Register(std::string_view name,
                          const fbmp_parser_vtable& vtable, void* user) {
  Result<internal::CParserType> type =
      internal::MakeCParserType(name, vtable, user, nullptr);
  if (!type.ok()) return type.status();
  const Status st = Register(name, type->provider);
  if (st.ok()) type->commit();
  return st;
}

Status Registry::RegisterAll(std::vector<Entry> entries) {
  std::lock_guard<std::mutex> lock(impl_->mu);
  for (size_t i = 0; i < entries.size(); ++i) {
    const Entry& e = entries[i];
    if (e.first.empty() || e.second == nullptr ||
        impl_->providers.contains(e.first)) {
      return Status(StatusCode::kInvalidArgument);
    }
    for (size_t j = 0; j < i; ++j) {
      if (entries[j].first == e.first) {
        return Status(StatusCode::kInvalidArgument);
      }
    }
  }
  for (Entry& e : entries) {
    impl_->providers.emplace(std::move(e.first), std::move(e.second));
  }
  return Status::Ok();
}

Status Registry::Unregister(std::string_view name) {
  std::shared_ptr<const ParserProvider> removed;  // Released after unlock.
  std::lock_guard<std::mutex> lock(impl_->mu);
  const auto it = impl_->providers.find(name);
  if (it == impl_->providers.end()) return Status(StatusCode::kNotFound);
  removed = std::move(it->second);
  impl_->providers.erase(it);
  return Status::Ok();
}

bool Registry::Contains(std::string_view name) const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return impl_->providers.find(name) != impl_->providers.end();
}

Result<std::unique_ptr<Parser>> Registry::Create(
    std::string_view name, const ParserConfig& config) const {
  std::shared_ptr<const ParserProvider> provider;
  {
    std::lock_guard<std::mutex> lock(impl_->mu);
    const auto it = impl_->providers.find(name);
    if (it == impl_->providers.end()) return Status(StatusCode::kNotFound);
    provider = it->second;
  }
  return provider->Create(config);
}

std::vector<std::string> Registry::Names() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  std::vector<std::string> names;
  names.reserve(impl_->providers.size());
  for (const auto& [name, p] : impl_->providers) names.push_back(name);
  return names;
}

}  // namespace fbmp
