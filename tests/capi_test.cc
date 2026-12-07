// Author: Ioannis Brant-Ioannidis

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "cmake/libdeflate_prefix.h"
#include "libdeflate.h"
#include "tests/test_util.h"

#include "fbmp/fbmp_c.h"

extern "C" int fbmp_capi_smoke(void);

namespace {

constexpr uint32_t kOwnedBit = 0x80000000u;

std::string_view DecodeSpan(const fbmp_batch_view& v, fbmp_span s) {
  if (s.offset & kOwnedBit) {
    return std::string_view(v.heap + (s.offset & ~kOwnedBit), s.length);
  }
  return std::string_view(v.base + s.offset, s.length);
}

std::string DeflateBytes(const std::string& data) {
  libdeflate_compressor* c = libdeflate_alloc_compressor(6);
  std::string out(libdeflate_deflate_compress_bound(c, data.size()), '\0');
  const size_t n = libdeflate_deflate_compress(c, data.data(), data.size(),
                                               out.data(), out.size());
  libdeflate_free_compressor(c);
  out.resize(n);
  return out;
}

TEST(CapiTest, Smoke) { EXPECT_EQ(fbmp_capi_smoke(), 0); }

TEST(CapiTest, ContextBudgetShareAndCap) {
  fbmp_context_options o;
  fbmp_context_options_init(&o);
  o.memory_budget_percent = 100;
  o.max_memory_budget = uint64_t{3} << 20;  // Below any real RAM.
  fbmp_context* ctx = fbmp_context_create_with(&o);
  ASSERT_NE(ctx, nullptr);
  EXPECT_EQ(fbmp_context_memory_budget(ctx), uint64_t{3} << 20);
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, Errors) {
  fbmp_context* ctx = fbmp_context_create(1);
  fbmp_session* s = nullptr;
  EXPECT_EQ(fbmp_session_create(ctx, "nope", nullptr, 0, nullptr, nullptr, &s),
            FBMP_NOT_FOUND);
  const char* cfg[] = {"pattern", "%{a}%{b}"};
  EXPECT_EQ(fbmp_session_create(ctx, "pattern", cfg, 1, nullptr, nullptr, &s),
            FBMP_INVALID_ARGUMENT);
  EXPECT_STREQ(fbmp_status_name(FBMP_TRUNCATED), "Truncated");
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, InputCounters) {
  fbmp_context* ctx = fbmp_context_create(1);
  fbmp_filter* f = fbmp_filter_text(0, "x", 1, 0) /* contains */;
  ASSERT_NE(f, nullptr);
  fbmp_session* s = nullptr;
  ASSERT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, f, nullptr, &s),
            FBMP_OK);
  fbmp_filter_destroy(f);

  const char text[] = "a\nb x\nc\nd x\ne\n";
  const size_t size = sizeof(text) - 1;
  fbmp_stream* st = fbmp_stream_open(s, "mem", 0);
  ASSERT_NE(st, nullptr);
  fbmp_stream_feed(st, text, size, 0, 1);
  fbmp_results* r = fbmp_stream_finish(st);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ(fbmp_results_input_count(r), 1u);
  EXPECT_EQ(fbmp_results_input_bytes(r, 0), size);
  // The prefilter skips the lines without "x" before they are parsed, as for
  // whole inputs: they count as skipped bytes, not as records seen.
  EXPECT_EQ(fbmp_results_input_seen(r, 0), 2u);
  EXPECT_EQ(fbmp_results_input_matched(r, 0), 2u);
  EXPECT_EQ(fbmp_results_input_malformed(r, 0), 0u);
  EXPECT_EQ(fbmp_results_input_bytes_skipped(r, 0), 6u);
  EXPECT_EQ(fbmp_results_input_seen(r, 1), 0u);  // Bad index.
  EXPECT_EQ(fbmp_results_input_bytes(nullptr, 0), 0u);
  fbmp_results_destroy(r);

  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, MatchTags) {
  fbmp_context* ctx = fbmp_context_create(1);
  fbmp_filter* f = fbmp_filter_text(0, "x", 1, 0);
  fbmp_filter* y = fbmp_filter_text(0, "y", 1, 0);
  fbmp_filter* d = fbmp_filter_text(0, "d", 1, 0);
  const fbmp_filter* tags[] = {y, d};
  fbmp_session* s = nullptr;
  EXPECT_EQ(fbmp_session_create_tagged(ctx, "lines", nullptr, 0, f, nullptr, 2,
                                       nullptr, &s),
            FBMP_INVALID_ARGUMENT);
  ASSERT_EQ(fbmp_session_create_tagged(ctx, "lines", nullptr, 0, f, tags, 2,
                                       nullptr, &s),
            FBMP_OK);
  // The session copied the filters.
  fbmp_filter_destroy(f);
  fbmp_filter_destroy(y);
  fbmp_filter_destroy(d);
  EXPECT_EQ(fbmp_session_tag_count(s), 2u);

  const char text[] = "a\nb x\nc y\nd x y\ne\n";
  fbmp_results* r =
      fbmp_session_parse_memory(s, "mem", text, sizeof(text) - 1, 0);
  ASSERT_EQ(fbmp_results_count(r), 3u);
  EXPECT_EQ(fbmp_results_tag_mask(r, 0), 1u);
  EXPECT_EQ(fbmp_results_tag_mask(r, 1), 2u);
  EXPECT_EQ(fbmp_results_tag_mask(r, 2), 7u);
  EXPECT_EQ(fbmp_results_tag_mask(r, 3), 0u);  // Bad index.
  ASSERT_EQ(fbmp_results_batch_count(r), 1u);
  fbmp_batch_view view;
  ASSERT_EQ(fbmp_results_batch(r, 0, &view), FBMP_OK);
  const uint64_t* masks = fbmp_results_batch_tags(r, 0);
  ASSERT_NE(masks, nullptr);
  EXPECT_EQ(masks[0], 1u);
  EXPECT_EQ(masks[1], 2u);
  EXPECT_EQ(masks[view.count - 1], 7u);
  EXPECT_EQ(fbmp_results_batch_tags(r, 1), nullptr);
  EXPECT_EQ(fbmp_results_input_matched(r, 0), 2u);
  EXPECT_EQ(fbmp_results_input_tagged(r, 0), 1u);
  fbmp_results_destroy(r);
  fbmp_session_destroy(s);

  // Without tags: no column, every mask is 1.
  ASSERT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, nullptr, &s),
            FBMP_OK);
  EXPECT_EQ(fbmp_session_tag_count(s), 0u);
  r = fbmp_session_parse_memory(s, "mem", text, sizeof(text) - 1, 0);
  EXPECT_EQ(fbmp_results_batch_tags(r, 0), nullptr);
  EXPECT_EQ(fbmp_results_tag_mask(r, 0), 1u);
  EXPECT_EQ(fbmp_results_input_tagged(r, 0), 0u);
  fbmp_results_destroy(r);
  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, ExplainSession) {
  fbmp_context* ctx = fbmp_context_create(1);
  fbmp_filter* x = fbmp_filter_text(0, "x", 1, 0);
  fbmp_filter* y = fbmp_filter_text(0, "y", 1, 0);
  fbmp_filter* f = fbmp_filter_and(x, y);
  const fbmp_filter* probes[] = {x, y};
  fbmp_session* s = nullptr;
  EXPECT_EQ(fbmp_session_create_explain(ctx, "lines", nullptr, 0, f, nullptr, 0,
                                        nullptr, 2, 0, nullptr, &s),
            FBMP_INVALID_ARGUMENT);
  ASSERT_EQ(fbmp_session_create_explain(ctx, "lines", nullptr, 0, f, nullptr, 0,
                                        probes, 2, 0, nullptr, &s),
            FBMP_OK);
  fbmp_filter_destroy(f);
  fbmp_filter_destroy(x);
  fbmp_filter_destroy(y);
  EXPECT_EQ(fbmp_session_probe_count(s), 2u);
  EXPECT_EQ(fbmp_session_is_explain(s), 1);
  EXPECT_EQ(fbmp_session_tag_count(s), 0u);

  const char text[] = "a\nb x\nc y\nd x y\n";
  fbmp_results* r =
      fbmp_session_parse_memory(s, "mem", text, sizeof(text) - 1, 0);
  // Every record is kept; the masks and probes say what each one passed.
  ASSERT_EQ(fbmp_results_count(r), 4u);
  const uint64_t* masks = fbmp_results_batch_tags(r, 0);
  ASSERT_NE(masks, nullptr);
  EXPECT_EQ(masks[0], 0u);
  EXPECT_EQ(masks[3], 1u);
  size_t words = 99;
  const uint64_t* bits = fbmp_results_batch_probes(r, 0, &words);
  ASSERT_NE(bits, nullptr);
  ASSERT_EQ(words, 1u);
  EXPECT_EQ(bits[0], 0u);
  EXPECT_EQ(bits[1], 1u);
  EXPECT_EQ(bits[2], 2u);
  EXPECT_EQ(bits[3], 3u);
  EXPECT_EQ(fbmp_results_batch_probes(r, 1, &words), nullptr);
  EXPECT_EQ(words, 0u);
  EXPECT_EQ(fbmp_results_input_matched(r, 0), 1u);
  EXPECT_EQ(fbmp_results_input_seen(r, 0), 4u);
  fbmp_results_destroy(r);
  fbmp_session_destroy(s);

  // A normal session is not an explain session and has no probe column.
  ASSERT_EQ(fbmp_session_create(ctx, "lines", nullptr, 0, nullptr, nullptr, &s),
            FBMP_OK);
  EXPECT_EQ(fbmp_session_is_explain(s), 0);
  EXPECT_EQ(fbmp_session_probe_count(s), 0u);
  r = fbmp_session_parse_memory(s, "mem", text, sizeof(text) - 1, 0);
  EXPECT_EQ(fbmp_results_batch_probes(r, 0, &words), nullptr);
  fbmp_results_destroy(r);
  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, BatchView) {
  fbmp_context* ctx = fbmp_context_create(2);
  ASSERT_NE(ctx, nullptr);
  fbmp_options opts;
  fbmp_options_init(&opts);
  opts.copy_strings = 0;
  opts.line_numbers = 1;

  fbmp_session* s = nullptr;
  ASSERT_EQ(fbmp_session_create(ctx, "jsonl", nullptr, 0, nullptr, &opts, &s),
            FBMP_OK);

  fbmp::test::TempDir dir;
  // Escaped JSON string values live in the batch heap (owned); unescaped
  // strings and raw lines live in base (unowned).
  const std::string f0 =
      dir.Write("a.jsonl",
                "{\"ts\":\"2024-01-01T00:00:01Z\",\"level\":\"info\","
                "\"msg\":\"hello\\nworld\"}\n"
                "{\"ts\":\"2024-01-01T00:00:02Z\",\"level\":\"warn\","
                "\"msg\":\"plain\"}\n");
  const std::string f1 =
      dir.Write("b.jsonl",
                "{\"ts\":\"2024-01-01T00:00:03Z\",\"level\":\"error\","
                "\"msg\":\"tab\\there\"}\n");

  const char* paths[] = {f0.c_str(), f1.c_str()};
  fbmp_results* r = fbmp_session_parse_files(s, paths, 2);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ(fbmp_results_status(r), FBMP_OK);
  ASSERT_EQ(fbmp_results_count(r), 3u);

  // Error handling.
  fbmp_batch_view bad{};
  EXPECT_EQ(fbmp_results_batch_count(nullptr), 0u);
  EXPECT_EQ(fbmp_results_batch(nullptr, 0, &bad), FBMP_INVALID_ARGUMENT);
  EXPECT_EQ(fbmp_results_batch(r, 0, nullptr), FBMP_INVALID_ARGUMENT);

  const size_t batch_count = fbmp_results_batch_count(r);
  ASSERT_GE(batch_count, 2u);
  EXPECT_EQ(fbmp_results_batch(r, batch_count, &bad), FBMP_INVALID_ARGUMENT);

  bool saw_base = false;
  bool saw_heap = false;
  bool saw_input0 = false;
  bool saw_input1 = false;
  size_t global_idx = 0;

  for (size_t bi = 0; bi < batch_count; ++bi) {
    fbmp_batch_view bv{};
    ASSERT_EQ(fbmp_results_batch(r, bi, &bv), FBMP_OK);
    ASSERT_GT(bv.count, 0u);
    if (bv.input_index == 0) saw_input0 = true;
    if (bv.input_index == 1) saw_input1 = true;

    for (size_t i = 0; i < bv.count; ++i, ++global_idx) {
      fbmp_record rec{};
      ASSERT_EQ(fbmp_results_get(r, global_idx, &rec), FBMP_OK);

      EXPECT_EQ(bv.timestamps_ns[i], rec.timestamp_ns);
      EXPECT_EQ(bv.time_flags[i], rec.time_flags);
      EXPECT_EQ(bv.record_flags[i], rec.flags);
      EXPECT_EQ(bv.byte_offsets[i], rec.byte_offset);
      EXPECT_EQ(bv.line_numbers[i], rec.line_number);
      EXPECT_EQ(bv.input_index, rec.input_index);

      if (bv.raw[i].offset & kOwnedBit) {
        saw_heap = true;
      } else {
        saw_base = true;
      }
      EXPECT_EQ(DecodeSpan(bv, bv.raw[i]),
                std::string_view(rec.raw.data, rec.raw.size));

      EXPECT_EQ(bv.attr_count[i], rec.attribute_count);
      ASSERT_LE(bv.attr_begin[i] + bv.attr_count[i], bv.attribute_total);
      for (uint32_t a = 0; a < bv.attr_count[i]; ++a) {
        const fbmp_attr_span& as = bv.attributes[bv.attr_begin[i] + a];
        if (as.value.offset & kOwnedBit) {
          saw_heap = true;
        } else {
          saw_base = true;
        }
        fbmp_str k{}, v{};
        ASSERT_EQ(fbmp_results_attribute(r, global_idx, a, &k, &v), FBMP_OK);
        EXPECT_EQ(DecodeSpan(bv, as.key), std::string_view(k.data, k.size));
        EXPECT_EQ(DecodeSpan(bv, as.value), std::string_view(v.data, v.size));
      }
    }
  }

  EXPECT_EQ(global_idx, fbmp_results_count(r));
  EXPECT_TRUE(saw_base);
  EXPECT_TRUE(saw_heap);
  EXPECT_TRUE(saw_input0);
  EXPECT_TRUE(saw_input1);

  fbmp_results_destroy(r);
  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

TEST(CapiTest, ParseInputsMixed) {
  fbmp_context* ctx = fbmp_context_create(2);
  ASSERT_NE(ctx, nullptr);
  fbmp_session* s = nullptr;
  ASSERT_EQ(
      fbmp_session_create(ctx, "logfmt", nullptr, 0, nullptr, nullptr, &s),
      FBMP_OK);

  fbmp::test::TempDir dir;
  const std::string file_data =
      "ts=10 level=info msg=from_file_1\n"
      "ts=11 level=warn msg=from_file_2\n";
  const std::string file_path = dir.Write("plain.log", file_data);

  const std::string range_data =
      "ts=20 level=info msg=from_range_1\n"
      "ts=21 level=error msg=from_range_2\n";
  const std::string deflate_data =
      "ts=30 level=warn msg=from_deflate_1\n"
      "ts=31 level=info msg=from_deflate_2\n";
  const std::string stored_data = "ts=40 level=debug msg=from_stored_1\n";

  const std::string deflated = DeflateBytes(deflate_data);
  const uint32_t deflate_crc =
      libdeflate_crc32(0, deflate_data.data(), deflate_data.size());

  // Pack ranges (split in two), deflated, and stored into one archive file.
  std::string archive = std::string(128, 'X');
  const uint64_t r0_off = archive.size();
  const uint64_t r0_len = 17;  // Split mid-line across two extents.
  archive += range_data.substr(0, r0_len);
  archive += std::string(64, 'Y');
  const uint64_t r1_off = archive.size();
  const uint64_t r1_len = range_data.size() - r0_len;
  archive += range_data.substr(r0_len);
  archive += std::string(32, 'Z');
  const uint64_t def_off = archive.size();
  archive += deflated;
  const uint64_t sto_off = archive.size();
  archive += stored_data;

  const std::string archive_path = dir.Write("archive.bin", archive);

  const uint64_t range_offsets[] = {r0_off, r1_off};
  const uint64_t range_lengths[] = {r0_len, r1_len};

  fbmp_input_desc descs[4]{};
  descs[0].kind = FBMP_INPUT_FILE;
  descs[0].path = file_path.c_str();
  descs[0].source_id = 101;

  descs[1].kind = FBMP_INPUT_RANGES;
  descs[1].path = archive_path.c_str();
  descs[1].offsets = range_offsets;
  descs[1].lengths = range_lengths;
  descs[1].range_count = 2;
  descs[1].source_id = 202;

  descs[2].kind = FBMP_INPUT_COMPRESSED;
  descs[2].path = archive_path.c_str();
  descs[2].offset = def_off;
  descs[2].length = deflated.size();
  descs[2].codec = 1;  // deflate
  descs[2].uncompressed_size = deflate_data.size();
  descs[2].crc32 = deflate_crc;
  descs[2].source_id = 303;

  descs[3].kind = FBMP_INPUT_COMPRESSED;
  descs[3].path = archive_path.c_str();
  descs[3].offset = sto_off;
  descs[3].length = stored_data.size();
  descs[3].codec = 0;  // stored
  descs[3].uncompressed_size = stored_data.size();
  descs[3].crc32 = 0;  // skip check
  descs[3].source_id = 404;

  fbmp_results* r = fbmp_session_parse_inputs(s, descs, 4);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ(fbmp_results_status(r), FBMP_OK);
  ASSERT_EQ(fbmp_results_input_count(r), 4u);

  for (size_t i = 0; i < 4; ++i) {
    EXPECT_EQ(fbmp_results_input_status(r, i), FBMP_OK);
  }
  EXPECT_EQ(fbmp_results_input_matched(r, 0), 2u);
  EXPECT_EQ(fbmp_results_input_bytes(r, 0), file_data.size());
  EXPECT_EQ(fbmp_results_input_matched(r, 1), 2u);
  EXPECT_EQ(fbmp_results_input_bytes(r, 1), range_data.size());
  EXPECT_EQ(fbmp_results_input_matched(r, 2), 2u);
  EXPECT_EQ(fbmp_results_input_bytes(r, 2), deflate_data.size());
  EXPECT_EQ(fbmp_results_input_matched(r, 3), 1u);
  EXPECT_EQ(fbmp_results_input_bytes(r, 3), stored_data.size());

  ASSERT_EQ(fbmp_results_count(r), 7u);

  const uint32_t expected_inputs[] = {0, 0, 1, 1, 2, 2, 3};
  const char* expected_msgs[] = {
      "from_file_1",    "from_file_2",    "from_range_1", "from_range_2",
      "from_deflate_1", "from_deflate_2", "from_stored_1"};

  for (size_t i = 0; i < 7; ++i) {
    fbmp_record rec{};
    ASSERT_EQ(fbmp_results_get(r, i, &rec), FBMP_OK);
    EXPECT_EQ(rec.input_index, expected_inputs[i]);
    fbmp_str k{}, v{};
    ASSERT_EQ(fbmp_results_attribute(r, i, 1, &k, &v), FBMP_OK);
    EXPECT_EQ(std::string_view(k.data, k.size), "msg");
    EXPECT_EQ(std::string_view(v.data, v.size), expected_msgs[i]);
  }
  fbmp_results_destroy(r);

  // Empty count is allowed.
  fbmp_results* empty_r = fbmp_session_parse_inputs(s, nullptr, 0);
  ASSERT_NE(empty_r, nullptr);
  EXPECT_EQ(fbmp_results_status(empty_r), FBMP_OK);
  EXPECT_EQ(fbmp_results_count(empty_r), 0u);
  fbmp_results_destroy(empty_r);

  // Argument validation.
  EXPECT_EQ(fbmp_session_parse_inputs(nullptr, descs, 1), nullptr);
  EXPECT_EQ(fbmp_session_parse_inputs(s, nullptr, 1), nullptr);

  fbmp_input_desc bad{};
  bad.kind = FBMP_INPUT_FILE;
  bad.path = nullptr;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  bad = descs[0];
  bad.kind = 99;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  bad = descs[1];
  bad.offsets = nullptr;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  bad = descs[1];
  bad.lengths = nullptr;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  bad = descs[2];
  bad.codec = -1;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  bad = descs[2];
  bad.codec = 2;
  EXPECT_EQ(fbmp_session_parse_inputs(s, &bad, 1), nullptr);

  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

}  // namespace
