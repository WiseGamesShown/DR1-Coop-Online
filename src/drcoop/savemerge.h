// Dead Rising save files (DeadRising_0N_Main): decoding and the co-op character merge.
//
// File format (writer 0x140332580): the raw data in 16-byte blocks, each followed by two u16 checksums,
// the byte sum and the alternating sum (+b0 -b1 +b2 ...). Not encrypted. Main: 0x63380 raw, 0x7C060 file.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace savefile {

constexpr size_t kMainRaw = 0x63380, kMainFile = 0x7C060;
constexpr size_t kPeopleCount = 0x6474, kPeople = 0x6DA0, kPersonSize = 0x15C0;  // the survivor records (raw)

// file (kMainFile bytes) -> raw (kMainRaw bytes). False if any block's checksums are wrong.
bool Decode(const uint8_t* file, uint8_t* raw);
// raw (kMainRaw bytes) -> file (kMainFile bytes).
void Encode(const uint8_t* raw, uint8_t* file);

// A host's save on a guest, before the game loads it: null when it is one the game could have written, else what is
// wrong. The game's loader takes the counts, sizes and class names below as they are (it only ever read its own files),
// so a made-up save could make it read past the save or build a character of the wrong class.
const char* HostSaveProblem(const uint8_t* raw);

// Copies the character from `from` into `into` (both raw): level, skill bits, PP totals and their
// copies, the kill counters, the inventory, the photo records and the player's own flags (unlocks, achievements but
// the shared play-time and ending ones, photographed subjects). Everything else (story, other flags, area, position,
// time) stays as in `into`.
void MergeCharacter(const uint8_t* from, uint8_t* into);
// The photo album's list in `into` (raw) becomes that of `own`, the save whose _Photo file the game reads next to it, or
// empty (null: no save of his own, an empty album).
void OwnAlbum(const uint8_t* own, uint8_t* into);
// Copies only the status, what the game-over screen's SAVE STATUS keeps: level and growth, skill bits, PP totals and
// their copies. The inventory, life, outfit, kill counters and photo records stay as in `into`.
void MergeStatus(const uint8_t* from, uint8_t* into);
// Makes the character in `raw` a New Game's: level 1 as the level manager's reset (0x140098610) leaves it, no PP, no
// growth, no kills, full life, no items, no photo records and no photographed-subject flags. Unlock bits, the
// unlock and achievement flags and the outfit stay as in `raw`.
void FreshCharacter(uint8_t* raw);
// A connected guest's save into a slot holding a save (as in 0.12: any of his slots, whichever he loaded and whatever
// world he plays): `slotFile` with the character of `dataFile` (the game's save data) merged in (MergeCharacter, or
// MergeStatus when `statusOnly`), encoded into `outFile`. `dataRaw` / `slotRaw` are kMainRaw scratch. False, with
// nothing in outFile, when either file does not decode.
bool MergeSaveFile(const uint8_t* dataFile, const uint8_t* slotFile, bool statusOnly, uint8_t* dataRaw, uint8_t* slotRaw,
                   uint8_t* outFile);

}  // namespace savefile
