// Author: Ioannis Brant-Ioannidis

#include <gtest/gtest.h>

#include "fbmp/fbmp_c.h"

extern "C" int fbmp_capi_smoke(void);

namespace {

TEST(CapiTest, Smoke) { EXPECT_EQ(fbmp_capi_smoke(), 0); }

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
  EXPECT_EQ(fbmp_results_input_seen(r, 0), 5u);
  EXPECT_EQ(fbmp_results_input_matched(r, 0), 2u);
  EXPECT_EQ(fbmp_results_input_malformed(r, 0), 0u);
  EXPECT_EQ(fbmp_results_input_bytes_skipped(r, 0), 0u);
  EXPECT_EQ(fbmp_results_input_seen(r, 1), 0u);  // Bad index.
  EXPECT_EQ(fbmp_results_input_bytes(nullptr, 0), 0u);
  fbmp_results_destroy(r);

  fbmp_session_destroy(s);
  fbmp_context_destroy(ctx);
}

}  // namespace
