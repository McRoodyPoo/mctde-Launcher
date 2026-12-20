# mctde-Launcher

A small native Win32 launcher for **mctde**, a mod for Dark Souls: Prepare to Die Edition.
Built dependency-free (static `/MT`, no .NET) so it runs cleanly under Proton/Wine in the same
prefix as the game.

It sits in the game's `DATA` folder beside `DARKSOULS.exe` and provides:

- **Increased Phantom Limit**: writes `[PhantomUnleashed] Mode=On/Off` to `mctde-link.ini`
  (the only way to opt in under Proton, where the in-game prompt is suppressed).
- **Eloise's PTDE Practice Tool**: toggles the chainloaded `dinput8.dll` in
  `mctde-Link_Chainload`; links to the latest release when not installed.
- **DSFix**: toggles DSFix (`dinput8.dll` ↔ `dinput8.dll.off`) and opens a settings panel
  that round-trips `dsfix.ini` (with an Advanced Options mode).
- **Auto-Launch DSCM**: starts the Dark Souls Connectivity Mod (`DSCM.exe`) behind the
  launcher when it opens (or when you tick the box), skipping it if it's already running. DSCM
  is run in place from its own folder so its self-updater keeps working; the launcher learns
  its path from a running instance, so the row stays greyed *Searching for DSCM…* until found.
- **PLAY / Exit**: launches `DARKSOULS.exe` in the same directory.

## Linux (native launcher, in progress)

`mctde-launcher` is a native Linux build that sits in the same `DATA` folder. PLAY runs
`DARKSOULS.exe` through Proton with a Proton build from your Steam install and the Steam Linux
Runtime it needs, and starts Steam first if it isn't running. PTDE doesn't have to be in your Steam
library: if it is, its existing prefix (your saves) and Proton choice are used, otherwise the
launcher makes a new prefix. Plain Wine can't work: the game's `steam_api.dll` has to reach the Steam client,
and only Proton bridges it into the prefix. `steam_appid.txt` (480) is still what keeps the game
on the shared mctde pool.

Opening `mctde-launcher` shows the launcher window (Qt 6), laid out like the Windows one. Given a
command it acts as a CLI; `mctde-launcher-cli` is the same CLI without the Qt dependency:

```
mctde-launcher status                 # settings + the Steam/Proton setup PLAY will use
mctde-launcher play [--wait]          # also starts DSCM first when Auto-Launch DSCM is on
mctde-launcher dscm
mctde-launcher set phantom|dsfix|practice|autoupdate|autoplay|dscm|dark on|off
mctde-launcher caches                 # bake the overlay font/icon/gauge caches
mctde-launcher update [--check]       # update the launcher and mctde-Link now
mctde-launcher integrate on|off       # double-clicking DARKSOULS.exe opens the launcher
```

Controllers drive the window like on Windows (`linux/gamepad.cpp`, SDL2 loaded at runtime, so
there's no build or runtime dependency on it). The window's **Settings** button opens the same DSFix / mctde tabbed Settings window as Windows
(`linux/settings.cpp`). While `[Launcher] RequireLauncher` is on, the window also registers a
per-user `.exe` opener (`linux/exe_opener.cpp`) so a double-clicked `DARKSOULS.exe` opens the launcher:
the Linux stand-in for mctde-Link's launcher guard, which can't fire under plain Wine because the game
quits on `steam_api` before it reaches Direct3D.

**Releases / updates.** The Windows and Linux launchers share one version (`LAUNCHER_VERSION` in
`mctde_launcher.cpp` and `core/install.cpp`, `MCTDE_LINUX_VERSION` in `linux/version.h`) and one
GitHub release per version, tagged `v<version>`, with a zip per OS:

| Asset | Contents |
|---|---|
| `mctde-launcher-windows.zip` | `mctde_launcher.exe`, README.md, CHANGELOG.md, LICENSE |
| `mctde-launcher-linux.zip` | `mctde-launcher`, `mctde-launcher-cli`, README-LINUX.md, CHANGELOG-LINUX.md, LICENSE |
| `*.sha256` | SHA-256 of each file (the Linux updater refuses a zip that doesn't match) |
| `mctde_launcher.exe`, `mctde-launcher-linux-<ver>.tar.gz` | bare files for pre-0.6.0 launchers, older installers and mctde-Link's install prompt |

Both launchers read `mctde-launcher=` from mctde-Link's `latest.txt` and take the zip for the OS they
run on. To release: bump the three version constants, build `bin/mctde_launcher.exe` with
`build_launcher.bat`, then run `tools/package_release.sh <version>` (it builds the Linux side itself),
which writes `dist/v<version>/` and prints the remaining steps. The root `latest.txt` is only for Linux
launchers older than 0.6.0, which read it from the `linux` branch; the script regenerates it.

**When a new mctde comes out.** The Windows launcher's Update button downloads mctde from the
project's R2 bucket, the same file mctde-Installer installs. The link and the version it holds are
written down in both repos and must match:

| Repo | Where |
|---|---|
| mctde-Launcher | `MCTDE_MOD_HOST` + `MCTDE_MOD_PATH` and `MCTDE_VERSION`, top of `mctde_launcher.cpp` |
| mctde-Installer | `MCTDE_MOD_URL` and `MCTDE_MOD_VERSION`, top of `src/Installer.cpp` |

Most recent link: `https://pub-a585848bebaf4be2a03b1c1051f1ba79.r2.dev/mctde-0.88.zip` (mctde 0.88).
Upload the new zip, change the link and version in both, release both, and only then bump `mctde=`
in mctde-Link's `latest.txt`: that line is what makes launchers offer the update. Both programs
write the installed version to `mctde-version.txt` next to the game exe; a copy with `dev` in that
file is never offered an mctde update.

Build with `./build_linux.sh` (C++17 compiler; the window also needs Qt 6 base dev files /
`qmake6`). Output: `bin/mctde-launcher` and `bin/mctde-launcher-cli`. `core/` holds the install
logic ported from the Windows launcher, so both behave the same on the same folder. Player-facing
Linux docs are in `dist/README-LINUX.md`.

## Build

```
build_launcher.bat
```

Requires MSVC (32-bit, matching the game). Edit the `VCVARS` path in the script for your VS
install. Output: `bin\mctde_launcher.exe`.

## Icon

`make_icon.ps1 -Png <art.png>` regenerates `mctde.ico` (multi-resolution) from a square PNG.
`build_launcher.bat` embeds it via `mctde_launcher.rc`.

## Deploy

Copy `bin\mctde_launcher.exe` (and `dsfix.ini` etc.) into the PTDE `DATA` folder, then point
your Steam shortcut / launch target at it.
