// Author: Ioannis Brant-Ioannidis

// One test group per built-in parser, through the public Session API.

#include "fbmp/parsers.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "fbmp/text_util.h"

namespace fbmp {
namespace {

using test::Bytes;

constexpr int64_t kSec = 1'000'000'000;
constexpr int64_t kBase = 1714566645;  // 2024-05-01T12:30:45Z

Context& Ctx() {
  static Context ctx(ContextOptions{2});
  return ctx;
}

// The data are often temporaries: copy the text into the results.
Results RunSpec(const std::string& data, SessionSpec spec) {
  spec.default_year = 2024;
  spec.copy_strings = true;
  Result<Session> s = Session::Create(Ctx(), std::move(spec));
  EXPECT_TRUE(s.ok()) << StatusCodeName(s.status().code());
  if (!s.ok()) return Results();
  return s->ParseBytes(Bytes(data));
}

SessionSpec Named(std::string name, ParserConfig config = {}) {
  SessionSpec spec;
  spec.parser_name = std::move(name);
  spec.parser_config = std::move(config);
  return spec;
}

// The keys of a record's attributes, in order.
std::vector<std::string> Keys(const RecordView& v) {
  std::vector<std::string> keys;
  for (const Attribute& a : v.attributes()) keys.emplace_back(v.Text(a.key));
  return keys;
}

using V = std::vector<std::string>;

TEST(LinesParserTest, EveryLineIsARecord) {
  Results r = RunSpec("a\r\nb\n\nlast", Named("lines"));
  ASSERT_EQ(r.size(), 4u);
  EXPECT_EQ(r.at(0).attribute("msg"), "a");
  EXPECT_EQ(r.at(1).attribute("msg"), "b");
  EXPECT_TRUE(r.at(2).attributes().empty());  // Empty values are not kept.
  EXPECT_EQ(r.at(3).attribute("msg"), "last");
  EXPECT_EQ(r.at(3).line_number(), 4u);
  EXPECT_EQ(r.at(1).byte_offset(), 3u);
}

TEST(PatternParserTest, FieldsAndStackTraces) {
  const std::string log =
      "2024-05-01T12:30:45.250Z [WARN] t-1 svc.db: slow query took 2s\n"
      "2024-05-01T12:30:46Z [ERROR] t-2 svc.api: request failed\n"
      "java.lang.IllegalStateException: boom\n"
      "\tat com.example.Foo.bar(Foo.java:42)\n"
      "2024-05-01T12:30:47Z [INFO] t-1 svc.api: ok\n";
  Results r = RunSpec(log, Named("pattern", {{"pattern", test::kPattern}}));
  ASSERT_EQ(r.size(), 3u);
  RecordView a = r.at(0);
  EXPECT_EQ(a.timestamp_ns(), kBase * kSec + 250'000'000);
  EXPECT_EQ(Keys(a), (V{"level", "thread", "source", "msg"}));
  EXPECT_EQ(a.attribute("level"), "WARN");
  EXPECT_EQ(a.attribute("thread"), "t-1");
  EXPECT_EQ(a.attribute("source"), "svc.db");
  EXPECT_EQ(a.attribute("msg"), "slow query took 2s");
  RecordView b = r.at(1);
  EXPECT_EQ(Keys(b), (V{"level", "thread", "source", "msg"}));
  EXPECT_EQ(b.attribute("level"), "ERROR");
  EXPECT_EQ(b.attribute("msg"),
            "request failed\n"
            "java.lang.IllegalStateException: boom\n"
            "\tat com.example.Foo.bar(Foo.java:42)");
  EXPECT_EQ(b.attribute("stacktrace"), "");
  EXPECT_EQ(b.line_number(), 2u);
  EXPECT_EQ(r.at(2).line_number(), 5u);
  EXPECT_EQ(r.at(2).attribute("msg"), "ok");
  EXPECT_EQ(r.at(2).attribute("stacktrace"), "");
}

TEST(PatternParserTest, AnyNameIsAnAttribute) {
  Results r = RunSpec(
      "2024-05-01T12:30:45Z alice Payment.Charge free text here\n",
      Named("pattern",
            {{"pattern", "%{ts} %{Owner} %{FunctionName} %{FreeText}"}}));
  ASSERT_EQ(r.size(), 1u);
  RecordView v = r.at(0);
  EXPECT_EQ(Keys(v), (V{"Owner", "FunctionName", "FreeText"}));
  EXPECT_EQ(v.attribute("Owner"), "alice");
  EXPECT_EQ(v.attribute("FunctionName"), "Payment.Charge");
  EXPECT_EQ(v.attribute("FreeText"), "free text here");
}

TEST(PatternParserTest, AttributesSkipAndSpaces) {
  Results r =
      RunSpec("10.0.0.1 - bob  [01/May/2024:12:30:45 +0000] GET /x 200\n",
              Named("pattern", {{"pattern",
                                 "%{client} %{_} %{user} [%{ts:clf}] "
                                 "%{method} %{path} %{status}"}}));
  ASSERT_EQ(r.size(), 1u);
  RecordView v = r.at(0);
  EXPECT_EQ(Keys(v), (V{"client", "user", "method", "path", "status"}));
  EXPECT_EQ(v.attribute("client"), "10.0.0.1");
  EXPECT_EQ(v.attribute("user"), "bob");
  EXPECT_EQ(v.attribute("method"), "GET");
  EXPECT_EQ(v.attribute("status"), "200");
  EXPECT_EQ(v.timestamp_ns(), kBase * kSec);
}

// The literals around a field make the prefilter's literal: "<T>11</T>"
// instead of "11", which a timestamp also contains.
TEST(PatternParserTest, RequiredContextIsTheFieldWithItsLiterals) {
  PatternOptions o;
  o.pattern =
      "<Z><Q>%{ts:iso8601}</Q><R>%{component}</R><T>%{level}</T>%{detail}";
  Result<std::unique_ptr<Parser>> p = MakePatternParser(o);
  ASSERT_TRUE(p.ok());
  EXPECT_EQ((*p)->RequiredContext("level", "11"), "</R><T>11</T>");
  EXPECT_EQ((*p)->RequiredContext("detail", "x"), "</T>x");
  EXPECT_EQ((*p)->RequiredContext("nope", "11"), "");
  // A value holding the closing literal can never be the field's whole value.
  EXPECT_EQ((*p)->RequiredContext("level", "1</T>1"), "");
  o.pattern = "%{a} %{b}";
  p = MakePatternParser(o);
  ASSERT_TRUE(p.ok());
  EXPECT_EQ((*p)->RequiredContext("a", "x"), "");  // Spaces are not literal.
}

TEST(PatternParserTest, BadTemplates) {
  PatternOptions o;
  o.pattern = "%{a}%{b}";
  EXPECT_FALSE(MakePatternParser(o).ok());
  o.pattern = "%{ts:nope}";
  EXPECT_FALSE(MakePatternParser(o).ok());
  o.pattern = "%{unclosed";
  EXPECT_FALSE(MakePatternParser(o).ok());
  o.pattern = "";
  EXPECT_FALSE(MakePatternParser(o).ok());
}

TEST(PatternParserTest, MalformedLines) {
  SessionSpec spec = Named(
      "pattern", {{"pattern", "%{ts:iso8601} %{msg}"}, {"multiline", "false"}});
  spec.keep_malformed = true;
  Results r = RunSpec("garbage line\n2024-05-01T12:30:45Z fine\n", spec);
  ASSERT_EQ(r.size(), 2u);
  EXPECT_TRUE(r.at(0).flags() & kRecordMalformed);
  EXPECT_EQ(r.at(0).raw(), "garbage line");
  EXPECT_TRUE(r.at(0).attributes().empty());
  EXPECT_EQ(r.at(1).attribute("msg"), "fine");
  EXPECT_EQ(r.inputs()[0].malformed, 1u);
}

TEST(SyslogParserTest, Rfc5424) {
  Results r = RunSpec(
      "<165>1 2024-05-01T12:30:45.003Z mymachine evntslog 1234 ID47 "
      "[exampleSDID@32473 iut=\"3\" eventSource=\"App\\\"x\"] An app event\n",
      Named("syslog"));
  ASSERT_EQ(r.size(), 1u);
  RecordView v = r.at(0);
  EXPECT_EQ(Keys(v), (V{"pri", "hostname", "app_name", "procid", "msgid",
                        "sd_id", "iut", "eventSource", "msg"}));
  EXPECT_EQ(v.attribute("pri"), "165");
  EXPECT_EQ(v.timestamp_ns(), kBase * kSec + 3'000'000);
  EXPECT_EQ(v.attribute("hostname"), "mymachine");
  EXPECT_EQ(v.attribute("app_name"), "evntslog");
  EXPECT_EQ(v.attribute("procid"), "1234");
  EXPECT_EQ(v.attribute("msgid"), "ID47");
  EXPECT_EQ(v.attribute("sd_id"), "exampleSDID@32473");
  EXPECT_EQ(v.attribute("iut"), "3");
  EXPECT_EQ(v.attribute("eventSource"), "App\"x");
  EXPECT_EQ(v.attribute("msg"), "An app event");
}

TEST(SyslogParserTest, Rfc5424NilValues) {
  Results r = RunSpec("<14>1 - - - - - - hello\n", Named("syslog"));
  ASSERT_EQ(r.size(), 1u);
  EXPECT_FALSE(r.at(0).has_time());
  EXPECT_EQ(Keys(r.at(0)), (V{"pri", "msg"}));
  EXPECT_EQ(r.at(0).attribute("msg"), "hello");
}

TEST(SyslogParserTest, Rfc3164) {
  Results r = RunSpec(
      "<34>May  1 12:30:45 mymachine su[230]: 'su root' failed on /dev/pts/8\n"
      "May  1 12:30:46 host kernel: oops\n"
      "May  1 12:30:47 host no tag here\n",
      Named("syslog"));
  ASSERT_EQ(r.size(), 3u);
  RecordView v = r.at(0);
  EXPECT_EQ(Keys(v), (V{"pri", "hostname", "app_name", "procid", "msg"}));
  EXPECT_EQ(v.attribute("pri"), "34");
  EXPECT_EQ(v.timestamp_ns(), kBase * kSec);
  EXPECT_TRUE(v.time_flags() & kTimeYearInferred);
  EXPECT_EQ(v.attribute("hostname"), "mymachine");
  EXPECT_EQ(v.attribute("app_name"), "su");
  EXPECT_EQ(v.attribute("procid"), "230");
  EXPECT_EQ(v.attribute("msg"), "'su root' failed on /dev/pts/8");
  EXPECT_EQ(r.at(1).attribute("pri"), "");
  EXPECT_EQ(r.at(1).attribute("app_name"), "kernel");
  EXPECT_EQ(r.at(2).attribute("app_name"), "");
  EXPECT_EQ(r.at(2).attribute("msg"), "no tag here");
}

TEST(LogfmtParserTest, KeysAndQuotes) {
  Results r = RunSpec(
      "ts=2024-05-01T12:30:45Z level=warn msg=\"disk \\\"almost\\\" full\" "
      "host=web-1 free=1.2GB flag\n"
      "time=1714566645 lvl=ERROR message=plain app=api\n"
      "no pairs at all\n",
      Named("logfmt"));
  ASSERT_EQ(r.size(), 2u);
  RecordView a = r.at(0);
  EXPECT_EQ(a.timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(a), (V{"level", "msg", "host", "free", "flag"}));
  EXPECT_EQ(a.attribute("level"), "warn");
  EXPECT_EQ(a.attribute("msg"), "disk \"almost\" full");
  EXPECT_EQ(a.attribute("host"), "web-1");
  EXPECT_EQ(a.attribute("free"), "1.2GB");
  RecordView b = r.at(1);
  EXPECT_EQ(b.timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(b), (V{"lvl", "message", "app"}));
  EXPECT_EQ(b.attribute("lvl"), "ERROR");
  EXPECT_EQ(b.attribute("message"), "plain");
  EXPECT_EQ(r.inputs()[0].malformed, 1u);
}

TEST(LogfmtParserTest, CustomTimeKeys) {
  Results r = RunSpec("when=2024-05-01T12:30:45Z ts=keep\n",
                      Named("logfmt", {{"time_keys", "when"}}));
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(r.at(0)), (V{"ts"}));
}

TEST(JsonlParserTest, KeysEscapesAndTypes) {
  Results r = RunSpec(
      "{\"time\":\"2024-05-01T12:30:45Z\",\"level\":\"error\","
      "\"msg\":\"line1\\nline2 \\u00e9\",\"host\":\"h1\",\"n\":42,"
      "\"obj\":{\"a\":[1,2]},\"ok\":true}\n"
      "\n"
      "{\"ts\":1714566645123,\"level\":30,\"message\":\"num level\"}\n"
      "not json\n"
      "{\"t\": \"2024-05-01T12:30:45Z\" , \"msg\" : \"spaces\" }",
      Named("jsonl"));
  ASSERT_EQ(r.size(), 3u);
  RecordView a = r.at(0);
  EXPECT_EQ(a.timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(a), (V{"level", "msg", "host", "n", "obj", "ok"}));
  EXPECT_EQ(a.attribute("level"), "error");
  EXPECT_EQ(a.attribute("msg"), "line1\nline2 \xC3\xA9");
  EXPECT_EQ(a.attribute("host"), "h1");
  EXPECT_EQ(a.attribute("n"), "42");
  EXPECT_EQ(a.attribute("obj"), "{\"a\":[1,2]}");
  EXPECT_EQ(a.attribute("ok"), "true");
  RecordView b = r.at(1);
  EXPECT_EQ(b.timestamp_ns(), kBase * kSec + 123'000'000);
  EXPECT_EQ(b.attribute("level"), "30");
  EXPECT_EQ(b.line_number(), 3u);
  EXPECT_EQ(r.at(2).attribute("msg"), "spaces");
  EXPECT_EQ(r.inputs()[0].malformed, 1u);
}

TEST(JsonlParserTest, ProjectionSkipsUnwantedKeys) {
  SessionSpec spec = Named("jsonl");
  spec.fields = kWantTimestamp;
  Results r = RunSpec(
      "{\"ts\":\"2024-05-01T12:30:45Z\",\"msg\":\"x\",\"other\":1}\n", spec);
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).timestamp_ns(), kBase * kSec);
  EXPECT_TRUE(r.at(0).attributes().empty());
}

TEST(CsvParserTest, HeaderMappingAndQuotes) {
  const std::string csv =
      "time,level,message,user\n"
      "2024-05-01T12:30:45Z,WARN,\"hello, \"\"world\"\"\",bob\n"
      "2024-05-01T12:30:46Z,INFO,plain,alice\r\n"
      "\n"
      "2024-05-01T12:30:47Z,ERROR,last,eve";
  Results r = RunSpec(csv, Named("csv"));
  ASSERT_EQ(r.size(), 3u);
  RecordView a = r.at(0);
  EXPECT_EQ(a.timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(a), (V{"level", "message", "user"}));
  EXPECT_EQ(a.attribute("level"), "WARN");
  EXPECT_EQ(a.attribute("message"), "hello, \"world\"");
  EXPECT_EQ(a.attribute("user"), "bob");
  EXPECT_EQ(a.line_number(), 2u);
  EXPECT_EQ(r.at(1).attribute("message"), "plain");
  EXPECT_EQ(r.at(1).attribute("user"), "alice");
  EXPECT_EQ(r.at(2).attribute("message"), "last");
  EXPECT_EQ(r.at(2).line_number(), 5u);
}

TEST(CsvParserTest, ExplicitColumnsTabsAndQuotedNewlines) {
  Results r = RunSpec("1714566645\tE\t\"two\nlines\"\n1714566646\tI\tone\n",
                      Named("csv", {{"delimiter", "tab"},
                                    {"header", "false"},
                                    {"columns", "ts=0,severity=1,text=2"},
                                    {"quoted_newlines", "true"}}));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(r.at(0)), (V{"severity", "text"}));
  EXPECT_EQ(r.at(0).attribute("severity"), "E");
  EXPECT_EQ(r.at(0).attribute("text"), "two\nlines");
  EXPECT_EQ(r.at(1).attribute("text"), "one");
  EXPECT_EQ(r.at(1).line_number(), 3u);
}

TEST(CsvParserTest, RenameByHeaderAndUnnamedColumns) {
  Results r = RunSpec("when,Owner,x\n1714566645,alice,1\n",
                      Named("csv", {{"columns", "ts=when,owner=Owner"}}));
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).timestamp_ns(), kBase * kSec);
  EXPECT_EQ(Keys(r.at(0)), (V{"owner", "x"}));
  Results h = RunSpec("a,b\n", Named("csv", {{"header", "false"}}));
  ASSERT_EQ(h.size(), 1u);
  EXPECT_EQ(Keys(h.at(0)), (V{"c0", "c1"}));
  CsvOptions bad;
  bad.columns = {"=1"};
  EXPECT_FALSE(MakeCsvParser(bad).ok());
  bad.columns = {"x="};
  EXPECT_FALSE(MakeCsvParser(bad).ok());
}

TEST(CsvParserTest, WrittenDatesOrderAndZone) {
  const std::string csv =
      "Date/Time,what\n3/07/2023 10:53,a\n13/07/2023 9:00,b\n";
  // Day or month first is not guessed for "3/07/2023": no time.
  Results guess = RunSpec(csv, Named("csv", {{"columns", "ts=Date/Time"}}));
  ASSERT_EQ(guess.size(), 2u);
  EXPECT_FALSE(guess.at(0).has_time());
  EXPECT_TRUE(guess.at(1).has_time());
  Results r = RunSpec(csv, Named("csv", {{"columns", "ts=Date/Time"},
                                         {"date_order", "dmy"},
                                         {"time_zone", "+01:00"}}));
  ASSERT_EQ(r.size(), 2u);
  // 2023-07-03 09:53 UTC.
  EXPECT_EQ(r.at(0).timestamp_ns(), int64_t{1688377980} * kSec);
  Results l = RunSpec(csv, Named("csv", {{"columns", "ts=Date/Time"},
                                         {"time_format", "%d/%m/%Y %H:%M"}}));
  ASSERT_EQ(l.size(), 2u);
  EXPECT_EQ(l.at(0).timestamp_ns(), int64_t{1688381580} * kSec);
  CsvOptions bad;
  bad.keys.time.zone = "Nowhere/Never";
  EXPECT_FALSE(MakeCsvParser(bad).ok());
  bad.keys.time.zone.clear();
  bad.keys.time.format = "%Q";
  EXPECT_FALSE(MakeCsvParser(bad).ok());
}

TEST(CsvParserTest, OneColumnGivesTimeAndAttributes) {
  const std::string csv =
      "Booked,Arrival,Departure\n"
      "27/10/2026,02/11/2026,03/11/2026\n"
      "28/10/2026,soon,\"a \"\"b\"\"\"\n";
  // Any order of the entries, by name or by index.
  for (const char* columns :
       {"ts=Arrival,arrival=Arrival,left=Departure,out=Departure",
        "arrival=Arrival,ts=Arrival,left=Departure,out=Departure",
        "ts=1,arrival=Arrival,left=2,out=Departure"}) {
    SCOPED_TRACE(columns);
    Results r = RunSpec(
        csv, Named("csv", {{"columns", columns}, {"date_order", "dmy"}}));
    ASSERT_EQ(r.size(), 2u);
    // 2026-11-02 00:00 UTC.
    EXPECT_EQ(r.at(0).timestamp_ns(), int64_t{1793577600} * kSec);
    EXPECT_EQ(Keys(r.at(0)), (V{"Booked", "arrival", "left", "out"}));
    EXPECT_EQ(r.at(0).attribute("arrival"), "02/11/2026");
    EXPECT_EQ(r.at(0).attribute("out"), "03/11/2026");
    // A time that cannot be read is still there as text.
    EXPECT_FALSE(r.at(1).has_time());
    EXPECT_EQ(r.at(1).attribute("arrival"), "soon");
    EXPECT_EQ(r.at(1).attribute("left"), "a \"b\"");
    EXPECT_EQ(r.at(1).attribute("out"), "a \"b\"");
  }
  // Naming a time key's column adds an attribute; it stays the timestamp.
  Results k = RunSpec(csv, Named("csv", {{"columns", "arrival=Arrival"},
                                         {"time_keys", "Arrival"},
                                         {"date_order", "dmy"}}));
  ASSERT_EQ(k.size(), 2u);
  EXPECT_EQ(k.at(0).timestamp_ns(), int64_t{1793577600} * kSec);
  EXPECT_EQ(k.at(0).attribute("arrival"), "02/11/2026");
}

TEST(CsvParserTest, LongRecordsCrossBlocks) {
  std::string csv = "msg,level\n";
  std::string expected;
  for (int i = 0; i < 50; ++i) {
    std::string m(static_cast<size_t>(i * 7), 'x');
    m += ",y";
    csv += "\"" + m + "\",INFO\n";
  }
  Results r = RunSpec(csv, Named("csv"));
  ASSERT_EQ(r.size(), 50u);
  for (size_t i = 0; i < 50; ++i) {
    EXPECT_EQ(r.at(i).attribute("msg").size(), i * 7 + 2);
    EXPECT_EQ(r.at(i).attribute("level"), "INFO");
  }
}

TEST(PatternParserTest, LeadingLiteralDoesNotSplitContinuation) {
  const std::string log =
      "[2024-05-01T12:30:45Z] first message\n"
      "[detail] continuation starting with bracket\n"
      "[2024-05-01T12:30:46Z] second message\n";
  Results r =
      RunSpec(log, Named("pattern", {{"pattern", "[%{ts:iso8601}] %{msg}"}}));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).attribute("msg"),
            "first message\n[detail] continuation starting with bracket");
  EXPECT_EQ(r.at(0).attribute("stacktrace"), "");
  EXPECT_EQ(r.at(1).attribute("msg"), "second message");
}

TEST(PatternParserTest, MultiLineWithClosingLiteral) {
  const std::string log =
      "<Z><Q>2024-05-01T12:30:45Z</Q><R>COMP</R>line one\n"
      "line two\n"
      "line three</Z>\n";
  Results r = RunSpec(
      log,
      Named("pattern",
            {{"pattern",
              "<Z><Q>%{ts:iso8601}</Q><R>%{component}</R>%{detail}</Z>"}}));
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).attribute("component"), "COMP");
  EXPECT_EQ(r.at(0).attribute("detail"), "line one\nline two\nline three");
}

TEST(PatternParserTest, SpaceDelimitedFieldDoesNotCrossNewline) {
  const std::string log =
      "2024-05-01T12:30:45Z only_a\n"
      "second line with spaces\n";
  Results r =
      RunSpec(log, Named("pattern", {{"pattern", "%{ts:iso8601} %{a} %{b}"}}));
  EXPECT_EQ(r.size(), 0u);
}

}  // namespace
}  // namespace fbmp
