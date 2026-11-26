#include "mumble_wire/pb.h"
#include <string.h>

static void put_varint(pb_writer_t *w, uint64_t v)
{
    uint8_t tmp[10];
    size_t n = 0;
    do {
        uint8_t b = v & 0x7f;
        v >>= 7;
        tmp[n++] = v ? (b | 0x80) : b;
    } while (v);
    if (w->len + n > w->cap) { w->overflow = true; return; }
    memcpy(w->buf + w->len, tmp, n);
    w->len += n;
}

void pb_w_init(pb_writer_t *w, uint8_t *buf, size_t cap)
{
    w->buf = buf; w->cap = cap; w->len = 0; w->overflow = false;
}

void pb_w_varint(pb_writer_t *w, uint32_t field, uint64_t v)
{
    put_varint(w, ((uint64_t)field << 3) | 0);
    put_varint(w, v);
}

void pb_w_bool(pb_writer_t *w, uint32_t field, bool v)
{
    pb_w_varint(w, field, v ? 1 : 0);
}

void pb_w_bytes(pb_writer_t *w, uint32_t field, const void *data, size_t len)
{
    put_varint(w, ((uint64_t)field << 3) | 2);
    put_varint(w, len);
    if (w->len + len > w->cap) { w->overflow = true; return; }
    memcpy(w->buf + w->len, data, len);
    w->len += len;
}

void pb_w_string(pb_writer_t *w, uint32_t field, const char *s)
{
    pb_w_bytes(w, field, s, strlen(s));
}

static bool get_varint(pb_reader_t *r, uint64_t *v)
{
    uint64_t res = 0;
    for (int shift = 0; shift < 64 && r->p < r->end; shift += 7) {
        uint8_t b = *r->p++;
        res |= (uint64_t)(b & 0x7f) << shift;
        if (!(b & 0x80)) { *v = res; return true; }
    }
    r->error = true;
    return false;
}

void pb_r_init(pb_reader_t *r, const uint8_t *data, size_t len)
{
    r->p = data; r->end = data + len; r->error = false;
}

bool pb_r_next(pb_reader_t *r, pb_field_t *f)
{
    if (r->error || r->p >= r->end) return false;
    uint64_t tag;
    if (!get_varint(r, &tag)) return false;
    f->field = (uint32_t)(tag >> 3);
    f->wire = (uint32_t)(tag & 7);
    f->varint = 0; f->data = NULL; f->len = 0;
    size_t need = 0;
    switch (f->wire) {
    case 0:
        return get_varint(r, &f->varint);
    case 1: need = 8; break;
    case 5: need = 4; break;
    case 2: {
        uint64_t n;
        if (!get_varint(r, &n)) return false;
        if (n > (uint64_t)(r->end - r->p)) { r->error = true; return false; }
        need = (size_t)n;
        break;
    }
    default:
        r->error = true;
        return false;
    }
    if ((size_t)(r->end - r->p) < need) { r->error = true; return false; }
    f->data = r->p; f->len = need; r->p += need;
    return true;
}

void pb_copy_string(char *dst, size_t cap, const pb_field_t *f)
{
    if (cap == 0) return;
    size_t n = f->len < cap - 1 ? f->len : cap - 1;
    memcpy(dst, f->data, n);
    dst[n] = 0;
}
