#pragma once
#include <cstdint>
#include "qoh99_inputs.h"

namespace qoh99 { namespace vnet {

enum MsgType : uint32_t {
    MSG_INPUT  = 0,
    MSG_SEQ    = 1,
    MSG_SEED   = 2,
    MSG_SIDE   = 3,
    MSG_CHAT   = 4,
    MSG_PARAM5 = 5,
    MSG_CONFIG = 6,
    MSG_READY  = 7,
};

#pragma pack(push, 1)

struct InputMsg {
    uint32_t type;
    uint32_t packedInput;
    int16_t  syncPosX;
    int16_t  syncPosY;
};
static_assert(sizeof(InputMsg) == 12, "InputMsg must be 12 bytes on the wire");

struct ScalarMsg {
    uint32_t type;
    uint32_t field1;
    uint32_t field2;
};

struct ConfigHeader {
    uint32_t type;
    uint32_t cfg40;
    uint32_t cfg48;
    uint8_t  block20[20];
};
constexpr uint32_t kConfigWireSize   = 4232;
constexpr uint32_t kConfigBlockOff   = 3412;
constexpr uint32_t kConfigBlockSize  = 0x334;

#pragma pack(pop)

inline uint32_t buildInputWord(uint32_t logical, uint32_t frameSeq) {
    return qohPackGameplayInputForNet(logical, frameSeq);
}

}}
