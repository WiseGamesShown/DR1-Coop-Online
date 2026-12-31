// On-screen text over the game's frame (Direct3D 11). The text is drawn with GDI into a texture and
// composited in IDXGISwapChain::Present: white text on a translucent dark box. The main box is centred below
// the HUD; the corner box sits at the bottom right (prompts such as a cutscene skip); the partner box, smaller, at
// the top right; the prompt box, centred above the game's own prompts; the ping, smallest, in the bottom left
// corner. Text is UTF-8.
#pragma once
#include "shot.h"

#include <stddef.h>
#include <stdint.h>

namespace overlay {

using LogFn = void (*)(const char* fmt, ...);
// Writes a slot and records it for undo (patchlog's LoggedWrite).
using WriteFn = bool (*)(void* at, const void* bytes, size_t len, bool code, const char* what);

// Hooks Present for every D3D11 swap chain in the process (through a throwaway swap chain's vtable).
// Call once from the main thread after the game has started (not from DllMain).
bool Install(LogFn log, WriteFn write);
// Releases every Direct3D object and d3dcompiler_47.dll (live reload, once the hooks are off and drained).
void Shutdown();

// The font of text drawn from now on (a string literal). Safe from any thread.
void SetFont(const char* face);
// Text to show; lines separated by '\n'. Empty hides the box. Safe from any thread.
void SetText(const char* text);
void SetCornerText(const char* text);
void SetPartnerText(const char* text);
// A context prompt ("[E] Revive") and where it sits: its bottom centre at (x, y), fractions of the screen's width
// and height (kept on the screen); x < 0: centred below the middle.
void SetPromptText(const char* text);
// The ping line in the bottom left corner, in a colour (0xRRGGBB). Empty hides it.
void SetPingText(const char* text, uint32_t rgb);
void SetPromptAnchor(float x, float y);
// Hides every box (the text is kept and shows again when unhidden). Safe from any thread.
void SetHidden(bool hidden);

// [Test] The next `frames` presented frames (1 to shot::kMaxBurst, one per Present), after the text is drawn, are saved
// as 24-bit BMPs in `dir` (ending in a backslash) under names[0..frames-1] (new files, at most shot::kMaxWidth wide);
// a frame not saved ends the burst. nullptr: requested; else why not (Present not hooked, the last request still
// pending, a path too long). Main thread.
const char* RequestShot(const wchar_t* dir, const char (*names)[shot::kNameMax], int frames);
// [Dev] Frames presented so far (Presents that are not tests), and the QueryPerformanceCounter value at the last one.
// Any thread. The public build counts nothing (0).
uint32_t PresentCount(uint64_t* lastQpc);

}  // namespace overlay
