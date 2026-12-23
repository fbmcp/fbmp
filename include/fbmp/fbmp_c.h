// Author: Ioannis Brant-Ioannidis

/* fbmp C API: a thin layer over the C++ API for C, C#, Python and others.
 *
 *   fbmp_context* ctx = fbmp_context_create(0);
 *   fbmp_filter* f = fbmp_filter_attribute("level", 1, "warn", 4, 1);
 *   fbmp_session* s = NULL;
 *   const char* cfg[] = {"pattern", "%{ts} %{level} %{msg}"};
 *   fbmp_session_create(ctx, "pattern", cfg, 1, f, NULL, &s);
 *   fbmp_results* r = fbmp_session_parse_file(s, "app.log", 7);
 *   for (size_t i = 0; i < fbmp_results_count(r); ++i) {
 *     fbmp_record rec;
 *     fbmp_results_get(r, i, &rec);   // rec.timestamp_ns, rec.raw ...
 *     for (size_t a = 0; a < rec.attribute_count; ++a) {
 *       fbmp_str key, value;
 *       fbmp_results_attribute(r, i, a, &key, &value);
 *     }
 *   }
 *   fbmp_results_destroy(r); fbmp_session_destroy(s);
 *   fbmp_filter_destroy(f); fbmp_context_destroy(ctx);
 *
 * Strings in records are not NUL-terminated: use data and size. They stay
 * valid until the results are destroyed. */

#ifndef FBMP_INCLUDE_FBMP_FBMP_C_H_
#define FBMP_INCLUDE_FBMP_FBMP_C_H_

#include <stddef.h>
#include <stdint.h>

#include "fbmp/export.h"
#include "fbmp/plugin.h"
#include "fbmp/types_c.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct fbmp_context fbmp_context;
typedef struct fbmp_filter fbmp_filter;
typedef struct fbmp_session fbmp_session;
typedef struct fbmp_results fbmp_results;
typedef struct fbmp_stream fbmp_stream;

/* Same values as fbmp::Action. */
typedef enum fbmp_action {
  FBMP_CONTINUE = 0,
  FBMP_SKIP_REST_OF_INPUT,
  FBMP_STOP_GROUP,
  FBMP_STOP_ALL
} fbmp_action;

typedef struct fbmp_record {
  int64_t timestamp_ns;
  uint16_t time_flags; /* fbmp::TimeFlags; bit 0: has a time. */
  uint8_t flags;       /* fbmp::RecordFlags. */
  fbmp_str raw;
  uint64_t byte_offset;
  uint64_t line_number;
  uint32_t input_index;
  uint32_t attribute_count;
} fbmp_record;

/* Same as fbmp::Encoding. */
typedef enum fbmp_encoding {
  FBMP_ENCODING_AUTO = 0,
  FBMP_ENCODING_UTF8,
  FBMP_ENCODING_UTF16LE,
  FBMP_ENCODING_UTF16BE,
  FBMP_ENCODING_WINDOWS_1250,
  FBMP_ENCODING_WINDOWS_1251,
  FBMP_ENCODING_WINDOWS_1252,
  FBMP_ENCODING_WINDOWS_1253,
  FBMP_ENCODING_WINDOWS_1254,
  FBMP_ENCODING_WINDOWS_1255,
  FBMP_ENCODING_WINDOWS_1256,
  FBMP_ENCODING_WINDOWS_1257,
  FBMP_ENCODING_WINDOWS_1258,
  FBMP_ENCODING_ISO_8859_1,
  FBMP_ENCODING_ISO_8859_2,
  FBMP_ENCODING_ISO_8859_7,
  FBMP_ENCODING_ISO_8859_15
} fbmp_encoding;

typedef struct fbmp_options {
  int copy_strings;     /* Default 0. */
  int line_numbers;     /* Default 1. */
  int multiline;        /* Default 1. */
  int keep_malformed;   /* Default 0. */
  int assume_sorted;    /* Default 0. */
  int default_year;     /* 0: current year. */
  uint64_t max_records; /* 0: no limit. */
  int encoding;         /* fbmp_encoding. Default FBMP_ENCODING_AUTO. */
} fbmp_options;

FBMP_API void fbmp_options_init(fbmp_options* options);
FBMP_API const char* fbmp_version(void);
FBMP_API const char* fbmp_status_name(fbmp_status status);
FBMP_API int fbmp_attest(const uint8_t nonce[32], uint8_t out_mac[64]);

/* threads: 0 means the number of performance cores. */
FBMP_API fbmp_context* fbmp_context_create(int threads);

typedef struct fbmp_context_options {
  int threads;                /* 0: the number of performance cores. */
  uint64_t memory_budget;     /* 0: memory_budget_percent of RAM, at most
                                 max_memory_budget. */
  int max_cpu_percent;        /* 1-100; 0 means 100. */
  int memory_budget_percent;  /* 1-100; 0 means 75. */
  uint64_t max_memory_budget; /* 0 means 16 GB. */
  const char* license_path;   /* Optional explicit license file path (UTF-8). */
  const char* license_text;   /* Optional raw FBM1 token text (UTF-8). */
} fbmp_context_options;

typedef struct fbmp_license_info {
  uint32_t size;
  int32_t state;         /* fbmp_license_state */
  int32_t usable;        /* Non-zero when valid, expiring soon, or in grace. */
  int32_t in_grace;      /* Non-zero during grace period. */
  int32_t expiring_soon; /* Non-zero within warn_days of expiration. */
  int32_t status;        /* FBMP_OK or FBMP_LICENSE_*. */
  int32_t max_major;
  int64_t expires_at;    /* UTC epoch seconds; 0 = perpetual. */
  int64_t grace_ends_at; /* UTC epoch seconds; 0 = none/perpetual. */
  char customer[128];
  char license_id[64];
} fbmp_license_info;

FBMP_API void fbmp_context_options_init(fbmp_context_options* options);
/* options may be NULL (all defaults). */
FBMP_API fbmp_context* fbmp_context_create_with(
    const fbmp_context_options* options);
/* The resolved values, after defaults and clamping. */
FBMP_API int fbmp_context_threads(const fbmp_context* ctx);
FBMP_API uint64_t fbmp_context_memory_budget(const fbmp_context* ctx);
FBMP_API int fbmp_context_max_cpu_percent(const fbmp_context* ctx);
FBMP_API fbmp_status fbmp_context_license_info(const fbmp_context* ctx,
                                               fbmp_license_info* out);
FBMP_API fbmp_status fbmp_verify_license(const char* token,
                                         fbmp_license_info* out);
FBMP_API void fbmp_context_destroy(fbmp_context* ctx);

/* Filters. Combinators copy their arguments; destroy every filter. */
FBMP_API fbmp_filter* fbmp_filter_all(void);
FBMP_API fbmp_filter* fbmp_filter_time_range(int64_t from_ns, int64_t to_ns);
FBMP_API fbmp_filter* fbmp_filter_none(void);
/* text_op: 0 contains, 1 equals, 2 prefix, 3 exists. On the raw record. */
FBMP_API fbmp_filter* fbmp_filter_text(int text_op, const char* value,
                                       size_t value_size, int case_insensitive);
/* The same on the value of the attribute `key` ("" if it is missing). */
FBMP_API fbmp_filter* fbmp_filter_attribute(const char* key, int text_op,
                                            const char* value,
                                            size_t value_size,
                                            int case_insensitive);
/* key: an attribute, or NULL for the raw record. */
FBMP_API fbmp_filter* fbmp_filter_regex(const char* key, const char* pattern,
                                        int case_insensitive);
FBMP_API fbmp_filter* fbmp_filter_and(const fbmp_filter* a,
                                      const fbmp_filter* b);
FBMP_API fbmp_filter* fbmp_filter_or(const fbmp_filter* a,
                                     const fbmp_filter* b);
FBMP_API fbmp_filter* fbmp_filter_not(const fbmp_filter* a);
FBMP_API void fbmp_filter_destroy(fbmp_filter* f);

/* config: key/value pairs, config[2*i] the key and config[2*i+1] the value.
 * filter and options may be NULL. */
FBMP_API fbmp_status fbmp_session_create(
    fbmp_context* ctx, const char* parser_name, const char* const* config,
    size_t config_pairs, const fbmp_filter* filter, const fbmp_options* options,
    fbmp_session** out);
/* The same with match tags: up to 63 more filters, tested on every record
 * next to `filter`. A record is kept when `filter` or any tag passes. Its
 * tag mask (fbmp_results_batch_tags, fbmp_results_tag_mask) has bit 0 set
 * when `filter` passed and bit k when tags[k - 1] passed. tags may be NULL
 * when tag_count is 0; then this is fbmp_session_create. The tags are
 * copied. */
FBMP_API fbmp_status fbmp_session_create_tagged(
    fbmp_context* ctx, const char* parser_name, const char* const* config,
    size_t config_pairs, const fbmp_filter* filter,
    const fbmp_filter* const* tags, size_t tag_count,
    const fbmp_options* options, fbmp_session** out);
/* An explain session, for a workflow sandbox only, never for production
 * parsing (fbmp::Session::CreateExplain). Every record is kept: its tag
 * mask says what it passed (0: nothing), and each of the probe_count
 * probes (at most 4096) sets one bit of the record's probe words
 * (fbmp_results_batch_probes). No prefilter; assume_sorted is ignored;
 * malformed records are kept with mask 0. probes may be NULL when
 * probe_count is 0. record_limit (0: none): the session delivers at most
 * that many records in all, of any mask, over every parse and stream; the
 * batch where it is reached is cut there and the request stops as with
 * max_records. */
FBMP_API fbmp_status fbmp_session_create_explain(
    fbmp_context* ctx, const char* parser_name, const char* const* config,
    size_t config_pairs, const fbmp_filter* filter,
    const fbmp_filter* const* tags, size_t tag_count,
    const fbmp_filter* const* probes, size_t probe_count, uint64_t record_limit,
    const fbmp_options* options, fbmp_session** out);
/* The number of probes of an explain session (0 for any other). */
FBMP_API size_t fbmp_session_probe_count(const fbmp_session* s);
/* 1 for an explain session, else 0. */
FBMP_API int fbmp_session_is_explain(const fbmp_session* s);
/* The number of match tags of the session (0 without tags). */
FBMP_API size_t fbmp_session_tag_count(const fbmp_session* s);
FBMP_API void fbmp_session_destroy(fbmp_session* s);

/* Parsers. These change the global registry that fbmp_session_create()
 * looks names up in.
 *
 * Adds a parser type written against fbmp/plugin.h from this process (C,
 * C#, Python, ...). The vtable is copied. On success fbmp owns `user` and
 * calls vtable->release(user) when the type is gone. */
FBMP_API fbmp_status fbmp_register_parser(const char* name,
                                          const fbmp_parser_vtable* vtable,
                                          void* user);
/* The host functions a plugin gets in fbmp_plugin_init(), for parsers
 * registered from this process that want them (fbmp::plugin::ParseTime
 * of fbmp/plugin_sdk.h: set fbmp::plugin::HostSlot() to this first).
 * Its register_parser is not used here. */
FBMP_API const fbmp_host_api* fbmp_plugin_host(void);
/* Removes a parser type; sessions already made keep working. */
FBMP_API fbmp_status fbmp_unregister_parser(const char* name);
/* 1 if a parser type of that name is registered, else 0. */
FBMP_API int fbmp_parser_exists(const char* name);

/* Plugin files (.dll / .dylib / .so, see fbmp/plugin.h). */
typedef struct fbmp_plugin fbmp_plugin;
/* Loads one plugin file (UTF-8 path) and registers its parsers, all or
 * nothing. */
FBMP_API fbmp_status fbmp_plugin_load(const char* path, fbmp_plugin** out);
/* Loads every "fbmp_*" plugin file in a folder, all or nothing. One handle
 * covers them all. */
FBMP_API fbmp_status fbmp_plugin_load_dir(const char* dir, fbmp_plugin** out);
/* The parser names the plugin added. index < count; else NULL. */
FBMP_API size_t fbmp_plugin_parser_count(const fbmp_plugin* p);
FBMP_API const char* fbmp_plugin_parser_name(const fbmp_plugin* p,
                                             size_t index);
/* Removes the plugin's parsers and frees the handle. The file stays loaded
 * while sessions made from its parsers live. */
FBMP_API void fbmp_plugin_unload(fbmp_plugin* p);

/* Parsing. Each call returns results to destroy, also on errors. */
FBMP_API fbmp_results* fbmp_session_parse_file(const fbmp_session* s,
                                               const char* path,
                                               uint64_t source_id);
FBMP_API fbmp_results* fbmp_session_parse_files(const fbmp_session* s,
                                                const char* const* paths,
                                                size_t count);
/* The bytes must stay valid while the results live, unless copy_strings. */
FBMP_API fbmp_results* fbmp_session_parse_memory(const fbmp_session* s,
                                                 const char* name,
                                                 const void* data, size_t size,
                                                 uint64_t source_id);
/* ranges: offsets[i], lengths[i] in the archive file. */
FBMP_API fbmp_results* fbmp_session_parse_ranges(
    const fbmp_session* s, const char* archive_path, const uint64_t* offsets,
    const uint64_t* lengths, size_t count, uint64_t source_id);
/* codec: 0 stored, 1 deflate. crc32: 0 to skip the check. */
FBMP_API fbmp_results* fbmp_session_parse_compressed(
    const fbmp_session* s, const char* archive_path, uint64_t offset,
    uint64_t length, int codec, uint64_t uncompressed_size, uint32_t crc32,
    uint64_t source_id);

typedef enum fbmp_input_kind {
  FBMP_INPUT_FILE = 0,
  FBMP_INPUT_RANGES = 1,
  FBMP_INPUT_COMPRESSED = 2
} fbmp_input_kind;

typedef struct fbmp_input_desc {
  int kind;                   /* fbmp_input_kind */
  const char* path;           /* file path or archive path */
  const uint64_t* offsets;    /* FBMP_INPUT_RANGES: offsets[range_count] */
  const uint64_t* lengths;    /* FBMP_INPUT_RANGES: lengths[range_count] */
  size_t range_count;         /* FBMP_INPUT_RANGES */
  uint64_t offset;            /* FBMP_INPUT_COMPRESSED */
  uint64_t length;            /* FBMP_INPUT_COMPRESSED */
  int codec;                  /* FBMP_INPUT_COMPRESSED: 0 stored, 1 deflate */
  uint64_t uncompressed_size; /* FBMP_INPUT_COMPRESSED */
  uint32_t crc32;             /* FBMP_INPUT_COMPRESSED: 0 to skip check */
  uint64_t source_id;
} fbmp_input_desc;

FBMP_API fbmp_results* fbmp_session_parse_inputs(const fbmp_session* s,
                                                 const fbmp_input_desc* inputs,
                                                 size_t count);

/* Streams. */
FBMP_API fbmp_stream* fbmp_stream_open(const fbmp_session* s, const char* name,
                                       uint64_t source_id);
FBMP_API fbmp_action fbmp_stream_feed(fbmp_stream* st, const void* data,
                                      size_t size, uint64_t offset, int last);
/* Ends the stream and destroys it; returns its results. */
FBMP_API fbmp_results* fbmp_stream_finish(fbmp_stream* st);
/* Drops the stream and everything it parsed. */
FBMP_API void fbmp_stream_abort(fbmp_stream* st);

/* Zero-copy columnar batch view. */
typedef struct fbmp_span {
  uint32_t offset; /* bit 31 set: offset in heap; clear: offset in base */
  uint32_t length;
} fbmp_span;

typedef struct fbmp_attr_span {
  fbmp_span key;
  fbmp_span value;
} fbmp_attr_span;

typedef struct fbmp_batch_view {
  size_t count; /* <= 4096 */
  uint32_t input_index;
  const int64_t* timestamps_ns;     /* [count] */
  const uint16_t* time_flags;       /* [count] */
  const uint8_t* record_flags;      /* [count] */
  const fbmp_span* raw;             /* [count] */
  const uint64_t* byte_offsets;     /* [count] */
  const uint64_t* line_numbers;     /* [count] */
  const uint32_t* attr_begin;       /* [count] */
  const uint32_t* attr_count;       /* [count] */
  const fbmp_attr_span* attributes; /* [attribute_total] */
  size_t attribute_total;
  const char* base; /* unowned span buffer */
  const char* heap; /* owned span buffer */
} fbmp_batch_view;

/* Results. */
FBMP_API fbmp_status fbmp_results_status(const fbmp_results* r);
FBMP_API size_t fbmp_results_count(const fbmp_results* r);
FBMP_API fbmp_status fbmp_results_get(const fbmp_results* r, size_t index,
                                      fbmp_record* out);
FBMP_API fbmp_status fbmp_results_attribute(const fbmp_results* r, size_t index,
                                            size_t attribute, fbmp_str* key,
                                            fbmp_str* value);
FBMP_API size_t fbmp_results_batch_count(const fbmp_results* r);
FBMP_API fbmp_status fbmp_results_batch(const fbmp_results* r,
                                        size_t batch_index,
                                        fbmp_batch_view* out);
/* The tag masks of a batch, one per record ([count] of its view), or NULL
 * when the session has no tags or batch_index is bad. Bit 0: the filter
 * passed; bit k: tag k - 1 passed. */
FBMP_API const uint64_t* fbmp_results_batch_tags(const fbmp_results* r,
                                                 size_t batch_index);
/* Explain sessions: the probe bits of a batch, *words per record ([count *
 * *words] of its view; bit k % 64 of word k / 64: probe k passed). NULL and
 * *words = 0 for other sessions, an empty batch or a bad batch_index. */
FBMP_API const uint64_t* fbmp_results_batch_probes(const fbmp_results* r,
                                                   size_t batch_index,
                                                   size_t* words);
/* The tag mask of one record: 1 when the session has no tags, 0 for a bad
 * index. */
FBMP_API uint64_t fbmp_results_tag_mask(const fbmp_results* r, size_t index);
FBMP_API size_t fbmp_results_input_count(const fbmp_results* r);
FBMP_API fbmp_status fbmp_results_input_status(const fbmp_results* r,
                                               size_t input);
FBMP_API uint64_t fbmp_results_input_matched(const fbmp_results* r,
                                             size_t input);
/* Per-input counters. Each returns 0 for a bad index. */
/* Bytes of the input (before UTF-16 is turned into UTF-8). */
FBMP_API uint64_t fbmp_results_input_bytes(const fbmp_results* r, size_t input);
/* Records the parser read, matched or not. */
FBMP_API uint64_t fbmp_results_input_seen(const fbmp_results* r, size_t input);
/* Records the parser could not read. */
FBMP_API uint64_t fbmp_results_input_malformed(const fbmp_results* r,
                                               size_t input);
/* Bytes never parsed (prefilter, sorted input). */
FBMP_API uint64_t fbmp_results_input_bytes_skipped(const fbmp_results* r,
                                                   size_t input);
/* Records kept only because a match tag passed (not counted as matched). */
FBMP_API uint64_t fbmp_results_input_tagged(const fbmp_results* r,
                                            size_t input);
FBMP_API void fbmp_results_destroy(fbmp_results* r);

#ifdef __cplusplus
}
#endif

#endif /* FBMP_INCLUDE_FBMP_FBMP_C_H_ */
