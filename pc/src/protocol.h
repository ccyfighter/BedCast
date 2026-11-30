#pragma once
#include <cstdint>

constexpr uint16_t BEDCAST_PORT = 38900;
constexpr size_t MAX_UDP_PAYLOAD = 1300;

enum PacketType : uint8_t {
    PKT_DISCOVER_REQ = 0x01,
    PKT_DISCOVER_RSP = 0x02,
    PKT_START_STREAM = 0x03,
    PKT_HEARTBEAT    = 0x04,
    PKT_STOP_STREAM  = 0x05,
    PKT_REQ_IDR      = 0x06,
    PKT_VIDEO_CHUNK  = 0x10,
    PKT_AUDIO_PACKET = 0x20
};

#pragma pack(push, 1)
struct StartStreamPacket {
    uint8_t type;         // 0x03
    uint16_t width;       // network byte order
    uint16_t height;      // network byte order
    uint8_t fps;
    uint16_t bitrateKbps; // network byte order
};

struct VideoChunkHeader {
    uint8_t type;         // 0x10
    uint32_t frameId;     // network byte order
    uint16_t chunkIdx;    // network byte order
    uint16_t totalChunks; // network byte order
    uint8_t flags;        // bit 0: isKeyFrame
    uint16_t payloadLen;  // network byte order
    uint16_t reserved;
};

struct AudioPacketHeader {
    uint8_t type;         // 0x20
    uint32_t seq;         // network byte order
    uint16_t payloadLen;  // network byte order
    uint8_t reserved;
};
#pragma pack(pop)
