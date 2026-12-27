// Author: Ioannis Brant-Ioannidis

// The "xml" parser: records by path, fields by path, inherited ancestors,
// entities, encodings, malformed documents and the safety limits.

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "tests/test_util.h"

#include "fbmp/fbmp.h"
#include "fbmp/parsers.h"

namespace fbmp {
namespace {

using test::Bytes;
using V = std::vector<std::string>;

Context& Ctx() {
  static Context ctx(ContextOptions{2});
  return ctx;
}

SessionSpec Xml(ParserConfig config) {
  SessionSpec spec;
  spec.parser_name = "xml";
  spec.parser_config = std::move(config);
  spec.copy_strings = true;
  spec.default_year = 2024;
  return spec;
}

Results ParseXml(const std::string& data, ParserConfig config) {
  Result<Session> s = Session::Create(Ctx(), Xml(std::move(config)));
  EXPECT_TRUE(s.ok()) << StatusCodeName(s.status().code());
  if (!s.ok()) return Results();
  return s->Parse(Input::Memory("mem", Bytes(data)));
}

// "key=value" for every attribute of a record, in order.
V Fields(const RecordView& r) {
  V out;
  for (const Attribute& a : r.attributes()) {
    out.push_back(std::string(r.Text(a.key)) + "=" +
                  std::string(r.Text(a.value)));
  }
  return out;
}

const std::string kReservations = R"(<?xml version="1.0" encoding="UTF-8"?>
<!-- nightly export -->
<ota:Reservations xmlns:ota="http://example.com/ota" hotel="H1">
  <ota:Reservation id="R1" status="booked">
    <Arrival>2024-05-01</Arrival>
    <Guest type="adult"><Country>GR</Country><Name>Ana &amp; Bo</Name></Guest>
    <Nights>
      <Night date="2024-05-01">120.50</Night>
      <Night date="2024-05-02"><![CDATA[130 <net>]]></Night>
    </Nights>
    <Total>250.50</Total>
  </ota:Reservation>
  <ota:Reservation id="R2" status="cancelled">
    <Arrival>2024-06-10</Arrival>
    <Guest><Country>DE</Country></Guest>
    <Nights><Night date="2024-06-10">99</Night></Nights>
    <Total>99</Total>
  </ota:Reservation>
</ota:Reservations>
)";

TEST(XmlParserTest, OneRecordPerElementWithFieldsByPath) {
  Results r = ParseXml(
      kReservations,
      {{"record_path", "/Reservations/Reservation"}, {"time_keys", "Arrival"}});
  ASSERT_EQ(r.size(), 2u);
  RecordView a = r.at(0);
  EXPECT_EQ(Fields(a),
            (V{"id=R1", "status=booked", "Guest.type=adult", "Guest.Country=GR",
               "Guest.Name=Ana & Bo", "Nights.Night.date=2024-05-01",
               "Nights.Night=120.50", "Nights.Night.date=2024-05-02",
               "Nights.Night=130 <net>", "Total=250.50"}));
  EXPECT_EQ(a.timestamp_ns(), int64_t{1714521600} * 1'000'000'000);
  EXPECT_EQ(a.line_number(), 4u);
  EXPECT_TRUE(a.raw().starts_with("<ota:Reservation id=\"R1\""));
  EXPECT_TRUE(a.raw().ends_with("</ota:Reservation>"));
  EXPECT_EQ(r.at(1).attribute("Guest.Country"), "DE");
  EXPECT_EQ(r.at(1).line_number(), 13u);
}

TEST(XmlParserTest, NestedRepeatsInheritTheirAncestors) {
  // Each night is a record; the reservation's fields, the total after the
  // nights included, and the export's hotel are copied down.
  Results r = ParseXml(
      kReservations, {{"record_path", "/Reservations/Reservation/Nights/Night"},
                      {"inherit", "/Reservations, /Reservations/Reservation"},
                      {"time_keys", "date"}});
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(Fields(r.at(0)),
            (V{"Reservations.hotel=H1", "Reservation.id=R1",
               "Reservation.status=booked", "Reservation.Arrival=2024-05-01",
               "Reservation.Guest.type=adult", "Reservation.Guest.Country=GR",
               "Reservation.Guest.Name=Ana & Bo", "Reservation.Total=250.50",
               "Night=120.50"}));
  EXPECT_EQ(r.at(1).attribute("Night"), "130 <net>");
  EXPECT_EQ(r.at(1).timestamp_ns(), int64_t{1714608000} * 1'000'000'000);
  EXPECT_EQ(r.at(2).attribute("Reservation.id"), "R2");
  EXPECT_EQ(r.at(2).attribute("Reservation.Total"), "99");
}

TEST(XmlParserTest, EntitiesAndCharacterReferences) {
  Results r = ParseXml(
      "<a><r v=\"&lt;&#65;&#x42;&quot;\">x &gt; y &unknown; &#0; "
      "&#xD800;</r></a>",
      {{"record_path", "/a/r"}});
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).attribute("v"), "<AB\"");
  EXPECT_EQ(r.at(0).attribute("r"), "x > y &unknown; &#0; &#xD800;");
}

TEST(XmlParserTest, EmptyElementsAndSelfClosingRecords) {
  Results r = ParseXml("<a><r id=\"1\"/><r><Note/><Code>7</Code></r></a>",
                       {{"record_path", "/a/r"}});
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(Fields(r.at(0)), (V{"id=1"}));
  EXPECT_EQ(Fields(r.at(1)), (V{"Note=", "Code=7"}));
}

TEST(XmlParserTest, SingleByteDeclarationIsRead) {
  // Windows-1253 Greek, as the declaration says.
  const std::string doc =
      "<?xml version=\"1.0\" encoding=\"windows-1253\"?>"
      "<a><r name=\"\xC1\xE8\xDE\xED\xE1\"/></a>";
  Results r = ParseXml(doc, {{"record_path", "/a/r"}});
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r.at(0).attribute("name"),
            "\xCE\x91\xCE\xB8\xCE\xAE\xCE\xBD\xCE\xB1");
}

TEST(XmlParserTest, DoctypeIsRefused) {
  Results r = ParseXml(
      "<?xml version=\"1.0\"?><!DOCTYPE a [<!ENTITY x SYSTEM "
      "\"file:///etc/passwd\">]><a><r>&x;</r></a>",
      {{"record_path", "/a/r"}});
  EXPECT_EQ(r.size(), 0u);
  ASSERT_EQ(r.inputs().size(), 1u);
  EXPECT_EQ(r.inputs()[0].status.code(), StatusCode::kInvalidArgument);
}

TEST(XmlParserTest, MalformedDocumentsKeepTheWholeRecordsBefore) {
  SessionSpec spec = Xml({{"record_path", "/a/r"}});
  spec.keep_malformed = true;
  Result<Session> s = Session::Create(Ctx(), spec);
  ASSERT_TRUE(s.ok());
  // The second record is cut off.
  Results r = s->Parse(Input::Memory("mem", Bytes("<a><r>1</r><r>2</x></a>")));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(r.at(0).attribute("r"), "1");
  EXPECT_NE(r.at(1).flags() & kRecordMalformed, 0);
  for (const std::string bad :
       {"<a><r>1</r></a><b/>", "<a><r>1</r>", "text<a/>", "<a><r x=1/></a>"}) {
    Results m = s->Parse(Input::Memory("mem", Bytes(bad)));
    bool malformed = false;
    for (size_t i = 0; i < m.size(); ++i) {
      malformed |= (m.at(i).flags() & kRecordMalformed) != 0;
    }
    EXPECT_TRUE(malformed) << bad;
  }
}

TEST(XmlParserTest, DepthIsLimited) {
  std::string deep;
  for (int i = 0; i < 70; ++i) deep += "<d>";
  for (int i = 0; i < 70; ++i) deep += "</d>";
  SessionSpec spec = Xml({{"record_path", "/d/d"}});
  spec.keep_malformed = true;
  Result<Session> s = Session::Create(Ctx(), spec);
  ASSERT_TRUE(s.ok());
  Results r = s->Parse(Input::Memory("mem", Bytes(deep)));
  ASSERT_GE(r.size(), 1u);
  EXPECT_NE(r.at(r.size() - 1).flags() & kRecordMalformed, 0);
}

TEST(XmlParserTest, SettingsAreChecked) {
  for (const ParserConfig& bad : {
           ParserConfig{},
           ParserConfig{{"record_path", "a/r"}},
           ParserConfig{{"record_path", "/a//r"}},
           ParserConfig{{"record_path", "/a/r"}, {"inherit", "/a/r"}},
           ParserConfig{{"record_path", "/a/r"}, {"inherit", "/b"}},
           ParserConfig{{"record_path", "/a/r"}, {"max_depth", "1"}},
           ParserConfig{{"record_path", "/a/r"}, {"max_depth", "x"}},
       }) {
    EXPECT_FALSE(Session::Create(Ctx(), Xml(bad)).ok());
  }
}

TEST(XmlParserTest, StreamsGiveTheSameRecords) {
  Result<Session> s = Session::Create(
      Ctx(), Xml({{"record_path", "/Reservations/Reservation/Nights/Night"},
                  {"inherit", "/Reservations/Reservation"}}));
  ASSERT_TRUE(s.ok());
  const std::string expected =
      test::Dump(s->Parse(Input::Memory("mem", Bytes(kReservations))));
  ASSERT_FALSE(expected.empty());
  for (size_t piece : {size_t{1}, size_t{7}, size_t{100}}) {
    Stream st = s->OpenStream();
    for (size_t at = 0; at < kReservations.size(); at += piece) {
      const size_t n = std::min(piece, kReservations.size() - at);
      st.Feed(
          ByteView(reinterpret_cast<const uint8_t*>(kReservations.data() + at),
                   n),
          at, at + n == kReservations.size());
    }
    EXPECT_EQ(test::Dump(st.Finish()), expected) << piece;
  }
}

}  // namespace
}  // namespace fbmp
