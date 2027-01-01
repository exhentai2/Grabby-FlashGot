# FlashGot

[![Download nightly build](https://img.shields.io/badge/download-nightly-blue)](https://nightly.link/benzBrake/Grabby-FlashGot/workflows/nightly.yml/master/FlashGot-nightly.zip)

This program is forked from the native application that comes with the [Grabby addon](https://github.com/pouriap/Grabby).

This program is a communication bridge between the addon and other applications on the computer such as download managers and yt-dlp.

### Releases

Push a tag with a `v` prefix and three or four numeric components to build a Release package automatically:

```powershell
git tag v0.60.1.0
git push origin v0.60.1.0
```

The release build extracts the version from the tag and writes it into `FlashGot.exe`: `v0.60.1.0` becomes Windows file and product version `0.60.1.0`; a three-component tag such as `v1.2.3` becomes Windows file version `1.2.3.0` and product version `1.2.3`. Prerelease and build suffixes such as `v1.2.3-rc.1+build.2` are preserved in the product version. Each numeric component must be between 0 and 65535.

The package contains `FlashGot.exe`, a UTF-8 `VERSION` file recording the complete release tag, this README, the project license, and the JSON examples for download jobs and downloader lists.

Push changes to the source or project files to build the latest nightly package automatically. Download it using the badge above.

### File-based JSON protocol

The executable keeps the existing stdin protocol (including an explicit `-` argument, which reads the job JSON from stdin for callers that pipe JSON) and also supports callers that cannot use stdin or stdout:

```text
FlashGot.exe --list-json <output-file>
FlashGot.exe --job-json <input-file>
```

`--list-json` writes the downloader availability list. `--job-json` reads the same job JSON that was previously sent through stdin. JSON files are UTF-8 without a BOM. Both commands return `0` on success and a non-zero exit code when the file cannot be read or written, the JSON cannot be parsed, or a downloader call fails.

[FlashGot-job-template.json](./FlashGot-job-template.json) contains a complete job object that callers can copy and populate:

```json
{
  "dmName": "Internet Download Manager",
  "optype": 0,
  "referer": "https://example.com/download-page",
  "dlpageReferer": "https://example.com/download-page",
  "dlpageCookies": "",
  "useragent": "Mozilla/5.0",
  "dlcount": 1,
  "links": [
    {
      "url": "https://example.com/files/example.zip",
      "desc": "Example download",
      "cookies": "",
      "postdata": "",
      "filename": "example.zip",
      "extension": "zip"
    }
  ]
}
```

All fields shown above are required; string fields may be empty. `dmName` must exactly match the name of an available downloader returned by `--list-json`, and `dlcount` must equal the number of objects in `links`. `optype` is `0` for one link, `1` for a selection, `2` for all links, or `3` for a quiet download.

An optional top-level `directory` string (absolute path) asks the downloader to save the job to that folder instead of its configured default. FluxDown receives it as the `dir` option of `aria2.addUri`; Ghost Downloader receives it as `--folder`. Other downloaders ignore the field, and when it is absent or empty the downloaders keep using their own default folder.

[FlashGot-downloader-list-example.json](./FlashGot-downloader-list-example.json) shows the downloader list written by `--list-json` (the actual entries depend on the installed applications):

```json
[
  { "name": "Internet Download Manager", "available": true },
  {
    "name": "Free Download Manager",
    "available": false,
    "error": "BAD - unexpected unknown error!"
  }
]
```

The `error` property is present only when `available` is `false`. `--job-json` does not write a response JSON file: use its process exit code for success or failure, and read stderr for the failure message.

It is based on `FlashGot.exe` which was part of the FlashGot addon. It has been updated to work with the latest versions of download managers and also support for new download managers has been added to it.

The application is written in C++. It was originally built with Visual Studio 2012 and has since been migrated to Visual Studio 2017 (`v141_xp` toolset) targeting Windows XP compatibility.

### Currently supported and tested download managers are as follows:

AB Download Manager 1.9.2 (**HTTP API**)

BitComet 2.1.0（⚠️ Cookie passing not supported）

Download Accelerator Plus 10 (⚠️ not recommended — official website is no longer accessible)

Download Accelerator Manager 5.6 (**new!**)

Download Master 7.3 (**native messaging**)

EagleGet 1.2 (**new!**)

FlareGet 4.8 (**updated**)

FluxDown (**aria2-compatible HTTP API, auto-start**)

Free Download Manager 5&6 (**new!**)

Free Download Manager 3

GetGo 6.2 (**new!**)

[GetRight 6.5 (**legacy command-line integration**)](#getright-integration)

Ghost Downloader 4.7.3 (**ghd CLI, auto-start**)

GigaGet 1.0.0.23

Mister 0.6.1 (**automation API, auto-start**)

Internet Download Accelerator 6.19

Internet Download Manager

Mass Downloader 3.9

ReGet Deluxe 5.2 (**updated**)

wxDownload Fast 0.6.0

Xtreme Download Manager 7.2 (**updated**)

XDown 2.0.9.5 (**native messaging**)

Thunder 25.0.6.1188 (**new!**)

### Portable downloader paths (FlashGot.ini)

An optional `FlashGot.ini` placed next to `FlashGot.exe` points FlashGot at portable installations that are not registered with Windows:

```ini
[Downloaders]
FluxDown=D:\Greensoft\FluxDown-portable
Ghost Downloader=D:\Greensoft\Ghost-Downloader
```

Only **FluxDown**, **Ghost Downloader**, and **Mister** read `FlashGot.ini`; every other downloader ignores the file and keeps its own automatic detection. Values may be either the installation folder or the executable path; keys match the downloader names shown in the downloader list (case-insensitive). Entries are optional: a missing or empty entry falls back to automatic detection. The file may be UTF-8 (with or without BOM), UTF-16 LE with BOM, or ANSI; lines starting with `;` or `#` are comments.

### Bundled DownloadPlus user script

The release package also includes `downloadPlus_Fx136.uc.js`, a locally modified copy of the DownloadPlus user script (originally from benzBrake's FirefoxCustomize) that pairs with this FlashGot build:

- reworks the download dialog: removes the `下载器另存为` ("downloader save as") and `保存到` ("save to") buttons, hides the native "save file" option and offers a bottom `保存文件` ("save file") button instead, and preselects the FlashGot option when a downloader is available;
- finds FlashGot in the profile's `chrome\UserTools\` folder under either name — `FlashGot.exe` (the release package name) or `grabby_flashgot.exe` (a renamed copy) — with `userChromeJS.downloadPlus.flashgotPath` taking precedence when it points to an existing file;
- does not use the `ctypes` module (whose path changed in Firefox 163), so the same script works on older and newer Firefox builds;
- invokes `FlashGot.exe --job-json <file>` directly instead of piping the job through PowerShell, saving a process launch per download and keeping the job JSON UTF-8 end to end.

Install it into the Firefox profile's `chrome\userChromeJS\` folder and restart Firefox.

### GetRight integration

GetRight uses its legacy `togetright.exe` command-line integration. GET links,
referers, and cookies are supported; POST download data is rejected explicitly.
GetRight 6.5 Free cannot download HTTPS URLs. It is still reported as available
when installed because availability detection only verifies the GetRight
installation and integration executable, not URL protocol support.

### AB Download Manager integration

AB Download Manager is detected from its per-user application registration, its uninstall registration, or the standard `%LOCALAPPDATA%\ABDownloadManager` installation directory. FlashGot queries `ABDownloadManager.exe --get-integration-port` instead of assuming a fixed API port. If AB Download Manager is not running, FlashGot starts it with `--start-if-not-started` and waits for the integration API to become ready.

The integration sends single and batch GET downloads to AB Download Manager's local `/add` API. It preserves the download page, referrer, cookies, User-Agent, and selected filename. Quiet FlashGot jobs are added and started silently. AB Download Manager's API does not accept POST request bodies, so jobs containing POST data fail with an explicit error instead of silently dropping the data.

### FluxDown integration

FluxDown is detected from the `FluxDown` entry in `FlashGot.ini`, its uninstall registration (`InstallLocation` / `DisplayIcon`), `%LOCALAPPDATA%\Programs\FluxDown`, or `%ProgramFiles%\FluxDown`. FlashGot submits the links through FluxDown's own Native Messaging host (`fluxdown-nmh.exe`, the same channel its browser extension uses): one framed `download` / `batch_download` message carries the URLs with their filename, save folder, referrer, cookies, and User-Agent. **No API service switch has to be enabled** — the channel bypasses the HTTP gateway entirely, and it works for portable copies as well. If FluxDown is not running, FlashGot starts `fluxdown-agent.exe --autostart` through the shell (so the app keeps its tray icon) and waits for the host to report it ready; otherwise the host itself launches the app.

Instead of starting the download right away, FluxDown opens its quick download dialog with everything pre-filled; the download starts when it is confirmed there. The dialog behavior is governed by FluxDown's own "免打扰下载" preference — with it enabled the download starts silently instead. Jobs containing POST data fail with an explicit error (the channel carries GET captures only).

### Ghost Downloader integration

Ghost Downloader is detected from the `Ghost Downloader` entry in `FlashGot.ini`, then from its `ghostdownloader://` protocol handler registration (`Software\Classes\ghostdownloader\shell\open\command`). FlashGot submits each link through Ghost Downloader's aria2 RPC compatibility endpoint (`POST http://127.0.0.1:<port>/jsonrpc`, default port 16800), preserving the selected filename (`out`), folder (`dir`), referrer, cookies, and User-Agent. The port and token are read from GhostDownloader's `UserConfig.json` (portable copies keep it next to the executable; installed copies in `%APPDATA%\GhostDownloader`).

Two Ghost Downloader settings are required for dialog mode, and FlashGot reports which one to change when they are off: **Aria2 RPC compatibility** must be enabled, and the task-window option (`EnableRaiseWindowWhenReceiveMsg`, on by default) makes Ghost Downloader open its task draft dialog — pre-filled with everything above — instead of downloading immediately. If Ghost Downloader is not running, FlashGot starts it through the shell and waits for the RPC port. Jobs containing POST data fail with an explicit error.

### Mister (Mister Download Manager) integration

Mister is the display name of Mister Download Manager (https://github.com/anefzaoui/misterdownloadmanager). It is detected from the `Mister` entry in `FlashGot.ini`, then from its uninstall registration (an `InstallLocation` or `DisplayIcon` containing `misterdownloadmanager`). Portable copies write nothing to the registry, so they need the `FlashGot.ini` entry. FlashGot invokes the bundled CLI `misterdownloadmanager-cli.exe add <url>` once per link with `--json`, passing the folder (`-o`), the selected filename (`-f`), the referrer (`-r`), the User-Agent (`--user-agent`), and the cookies (`-c`). The app's Download File Info dialog opens with those values pre-filled (start the download now, download later, or cancel); no task is added until the user chooses there. FlashGot passes neither `-s` (silent) nor `-l` (queue without asking), which would skip the dialog. If the app is not running, FlashGot starts `misterdownloadmanager.exe` and waits for it; if the automation API is off (its default), FlashGot turns it on with `misterdownloadmanager-cli.exe api on` — the setting persists. When the app was already running, FlashGot launches it again afterwards so the main window is shown. The CLI accepts GET, FTP and magnet URLs, so jobs containing POST download data fail with an explicit error.

### Launcher integrity level

Firefox runs at medium integrity, while Explorer (and the taskbar it hosts) can run at a higher level, for example with the built-in Administrator account and UAC enabled. Processes a browser spawns inherit the lower level, and UIPI then rejects their `Shell_NotifyIcon` calls, so FluxDown and Ghost Downloader start without a tray icon. When FlashGot detects that its own integrity level is below Explorer's, it starts these downloaders through the shell (`Shell.Application`'s `ShellExecute`) instead of `ShellExecuteEx`, so they run at Explorer's level like a double-click would. Ghost Downloader's background instance is started this way before `ghd.exe` submits links (a `ghd.exe` child process cannot be launched at a higher level directly). When the levels already match, nothing changes.

### Download Master integration

Download Master 7.x is detected through its registered `com.westbyte.downloadmaster` native messaging manifest. The manifest path is read from `Software\Mozilla\NativeMessagingHosts\com.westbyte.downloadmaster`, so the Download Master installation directory is not hardcoded. Older versions can still use the legacy `DMIE.MoveURL` COM integration when the native host is not registered.

The native integration supports single and batch GET downloads, referrers, cookies, link titles, and selected filenames. Download Master's native API does not accept POST data or a caller-provided User-Agent: jobs containing POST data fail with an explicit error, while Download Master uses its own User-Agent for other jobs.

### XDown integration

XDown is detected through its registered `org.xdown.xmsg` Chrome, Edge, or Firefox native messaging manifest. FlashGot checks per-user registrations before machine-wide registrations, including both registry views. If no browser registration is available, it uses `HKCU\Software\XDown\setup\APP_PATH` to locate `XDownHosts.json` beside the installed application. The manifest and its referenced native host executable must both exist.

The integration performs XDown's version 1 handshake and sends single or batch GET downloads using the `create_downloads` API. It preserves the referrer, cookies, User-Agent, and selected filename. After XDown acknowledges the request, FlashGot stops only the temporary native host proxy; the XDown application and accepted tasks remain running. XDown's API does not accept POST request bodies, so jobs containing POST data fail explicitly. Quiet FlashGot jobs use XDown's normal add behavior because the API has no silent option; XDown's own settings determine whether it shows a window or starts immediately.

### The following download managers are still supported but are ancient. They don't even support HTTPS so only HTTP urls will work with these:

FlashGet

Star Downloader

TrueDownloader

### The following download managers were supported by FlashGot but are currently not supported:

HiDownload (has issues)

Orbit (has issues)

Fresh Download (discontinued)

InstantGet (discontinued)

Retriever (discontinued)

Jdownloader (untested)

pyLoad (untested)

Net Transport
