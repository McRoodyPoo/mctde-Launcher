# mctde-Launcher Changelog

## v0.7.5

- New installs hide your own row in the overlay.
- Settings > mctde > "Hide your own row" shows it again.

## v0.7.4

- With Auto-Update on, PLAY waits until the launcher and mctde-Link are up to date. Before, you could start the game while an update was still downloading.
- Auto-Play's countdown waits for that too.

## v0.7.3

- The version line also shows mctde. An out-of-date entry gets a "!" and becomes a link: to the source on GitHub, or for mctde to its NexusMods page.
- Auto-Update is now off for new installs. If you already have it on, it stays on.
- With Auto-Update off, the toggle turns into an "Update Link" / "Update Launcher" / "Update mctde" button ("Update All" for more than one) when something is out of date.
- "Update mctde" downloads the new mctde and installs it for you, after asking. Your DSFix settings and key bindings are kept.
- The Changelog opens by itself the first time you start the launcher after it or mctde-Link was updated.
- Modders: put `dev` in `mctde-version.txt` next to the game exe and the launcher never offers to replace that copy's mctde files.

## v0.7.2

- Changelog has a tab each for mctde-Launcher, mctde-Link and mctde-Installer, instead of one long page. LB / RB switch tabs on a controller.
- Also fixes the Linux launcher on distros with an older Qt (one shared version).

## v0.7.1

- No Windows changes: this release fixes the Linux launcher's Vulkan tab (one shared version).

## v0.7.0

- New Settings tab "Vulkan": turn the bundled DXVK renderer on or off.
- The Vulkan tab also tunes dxvk.conf: present interval, max frame latency, DXVK HUD.
- "Edit dxvk.conf" opens the file for hand edits.
- Under Proton the toggle is greyed out, since Proton brings its own DXVK.
- A config reset keeps your Vulkan choice and chainload folder.

## v0.6.1: RightLook

- No Windows changes: this release fixes the Linux launcher's look when it's started by the installer or a Steam shortcut. The version moves with it because Windows and Linux share one launcher version.

## v0.6.0: OneRelease

- Roomier main window: the left-hand toggles are spaced further apart and the Auto-Play / Auto-Update toggles sit higher, so nothing gets cut off (including the controller focus ring and button icon).
- When Eloise's PTDE Practice Tool isn't installed, its greyed-out toggle now shows as a full grey "off" switch instead of a clipped circle.
- The controller button icon sits right after the focused toggle's label instead of at the far edge of the row.
- Turning on Advanced Options with a controller no longer dismisses its warning instantly: the box stays up until you press A again.
- Bakes the game's own LB / RB / LT / RT button labels for mctde-Link 0.4.9's controller-setup hint.
- Built with MSVC on GitHub Actions; the build fails if the launcher ever needs the Visual C++ runtime.
- One release for Windows and Linux: every launcher release now carries `mctde-launcher-windows.zip` (the exe plus README, changelog and license) and `mctde-launcher-linux.zip`. Auto-Update downloads the zip for your OS; the Windows launcher takes the exe out of the Windows zip (falling back to the bare exe on older releases).
- Auto-Play: tick it next to Auto-Update and the launcher counts down from 5 and starts the game. While it counts, PLAY reads "STOP (5)"; pressing it (or any key or click) cancels.
- Controller support: a connected XInput controller drives the launcher and Settings, with Xbox, PlayStation or Switch button icons on the focused control.
- New look: checkboxes are toggle switches, dropdowns are flat with a chevron, and buttons, borders and accents follow a refreshed light and dark palette (smooth, anti-aliased drawing via GDI+).
- mctde-Link updates read `d3d9.dll` out of `mctde-Link.zip`, since Link releases from 0.4.7 on ship no standalone dll.

## v0.5.4: CleanSlate

- Hide Soul Counter is now on by default: the bottom-right soul display is hidden out of the box (box, icon, number, and the "+N" popup). Untick "Hide soul counter" in Settings > mctde to show it again.
- Auto-Update is now on by default: the launcher keeps itself and mctde-Link up to date on launch. Untick "Auto-Update" on the launcher to turn it off.
- On first launch this release resets mctde-link.ini to the new documented defaults and tells you it did, so everyone (including people coming from older builds) picks up the new defaults. Your previous mctde-link.ini is replaced, so reopen Settings to redo any customisations.
- Fixed the "Advanced Options" checkbox in mctde Settings disappearing when you toggled it (it kept working but went invisible).
- Fixed the longer labels in the mctde advanced settings (Toggle modifier, Ping send interval, Ping stale timeout, WebSocket send, Manual nudge key) getting clipped and wrapping onto the next row.

## v0.5.3: OneStop

- Merged the DSFix config and mctde settings into one "Settings" window with two tabs (DSFix and mctde), sharing a single Save/Cancel bar that writes both inis at once.
- Replaced the separate "mctde Settings" and DSFix "Config" buttons on the main window with one "Settings" button.
- The Settings window now sizes to the active tab's content, so a short page no longer leaves dead space above the buttons; taller pages scroll.
- The scrollbar only shows when a page actually overflows (no greyed-out bar on pages that already fit).
- Scrolling the mouse wheel over a dropdown or slider no longer changes its value: the wheel scrolls the page instead (a dropdown still takes the wheel while its list is open).
- Fixed the "Overlay" section header rendering in white instead of the gold accent colour.

## v0.5.2: CleanSweep

- Added "Edit ini" buttons that open mctde-link.ini (mctde Settings) and dsfix.ini (DSFix config) in your default editor.
- Classic Font mode now hides the Font, Font size, and HP size rows, since the baked DS bitmap font ignores them.
- Removed the "Show mctde header" toggle, which did nothing (the overlay draws no header).
- Fixed the "Screen corner" label being clipped by its dropdown in mctde Settings (the overlay controls now align with the list below).
- Removed a duplicate "Show ping" checkbox: the true-ping master switch now lives in the advanced Ping section as "Enable true ping measurement".
- Removed the dev-only "Dump overlay data to log" checkbox (set [Debug] DumpOverlayData=1 by hand via the new Edit ini button if you need it).

## v0.5.1: SoFresh

- New install/update defaults: Classic Font, Health Bar (damage), bottom-right, Y-pad 97, logging off.
- "FPS Stabilizer" checkbox relabelled to warn it causes microstutters.
- Overlay icons and HP-gauge now bake from the packed menu TPFs, not just unpacked DDS.

## v0.5.0: MissionControl

- New "mctde Settings" button and dialog that round-trips mctde-link.ini, with curated options up front and the rest behind Advanced Options.
- Live overlay preview in mctde Settings that mirrors corner, font, size, padding, and the show/hide toggles as you change them.
- Owner-drawn font picker that renders each installed font in its own typeface, plus sliders for HP size and overlay padding.
- Hide Soul Counter toggle that hides the entire bottom-right soul display: box, icon, number, and the "+N" popup.
- "Revert to Defaults" button in the DSFix config that fills every field with the recommended defaults (nothing saved until you click Save).
- DSFix Log Level is now a full 0-11 dropdown instead of a single on/off checkbox.
- FPS Stabilizer (basic) and Unlock FPS (advanced) now stay in lockstep so neither silently overrides the other.
- HUD Mod moved into Advanced Options, since its full-HUD recomposite is a niche, glitch-prone tweak.
- Repositioned the banner art in both themes: the title and Artorias shrink and anchor to the top-right, opening the lower-left for the controls.
- Force steam_appid.txt to 480 (Spacewar) before launch so every install shares the same mctde matchmaking pool.
- PhantomUnleashed now also writes VerifyOnly=0 so the phantom-cap patch actually applies instead of only logging.
- Regenerate a complete, fully documented mctde-link.ini when it's missing, instead of a bare-bones file.

## v0.4.1: AliasArmistice

- DSFix antialiasing is now forced off before every launch. SMAA (and SSAO) collide with the in-frame overlay and smear the 3D world with red/yellow corruption that only a resolution change clears; keeping AA off sidesteps the collision entirely.
- Moved the AA type and quality controls out of the basic DSFix config into Advanced Options. A deliberate AA choice made there is remembered ([Launcher] AllowAA) and respected (the launch-time force-off then leaves it alone) so you can opt back in at your own risk.

## v0.4.0: SplitBanner

- New full-window banner artwork for both themes, replacing the previous gray-art banner: the "Dark Souls: Prepare To Die Edition" logo and Artorias figure over a black/cream split (mirrored between light and dark), with an "mctde" subtitle, zoomed in and anchored to the top-right.
- Aligned the left-column checkboxes (Phantom, Practice, DSFix, Auto-Launch DSCM) with the Dark Mode checkbox.
- Fixed the Auto-Update label disappearing where it overlaps the banner's inverse-shaded half. Its text now contrasts with that half in each theme.
- Refreshed the bundled mctde-Link changelog so the offline Changelog view includes Link 0.4.3 (Reversal), 0.4.4 (Homecoming), and 0.4.5 (Clean Exit).

## v0.3.2

- Detect DSCM.exe sitting in the DATA folder beside the launcher, so the Auto-Launch DSCM row lights up even when DSCM isn't already running and no path has been remembered yet. (DSCM is still launched in place and never copied/moved.)

## v0.3.1: Auto-DSCM

- Auto-Launch DSCM checkbox: starts the Dark Souls Connectivity Mod (DSCM.exe) when the launcher opens, or the moment you tick the box.
- DSCM opens behind the launcher window without stealing focus, and is skipped if it's already running.
- Runs DSCM from its own folder so its in-place self-updater keeps working (never copies a stale build into DATA).
- Finds DSCM's path from a running instance and remembers it; the row stays greyed "Searching for DSCM..." until found.

## v0.2.0: FengShui

- Dark Mode toggle with a fully themed light/dark UI.
- Redesigned header: live title text with a large themed Artorias filling the dead space.
- Artorias and title invert to match the theme (dark in light mode, light in dark mode).
- Auto-update for both the launcher and mctde-Link, with a version display above Play.
- Existing dsfix.ini settings are preserved: only options you actually change get written.
- Changelog viewer now fetches the latest notes live from GitHub.
- Now licensed under GPL-3.0.

## v0.1.0

First release of the standalone launcher.

- Native Win32 launcher (no .NET runtime) that runs under Proton/Wine in the same prefix
  as the game.
- PLAY launches DARKSOULS.exe; Exit closes the launcher.
- Increased Phantom Limit toggle (writes [PhantomUnleashed] Mode=On/Off to mctde-link.ini):
  the way to opt in on Linux/Proton, where the in-game prompt is unavailable.
- Eloise's PTDE Practice Tool toggle; links to the latest release when not installed.
- DSFix toggle (greyed out when DSFix isn't present) plus a Configure panel that
  round-trips dsfix.ini:
  - Video: internal/output resolution, AA + AA Quality, SSAO, Texture Filtering,
    Borderless Fullscreen, HUD Mod.
  - Cursor: capture/disable cursor.
  - Other: skip intro, logging.
  - Depth of Field and Framerate, with a simple basic mode (Original DoF / FPS Stabilizer)
    and a detailed Advanced Options mode.
  - Advanced Options also exposes Save Game Backups, a "not ready to use" section, and
    Dinput DLL chaining (a cascading list that detects other DLLs in the DATA folder).
- Custom mask app icon and Dark Souls banner art.
- Changelog viewer for both the launcher and mctde-Link.
