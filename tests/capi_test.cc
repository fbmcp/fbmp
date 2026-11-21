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

}  // namespace
