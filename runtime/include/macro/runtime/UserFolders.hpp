#pragma once
// Where this app's per-user files live on the current OS (docs/research/UserDataPaths.md has the table and sources).
// Each folder becomes a URI scheme; game code only ever sees save://, config://, screenshots:// and friends.
#include <string>
#include <string_view>
#include "macro/core/FileSystem.hpp"

namespace macro {

struct UserFolders {
    std::string user;        ///< the app's data root                     user://
    std::string save;        ///< saves                                   save://
    std::string config;      ///< settings                                config://
    std::string cache;       ///< deletable (the OS may purge it)         cache://
    std::string logs;        ///< logs and other state                    logs://
    std::string mods;        ///< user-installed mods                     mods://
    std::string screenshots; ///< public: Pictures/<App>                  screenshots://
    std::string exports;     ///< public: Documents/<App>                 exports://
};

/// Turns a display name into a folder name: keeps letters, digits, spaces, '-', '_' and '.', drops the rest
/// ("Game 2: Bad Guy's Revenge!" -> "Game 2 Bad Guys Revenge"). On Linux the XDG convention is lower case with
/// dashes ("turbo-racers").
std::string FolderName(std::string_view name, bool xdgStyle);

/// The OS folders for `organization` / `app`. `portableRoot` non-empty = portable mode: everything under that
/// folder (USB sticks, development builds). Never fails: falls back to the portable layout if the OS gives
/// no home folder.
UserFolders ResolveUserFolders(std::string_view organization, std::string_view app, std::string_view portableRoot = {});

/// Mounts every folder above as a writable DirectoryMount (public ones marked FileVisibility::Public), skipping
/// schemes that are already mounted (the Web host mounts its own).
void MountUserFolders(VirtualFileSystem& files, const UserFolders& folders);

} // namespace macro
