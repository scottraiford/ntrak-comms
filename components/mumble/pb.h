#pragma once

// Minimal protobuf wire-format codec: just enough for the Mumble control
// messages this client speaks (varint, bool, string, bytes). No generated
// code, no build-time tooling, no allocation. Unknown fields are skipped.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;
    bool     overflow;
} pb_writer_t;

void   pb_w_init(pb_writer_t *w, uint8_t *buf, size_t cap);
void   pb_w_varint(pb_writer_t *w, uint32_t field, uint64_t v);
void   pb_w_bool(pb_writer_t *w, uint32_t field, bool v);
void   pb_w_bytes(pb_writer_t *w, uint32_t field, const void *data, size_t len);
void   pb_w_string(pb_writer_t *w, uint32_t field, const char *s);

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    bool           error;
} pb_reader_t;

typedef struct {
    uint32_t       field;
    uint32_t       wire;      // 0 varint, 1 fixed64, 2 length-delimited, 5 fixed32
    uint64_t       varint;    // wire 0
    const uint8_t *data;      // wire 1, 2, 5
    size_t         len;
} pb_field_t;

void pb_r_init(pb_reader_t *r, const uint8_t *data, size_t len);
bool pb_r_next(pb_reader_t *r, pb_field_t *f);          // false at end or on error
void pb_copy_string(char *dst, size_t cap, const pb_field_t *f);  // NUL-terminates, truncates
