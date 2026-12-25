#include "SteamApi.hpp"

namespace macro::steam {

bool Api::Load(std::string& error) {
    if (!DynamicLibrary::IsSupported()) { error = "no shared libraries on this platform"; return false; }
#if defined(_WIN32)
    const char* names[] = {"steam_api64.dll", "steam_api.dll"};
#elif defined(__APPLE__)
    const char* names[] = {"libsteam_api.dylib", "@executable_path/libsteam_api.dylib", "@executable_path/../Frameworks/libsteam_api.dylib"};
#else
    const char* names[] = {"libsteam_api.so", "./libsteam_api.so"};
#endif
    for (const char* n : names) { if (lib.Open(n)) { break; } }
    if (!lib.IsOpen()) { error = "the Steam API library is not next to the game (" + lib.LastError() + ")"; return false; }
    bool ok = true;
    auto get = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(lib.Symbol(name));
        if (!fn) { ok = false, error += std::string(error.empty() ? "missing: " : ", ") + name; }
    };
    get(InitFlat, "SteamAPI_InitFlat");
    get(Shutdown, "SteamAPI_Shutdown");
    get(RestartAppIfNecessary, "SteamAPI_RestartAppIfNecessary");
    get(ManualDispatch_Init, "SteamAPI_ManualDispatch_Init");
    get(ManualDispatch_RunFrame, "SteamAPI_ManualDispatch_RunFrame");
    get(ManualDispatch_GetNextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    get(ManualDispatch_FreeLastCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    get(ManualDispatch_GetAPICallResult, "SteamAPI_ManualDispatch_GetAPICallResult");
    get(GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    // Interface accessors (their versions are the SDK 1.65 ones; Steam keeps old versions working).
    get(SteamUser, "SteamAPI_SteamUser_v023");
    get(SteamFriends, "SteamAPI_SteamFriends_v018");
    get(SteamUtils, "SteamAPI_SteamUtils_v011");
    get(SteamUserStats, "SteamAPI_SteamUserStats_v013");
    get(SteamRemoteStorage, "SteamAPI_SteamRemoteStorage_v016");
    get(SteamMatchmaking, "SteamAPI_SteamMatchmaking_v009");
    get(SteamUGC, "SteamAPI_SteamUGC_v021");
    get(SteamNetworkingMessages, "SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
    get(User_GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    get(Friends_GetPersonaName, "SteamAPI_ISteamFriends_GetPersonaName");
    get(Friends_GetFriendCount, "SteamAPI_ISteamFriends_GetFriendCount");
    get(Friends_GetFriendByIndex, "SteamAPI_ISteamFriends_GetFriendByIndex");
    get(Friends_GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    get(Friends_GetFriendPersonaState, "SteamAPI_ISteamFriends_GetFriendPersonaState");
    get(Friends_GetMediumFriendAvatar, "SteamAPI_ISteamFriends_GetMediumFriendAvatar");
    get(Friends_SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence");
    get(Friends_ActivateGameOverlay, "SteamAPI_ISteamFriends_ActivateGameOverlay");
    get(Friends_ActivateGameOverlayToWebPage, "SteamAPI_ISteamFriends_ActivateGameOverlayToWebPage");
    get(Friends_ActivateGameOverlayInviteDialog, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog");
    get(Utils_GetImageSize, "SteamAPI_ISteamUtils_GetImageSize");
    get(Utils_GetImageRGBA, "SteamAPI_ISteamUtils_GetImageRGBA");
    get(Utils_GetAppID, "SteamAPI_ISteamUtils_GetAppID");
    get(Stats_SetAchievement, "SteamAPI_ISteamUserStats_SetAchievement");
    get(Stats_GetAchievement, "SteamAPI_ISteamUserStats_GetAchievement");
    get(Stats_SetStatInt32, "SteamAPI_ISteamUserStats_SetStatInt32");
    get(Stats_GetStatInt32, "SteamAPI_ISteamUserStats_GetStatInt32");
    get(Stats_StoreStats, "SteamAPI_ISteamUserStats_StoreStats");
    get(Stats_FindOrCreateLeaderboard, "SteamAPI_ISteamUserStats_FindOrCreateLeaderboard");
    get(Stats_UploadLeaderboardScore, "SteamAPI_ISteamUserStats_UploadLeaderboardScore");
    get(Stats_DownloadLeaderboardEntries, "SteamAPI_ISteamUserStats_DownloadLeaderboardEntries");
    get(Stats_GetDownloadedLeaderboardEntry, "SteamAPI_ISteamUserStats_GetDownloadedLeaderboardEntry");
    get(Storage_GetFileCount, "SteamAPI_ISteamRemoteStorage_GetFileCount");
    get(Storage_GetFileNameAndSize, "SteamAPI_ISteamRemoteStorage_GetFileNameAndSize");
    get(Storage_FileWrite, "SteamAPI_ISteamRemoteStorage_FileWrite");
    get(Storage_FileRead, "SteamAPI_ISteamRemoteStorage_FileRead");
    get(Storage_GetFileSize, "SteamAPI_ISteamRemoteStorage_GetFileSize");
    get(Storage_GetFileTimestamp, "SteamAPI_ISteamRemoteStorage_GetFileTimestamp");
    get(Mm_CreateLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    get(Mm_JoinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    get(Mm_LeaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    get(Mm_SetLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    get(Mm_GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    get(Mm_GetNumLobbyMembers, "SteamAPI_ISteamMatchmaking_GetNumLobbyMembers");
    get(Mm_GetLobbyMemberByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyMemberByIndex");
    get(Mm_RequestLobbyList, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    get(Mm_GetLobbyByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    get(Ugc_GetNumSubscribedItems, "SteamAPI_ISteamUGC_GetNumSubscribedItems");
    get(Ugc_GetSubscribedItems, "SteamAPI_ISteamUGC_GetSubscribedItems");
    get(Ugc_GetItemInstallInfo, "SteamAPI_ISteamUGC_GetItemInstallInfo");
    get(Ugc_CreateItem, "SteamAPI_ISteamUGC_CreateItem");
    get(Ugc_StartItemUpdate, "SteamAPI_ISteamUGC_StartItemUpdate");
    get(Ugc_SetItemTitle, "SteamAPI_ISteamUGC_SetItemTitle");
    get(Ugc_SetItemContent, "SteamAPI_ISteamUGC_SetItemContent");
    get(Ugc_SubmitItemUpdate, "SteamAPI_ISteamUGC_SubmitItemUpdate");
    get(Msg_SendMessageToUser, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    get(Msg_ReceiveMessagesOnChannel, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    get(Msg_AcceptSessionWithUser, "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    get(Msg_CloseSessionWithUser, "SteamAPI_ISteamNetworkingMessages_CloseSessionWithUser");
    get(Identity_SetSteamID64, "SteamAPI_SteamNetworkingIdentity_SetSteamID64");
    get(Identity_GetSteamID64, "SteamAPI_SteamNetworkingIdentity_GetSteamID64");
    get(Message_Release, "SteamAPI_SteamNetworkingMessage_t_Release");
    // optional (older runtimes name the interface differently; without it DLC is simply not owned)
    SteamApps = reinterpret_cast<void* (*)()>(lib.Symbol("SteamAPI_SteamApps_v009"));
    if (!SteamApps) { SteamApps = reinterpret_cast<void* (*)()>(lib.Symbol("SteamAPI_SteamApps_v008")); }
    Apps_BIsSubscribedApp = reinterpret_cast<bool (*)(void*, std::uint32_t)>(lib.Symbol("SteamAPI_ISteamApps_BIsSubscribedApp"));
    Apps_BIsDlcInstalled = reinterpret_cast<bool (*)(void*, std::uint32_t)>(lib.Symbol("SteamAPI_ISteamApps_BIsDlcInstalled"));
    if (!ok) { lib.Close(); }
    return ok;
}

} // namespace macro::steam
