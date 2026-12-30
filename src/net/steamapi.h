// The flat exports of the game's steam_api64.dll that SteamTransport uses, as a table of function pointers looked up
// by name (transport.cpp steam::Get; never another copy of the DLL). The tests put a fake table in its place
// (DRCOOP_TESTS: SetTestApi), so the Steam paths run without Steam.
//
// Hand-declared from the Steamworks flat API of the DLL's time (2015-2016; no SDK in the repo): the first argument is
// the interface pointer; a CSteamID goes in by value as a 64-bit integer and comes back in RAX (checked against the
// DLL's disassembly for GetSteamID and the P2P calls; HasFriend follows the same declarations, unchecked).
#pragma once
#include <stdint.h>

namespace net {
namespace steam {

using SteamNetworkingFn = void* (*)();
using SteamUserFn = void* (*)();
using GetSteamIdFn = uint64_t (*)(void* user);
using SendP2PFn = bool (*)(void* net, uint64_t to, const void* data, uint32_t len, int sendType, int channel);
using IsP2PAvailableFn = bool (*)(void* net, uint32_t* size, int channel);
using ReadP2PFn = bool (*)(void* net, void* dest, uint32_t cap, uint32_t* size, uint64_t* from, int channel);
using AcceptFn = bool (*)(void* net, uint64_t user);
using CloseSessionFn = bool (*)(void* net, uint64_t user);
using AllowRelayFn = bool (*)(void* net, bool allow);
using SteamFriendsFn = void* (*)();
using SetRichPresenceFn = bool (*)(void* friends, const char* key, const char* value);
using GetPersonaNameFn = const char* (*)(void* friends);
using RegisterCallbackFn = void (*)(void* callback, int id);
using UnregisterCallbackFn = void (*)(void* callback);
using LoggedOnFn = bool (*)(void* user);
// P2PSessionState_t (SDK 1.3x, pack 8): the remote address after these fields is not read.
struct SessionState {
    uint8_t active, connecting, error, relay;
    int32_t bytesQueued, packetsQueued;
    uint32_t ip;
    uint16_t port;
};
using SessionStateFn = bool (*)(void* net, uint64_t user, SessionState* out);
// ISteamFriends::HasFriend (k_EFriendFlagImmediate = 4: real friends).
constexpr int kFriendFlagImmediate = 4;
using HasFriendFn = bool (*)(void* friends, uint64_t user, int flags);

struct Api {
    SteamNetworkingFn networking;
    SteamUserFn user;
    GetSteamIdFn getSteamId;
    SendP2PFn send;
    IsP2PAvailableFn available;
    ReadP2PFn read;
    AcceptFn accept;
    CloseSessionFn closeSession;
    AllowRelayFn allowRelay;
    SteamFriendsFn friends;              // optional (join through Steam, HasFriend)
    SetRichPresenceFn setRichPresence;   // optional
    GetPersonaNameFn getPersonaName;     // optional (the name over our Frank when the ini has none)
    RegisterCallbackFn registerCallback; // optional
    UnregisterCallbackFn unregisterCallback;  // optional (live reload needs it once a callback is registered)
    LoggedOnFn loggedOn;                 // optional (Status)
    SessionStateFn sessionState;         // optional (Status)
    HasFriendFn hasFriend;               // optional; a host with no SteamPeer needs it (friends only)
};

#ifdef DRCOOP_TESTS
// Tests only: Get() returns this table instead of the DLL's (nullptr: the DLL's again).
void SetTestApi(const Api* api);
#endif

}  // namespace steam
}  // namespace net
