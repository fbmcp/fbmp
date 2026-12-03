// Author: Ioannis Brant-Ioannidis

/* The parser plugin ABI: a stable C interface for parsers that are built
 * apart from fbmp.
 *
 * Use it when a parser lives in its own .dll / .dylib / .so next to the
 * fbmp library, or is written in another language (C, C#, Python, ...).
 * Only C types and function pointers cross the boundary, so the plugin may
 * use any compiler, C++ standard library or C runtime. A plugin links to
 * nothing from fbmp: every host function it needs comes in fbmp_host_api.
 *
 * C++ authors should not use this header directly: fbmp/plugin_sdk.h
 * wraps it in the same LineParser<Impl> style as fbmp/parser.h.
 *
 * A plugin file exports one function:
 *
 *   FBMP_PLUGIN_EXPORT fbmp_status fbmp_plugin_init(
 *       const fbmp_host_api* host, fbmp_registrar* registrar) {
 *     fbmp_parser_vtable vt = {sizeof(vt)};
 *     vt.create = &my_create;
 *     vt.parse_block = &my_parse_block;
 *     return host->register_parser(registrar, "my", &vt, NULL);
 *   }
 *
 * Rules:
 *   - A parser instance (`self`) is immutable once created. parse_block and
 *     the other callbacks are called from many threads at once with the
 *     same `self`. Per-thread or per-input scratch goes into the states.
 *   - Whoever allocates frees: the host calls destroy() for `self`,
 *     destroy_state() for states, and release() for `user`.
 *   - No exception, longjmp or panic may leave a callback.
 *   - Every struct starts with struct_size. The host reads only the fields
 *     that fit in struct_size, so a plugin built against an older header
 *     keeps working with a newer host of the same FBMP_PLUGIN_ABI_VERSION.
 *   - Text given to begin(), set_raw() and add_attribute() must lie inside
 *     the block. Text the parser made itself goes through
 *     add_attribute_owned(), which copies it. */

#ifndef FBMP_INCLUDE_FBMP_PLUGIN_H_
#define FBMP_INCLUDE_FBMP_PLUGIN_H_

#include <stddef.h>
#include <stdint.h>

#include "fbmp/types_c.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The major version of this ABI. A host refuses plugins of another major
 * version (FBMP_UNSUPPORTED). */
#define FBMP_PLUGIN_ABI_VERSION 1u

/* Name of the function a plugin file exports. */
#define FBMP_PLUGIN_INIT_SYMBOL "fbmp_plugin_init"

#if defined(_WIN32)
#define FBMP_PLUGIN_EXPORT __declspec(dllexport)
#else
#define FBMP_PLUGIN_EXPORT __attribute__((visibility("default")))
#endif

/* Same bits as fbmp::FieldMask. */
#define FBMP_WANT_TIMESTAMP 1u
#define FBMP_WANT_ATTRIBUTES 2u

/* Same bits as fbmp::TimeFlags. */
#define FBMP_TIME_PRESENT 1u
#define FBMP_TIME_HAS_ZONE 2u
#define FBMP_TIME_YEAR_INFERRED 4u
#define FBMP_TIME_EPOCH 8u

/* Same values as fbmp::TimeFormat. */
typedef enum fbmp_time_format {
  FBMP_TIME_ISO8601 = 0,
  FBMP_TIME_RFC3164,
  FBMP_TIME_CLF,
  FBMP_TIME_EPOCH_SECONDS,
  FBMP_TIME_EPOCH_MILLIS,
  FBMP_TIME_EPOCH_MICROS,
  FBMP_TIME_EPOCH_NANOS,
  FBMP_TIME_EPOCH_AUTO,
  FBMP_TIME_AUTO
} fbmp_time_format;

/* What the engine asks of the parser for this request (fbmp::ParseSpec). */
typedef struct fbmp_parse_spec {
  uint32_t struct_size;
  uint32_t fields; /* FBMP_WANT_* bits: projection. */
  int32_t multiline;
  int32_t default_year;
  uint64_t max_record_bytes;
} fbmp_parse_spec;

/* What the engine needs to know about a parser (fbmp::ParserCaps). The
 * host fills the defaults before calling caps(). */
typedef struct fbmp_parser_caps {
  uint32_t struct_size;
  int32_t multiline;      /* Default 0. */
  int32_t splittable;     /* Default 1. */
  int32_t raw_field_text; /* Default 1. */
} fbmp_parser_caps;

/* A block of whole records (fbmp::Block). */
typedef struct fbmp_block {
  uint32_t struct_size;
  const char* begin;
  const char* end;
  /* Bytes in [end, readable_end) may be read but are not in the block. */
  const char* readable_end;
  uint64_t first_line;
  const fbmp_parse_spec* spec;
  void* thread_state; /* From new_thread_state(), or NULL. */
  void* input_state;  /* From begin_input(), or NULL. */
} fbmp_block;

/* Where a parser writes records; used only through fbmp_sink_api. */
typedef struct fbmp_sink fbmp_sink;

/* Same calls as fbmp::RecordSink. Begin a record, set its time and add
 * its attributes, then commit, commit_malformed or discard it. */
typedef struct fbmp_sink_api {
  uint32_t struct_size;
  void (*begin)(fbmp_sink* sink, const char* raw, size_t raw_size,
                uint64_t line);
  void (*set_raw)(fbmp_sink* sink, const char* raw, size_t raw_size);
  /* flags: FBMP_TIME_* bits; FBMP_TIME_PRESENT is added. */
  void (*set_time)(fbmp_sink* sink, int64_t ns, uint16_t flags);
  /* Key and value inside the block. */
  void (*add_attribute)(fbmp_sink* sink, const char* key, size_t key_size,
                        const char* value, size_t value_size);
  void (*add_attribute_owned)(fbmp_sink* sink, const char* key, size_t key_size,
                              int copy_key, const char* value,
                              size_t value_size, int copy_value);
  /* A key that stays unchanged while the parser runs (a literal): copied
   * once per batch instead of once per record. */
  void (*add_attribute_fixed_key)(fbmp_sink* sink, const char* key,
                                  size_t key_size, const char* value,
                                  size_t value_size, int copy_value);
  /* `pairs` key/value pairs, kv[2*i] the key and kv[2*i+1] the value, all
   * inside the block: one call per record instead of one per attribute. */
  void (*add_attributes)(fbmp_sink* sink, const fbmp_str* kv, size_t pairs);
  void (*mark_truncated)(fbmp_sink* sink);
  void (*commit)(fbmp_sink* sink);
  void (*commit_malformed)(fbmp_sink* sink);
  void (*discard)(fbmp_sink* sink);
  /* Non-zero when the parser should stop. */
  int (*stopped)(const fbmp_sink* sink);
} fbmp_sink_api;

/* A parser type: how to create instances and what they do. The host copies
 * the struct, so it may live on the stack. `self` is what create() made. */
typedef struct fbmp_parser_vtable {
  uint32_t struct_size;

  /* Required. Makes an instance from key/value settings, config[2*i] the
   * key and config[2*i+1] the value. `user` is the pointer given at
   * registration. */
  fbmp_status (*create)(void* user, const fbmp_str* config, size_t pairs,
                        void** self);
  /* Required. Parses every record of the block into the sink. */
  void (*parse_block)(const void* self, const fbmp_block* block,
                      const fbmp_sink_api* api, fbmp_sink* sink);

  /* Optional (NULL: the default). */
  void (*destroy)(void* self);
  void (*caps)(const void* self, fbmp_parser_caps* caps);
  /* Called once per input with its first bytes. May make an input state.
   * Sets *skip to the bytes before the first record (a header). */
  fbmp_status (*begin_input)(const void* self, const char* head,
                             size_t head_size, const fbmp_parse_spec* spec,
                             void** input_state, size_t* skip);
  void* (*new_thread_state)(const void* self);
  void (*destroy_state)(const void* self, void* state);
  /* Non-zero if the line (without "\r\n") starts a record. Only used when
   * caps.multiline is set. Runs on every line. */
  int (*is_record_start)(const void* self, const char* line, size_t size);
  /* Called with `user` once the type is unregistered and every parser
   * made from it is gone. Not called if registration failed: then the
   * caller still owns `user`. */
  void (*release)(void* user);
} fbmp_parser_vtable;

/* Where a plugin registers its parsers; used only through the host API. */
typedef struct fbmp_registrar fbmp_registrar;

/* What the host gives a plugin. */
typedef struct fbmp_host_api {
  uint32_t struct_size;
  uint32_t abi_version;     /* FBMP_PLUGIN_ABI_VERSION of the host. */
  const char* fbmp_version; /* "2.0.0". */

  /* Adds a parser type under `name`. FBMP_INVALID_ARGUMENT if the name is
   * taken or the vtable lacks a required function. */
  fbmp_status (*register_parser)(fbmp_registrar* registrar, const char* name,
                                 const fbmp_parser_vtable* vtable, void* user);

  /* fbmp::ParseTime: a timestamp at the start of the text. Returns non-zero
   * on success and fills ns, flags (FBMP_TIME_*, without PRESENT) and the
   * bytes used. Any out pointer may be NULL. */
  int (*parse_time)(const char* text, size_t size, fbmp_time_format format,
                    int default_year, int64_t* ns, uint16_t* flags,
                    size_t* consumed);
  /* fbmp::ParseUint64: a run of ASCII digits. */
  int (*parse_uint64)(const char* text, size_t size, uint64_t* out,
                      size_t* consumed);
} fbmp_host_api;

/* The function a plugin file exports as FBMP_PLUGIN_INIT_SYMBOL. Return a
 * non-OK status to refuse loading; everything it registered is removed. */
typedef fbmp_status (*fbmp_plugin_init_fn)(const fbmp_host_api* host,
                                           fbmp_registrar* registrar);

#ifdef __cplusplus
}
#endif

#endif /* FBMP_INCLUDE_FBMP_PLUGIN_H_ */
