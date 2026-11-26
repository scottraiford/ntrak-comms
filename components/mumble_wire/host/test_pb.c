#include "check.h"
#include "mumble_wire/pb.h"
#include <string.h>

int main(void)
{
    uint8_t buf[128];
    pb_writer_t w;
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 300);
    pb_w_string(&w, 2, "hello");
    pb_w_bool(&w, 5, true);
    pb_w_varint(&w, 7, 1ULL << 40);
    uint8_t blob[16] = { 1, 2, 3 };
    pb_w_bytes(&w, 3, blob, sizeof blob);
    CHECK(!w.overflow);
    // field 1 varint 300 = 08 AC 02
    CHECK(buf[0] == 0x08 && buf[1] == 0xAC && buf[2] == 0x02);

    pb_reader_t r; pb_field_t f;
    pb_r_init(&r, buf, w.len);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 1 && f.wire == 0 && f.varint == 300);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 2 && f.wire == 2 && f.len == 5 && !memcmp(f.data, "hello", 5));
    char s[4]; pb_copy_string(s, sizeof s, &f); CHECK(!strcmp(s, "hel"));     // truncates, terminates
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 5 && f.varint == 1);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 7 && f.varint == (1ULL << 40));
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 3 && f.wire == 2 && f.len == 16 && f.data[2] == 3);
    CHECK(!pb_r_next(&r, &f)); CHECK(!r.error);

    // overflow is reported, not silently truncated
    uint8_t tiny[4];
    pb_w_init(&w, tiny, sizeof tiny);
    pb_w_string(&w, 1, "too long for four bytes");
    CHECK(w.overflow);

    // truncated length-delimited field is an error, not a read past the end
    uint8_t bad[] = { 0x12, 0x10, 'a', 'b' };
    pb_r_init(&r, bad, sizeof bad);
    CHECK(!pb_r_next(&r, &f)); CHECK(r.error);

    // unknown wire type is an error
    uint8_t bad2[] = { 0x0B };     // field 1, wire 3 (start group)
    pb_r_init(&r, bad2, sizeof bad2);
    CHECK(!pb_r_next(&r, &f)); CHECK(r.error);

    // fixed32 / fixed64 are skipped with the right widths
    uint8_t fixed[] = { 0x0D, 1, 2, 3, 4, 0x11, 1, 2, 3, 4, 5, 6, 7, 8, 0x18, 0x07 };
    pb_r_init(&r, fixed, sizeof fixed);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 1 && f.wire == 5 && f.len == 4);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 2 && f.wire == 1 && f.len == 8);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 3 && f.varint == 7);
    CHECK(!pb_r_next(&r, &f)); CHECK(!r.error);
    DONE();
}
