// Shared by DRCoop.dll and DRCoopBot.exe: both ends of a session must agree on these.
#pragma once
#include <stdint.h>

constexpr uint32_t kDRCoopVersion = 0x00000D00;                 // release 1.0 (0.13 while in development); both players' numbers must match, never shown
constexpr const char* kGameBuild  = "Master Oct  6 2016 23:23:44";
