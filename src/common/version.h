// Shared by DRCoop.dll and DRCoopBot.exe: both ends of a session must agree on these.
#pragma once
#include <stdint.h>

constexpr uint32_t kDRCoopVersion = 0x00010100;                 // 1.1 (release 1.0 was 0x0D00); both players' numbers must match
constexpr const char* kGameBuild  = "Master Oct  6 2016 23:23:44";
