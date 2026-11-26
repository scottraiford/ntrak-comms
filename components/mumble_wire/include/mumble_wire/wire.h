#pragma once

// Mumble's framing, the same at both ends of a connection: the control-channel
// message type ids (the 6-byte TCP frame is a big-endian u16 type and u32
// length), and the legacy voice packet layout that rides UDP or the
// UDPTunnel message:
//
//   header byte   type << 5 | target          (type 4 = Opus, 1 = ping)
//   session       mvarint, server-to-client only
//   sequence      mvarint, in 10 ms units
//   Opus header   mvarint: length | VOICE_LAST_BIT on a transmission's last frame
//   Opus data
//   (positional audio, three floats, may follow; nothing here sends or reads it)
//
// A server announcing protocol 1.4 or older keeps Mumble 1.5 clients on this
// layout rather than 1.5's protobuf voice packets.

enum {
    MT_VERSION = 0, MT_UDPTUNNEL = 1, MT_AUTHENTICATE = 2, MT_PING = 3, MT_REJECT = 4,
    MT_SERVERSYNC = 5, MT_CHANNELREMOVE = 6, MT_CHANNELSTATE = 7, MT_USERREMOVE = 8,
    MT_USERSTATE = 9, MT_BANLIST = 10, MT_TEXTMESSAGE = 11, MT_PERMISSIONDENIED = 12,
    MT_ACL = 13, MT_QUERYUSERS = 14, MT_CRYPTSETUP = 15, MT_CONTEXTACTIONMODIFY = 16,
    MT_CONTEXTACTION = 17, MT_USERLIST = 18, MT_VOICETARGET = 19, MT_PERMISSIONQUERY = 20,
    MT_CODECVERSION = 21, MT_USERSTATS = 22, MT_REQUESTBLOB = 23, MT_SERVERCONFIG = 24,
    MT_SUGGESTCONFIG = 25,
};

#define MUMBLE_FRAME_HDR   6          // u16 type, u32 length, both big-endian

#define VOICE_PING         1          // header type
#define VOICE_OPUS         4
#define VOICE_LAST_BIT     0x2000     // in the Opus length mvarint
#define VOICE_LEN_MASK     0x1fff
#define VOICE_TARGET_NORMAL   0       // talking to the channel
#define VOICE_TARGET_LOOPBACK 31      // the server sends it straight back
#define UDP_PING           (VOICE_PING << 5)
