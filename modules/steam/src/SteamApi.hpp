#pragma once
// The Steamworks flat C API, declared here (not from the SDK: its headers may not be redistributed) and loaded at run
// time from steam_api64.dll / libsteam_api.so / libsteam_api.dylib, which a game ships next to its executable.
// Only what modules/steam uses, with the SDK's own names, types and structure packing (Valve packs callback structs
// to 4 bytes on Linux / macOS and 8 on Windows). Checked against Steamworks SDK 1.65.
#include <cstdint>
#include <string>

#include "macro/core/DynamicLibrary.hpp"

namespace macro::steam {

using HSteamPipe = std::int32_t;
using HSteamUser = std::int32_t;
using SteamAPICall_t = std::uint64_t;

#if defined(_WIN32)
#pragma pack(push, 8)
#else
#pragma pack(push, 4)
#endif
struct CallbackMsg_t { HSteamUser hSteamUser; int iCallback; std::uint8_t* pubParam; int cubParam; };
struct SteamAPICallCompleted_t { SteamAPICall_t hAsyncCall; int iCallback; std::uint32_t cubParam; }; // 703
struct LobbyCreated_t { int eResult; std::uint64_t steamIDLobby; };                                    // 513
struct LobbyEnter_t { std::uint64_t steamIDLobby; std::uint32_t chatPermissions; bool locked; std::uint32_t chatRoomEnterResponse; }; // 504
struct LobbyMatchList_t { std::uint32_t lobbiesMatching; };                                            // 510
struct LeaderboardFindResult_t { std::uint64_t hLeaderboard; std::uint8_t found; };                    // 1104
struct LeaderboardScoresDownloaded_t { std::uint64_t hLeaderboard, hEntries; int entryCount; };        // 1105
struct LeaderboardScoreUploaded_t { std::uint8_t success; std::uint64_t hLeaderboard; std::int32_t score; std::uint8_t changed; int rankNew, rankPrevious; }; // 1106
struct LeaderboardEntry_t { std::uint64_t steamIDUser; std::int32_t globalRank, score, details; std::uint64_t hUGC; };
struct GameOverlayActivated_t { std::uint8_t active; bool userInitiated; std::uint32_t appID, overlayPID; }; // 331
struct CreateItemResult_t { int eResult; std::uint64_t publishedFileId; bool needsLegalAgreement; };   // 3403
struct SubmitItemUpdateResult_t { int eResult; bool needsLegalAgreement; std::uint64_t publishedFileId; }; // 3404
#pragma pack(pop)

/// SteamNetworkingIdentity: a type, a size and 128 bytes (a SteamID among them).
struct SteamNetworkingIdentity { int type; int cbSize; std::uint8_t data[128]; };
static_assert(sizeof(SteamNetworkingIdentity) == 136);
/// The start of SteamNetworkingMessage_t (the fields read here; the rest is Steam's).
struct SteamNetworkingMessage_t { void* data; int size; std::uint32_t conn; SteamNetworkingIdentity peer; };
struct SessionRequest_t { SteamNetworkingIdentity remote; }; // 1251

enum : int {
    kCallbackOverlay = 331, kCallbackLobbyEnter = 504, kCallbackLobbyMatchList = 510, kCallbackLobbyCreated = 513,
    kCallbackCallCompleted = 703, kCallbackLeaderboardFind = 1104, kCallbackLeaderboardDownloaded = 1105,
    kCallbackLeaderboardUploaded = 1106, kCallbackSessionRequest = 1251, kCallbackCreateItem = 3403, kCallbackSubmitItem = 3404,
};

/// Function pointers, by their flat API names. Interfaces are opaque (void*).
struct Api {
    DynamicLibrary lib;
    int (*InitFlat)(char* errMsg1024) = nullptr; // ESteamAPIInitResult: 0 = OK
    void (*Shutdown)() = nullptr;
    bool (*RestartAppIfNecessary)(std::uint32_t) = nullptr;
    void (*ManualDispatch_Init)() = nullptr;
    void (*ManualDispatch_RunFrame)(HSteamPipe) = nullptr;
    bool (*ManualDispatch_GetNextCallback)(HSteamPipe, CallbackMsg_t*) = nullptr;
    void (*ManualDispatch_FreeLastCallback)(HSteamPipe) = nullptr;
    bool (*ManualDispatch_GetAPICallResult)(HSteamPipe, SteamAPICall_t, void*, int, int, bool*) = nullptr;
    HSteamPipe (*GetHSteamPipe)() = nullptr;

    void* (*SteamUser)() = nullptr;
    void* (*SteamFriends)() = nullptr;
    void* (*SteamUtils)() = nullptr;
    void* (*SteamUserStats)() = nullptr;
    void* (*SteamRemoteStorage)() = nullptr;
    void* (*SteamMatchmaking)() = nullptr;
    void* (*SteamUGC)() = nullptr;
    void* (*SteamNetworkingMessages)() = nullptr;
    void* (*SteamApps)() = nullptr; ///< (optional: DLC ownership)
    bool (*Apps_BIsSubscribedApp)(void*, std::uint32_t) = nullptr;
    bool (*Apps_BIsDlcInstalled)(void*, std::uint32_t) = nullptr;

    std::uint64_t (*User_GetSteamID)(void*) = nullptr;
    const char* (*Friends_GetPersonaName)(void*) = nullptr;
    int (*Friends_GetFriendCount)(void*, int) = nullptr;
    std::uint64_t (*Friends_GetFriendByIndex)(void*, int, int) = nullptr;
    const char* (*Friends_GetFriendPersonaName)(void*, std::uint64_t) = nullptr;
    int (*Friends_GetFriendPersonaState)(void*, std::uint64_t) = nullptr;
    int (*Friends_GetMediumFriendAvatar)(void*, std::uint64_t) = nullptr;
    bool (*Friends_SetRichPresence)(void*, const char*, const char*) = nullptr;
    void (*Friends_ActivateGameOverlay)(void*, const char*) = nullptr;
    void (*Friends_ActivateGameOverlayToWebPage)(void*, const char*, int) = nullptr;
    void (*Friends_ActivateGameOverlayInviteDialog)(void*, std::uint64_t) = nullptr;
    bool (*Utils_GetImageSize)(void*, int, std::uint32_t*, std::uint32_t*) = nullptr;
    bool (*Utils_GetImageRGBA)(void*, int, std::uint8_t*, int) = nullptr;
    std::uint32_t (*Utils_GetAppID)(void*) = nullptr;
    bool (*Stats_SetAchievement)(void*, const char*) = nullptr;
    bool (*Stats_GetAchievement)(void*, const char*, bool*) = nullptr;
    bool (*Stats_SetStatInt32)(void*, const char*, std::int32_t) = nullptr;
    bool (*Stats_GetStatInt32)(void*, const char*, std::int32_t*) = nullptr;
    bool (*Stats_StoreStats)(void*) = nullptr;
    SteamAPICall_t (*Stats_FindOrCreateLeaderboard)(void*, const char*, int, int) = nullptr;
    SteamAPICall_t (*Stats_UploadLeaderboardScore)(void*, std::uint64_t, int, std::int32_t, const std::int32_t*, int) = nullptr;
    SteamAPICall_t (*Stats_DownloadLeaderboardEntries)(void*, std::uint64_t, int, int, int) = nullptr;
    bool (*Stats_GetDownloadedLeaderboardEntry)(void*, std::uint64_t, int, LeaderboardEntry_t*, std::int32_t*, int) = nullptr;
    std::int32_t (*Storage_GetFileCount)(void*) = nullptr;
    const char* (*Storage_GetFileNameAndSize)(void*, int, std::int32_t*) = nullptr;
    bool (*Storage_FileWrite)(void*, const char*, const void*, std::int32_t) = nullptr;
    std::int32_t (*Storage_FileRead)(void*, const char*, void*, std::int32_t) = nullptr;
    std::int32_t (*Storage_GetFileSize)(void*, const char*) = nullptr;
    std::int64_t (*Storage_GetFileTimestamp)(void*, const char*) = nullptr;
    SteamAPICall_t (*Mm_CreateLobby)(void*, int, int) = nullptr;
    SteamAPICall_t (*Mm_JoinLobby)(void*, std::uint64_t) = nullptr;
    void (*Mm_LeaveLobby)(void*, std::uint64_t) = nullptr;
    bool (*Mm_SetLobbyData)(void*, std::uint64_t, const char*, const char*) = nullptr;
    const char* (*Mm_GetLobbyData)(void*, std::uint64_t, const char*) = nullptr;
    int (*Mm_GetNumLobbyMembers)(void*, std::uint64_t) = nullptr;
    std::uint64_t (*Mm_GetLobbyMemberByIndex)(void*, std::uint64_t, int) = nullptr;
    SteamAPICall_t (*Mm_RequestLobbyList)(void*) = nullptr;
    std::uint64_t (*Mm_GetLobbyByIndex)(void*, int) = nullptr;
    std::uint32_t (*Ugc_GetNumSubscribedItems)(void*, bool) = nullptr;
    std::uint32_t (*Ugc_GetSubscribedItems)(void*, std::uint64_t*, std::uint32_t, bool) = nullptr;
    bool (*Ugc_GetItemInstallInfo)(void*, std::uint64_t, std::uint64_t*, char*, std::uint32_t, std::uint32_t*) = nullptr;
    SteamAPICall_t (*Ugc_CreateItem)(void*, std::uint32_t, int) = nullptr;
    std::uint64_t (*Ugc_StartItemUpdate)(void*, std::uint32_t, std::uint64_t) = nullptr;
    bool (*Ugc_SetItemTitle)(void*, std::uint64_t, const char*) = nullptr;
    bool (*Ugc_SetItemContent)(void*, std::uint64_t, const char*) = nullptr;
    SteamAPICall_t (*Ugc_SubmitItemUpdate)(void*, std::uint64_t, const char*) = nullptr;
    int (*Msg_SendMessageToUser)(void*, const SteamNetworkingIdentity&, const void*, std::uint32_t, int, int) = nullptr;
    int (*Msg_ReceiveMessagesOnChannel)(void*, int, SteamNetworkingMessage_t**, int) = nullptr;
    bool (*Msg_AcceptSessionWithUser)(void*, const SteamNetworkingIdentity&) = nullptr;
    bool (*Msg_CloseSessionWithUser)(void*, const SteamNetworkingIdentity&) = nullptr;
    void (*Identity_SetSteamID64)(SteamNetworkingIdentity*, std::uint64_t) = nullptr;
    std::uint64_t (*Identity_GetSteamID64)(SteamNetworkingIdentity*) = nullptr;
    void (*Message_Release)(SteamNetworkingMessage_t*) = nullptr;

    /// Opens the library and resolves every function; false (with `error`) when the library or a function is missing.
    bool Load(std::string& error);
};

} // namespace macro::steam
