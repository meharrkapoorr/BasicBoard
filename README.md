# basicboard

a small terminal dashboard written in C++. the planner borrows its vertical
time grid from japanese paper planners. it keeps a local calendar, tasks and
notes together, with shortcuts for searching the web and checking mail.

the planner works offline. search and google sync use official APIs when set
up, and links open in your browser. there’s no telemetry or AI service.

![basicboard showing an example day in the terminal](assets/terminal-preview.png)

[original terminal capture](assets/terminal-preview.txt)

## download

The release workflow packages macOS 15+ (Apple Silicon and Intel),
Windows x64 and Linux x86-64 builds. Extract the archive and run
`./bin/basicboard` from a terminal, or `.\bin\basicboard.exe` on Windows.
The Linux build targets Ubuntu 24.04 and uses the system libcurl, SQLite
and OpenSSL 3 libraries. The macOS binaries ship without Apple notarization.

## build

use CMake 3.24+, a C++20 compiler, SQLite 3.35+, libcurl 7.85+ and OpenSSL 3.
CMake can fetch pinned versions of FTXUI and nlohmann/json if needed.

- Debian or Ubuntu — install `build-essential cmake libsqlite3-dev libcurl4-openssl-dev libssl-dev`.
- macOS — install Xcode command line tools and `brew install cmake curl sqlite openssl@3`.
  Set `CMAKE_PREFIX_PATH="$(brew --prefix curl):$(brew --prefix sqlite)"` and
  `OPENSSL_ROOT_DIR="$(brew --prefix openssl@3)"` in the shell if CMake selects older libraries.
- Windows — use Visual Studio 2022, CMake and vcpkg with `curl`, `sqlite3` and
  `openssl` for `x64-windows`. Pass `-A x64 -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`
  when configuring. The executable is `build/Release/basicboard.exe` with the Visual Studio generator.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
./build/basicboard
```

## use

press `:` to type a command, `Tab` to complete it, or `↑` and `↓` to recall
commands. `F1` opens help. `F2` to `F7` cover the planner, search, inbox, tasks,
notes and system panel. `Esc` returns to the planner and `q` exits.

- `plan tomorrow`, `plan week`, `plan full` for 24 hours and `plan hours` for your
  configured hours. Use `←` / `→` for dates and `↑` / `↓` or `PgUp` / `PgDn` for time.
- `add 14:00 16:00 Physics`, `all-day Lab day`, `move 3 15:00`, `resize 3 17:00`.
  On the planner `j` / `k` selects a block, `n` starts a block at the top visible
  time, and `e`, `m`, `r` or `d` prepares an edit, move, resize or delete.
- `category 3 study` adds a category. For overnight blocks use
  `YYYY-MM-DD@HH:MM` where needed. `import path.ics` and `export path.ics` accept quoted paths.
- `search black holes`, `open 3`, `copy 3`, `history clear`. With no terminal
  provider, press Enter on the labelled browser fallback to search Google.
- `task add Read chapter 5`, `task add due tomorrow Email the lab`, `task done 2`.
  Tasks are organized by date. Unfinished deadlines also show up when overdue.
- `note new lab`, `note append lab Measure twice`, `note list`. Use `e` in a
  note to edit the Markdown file with your regular editor.

copy [config.toml.example](config.toml.example) to the path printed by
`basicboard --config-path`. `settings` shows the config and data paths.
Linux uses the XDG config and data locations. macOS uses `~/Library/Application Support/BasicBoard`,
and Windows uses `%LOCALAPPDATA%\BasicBoard`. `BASICBOARD_HOME` overrides both
paths for an isolated profile. Notes are ordinary Markdown files in the data
directory. Calendar blocks, tasks and opt-out search history are in SQLite.

## optional connections

**personal instagram.** Run `instagram` or pick **Open Instagram Direct in
browser** under `inbox` to open your existing web inbox. On Linux, you can
also mirror personal Instagram notifications, including DM alerts, from a
paired Android phone. Grant KDE Connect notification access on Android,
enable Instagram in its **Send notifications** settings, and enable **Receive
notifications** on the desktop. On the desktop, run
`kdeconnect-cli --list-available --id-only`. Put the phone's ID in
`instagram.device` in the example config and restart Basic Board in the same
Linux desktop session. Basic Board reads up to five recent Instagram alerts
through `busctl` and keeps them in memory. Open `inbox` or run
`instagram refresh` to refresh on demand.
Set `instagram.refresh_seconds = 0` to turn off scheduled refresh. Set
`notifications.previews = false` to hide notification text.
[KDE Connect notification sync](https://userbase.kde.org/KDEConnect#Send_Notifications)

**terminal search.** Set `web.provider = "brave"` and save your API key with
`basicboard --set-secret brave`. Existing Google Custom Search JSON API
customers can set `web.provider = "google"` and `web.google_engine_id`, then
run `basicboard --set-secret google-key`. Google closed that API to new
customers and plans to discontinue it January 1, 2027.
[Brave Web Search](https://api-dashboard.search.brave.com/documentation/services/web-search)
· [Google Custom Search](https://developers.google.com/custom-search/v1/overview)

**google calendar and gmail.** In Google Cloud, enable the APIs you want,
configure the consent screen and create a **Desktop app** OAuth client.
Add your account as a test user if the app is still in Testing. Set the
client ID in `google.client_id` and run `basicboard --set-secret google-client-secret`.
In Basic Board, run `auth calendar` or `auth gmail` and finish consent in a
browser on the same computer. `sync` pulls a read-only snapshot of your
primary calendar from seven days ago through 45 days ahead and reads the
Gmail inbox’s unread thread count and up to five unread threads. Gmail uses
sender, timestamp and optional subject metadata. `auth forget calendar`
removes the local connection and cached Calendar blocks. Use your Google
account settings to revoke access on Google's side.
[Google desktop OAuth](https://developers.google.com/identity/protocols/oauth2/native-app)
· [Gmail API](https://developers.google.com/workspace/gmail/api/reference/rest)

`--set-secret` prompts without echo and saves to Keychain, Windows Credential
Manager or Linux Secret Service. On Linux, install `libsecret-tools` for
`secret-tool` and use an unlocked desktop keyring. `wl-copy` or `xclip` provides
the Linux clipboard. Set `web.browser` to an executable to override the OS
default. With a Chromium-family executable and `dedicated_browser = true`,
Basic Board reuses a separate browser profile when supported.

## limits and todo

- Calendar sync is read-only and covers the primary calendar. Terminal
  search and Google account setup need your own credentials.
- `.ics` handles one-off timed, overnight and all-day events. It skips
  recurrence and named zones unavailable in the C++ time-zone database.
  Timed blocks are stored and exported as local wall-clock times.
- Instagram phone mirroring shows notifications Android delivers. It has no
  unread counts, conversation history, or reply controls. Selecting an
  alert opens Instagram Direct in your browser. Meta's messaging API
  covers professional accounts. [Meta Instagram Messaging](https://developers.facebook.com/documentation/business-messaging/instagram-messaging)
- Discord personal DMs are unsupported. [Discord account automation](https://support.discord.com/hc/en-us/articles/115002192352-Automated-User-Accounts-Self-Bots)
- For now, the next gaps are recurring calendar imports, more calendar
  sources, and hands-on testing on macOS and Windows. CI includes build
  jobs for all three platforms.

[benchmarks and test details](PERFORMANCE.md)

## license

[MIT](LICENSE). [third-party notices](THIRD_PARTY_NOTICES.md).
