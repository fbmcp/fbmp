// Author: Ioannis Brant-Ioannidis

// Parser plugins: loading plugin files, the C ABI adapter, and parsers
// compiled in with FBMP_EXTRA_PARSERS.

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "fbmp/fbmp_c.h"
#include "fbmp/parser.h"
#include "fbmp/plugin_sdk.h"

namespace {

using fbmp::Registry;

const std::string kColonData =
    "at: 2024-05-01T12:00:00Z\n"
    "boot: started\n"
    "  extra detail\n"
    "net: up\n"
    "no colon here\n";

// The same "colon" format as the plugin, as an in-process C++ parser.
class CppColonParser final : public fbmp::LineParser<CppColonParser> {
 public:
  std::string_view name() const override { return "colon"; }
  fbmp::ParserCaps caps() const override {
    fbmp::ParserCaps c;
    c.multiline = true;
    return c;
  }
  bool IsStart(std::string_view line) const {
    return !line.empty() && line[0] != ' ';
  }
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::Block& b,
                   fbmp::RecordSink& sink) const {
    const size_t colon = r.first_line.find(": ");
    if (colon == std::string_view::npos) return false;
    const std::string_view key = r.first_line.substr(0, colon);
    const std::string_view value = r.first_line.substr(colon + 2);
    if (key == "at") {
      fbmp::ParsedTime t;
      if (!fbmp::ParseTime(value, fbmp::TimeFormat::kIso8601,
                           b.spec->default_year, &t)) {
        return false;
      }
      sink.SetTime(t.ns, t.flags);
      return true;
    }
    if (sink.wants_attributes()) {
      sink.AddAttribute(key, value);
      if (!r.rest.empty()) sink.AddAttributeFixedKey("more", r.rest, false);
    }
    return true;
  }
};

// Results point into `data`: keep it alive while they are used.
fbmp::Results Parse(fbmp::Context& ctx, fbmp::SessionSpec spec,
                    const std::string& data) {
  fbmp::Result<fbmp::Session> s = fbmp::Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok());
  if (!s.ok()) return {};
  return s->ParseBytes(fbmp::test::Bytes(data));
}

fbmp::SessionSpec ByName(const Registry& r, std::string name) {
  fbmp::SessionSpec spec;
  spec.registry = &r;
  spec.parser_name = std::move(name);
  spec.keep_malformed = true;
  return spec;
}

TEST(PluginTest, LoadsAndParsesLikeACppParser) {
  Registry registry(Registry::Builtins::kExclude);
  fbmp::Result<fbmp::PluginInfo> info =
      registry.LoadPlugin(FBMP_TEST_COLON_PLUGIN);
  ASSERT_TRUE(info.ok()) << info.status().detail();
  EXPECT_EQ(info->parsers, std::vector<std::string>{"colon"});
  EXPECT_TRUE(registry.Contains("colon"));
  EXPECT_FALSE(Registry::Global().Contains("colon_plugin_only"));

  fbmp::Context ctx(fbmp::ContextOptions{2});
  const fbmp::Results plugin =
      Parse(ctx, ByName(registry, "colon"), kColonData);
  ASSERT_EQ(plugin.size(), 4u);
  EXPECT_TRUE(plugin.at(0).has_time());
  EXPECT_EQ(plugin.at(1).attribute("boot"), "started");
  EXPECT_EQ(plugin.at(1).attribute("more"), "  extra detail");
  EXPECT_EQ(plugin.at(2).attribute("net"), "up");
  EXPECT_TRUE(plugin.at(3).flags() & fbmp::kRecordMalformed);

  CppColonParser cpp;
  fbmp::SessionSpec by_instance;
  by_instance.parser = &cpp;
  by_instance.keep_malformed = true;
  const fbmp::Results expected = Parse(ctx, by_instance, kColonData);
  EXPECT_EQ(fbmp::test::Dump(plugin), fbmp::test::Dump(expected));
}

TEST(PluginTest, SameResultsForAnyThreadCountSliceAndPrefilter) {
  Registry registry(Registry::Builtins::kExclude);
  ASSERT_TRUE(registry.LoadPlugin(FBMP_TEST_COLON_PLUGIN).ok());
  std::string data;
  for (int i = 0; i < 20000; ++i) {
    data +=
        "k" + std::to_string(i % 97) + ": value " + std::to_string(i) + "\n";
    if (i % 13 == 0) data += "  continued " + std::to_string(i) + "\n";
  }
  CppColonParser cpp;
  for (const bool filtered : {false, true}) {
    fbmp::Context one(fbmp::ContextOptions{1});
    fbmp::SessionSpec base;
    base.parser = &cpp;
    if (filtered) {
      base.filter = fbmp::Filter::AttrEquals("k42", "value 9741");
    }
    const std::string want = fbmp::test::Dump(Parse(one, base, data));
    for (const int threads : {1, 3, 8}) {
      fbmp::Context ctx(fbmp::ContextOptions{threads});
      fbmp::SessionSpec spec = ByName(registry, "colon");
      spec.keep_malformed = false;
      spec.slice_bytes = size_t{16} << 10;
      spec.filter = base.filter;
      EXPECT_EQ(fbmp::test::Dump(Parse(ctx, spec, data)), want)
          << threads << " threads, filtered " << filtered;
    }
  }
}

TEST(PluginTest, StaysLoadedWhileASessionUsesIt) {
  Registry registry(Registry::Builtins::kExclude);
  fbmp::Result<fbmp::PluginInfo> info =
      registry.LoadPlugin(FBMP_TEST_COLON_PLUGIN);
  ASSERT_TRUE(info.ok());
  fbmp::Context ctx(fbmp::ContextOptions{2});
  fbmp::Result<fbmp::Session> s =
      fbmp::Session::Create(ctx, ByName(registry, "colon"));
  ASSERT_TRUE(s.ok());
  ASSERT_TRUE(registry.UnloadPlugin(*info).ok());
  EXPECT_FALSE(registry.Contains("colon"));
  EXPECT_FALSE(fbmp::Session::Create(ctx, ByName(registry, "colon")).ok());
  // The session still holds the parser, and so the plugin's code.
  EXPECT_EQ(s->ParseBytes(fbmp::test::Bytes(kColonData)).size(), 4u);
}

TEST(PluginTest, NameClashAddsNothing) {
  Registry registry(Registry::Builtins::kExclude);
  ASSERT_TRUE(registry.LoadPlugin(FBMP_TEST_COLON_PLUGIN).ok());
  fbmp::Result<fbmp::PluginInfo> clash =
      registry.LoadPlugin(FBMP_TEST_CLASH_PLUGIN);
  ASSERT_FALSE(clash.ok());
  EXPECT_EQ(clash.status().code(), fbmp::StatusCode::kInvalidArgument);
  EXPECT_FALSE(registry.Contains("clash_other"));
  EXPECT_EQ(registry.Names(), std::vector<std::string>{"colon"});
}

TEST(PluginTest, RefusesOtherAbiAndMissingFiles) {
  Registry registry(Registry::Builtins::kExclude);
  fbmp::Result<fbmp::PluginInfo> future =
      registry.LoadPlugin(FBMP_TEST_FUTURE_ABI_PLUGIN);
  ASSERT_FALSE(future.ok());
  EXPECT_EQ(future.status().code(), fbmp::StatusCode::kUnsupported);

  fbmp::Result<fbmp::PluginInfo> missing =
      registry.LoadPlugin("/no/such/fbmp_plugin.so");
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.status().code(), fbmp::StatusCode::kIo);
  EXPECT_TRUE(registry.Names().empty());
}

TEST(PluginTest, LoadsAFolder) {
  Registry registry(Registry::Builtins::kExclude);
  fbmp::Result<std::vector<fbmp::PluginInfo>> all =
      registry.LoadPluginDir(FBMP_TEST_GOOD_PLUGIN_DIR);
  ASSERT_TRUE(all.ok());
  ASSERT_EQ(all->size(), 1u);
  EXPECT_TRUE(registry.Contains("colon"));
  EXPECT_FALSE(registry.LoadPluginDir("/no/such/folder").ok());
}

TEST(PluginTest, CApiLoadsIntoTheGlobalRegistry) {
  // registry_test.cc registers a C++ "colon" globally: the plugin clashes.
  fbmp_plugin* p = nullptr;
  ASSERT_EQ(fbmp_parser_exists("colon"), 1);
  EXPECT_EQ(fbmp_plugin_load(FBMP_TEST_COLON_PLUGIN, &p),
            FBMP_INVALID_ARGUMENT);
  EXPECT_EQ(p, nullptr);

  ASSERT_EQ(fbmp_plugin_load(FBMP_TEST_COLON_C_PLUGIN, &p), FBMP_OK);
  ASSERT_EQ(fbmp_plugin_parser_count(p), 1u);
  EXPECT_STREQ(fbmp_plugin_parser_name(p, 0), "colon_c");
  EXPECT_EQ(fbmp_plugin_parser_name(p, 1), nullptr);
  EXPECT_EQ(fbmp_parser_exists("colon_c"), 1);

  fbmp_context* ctx = fbmp_context_create(2);
  fbmp_session* s = nullptr;
  ASSERT_EQ(
      fbmp_session_create(ctx, "colon_c", nullptr, 0, nullptr, nullptr, &s),
      FBMP_OK);
  fbmp_results* r = fbmp_session_parse_memory(s, "mem", kColonData.data(),
                                              kColonData.size(), 0);
  EXPECT_EQ(fbmp_results_count(r), 3u);  // The malformed line is dropped.
  fbmp_results_destroy(r);
  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);

  fbmp_plugin_unload(p);
  EXPECT_EQ(fbmp_parser_exists("colon_c"), 0);
  EXPECT_EQ(fbmp_parser_exists("colon"), 1);
}

// A C parser registered from this process: every line is a record with
// one attribute "len"; counts its states so the test sees them freed.
struct CounterUser {
  std::atomic<int> parsers{0};
  std::atomic<int> states{0};
  bool released = false;
};

TEST(PluginTest, InProcessCParserAndOwnership) {
  fbmp_parser_vtable vt{};
  vt.struct_size = sizeof(vt);
  vt.create = [](void* user, const fbmp_str*, size_t, void** self) {
    ++static_cast<CounterUser*>(user)->parsers;
    *self = user;
    return FBMP_OK;
  };
  vt.destroy = [](void* self) { --static_cast<CounterUser*>(self)->parsers; };
  vt.new_thread_state = [](const void* self) -> void* {
    ++static_cast<CounterUser*>(const_cast<void*>(self))->states;
    return new int(0);
  };
  vt.destroy_state = [](const void* self, void* state) {
    --static_cast<CounterUser*>(const_cast<void*>(self))->states;
    delete static_cast<int*>(state);
  };
  vt.parse_block = [](const void*, const fbmp_block* b,
                      const fbmp_sink_api* api, fbmp_sink* sink) {
    ++*static_cast<int*>(b->thread_state);
    const char* p = b->begin;
    uint64_t line = b->first_line;
    while (p < b->end) {
      const char* nl = static_cast<const char*>(
          std::memchr(p, '\n', static_cast<size_t>(b->end - p)));
      const char* e = nl != nullptr ? nl : b->end;
      api->begin(sink, p, static_cast<size_t>(e - p), line++);
      const std::string len = std::to_string(e - p);
      api->add_attribute_fixed_key(sink, "len", 3, len.data(), len.size(), 1);
      api->commit(sink);
      p = e + 1;
    }
  };
  vt.release = [](void* user) {
    static_cast<CounterUser*>(user)->released = true;
  };

  CounterUser user;
  {
    Registry registry(Registry::Builtins::kExclude);
    ASSERT_TRUE(registry.Register("len", vt, &user).ok());
    EXPECT_FALSE(registry.Register("len", vt, &user).ok());
    fbmp_parser_vtable incomplete{};
    incomplete.struct_size = sizeof(incomplete);
    EXPECT_FALSE(registry.Register("bad", incomplete, nullptr).ok());

    fbmp::Context ctx(fbmp::ContextOptions{2});
    const std::string data = "a\nbcd\n\nefgh\n";
    const fbmp::Results r = Parse(ctx, ByName(registry, "len"), data);
    ASSERT_EQ(r.size(), 4u);
    EXPECT_EQ(r.at(1).attribute("len"), "3");
    EXPECT_EQ(r.at(3).attribute("len"), "4");
    EXPECT_EQ(user.parsers.load(), 0);
    EXPECT_EQ(user.states.load(), 0);
    EXPECT_FALSE(user.released);
  }
  // The failed second Register() did not take `user`; the registry did.
  EXPECT_TRUE(user.released);
}

// The SDK's parser class, registered in this process through its vtable.
class SdkUpper final : public fbmp::plugin::LineParser<SdkUpper> {
 public:
  bool ParseRecord(const fbmp::RecordText& r, const fbmp::plugin::Block&,
                   fbmp::plugin::RecordSink& sink) const {
    if (r.first_line.empty()) return true;
    uint64_t n = 0;
    size_t used = 0;
    if (!fbmp::plugin::ParseUint64(r.first_line, &n, &used)) return false;
    sink.AddAttributeFixedKey("n", r.first_line.substr(0, used), false);
    return true;
  }
};

TEST(PluginTest, SdkClassInProcess) {
  fbmp::plugin::HostSlot() = fbmp_plugin_host();
  Registry registry(Registry::Builtins::kExclude);
  ASSERT_TRUE(
      registry.Register("num", fbmp::plugin::Vtable<SdkUpper>(), nullptr).ok());
  fbmp::Context ctx(fbmp::ContextOptions{1});
  const std::string data = "12 a\nx\n7\n";
  const fbmp::Results r = Parse(ctx, ByName(registry, "num"), data);
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(r.at(0).attribute("n"), "12");
  EXPECT_TRUE(r.at(1).flags() & fbmp::kRecordMalformed);
  EXPECT_EQ(r.at(2).attribute("n"), "7");
}

TEST(PluginTest, RegistryWithoutBuiltinsAndUnregister) {
  Registry empty(Registry::Builtins::kExclude);
  EXPECT_TRUE(empty.Names().empty());
  Registry full;
  EXPECT_TRUE(full.Contains("lines"));
  EXPECT_TRUE(full.Unregister("lines").ok());
  EXPECT_FALSE(full.Contains("lines"));
  EXPECT_EQ(full.Unregister("lines").code(), fbmp::StatusCode::kNotFound);
  EXPECT_TRUE(Registry::Global().Contains("lines"));  // Untouched.
}

// Compiled in only with -DFBMP_EXTRA_PARSERS=parsers/contrib/example_kv.
TEST(PluginTest, ExtraParserCompiledIn) {
  if (!Registry::Global().Contains("example_kv")) {
    GTEST_SKIP()
        << "built without FBMP_EXTRA_PARSERS=parsers/contrib/example_kv";
  }
  fbmp::Context ctx(fbmp::ContextOptions{1});
  const std::string data =
      "2024-05-01T12:00:00Z|level=warn|msg=disk full\nnot a time|a=b\n";
  const fbmp::Results r =
      Parse(ctx, ByName(Registry::Global(), "example_kv"), data);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_TRUE(r.at(0).has_time());
  EXPECT_EQ(r.at(0).attribute("level"), "warn");
  EXPECT_EQ(r.at(0).attribute("msg"), "disk full");
  EXPECT_TRUE(r.at(1).flags() & fbmp::kRecordMalformed);

  fbmp::SessionSpec bad = ByName(Registry::Global(), "example_kv");
  bad.parser_config = {{"separator", "||"}};
  EXPECT_FALSE(fbmp::Session::Create(ctx, bad).ok());
}

}  // namespace
