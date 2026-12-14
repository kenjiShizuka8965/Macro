# Where games keep user files — per platform (5 Dec 2026)

## Desktop conventions (sources: Microsoft KNOWNFOLDERID, freedesktop basedir spec 0.8, Apple File System
Programming Guide, SDL_GetPrefPath docs)

| Kind | Windows | macOS | Linux (XDG) |
|---|---|---|---|
| Saves | `FOLDERID_SavedGames` = `%USERPROFILE%\Saved Games\<Org>\<App>` (Vista+, made for this) | `~/Library/Application Support/<App>/saves` | `$XDG_DATA_HOME/<app>/saves` (default `~/.local/share`) |
| Config | `FOLDERID_RoamingAppData\<Org>\<App>` | `~/Library/Application Support/<App>/config` (Preferences/ is for NSUserDefaults plists) | `$XDG_CONFIG_HOME/<app>` (default `~/.config`) |
| Cache (deletable) | `FOLDERID_LocalAppData\<Org>\<App>\cache` | `~/Library/Caches/<App>` (system may purge) | `$XDG_CACHE_HOME/<app>` (default `~/.cache`) |
| Logs / state | `LocalAppData\...\logs` | `~/Library/Logs/<App>` | `$XDG_STATE_HOME/<app>` (default `~/.local/state`) |
| Mods | `Documents\My Games\<App>\mods` is common; we use `LocalAppData\...\mods` | `Application Support/<App>/mods` | `$XDG_DATA_HOME/<app>/mods` |
| Screenshots (user-visible) | `FOLDERID_Pictures\<App>` | `~/Pictures/<App>` | `$(xdg-user-dir PICTURES)/<app>` from `~/.config/user-dirs.dirs`, else `~/Pictures` |

Rules from the specs: XDG variables must be absolute — relative values are ignored; Apple says Caches may be deleted
by the system; SDL insists org/app names never change once shipped and avoid punctuation (they become folder
names). Many games misuse Documents; Microsoft's dedicated Saved Games folder exists since Vista.

**Portable mode** (USB stick, dev builds): everything under `<exe dir>/user/` when `--portable` is passed or a file
named `portable.txt` sits next to the executable. Dev builds of Turbo Racers keep today's behaviour this way.

## Web

| Store | Size | API | Verdict |
|---|---|---|---|
| localStorage | ~5 MB, strings only | synchronous, blocks main thread, not in workers | small settings only (web.dev says avoid) |
| IndexedDB | quota = share of disk | async, binary (Blob/ArrayBuffer), main + workers | **saves/config/cache** |
| OPFS | same quota | async; sync handles only in workers; Baseline since Mar 2023; secure context | later, large caches |
| Download (Blob + `<a download>`) | n/a | user-visible file in Downloads | **public files**: screenshots, exports |
| File System Access `showSaveFilePicker` | n/a | Chromium only, user permission | optional "Save as…" where available |

Storage is "best effort" (evictable) unless `navigator.storage.persist()` is granted. Private browsing wipes it.

Design consequence: C++ needs synchronous reads, browsers give async storage → a **write-through mirror**:
an in-memory mount filled from IndexedDB before the engine starts, every write updates memory immediately and
queues an async IndexedDB put (same idea as Emscripten's IDBFS, without its explicit sync calls). localStorage is the
fallback when IndexedDB is unavailable (e.g. some file:// contexts), base64-encoded, small files only.

## Internal vs public files (the user's generalisation)

- *Internal* = only the game reads it back (saves, config, cache, mods): hidden app folders; IndexedDB on the Web.
- *Public* = the person takes it elsewhere (screenshots, exported replays, photos): Pictures/Documents on desktop;
  a **download** on the Web. URI schemes encode this: `save:// config:// cache:// mods:// logs://` internal,
  `screenshots:// exports://` public. `picked://` = files the person chose in an open/save dialog.

## File dialogs

- tinyfiledialogs (zlib, single C file) — current v3.21.2 is only on SourceForge, which this sandbox cannot reach
  (the GitHub mirror is v2.9.3 from 2017). nativefiledialog-extended (zlib) links GTK or D-Bus portals on Linux.
- Decision: our own thin backends, same approach tinyfd uses: Win32 `IFileOpenDialog/IFileSaveDialog` (COM),
  macOS `NSOpenPanel/NSSavePanel` (.mm, untested here), Linux `zenity` then `kdialog` subprocesses (zenity uses the
  desktop portal on Flatpak/Steam Deck), Web `<input type=file>` + download (or `showSaveFilePicker`).
  API is callback-based because the Web cannot block.
