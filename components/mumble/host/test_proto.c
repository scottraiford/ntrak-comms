#include "check.h"
#include "mumble_wire/pb.h"
#include "proto.h"
#include <string.h>

int main(void)
{
    uint8_t buf[256];

    // Authenticate round-trips through the generic reader with the right field numbers.
    size_t n = proto_encode_authenticate(buf, sizeof buf, "station-3", "secret", NULL, 0, true);
    CHECK(n > 0);
    pb_reader_t r; pb_field_t f;
    pb_r_init(&r, buf, n);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 1 && f.len == 9 && !memcmp(f.data, "station-3", 9));
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 2 && f.len == 6);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 5 && f.varint == 1);
    CHECK(!pb_r_next(&r, &f));
    // empty password is omitted, not sent as ""
    n = proto_encode_authenticate(buf, sizeof buf, "x", "", NULL, 0, true);
    pb_r_init(&r, buf, n);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 1);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 5);
    // access tokens: field 3, once per code; without a username, only the codes (a later Authenticate)
    static const char toks[2][MUMBLE_TOKEN_MAX] = { "yard", "east end" };
    n = proto_encode_authenticate(buf, sizeof buf, "x", NULL, toks, 2, true);
    pb_r_init(&r, buf, n);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 1);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 3 && f.wire == 2 && f.len == 4 && !memcmp(f.data, "yard", 4));
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 3 && f.len == 8 && !memcmp(f.data, "east end", 8));
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 5);
    n = proto_encode_authenticate(buf, sizeof buf, NULL, NULL, toks, 1, false);
    pb_r_init(&r, buf, n);
    CHECK(pb_r_next(&r, &f)); CHECK(f.field == 3 && f.len == 4);
    CHECK(!pb_r_next(&r, &f));
    CHECK(proto_encode_authenticate(buf, sizeof buf, NULL, NULL, toks, 0, false) == 0);   // an empty list: an empty message

    // Version
    n = proto_encode_version(buf, sizeof buf, 0x010204, "rel", "os", "osv");
    proto_version_t v;
    CHECK(proto_decode_version(buf, n, &v));
    CHECK(v.version == 0x010204 && !strcmp(v.release, "rel"));

    // ChannelState: partial update carries no name, and has_name says so.
    pb_writer_t w;
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 2); pb_w_varint(&w, 2, 1); pb_w_string(&w, 3, "Red");
    pb_w_varint(&w, 9, 0);   // position: unknown to us, skipped
    proto_channelstate_t cs;
    CHECK(proto_decode_channelstate(buf, w.len, &cs));
    CHECK(cs.channel_id == 2 && cs.has_parent && cs.parent == 1 && cs.has_name && !strcmp(cs.name, "Red"));
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 2); pb_w_varint(&w, 2, 0);
    CHECK(proto_decode_channelstate(buf, w.len, &cs));
    CHECK(cs.channel_id == 2 && cs.has_parent && !cs.has_name);
    // missing channel_id is rejected
    pb_w_init(&w, buf, sizeof buf);
    pb_w_string(&w, 3, "nameless");
    CHECK(!proto_decode_channelstate(buf, w.len, &cs));

    // UserState
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 7); pb_w_string(&w, 3, "Scott"); pb_w_varint(&w, 5, 1); pb_w_bool(&w, 9, true);
    proto_userstate_t us;
    CHECK(proto_decode_userstate(buf, w.len, &us));
    CHECK(us.session == 7 && us.has_name && !strcmp(us.name, "Scott") && us.has_channel && us.channel_id == 1);

    // ServerSync
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 9); pb_w_varint(&w, 2, 1920000); pb_w_string(&w, 3, "welcome");
    proto_serversync_t ss;
    CHECK(proto_decode_serversync(buf, w.len, &ss));
    CHECK(ss.has_session && ss.session == 9 && ss.max_bandwidth == 1920000 && !strcmp(ss.welcome, "welcome"));

    // CryptSetup: only 16-byte fields are accepted
    uint8_t key[16] = { 0xAA }, nonce[16] = { 0xBB };
    pb_w_init(&w, buf, sizeof buf);
    pb_w_bytes(&w, 1, key, 16); pb_w_bytes(&w, 3, nonce, 15);
    proto_cryptsetup_t cr;
    CHECK(proto_decode_cryptsetup(buf, w.len, &cr));
    CHECK(cr.has_key && cr.key[0] == 0xAA && !cr.has_server_nonce && !cr.has_client_nonce);

    // CodecVersion with the real server's alpha value (a negative int32 on the wire)
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 1, 18446744071562067979ULL); pb_w_varint(&w, 2, 0); pb_w_bool(&w, 3, true); pb_w_bool(&w, 4, true);
    proto_codecversion_t cv;
    CHECK(proto_decode_codecversion(buf, w.len, &cv));
    CHECK(cv.opus);

    // PermissionDenied
    pb_w_init(&w, buf, sizeof buf);
    pb_w_varint(&w, 2, 3); pb_w_string(&w, 4, "nope"); pb_w_varint(&w, 5, 1);
    proto_permissiondenied_t pd;
    CHECK(proto_decode_permissiondenied(buf, w.len, &pd));
    CHECK(pd.channel_id == 3 && pd.has_type && pd.type == 1 && !strcmp(pd.reason, "nope"));

    // userstate move
    n = proto_encode_userstate_move(buf, sizeof buf, 9, 2);
    CHECK(proto_decode_userstate(buf, n, &us));
    CHECK(us.session == 9 && us.has_channel && us.channel_id == 2 && !us.has_name);
    DONE();
}
