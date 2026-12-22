#pragma once
#include <cstdint>
#include <cstddef>

namespace qoh99 { namespace fld {

constexpr size_t kFighterSize     = 0x5FC;

constexpr size_t kFi_ChildPtr     = 164;
constexpr size_t kFi_Facing       = 170;
constexpr size_t kFi_PlayerIndex  = 172;
constexpr size_t kFi_CharId       = 174;
constexpr size_t kFi_MoveSel      = 0xAE;
constexpr size_t kFi_ControlLock  = 1400;
constexpr size_t kFi_PairedPtr    = 1436;

constexpr size_t kCmd_DirRing     = 8;
constexpr size_t kCmd_DirHold     = 136;
constexpr size_t kCmd_DirHead     = 264;
constexpr size_t kCmd_BtnRing     = 268;
constexpr size_t kCmd_BtnHold     = 332;
constexpr size_t kCmd_BtnHead     = 396;
constexpr size_t kCmd_MinSize     = 0x1B4;
constexpr size_t kCmd_SaveSize    = 0x200;

}}
