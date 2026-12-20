// mctde_launcher.cpp
//
// Standalone launcher for the mctde-Link mod. Native Win32 (no .NET / no runtime) so it
// runs cleanly under Proton/Wine in the SAME prefix as the game -- it spawns DARKSOULS.exe
// directly. Point your Steam shortcut at this exe.
//
// It sits in the DATA folder next to d3d9.dll, dinput8.dll (DSFix), dsfix.ini, mctde-link.ini
// and DARKSOULS.exe, and exposes:
//   * "PhantomUnleashed (uncommon)"  -> writes [PhantomUnleashed] Mode=On/Off in mctde-link.ini.
//        On Proton the in-game Ask prompt is suppressed (PhantomUnleashed.cpp), so this is the
//        only way Linux players can opt in without hand-editing the ini.
//   * "DSFix" (+ Config)         -> enables/disables DSFix by renaming its wrapper
//        dinput8.dll <-> dinput8.dll.off, and opens a settings panel that round-trips dsfix.ini.
//   * PLAY / Exit.
//
// Build: launcher\build_launcher.bat  (32-bit, /MT, no external deps).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <winhttp.h>
#include <string>
#include <vector>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cctype>
#include <unordered_set>
#include <functional>
#include <commctrl.h>
#include <objidl.h>
#include <gdiplus.h>
#include "resource.h"

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "version.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "gdiplus.lib")

#define WM_CHANGELOG_READY (WM_APP + 1)
#define WM_VERSIONS_READY  (WM_APP + 2)
#define WM_UPDATE_DONE     (WM_APP + 3)   // the Update button's background work has finished
#define WM_UPDATE_PROGRESS (WM_APP + 4)   // ...or its percentage changed
#define WM_AUTOUPDATE_DONE (WM_APP + 5)   // the automatic (Auto-Update) check/update has finished

// This launcher's own version, shared with the Linux launcher (linux/version.h). Bump both on each
// launcher release and keep latest.txt's mctde-launcher= line in sync, or self-update can loop.
static const char* LAUNCHER_VERSION = "0.7.5";   // == core/install.cpp == linux/version.h

// ---- mctde itself (the game-data mod): where the Update button downloads it from.
//
//   *** SHARED WITH mctde-Installer -- KEEP THE TWO IN STEP ***
//   Most recent mctde download (the project's R2 bucket):
//       https://pub-a585848bebaf4be2a03b1c1051f1ba79.r2.dev/mctde-0.88.zip      (mctde 0.88)
//   mctde-Installer downloads the same file: MCTDE_MOD_URL and MCTDE_MOD_VERSION in its
//   src/Installer.cpp. When a new mctde is uploaded to the bucket, change the link and the version
//   in BOTH repos, release both, and only then bump mctde= in mctde-Link's latest.txt (that line is
//   what makes launchers offer the update).
//
// MCTDE_MOD_HOST + MCTDE_MOD_PATH are that link; MCTDE_VERSION is the version the zip holds.
#define MCTDE_MOD_HOST L"pub-a585848bebaf4be2a03b1c1051f1ba79.r2.dev"
#define MCTDE_MOD_PATH L"/mctde-0.88.zip"
static const char* MCTDE_VERSION = "0.88";
// Which mctde is installed is recorded in this file beside the game exe: one line, the version.
// The launcher and mctde-Installer both write it after installing mctde. An install without the
// file dates from before the file existed, which makes it MCTDE_UNMARKED_VERSION: never bump that.
#define MCTDE_VERSION_FILE     L"mctde-version.txt"
#define MCTDE_UNMARKED_VERSION "0.88"
// Where an out-of-date entry of the version line leads.
#define LAUNCHER_SOURCE_URL L"https://github.com/McRoodyPoo/mctde-Launcher"
#define LINK_SOURCE_URL     L"https://github.com/McRoodyPoo/mctde-Link"
#define MCTDE_NEXUS_URL     L"https://www.nexusmods.com/darksouls/mods/1926"

// Bump this whenever a release must force-reset mctde-link.ini to the documented defaults (e.g. a
// changed default like Hide Soul Counter now on). On launch, if the ini's [Launcher] ConfigVersion
// doesn't match this, the launcher overwrites the whole ini and tells the player it was reset.
static const wchar_t* INI_CONFIG_VERSION = L"0.5.4";

// ------------------------------------------------------------ control IDs
#define IDC_CHK_PHANTOM  1001
#define IDC_CHK_DSFIX    1002
#define IDC_BTN_CONFIG   1003
#define IDC_BTN_PLAY     1004
#define IDC_BTN_EXIT     1005
#define IDC_CHK_PRACTICE 1006
#define IDC_LNK_PRACTICE 1007
#define IDC_BTN_CHANGELOG 1008
#define IDC_CHK_AUTOUPDATE 1009
#define IDC_CHK_DARK 1010
#define IDC_CHK_DSCM 1011

// Timer that keeps re-scanning for DSCM while the row reads "Searching for DSCM...".
#define IDT_DSCM_POLL 1
// Short-lived timer that keeps a just-launched DSCM window behind the launcher (its window
// appears a moment after launch, landing on top, so we sink it back for a few seconds).
#define IDT_DSCM_FRONT 2
// Ticks once a second to refresh the top-left date/time readout.
#define IDT_CLOCK 3
// Polls the gamepad (XInput) ~30x/sec to drive UI navigation with a controller.
#define IDT_XINPUT 4
// Ticks once a second for the Auto-Play countdown before auto-launching the game.
#define IDT_AUTOPLAY 5

// Where the greyed-out practice-tool row links when the tool isn't bundled.
// Eloise's PTDE Practice Tool (tasrunner branch).
static const wchar_t* PRACTICE_RELEASE_URL =
    L"https://github.com/helloeloise/ptde_practice_tool/tree/tasrunner";

// DSFix config dialog controls
#define IDC_DS_ADV       2050
#define IDC_DS_RW        2001
#define IDC_DS_RH        2002
#define IDC_DS_PW        2003
#define IDC_DS_PH        2004
#define IDC_DS_AATYPE    2005
#define IDC_DS_AAQUAL    2006
#define IDC_DS_SSAO      2007
#define IDC_DS_FILTER    2009
#define IDC_DS_BORDER    2010
#define IDC_DS_CAPCUR    2014
#define IDC_DS_DISCUR    2015
#define IDC_DS_SKIP      2016
#define IDC_DS_LOG       2017
#define IDC_DS_HUDMOD    2018
#define IDC_DS_DINPUT    2100   // base of 10 consecutive ids (2100..2109) for chain dropdowns
#define IDC_DS_DOFRES    2008
#define IDC_DS_DISDOFSCL 2020
#define IDC_DS_DOFBLUR   2021
#define IDC_DS_DEFDOF    2022
#define IDC_DS_UNLOCKFPS 2023
#define IDC_DS_FPSLIMIT  2024
#define IDC_DS_FPSTHRESH 2025
#define IDC_DS_FPSSTAB   2026
#define IDC_DS_ENBACKUP  2027
#define IDC_DS_BKPINT    2028
#define IDC_DS_BKPMAX    2029
#define IDC_DS_FORCEWIN  2030
#define IDC_DS_ENVSYNC   2031
#define IDC_DS_FSHZ      2032
#define IDC_DS_EDITINI   2033
#define IDC_DS_SAVE      2011
#define IDC_DS_CANCEL    2012
#define IDC_DS_REVERT    2013
// Tabbed Settings host (hosts the DSFix + mctde panels under two tabs, with one shared Save bar).
#define IDC_SET_TAB_DS   2040
#define IDC_SET_TAB_MC   2041
#define IDC_SET_SAVE     2042
#define IDC_SET_CANCEL   2043
#define IDC_SET_TAB_VK   2044
// Changelog window: one tab per project, over one shared read-only text box.
#define IDC_CL_TAB_LAUNCHER  2050
#define IDC_CL_TAB_LINK      2051
#define IDC_CL_TAB_INSTALLER 2052
#define IDC_CL_TEXT          2053
// Vulkan (DXVK) config tab controls.
#define IDC_VK_ENABLE    2400   // on/off toggle: mctde-link.ini [Compatibility] RealD3D9Path
#define IDC_VK_PRESENT   2401   // dxvk.conf d3d9.presentInterval
#define IDC_VK_MAXLAT    2402   // dxvk.conf d3d9.maxFrameLatency
#define IDC_VK_HUD       2403   // dxvk.conf dxvk.hud (fps,frametimes)
#define IDC_VK_EDITCONF  2404   // open dxvk.conf in the default editor
// HUD Mod sub-window
#define IDC_HUD_EN       2060
#define IDC_HUD_MIN      2061
#define IDC_HUD_SCALE    2062
#define IDC_HUD_OP       2063
#define IDC_HUD_SAVE     2064
#define IDC_HUD_CANCEL   2065
#define IDC_HUD_LBL_SCALE 2066
#define IDC_HUD_LBL_OP    2067

// Hide Souls Counter (Advanced): toggles the mctde-link [HideSoulCounter] code patch. With
// HideBox=1 it clears the soul dialog's draw-enable byte ([this+0x98]) every frame, hiding the
// ENTIRE bottom-right soul display -- box/plate + icon + number + "+N" popup -- leaving the
// corner empty. Code-only (no DSFix HUD Mod, no texture edits); reversible on game close.
#define IDC_DS_HIDESOUL   2070

#define IDC_CHK_AUTOPLAY  1013
#define IDC_BTN_UPDATE    1014   // "Update ..." button shown in place of the Auto-Update toggle
// Main-window "mctde Settings" button + its dialog.
#define IDC_BTN_MCTDE     1012
#define IDC_MC_ADV        2200
#define IDC_MC_SAVE       2201
#define IDC_MC_CANCEL     2202
#define IDC_MC_FONT       2203
#define IDC_MC_SIZE       2204
#define IDC_MC_CORNER     2205
#define IDC_MC_PADX       2206
#define IDC_MC_PADY       2207
#define IDC_MC_SHOWHP     2209
#define IDC_MC_SHOWPING   2210
#define IDC_MC_SHOWNAME   2211
#define IDC_MC_FORCETOP   2212
#define IDC_MC_PREVIEW    2213
#define IDC_MC_HPBARS     2214
#define IDC_MC_HPSIZE     2215
#define IDC_MC_HPDISP     2216
#define IDC_MC_CLASSICFONT 2217
#define IDC_MC_EDITINI    2218
#define IDC_MC_DYN        2300   // base for the data-driven settings table (2300..)

static HINSTANCE g_inst = nullptr;
static HFONT     g_uiFont = nullptr;     // standard control font
static HFONT     g_titleFont = nullptr;  // "Dark Souls"
static HFONT     g_hdrFont   = nullptr;  // semibold accent section headers
static HFONT     g_subFont = nullptr;    // "Prepare To Die Edition"
static HFONT     g_mctdeFont = nullptr;  // "mctde"
static HBITMAP   g_artorias = nullptr;   // trimmed white-on-black silhouette, drawn themed
static HBITMAP   g_bgDark = nullptr;     // full pre-composed banner; whole-window bg in dark mode
static HBITMAP   g_bgLight = nullptr;    // same, for light mode (pre-letterboxed to the client)

static HWND g_hMain       = nullptr;     // main window, for gating the bg image to it alone
static HWND g_chkPhantom  = nullptr;
static HWND g_chkDsfix    = nullptr;
static HWND g_chkPractice = nullptr;
static HWND g_chkAutoUpdate = nullptr;
static HWND g_chkDark     = nullptr;
static HWND g_chkDscm     = nullptr;
static bool g_dscmReady   = false;      // a launchable DSCM.exe path is known
static DWORD g_dscmPid    = 0;          // pid of a DSCM we launched (to keep it behind us)
static int  g_dscmFrontTicks = 0;       // IDT_DSCM_FRONT countdown
static HWND g_lblVersion  = nullptr;     // version line: "Launcher x   Link y   mctde z"
static HWND g_lblClock    = nullptr;     // live date/time readout in the top-left corner
static std::string g_latestLink, g_latestLauncher, g_latestMctde;  // filled by the update thread
static HWND g_btnUpdate   = nullptr;     // "Update ..." button; stands in for the Auto-Update toggle
static bool g_updateBusy  = false;       // the Update button's download is running
static bool g_autoUpdating = false;      // Auto-Update is on and its check/update is still running: PLAY waits
static bool g_autoPlayPending = false;   // the Auto-Play countdown starts once that has finished
static volatile LONG g_updatePct = -1;   // its progress in percent (mctde only); -1 = none to show
static std::wstring g_updateError;       // why it failed, when there is something specific to say
static bool g_mctdeVisited = false;      // Update already opened the mctde download page this run
static HWND g_lnkPractice = nullptr;   // shown instead of a label when the tool isn't bundled
static HFONT g_linkFont   = nullptr;   // underlined font for the link
static WNDPROC g_origStaticProc = nullptr;
static HWND g_btnPlay     = nullptr;     // PLAY button, so the Auto-Play countdown can retitle it
static HWND g_chkAutoPlay = nullptr;
static bool g_autoActive  = false;       // Auto-Play countdown is running
static int  g_autoCount   = 0;           // seconds left on the countdown
static bool g_xiConnected = false;       // a gamepad is on port 0 (drives the on-button A glyph)
static int  g_glyphStyle  = 0;           // controller icon set: 0 Xbox, 1 PlayStation, 2 Switch

// Subclass for the link static: show a hand cursor on hover; everything else is default.
static LRESULT CALLBACK LinkProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_SETCURSOR) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
    return CallWindowProcW(g_origStaticProc, h, m, w, l);
}

// ------------------------------------------------------------ paths
static std::wstring g_dir;  // directory the launcher lives in (the DATA folder), trailing '\\'

static std::wstring ModuleDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p = buf;
    size_t slash = p.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"" : p.substr(0, slash + 1);
}
static std::wstring PathIn(const wchar_t* name) { return g_dir + name; }
static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// True when the launcher is running under Wine / Proton (Linux). ntdll exports
// wine_get_version only there. Used to adapt the Vulkan tab: on Proton the game
// already runs on Vulkan via Proton's own DXVK, so the bundled-DXVK on/off toggle is
// pointless (and double-DXVK can glitch) -- we grey it out there but still let players
// edit dxvk.conf, which Proton's DXVK reads from the game's working directory.
static bool RunningUnderWine() {
    HMODULE nt = GetModuleHandleW(L"ntdll.dll");
    return nt && GetProcAddress(nt, "wine_get_version") != nullptr;
}

// The bundled DXVK d3d9 the installer drops next to the launcher, and whether
// mctde-Link is currently pointed at it (Vulkan on) via [Compatibility] RealD3D9Path.
static std::wstring DxvkDllPath() { return PathIn(L"d3d9_dxvk.dll"); }
static bool DxvkInstalled()       { return FileExists(DxvkDllPath()); }

// ------------------------------------------------------------ theme (light / dark)
static bool   g_dark = false;
static HBRUSH g_brBg = nullptr, g_brField = nullptr;

static COLORREF ThBg()     { return g_dark ? RGB(30, 30, 30)    : RGB(245, 246, 249); }
static COLORREF ThText()   { return g_dark ? RGB(225, 225, 225) : RGB(32, 34, 40); }
static COLORREF ThField()  { return g_dark ? RGB(45, 45, 48)    : RGB(255, 255, 255); }
static COLORREF ThBtn()    { return g_dark ? RGB(55, 55, 58)    : RGB(236, 238, 242); }
static COLORREF ThBorder() { return g_dark ? RGB(95, 95, 100)   : RGB(205, 209, 217); }
static COLORREF ThAccent() { return g_dark ? RGB(205, 175, 95)  : RGB(178, 134, 48); }

// ---- GDI+ helpers: smooth, anti-aliased shapes for the custom controls ----
static ULONG_PTR g_gdiplusToken = 0;
static Gdiplus::Color GpC(COLORREF c, BYTE a = 255) {
    return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c));
}
static void GpRoundPath(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float rad) {
    float d = rad * 2; if (d > w) d = w; if (d > h) d = h;
    p.Reset();
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}
static void GpFillRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float rad, Gdiplus::Color fill) {
    Gdiplus::GraphicsPath p; GpRoundPath(p, x, y, w, h, rad);
    Gdiplus::SolidBrush b(fill); g.FillPath(&b, &p);
}
static void GpStrokeRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float rad, Gdiplus::Color col, float pw) {
    Gdiplus::GraphicsPath p; GpRoundPath(p, x + pw / 2, y + pw / 2, w - pw, h - pw, rad);
    Gdiplus::Pen pen(col, pw); g.DrawPath(&pen, &p);
}
// Vertical-gradient fill of a rounded rect (the "glass"/depth look). The brush rect is grown 1px
// top and bottom so the gradient never leaves a hard wrap line at the exact top/bottom edge.
static void GpFillRoundVGrad(Gdiplus::Graphics& g, float x, float y, float w, float h, float rad,
                             Gdiplus::Color top, Gdiplus::Color bot) {
    Gdiplus::GraphicsPath p; GpRoundPath(p, x, y, w, h, rad);
    Gdiplus::LinearGradientBrush br(Gdiplus::RectF(x, y - 1.0f, w, h + 2.0f), top, bot,
                                    Gdiplus::LinearGradientModeVertical);
    g.FillPath(&br, &p);
}
static COLORREF Lighten(COLORREF c, int d) {
    int r = GetRValue(c) + d, g = GetGValue(c) + d, b = GetBValue(c) + d;
    return RGB(r > 255 ? 255 : r, g > 255 ? 255 : g, b > 255 ? 255 : b);
}
static COLORREF Darken(COLORREF c, int d) {
    int r = GetRValue(c) - d, g = GetGValue(c) - d, b = GetBValue(c) - d;
    return RGB(r < 0 ? 0 : r, g < 0 ? 0 : g, b < 0 ? 0 : b);
}

static bool DarkModeEnabled() {
    return GetPrivateProfileIntW(L"Launcher", L"DarkMode", 0, PathIn(L"mctde-link.ini").c_str()) != 0;
}
static void SetDarkMode(bool on) {
    WritePrivateProfileStringW(L"Launcher", L"DarkMode", on ? L"1" : L"0", PathIn(L"mctde-link.ini").c_str());
}
static void ApplyTheme() {
    if (g_brBg)    DeleteObject(g_brBg);
    if (g_brField) DeleteObject(g_brField);
    g_brBg = CreateSolidBrush(ThBg());
    g_brField = CreateSolidBrush(ThField());
}

// Flat owner-drawn button (drawn in both themes -- the only portable way to get dark buttons
// without the Win10 dark-control APIs, which don't exist under Wine/Proton).
// Draw the controller "confirm" badge (filled circle + glyph) into rect bg, using the chosen icon
// set. Xbox = green A, PlayStation = blue cross, Switch = dark A. The physical button is always the
// XInput confirm button; the set just changes which icon we show (see Steam Input note).
static void DrawGlyphInto(HDC dc, RECT bg) {
    float x = (float)bg.left, y = (float)bg.top;
    float w = (float)(bg.right - bg.left), h = (float)(bg.bottom - bg.top);
    COLORREF top, bot;                 // the confirm button is always A/cross; the set picks the look
    switch (g_glyphStyle) {
        case 1: top = RGB(96, 138, 222); bot = RGB(44, 82, 168);  break;  // PlayStation blue (cross)
        case 2: top = RGB(74, 80, 92);   bot = RGB(34, 38, 48);   break;  // Switch dark grey (A)
        default:top = RGB(86, 190, 98);  bot = RGB(34, 122, 52);  break;  // Xbox green (A)
    }
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    // Disc: vertical gradient body, a soft outer rim and a bright top arc so it reads as a 3D button.
    Gdiplus::GraphicsPath disc; disc.AddEllipse(x, y, w - 1, h - 1);
    Gdiplus::LinearGradientBrush body(Gdiplus::RectF(x, y - 1, w, h + 2), GpC(top), GpC(bot),
                                      Gdiplus::LinearGradientModeVertical);
    g.FillPath(&body, &disc);
    { Gdiplus::Pen rim(GpC(RGB(0, 0, 0), 70), 1.0f); g.DrawEllipse(&rim, x, y, w - 1, h - 1); }
    { Gdiplus::Pen hi(GpC(RGB(255, 255, 255), 150), 1.2f);
      g.DrawArc(&hi, x + 1.4f, y + 1.2f, w - 3.8f, h - 3.8f, 200, 140); }   // top-left sheen
    // Symbol, centred.
    float cx = x + w / 2.0f, cy = y + h / 2.0f;
    if (g_glyphStyle == 1) {            // PlayStation cross: two thick round-capped strokes (crisp at any size)
        float s = w * 0.24f, tw = w * 0.15f; if (tw < 2.0f) tw = 2.0f;
        Gdiplus::Pen pen(GpC(RGB(255, 255, 255)), tw);
        pen.SetStartCap(Gdiplus::LineCapRound); pen.SetEndCap(Gdiplus::LineCapRound);
        g.DrawLine(&pen, cx - s, cy - s, cx + s, cy + s);
        g.DrawLine(&pen, cx - s, cy + s, cx + s, cy - s);
    } else {                            // Xbox / Switch: a bold white 'A'
        HFONT gf = CreateFontW((int)(h * 0.74f), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                               0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HGDIOBJ ogf = SelectObject(dc, gf);
        SetTextColor(dc, RGB(255, 255, 255)); SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, L"A", -1, &bg, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, ogf); DeleteObject(gf);
    }
}
static void PaintBgSlice(HWND h, HDC dc, int w, int hgt);   // defined with the toggle rendering below
static bool BgActive(HWND hWnd);                            // defined below
static void DrawComboListItem(LPDRAWITEMSTRUCT di);         // defined with the combo helpers below
static void ThemeDrawButton(LPDRAWITEMSTRUCT d) {
    RECT r = d->rcItem;
    int W = r.right - r.left, H = r.bottom - r.top;
    bool pressed   = (d->itemState & ODS_SELECTED) != 0;
    // The affirmative actions (PLAY, Save) are the gold "primary" button. We key on the control id
    // rather than ODS_DEFAULT: under a plain window / our own message loop that style bit doesn't
    // reliably reach the owner-draw item, so the primary styling never actually showed.
    bool isDefault = (d->itemState & ODS_DEFAULT) != 0 || d->CtlID == IDC_BTN_PLAY || d->CtlID == IDC_SET_SAVE;
    bool disabled  = (d->itemState & ODS_DISABLED) != 0;
    bool focused   = (d->itemState & ODS_FOCUS) != 0;
    // Paint what's behind the rounded shape so the corners aren't square: the banner on the main
    // window, the theme surface elsewhere.
    if (BgActive(g_hMain) && GetParent(d->hwndItem) == g_hMain) PaintBgSlice(d->hwndItem, d->hDC, W, H);
    else { HBRUSH bb = CreateSolidBrush(ThBg()); FillRect(d->hDC, &r, bb); DeleteObject(bb); }
    // The default action (PLAY / Save) is an accent "primary" button; others are neutral surfaces.
    COLORREF base = isDefault ? ThAccent() : ThBtn();
    // Vertical gradient (lighter top, darker bottom) gives the face depth instead of a flat slab.
    COLORREF faceTop = Lighten(base, isDefault ? 18 : 12);
    COLORREF faceBot = Darken(base, isDefault ? 20 : 12);
    if (pressed) { COLORREF t = faceTop; faceTop = Darken(faceBot, 6); faceBot = t; }  // invert = pushed in
    const float rad = 7.0f;
    const float bx = r.left + 0.5f, bw = W - 1.0f, bh = H - 1.0f;
    {
        Gdiplus::Graphics g(d->hDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        // Soft drop shadow: a few stacked, fading round rects offset downward (no real blur in GDI+,
        // but stacked low-alpha passes read as a soft shadow), skipped while pressed.
        if (!pressed)
            for (int i = 3; i >= 1; --i)
                GpFillRound(g, bx, r.top + 0.5f + i, bw, bh, rad, GpC(RGB(0, 0, 0), (BYTE)(i == 3 ? 10 : i == 2 ? 16 : 22)));
        GpFillRoundVGrad(g, bx, r.top + 0.5f, bw, bh, rad, GpC(faceTop), GpC(faceBot));
        // Inner top highlight (glass) + crisp outer border.
        GpStrokeRound(g, bx + 1.0f, r.top + 1.5f, bw - 2.0f, bh - 2.0f, rad - 1,
                      GpC(RGB(255, 255, 255), isDefault ? 70 : 55), 1.0f);
        GpStrokeRound(g, bx, r.top + 0.5f, bw, bh, rad,
                      GpC(isDefault ? Darken(ThAccent(), 30) : ThBorder(), isDefault ? 255 : 170), 1.0f);
        if (focused)
            GpStrokeRound(g, bx + 2.0f, r.top + 2.5f, bw - 4.0f, bh - 4.0f, rad - 1,
                          GpC(g_dark ? RGB(255, 235, 170) : RGB(255, 255, 255)), 1.6f);
    }
    wchar_t txt[64] = {0}; GetWindowTextW(d->hwndItem, txt, 64);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, disabled ? (g_dark ? RGB(120,120,120) : RGB(150,150,150))
                       : isDefault ? (g_dark ? RGB(28,22,10) : RGB(255,250,242))
                       : ThText());
    HFONT of = (HFONT)SelectObject(d->hDC, g_uiFont);
    RECT tr = r; if (pressed) { tr.top++; }
    // The Update button's longest label reaches the controller badge on the right: make room.
    if (focused && g_xiConnected && d->CtlID == IDC_BTN_UPDATE) tr.right -= 24;
    DrawTextW(d->hDC, txt, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(d->hDC, of);
    if (focused && g_xiConnected) {
        int sz = 22, cx = r.right - 16, cy = (r.top + r.bottom) / 2;
        RECT bg = { cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2 };
        DrawGlyphInto(d->hDC, bg);
    }
}

// The pre-composed banner for the active theme (null if it failed to load).
static HBITMAP CurrentBg() { return g_dark ? g_bgDark : g_bgLight; }

// True when a pre-composed banner is the live background (on the main window). In that state the
// window's solid fill is replaced by the image and child controls paint transparently so it
// shows through behind them; the programmatic header is suppressed (the image carries it).
static bool BgActive(HWND hWnd) { return CurrentBg() && hWnd == g_hMain; }

// Stretch the active banner to fill the whole client area. The dark banner matches the client
// aspect and the light banner is pre-letterboxed to it, so this is a 1:1/uniform blit -- no
// visible stretch.
static void PaintBg(HWND hWnd, HDC hdc) {
    RECT rc; GetClientRect(hWnd, &rc);
    HBITMAP bmp = CurrentBg();
    BITMAP bm; GetObjectW(bmp, sizeof(bm), &bm);
    HDC mem = CreateCompatibleDC(hdc);
    HGDIOBJ o = SelectObject(mem, bmp);
    SetStretchBltMode(hdc, HALFTONE);
    SetBrushOrgEx(hdc, 0, 0, nullptr);
    StretchBlt(hdc, 0, 0, rc.right, rc.bottom, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
    SelectObject(mem, o);
    DeleteDC(mem);
}

// Transparent controls don't erase, so when one repaints (checkbox toggled, label retitled) it
// can leave ghosts over the banner. Repaint the banner behind the control, then redraw it clean.
static void RepaintOverBg(HWND child) {
    if (!BgActive(g_hMain) || !child) return;
    RECT r; GetWindowRect(child, &r);
    MapWindowPoints(HWND_DESKTOP, g_hMain, (POINT*)&r, 2);
    RedrawWindow(g_hMain, &r, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

// ---- modern toggle-switch rendering for checkboxes ----
// Checkboxes stay real BS_AUTOCHECKBOX controls (so click/space/BM_GETCHECK keep working); we only
// subclass their painting to draw a sliding switch + label, with the focus ring and controller badge
// built in. The switch sits on the left so every row's switch lines up regardless of label length.
// On the main window the rows sit over the banner, so we blit the matching banner slice behind each.
static WNDPROC g_origCheckProc = nullptr;
static void PaintBgSlice(HWND h, HDC dc, int w, int hgt) {
    HBITMAP bmp = CurrentBg();
    if (!bmp) { RECT r = {0,0,w,hgt}; FillRect(dc, &r, (HBRUSH)(COLOR_BTNFACE + 1)); return; }
    BITMAP bm; GetObjectW(bmp, sizeof(bm), &bm);
    RECT cr; GetClientRect(g_hMain, &cr);
    POINT off = {0,0}; MapWindowPoints(h, g_hMain, &off, 1);
    HDC mem = CreateCompatibleDC(dc); HGDIOBJ ob = SelectObject(mem, bmp);
    SetStretchBltMode(dc, HALFTONE);
    StretchBlt(dc, 0, 0, w, hgt, mem,
               MulDiv(off.x, bm.bmWidth, cr.right), MulDiv(off.y, bm.bmHeight, cr.bottom),
               MulDiv(w, bm.bmWidth, cr.right),     MulDiv(hgt, bm.bmHeight, cr.bottom), SRCCOPY);
    SelectObject(mem, ob); DeleteDC(mem);
}
// Toggle geometry shared by painting and layout: switch at x 2..32, label from x 38, and the
// controller badge TOGGLE_BADGE_GAP px after the label. Rows are TOGGLE_ROW_H tall so the focus
// ring (switch + 5px) and the badge both fit without being clipped at the top/bottom.
static const int TOGGLE_LABEL_X  = 38;
static const int TOGGLE_BADGE_SZ = 20;
static const int TOGGLE_BADGE_GAP = 5;
static const int TOGGLE_ROW_H    = 26;
static void DrawToggleSwitch(HDC dc, int px, int py, int pw, int ph, bool on, bool enabled) {
    // A disabled switch stays a clearly-shaped pill (muted track + a grey knob), so it reads as
    // "greyed out", not as a lone floating circle the way a near-invisible track + white knob did.
    COLORREF track = !enabled ? (g_dark ? RGB(74,74,82)  : RGB(210,212,218))
                   : on       ? ThAccent()
                              : (g_dark ? RGB(92,92,100)  : RGB(176,178,186));
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    GpFillRound(g, (float)px, (float)py, (float)pw, (float)ph, ph / 2.0f, GpC(track));
    float kd = ph - 4.0f;
    float kx = on ? (px + pw - kd - 2.0f) : (px + 2.0f), ky = py + 2.0f;
    // Soft drop shadow under the knob (stacked low-alpha ellipses) instead of the old hard 1px
    // outline -- that outline read as a harsh "skinny pixel line" ringing every switch.
    for (int i = 2; i >= 1; --i) {
        Gdiplus::SolidBrush sh(GpC(RGB(0, 0, 0), (BYTE)(i == 2 ? 16 : 26)));
        g.FillEllipse(&sh, kx - 0.4f, ky + i * 0.9f, kd + 0.8f, kd + 0.8f);
    }
    COLORREF knob = enabled ? RGB(255, 255, 255) : (g_dark ? RGB(150, 150, 158) : RGB(238, 240, 244));
    Gdiplus::SolidBrush kb(GpC(knob));
    g.FillEllipse(&kb, kx, ky, kd, kd);
}
static void PaintToggle(HWND h, HDC dc) {
    RECT rc; GetClientRect(h, &rc);
    int W = rc.right, H = rc.bottom;
    bool on = (SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED);
    bool focused = (GetFocus() == h), enabled = IsWindowEnabled(h) != 0;
    if (BgActive(g_hMain) && GetParent(h) == g_hMain) PaintBgSlice(h, dc, W, H);
    else { HBRUSH b = CreateSolidBrush(ThBg()); FillRect(dc, &rc, b); DeleteObject(b); }
    int pw = 30, ph = min(18, H - 2), px = 2, py = (H - ph) / 2;
    DrawToggleSwitch(dc, px, py, pw, ph, on, enabled);
    if (focused) {
        Gdiplus::Graphics g(dc); g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        GpStrokeRound(g, px - 2.0f, py - 2.5f, pw + 4.0f, ph + 5.0f, (ph + 5) / 2.0f, GpC(ThAccent()), 2.0f);
    }
    SetBkMode(dc, TRANSPARENT);
    COLORREF txtc = !enabled ? (g_dark ? RGB(120,120,120) : RGB(150,150,150))
                  : (h == g_chkAutoUpdate) ? (g_dark ? RGB(20,20,20) : RGB(230,230,230))
                  : (focused ? ThAccent() : ThText());
    SetTextColor(dc, txtc);
    HFONT of = (HFONT)SelectObject(dc, g_uiFont);
    wchar_t label[128] = {0}; GetWindowTextW(h, label, 128);
    RECT tr = rc; tr.left = TOGGLE_LABEL_X; tr.right = W - 4;
    DrawTextW(dc, label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    if (focused && g_xiConnected) {
        // Sit the badge a fixed gap after the label text, so it reads as part of the row no matter
        // how wide the control is (it used to hug the control's right edge, far from short labels).
        RECT cr = tr;
        HFONT of2 = (HFONT)SelectObject(dc, g_uiFont);
        DrawTextW(dc, label, -1, &cr, DT_LEFT | DT_SINGLELINE | DT_CALCRECT);
        SelectObject(dc, of2);
        int sz = TOGGLE_BADGE_SZ;
        int bx = min((int)cr.right + TOGGLE_BADGE_GAP, W - sz - 2), by = (H - sz) / 2;
        RECT bg = { bx, by, bx + sz, by + sz };
        DrawGlyphInto(dc, bg);
    }
}
// Width a toggle needs to show switch + label + the controller badge without clipping.
static int ToggleNeedWidth(HWND h) {
    wchar_t label[128] = {0}; GetWindowTextW(h, label, 128);
    HDC dc = GetDC(h); HFONT of = (HFONT)SelectObject(dc, g_uiFont);
    SIZE ts = {0, 0}; GetTextExtentPoint32W(dc, label, (int)wcslen(label), &ts);
    SelectObject(dc, of); ReleaseDC(h, dc);
    return TOGGLE_LABEL_X + ts.cx + TOGGLE_BADGE_GAP + TOGGLE_BADGE_SZ + 3;
}
static LRESULT CALLBACK ToggleProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {   // double-buffered so nothing flickers
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        PaintToggle(h, mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    LRESULT r = CallWindowProcW(g_origCheckProc, h, m, w, l);
    // The native checkbox paints its pressed box directly (outside WM_PAINT) on press/toggle/focus,
    // so repaint over it then -- but NOT on WM_MOUSEMOVE (that caused the hover flicker).
    switch (m) {
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_KEYDOWN: case WM_KEYUP: case BM_SETSTATE: case BM_SETCHECK:
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE:
            InvalidateRect(h, nullptr, FALSE); UpdateWindow(h);
            break;
    }
    return r;
}
static void MakeToggle(HWND h) {
    if (!h) return;
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)ToggleProc);
    if (!g_origCheckProc) g_origCheckProc = prev;
}

// Shared themed message handling for every launcher window. Returns true (with *result set)
// when it handled the message; in light mode it mostly declines so the OS draws natively.
static bool ThemeHandle(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    switch (msg) {
    case WM_ERASEBKGND:
        if (BgActive(hWnd)) { PaintBg(hWnd, (HDC)wParam); *result = 1; return true; }
        { RECT rc; GetClientRect(hWnd, &rc); FillRect((HDC)wParam, &rc, g_brBg); *result = 1; return true; }
    case WM_CTLCOLORSTATIC:
        if (g_hdrFont && (HFONT)SendMessageW((HWND)lParam, WM_GETFONT, 0, 0) == g_hdrFont) {
            SetTextColor((HDC)wParam, ThAccent());      // section headers in the accent colour
            SetBkMode((HDC)wParam, BgActive(hWnd) ? TRANSPARENT : OPAQUE);
            SetBkColor((HDC)wParam, ThBg());
            *result = (LRESULT)(BgActive(hWnd) ? GetStockObject(NULL_BRUSH) : g_brBg);
            return true;
        }
        if ((HWND)lParam == g_lnkPractice) {            // the download link keeps a blue
            SetTextColor((HDC)wParam, g_dark ? RGB(90, 160, 250) : RGB(0, 90, 200));
            SetBkColor((HDC)wParam, ThBg());
            SetBkMode((HDC)wParam, BgActive(hWnd) ? TRANSPARENT : OPAQUE);
            *result = (LRESULT)(BgActive(hWnd) ? GetStockObject(NULL_BRUSH) : g_brBg);
            return true;
        }
        // fall through to the generic static/button colouring
    case WM_CTLCOLORBTN:
        if (BgActive(hWnd)) {                            // let the banner show through the control
            // The Auto-Update checkbox sits over the banner's right half, which is the inverse
            // shade of the theme (cream in dark mode, black in light). Colour its text to contrast
            // with that half instead of the theme, or it vanishes into the background.
            SetTextColor((HDC)wParam, (HWND)lParam == g_chkAutoUpdate
                                          ? (g_dark ? RGB(20, 20, 20) : RGB(230, 230, 230))
                                          : ThText());
            SetBkMode((HDC)wParam, TRANSPARENT);
            *result = (LRESULT)GetStockObject(NULL_BRUSH);
            return true;
        }
        SetTextColor((HDC)wParam, ThText());
        SetBkColor((HDC)wParam, ThBg());
        SetBkMode((HDC)wParam, OPAQUE);
        *result = (LRESULT)g_brBg;
        return true;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetTextColor((HDC)wParam, ThText());
        SetBkColor((HDC)wParam, ThField());
        SetBkMode((HDC)wParam, OPAQUE);
        *result = (LRESULT)g_brField;
        return true;
    case WM_DRAWITEM: {
        LPDRAWITEMSTRUCT d = (LPDRAWITEMSTRUCT)lParam;
        if (d->CtlType == ODT_BUTTON)   { ThemeDrawButton(d);   *result = TRUE; return true; }
        if (d->CtlType == ODT_COMBOBOX) { DrawComboListItem(d); *result = TRUE; return true; }
        return false;
    }
    }
    return false;
}

// ------------------------------------------------------------ mctde-link.ini (standard INI)
static bool PhantomEnabled() {
    wchar_t buf[16] = {0};
    GetPrivateProfileStringW(L"PhantomUnleashed", L"Mode", L"Off", buf, 16, PathIn(L"mctde-link.ini").c_str());
    return _wcsicmp(buf, L"On") == 0;
}
static void SetPhantom(bool on) {
    const std::wstring ini = PathIn(L"mctde-link.ini");
    WritePrivateProfileStringW(L"PhantomUnleashed", L"Mode", on ? L"On" : L"Off", ini.c_str());
    // The in-game engine reads VerifyOnly with a default that means "log only, never patch", so a
    // section that holds only Mode= silently does nothing. Make sure the apply switch is present
    // (only ever write it absent -> 0; never clobber a user who set it to 1 on a suspect exe).
    wchar_t vo[8] = {0};
    GetPrivateProfileStringW(L"PhantomUnleashed", L"VerifyOnly", L"", vo, 8, ini.c_str());
    if (vo[0] == L'\0')
        WritePrivateProfileStringW(L"PhantomUnleashed", L"VerifyOnly", L"0", ini.c_str());
}

// AA opt-in. By default the launcher forces DSFix antialiasing OFF before every launch:
// SMAA (its stencil-masked edge blend) and SSAO collide with the in-frame overlay and smear
// the world render with red/yellow garbage until a device reset. A user can deliberately
// re-enable AA from the DSFix config's Advanced Options, which sets this flag; the launch-time
// force-off then leaves their choice alone. Default 0 = AA enforced off.
static bool AaOptIn() {
    return GetPrivateProfileIntW(L"Launcher", L"AllowAA", 0, PathIn(L"mctde-link.ini").c_str()) != 0;
}
static void SetAaOptIn(bool on) {
    WritePrivateProfileStringW(L"Launcher", L"AllowAA", on ? L"1" : L"0",
                               PathIn(L"mctde-link.ini").c_str());
}

// ------------------------------------------------------------ optional-DLL enable/disable (rename)
// A toggleable DLL is "active" under its real name and "parked" as <name>.off when disabled.
// We never delete it, only rename. The chainloader's *.dll scan (and the game's wrapper loader)
// both skip the .off copy.
static void ToggleParked(const std::wstring& active, const std::wstring& parked, bool enable) {
    if (enable) {
        if (!FileExists(active) && FileExists(parked))
            MoveFileExW(parked.c_str(), active.c_str(), MOVEFILE_REPLACE_EXISTING);
    } else {
        if (FileExists(active)) {
            if (FileExists(parked)) DeleteFileW(parked.c_str());
            MoveFileW(active.c_str(), parked.c_str());
        }
    }
}

// DSFix is the dinput8.dll wrapper that sits beside DARKSOULS.exe.
static bool DsfixInstalled() {  // bundled at all (either active or parked)?
    return FileExists(PathIn(L"dinput8.dll")) || FileExists(PathIn(L"dinput8.dll.off"));
}
static bool DsfixEnabled() { return FileExists(PathIn(L"dinput8.dll")); }
static void ApplyDsfix(bool enable) {
    ToggleParked(PathIn(L"dinput8.dll"), PathIn(L"dinput8.dll.off"), enable);
}

// Eloise's PTDE Practice Tool is a dinput8.dll, but we bundle it in the ChainloadFolder
// (default mctde-Link_Chainload) under a UNIQUE name -- ptde_practice.dll -- so it does not
// collide with DSFix's own dinput8.dll beside DARKSOULS.exe. (Windows keys loaded modules by
// base name: a chainloaded "dinput8.dll" would just return DSFix's already-loaded handle and
// never run, so the unique name lets both run together.) A chainloaded tool's filename is
// irrelevant to the game -- mctde-Link only LoadLibrary's it to run its DllMain hooks. The
// chainloader scans <folder>\*.dll (dllmain.cpp), so parking it as .off disables it.
static std::wstring ChainloadDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"Compatibility", L"ChainloadFolder", L"mctde-Link_Chainload",
                             buf, MAX_PATH, PathIn(L"mctde-link.ini").c_str());
    std::wstring folder = (buf[0]) ? buf : L"mctde-Link_Chainload";
    return g_dir + folder + L"\\";
}
static std::wstring PracticeActive() { return ChainloadDir() + L"ptde_practice.dll"; }
static std::wstring PracticeParked() { return ChainloadDir() + L"ptde_practice.dll.off"; }
static bool PracticeInstalled() { return FileExists(PracticeActive()) || FileExists(PracticeParked()); }
static bool PracticeEnabled()   { return FileExists(PracticeActive()); }
static void ApplyPractice(bool enable) {
    ToggleParked(PracticeActive(), PracticeParked(), enable);
}

// ------------------------------------------------------------ dsfix.ini (space-separated "key value")
// DSFix uses lines of the form "renderWidth 1920" with '#' comments. We preserve the whole
// file and only rewrite the token following a known key (or append the key if it is missing).
static std::string ReadFileUtf8(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return "";
    std::ostringstream ss; ss << f.rdbuf();
    return ss.str();
}
static void WriteFileUtf8(const std::wstring& path, const std::string& data) {
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc);
    f.write(data.data(), (std::streamsize)data.size());
}
static std::wstring DsfixIniPath() { return PathIn(L"dsfix.ini"); }

// The full, documented default mctde-link.ini. SINGLE SOURCE OF TRUTH for a freshly-generated
// config: if the user deletes their ini, we rewrite THIS so they get every section + comment
// back, not a bare-bones file pieced together one key at a time by the first WritePrivateProfile
// call. Keep in sync with samples/mctde-link.sample.ini.
static const char* const kDefaultIni =
R"INI([Settings]
EnableLogging=0
; Force a clean process exit when the game window closes, so the overlay's background threads
; can't leave a lingering "zombie" DARKSOULS.exe behind. Leave at 1 unless it ever exits early.
ExitWithGame=1

[Launcher]
; Config schema tag. The launcher force-resets this whole file to the documented defaults whenever
; this doesn't match the build's expected tag, then rewrites it. Managed by the launcher; don't edit.
ConfigVersion=0.5.4

; 1 = if the game is started WITHOUT mctde_launcher.exe, close the game and open the launcher
; instead, so you always go through it. Only enforced when mctde_launcher.exe is present next
; to the game; set to 0 to allow launching the game directly.
RequireLauncher=1

; Auto-Update: 1 = on launch, silently self-update the launcher and mctde-Link to the latest GitHub
; release when a newer one exists (the launcher relaunches itself after updating); 0 = off (default):
; the launcher then shows what is out of date and an Update button instead. Tick "Auto-Update" on
; the launcher to turn it on. A missing core d3d9.dll is always re-fetched regardless of this setting.
AutoUpdate=0

; Auto-Play: 1 = on launch, count down from 5 and then start the game automatically (any key,
; click, or controller button cancels the countdown so you can still configure). 0 = off (default).
; Handy for controller / couch play so you can boot straight into the game past the launcher.
AutoPlay=0

[PhantomUnleashed]
; Built-in phantom-cap raiser. Rewrite of Metal-Crow's MultiPhantom/Overhaul patch on
; mctde-Link's patch engine; offset facts credited to his reverse-engineering work.
; Mode = Ask | On | Off
;   Ask = show a Yes/No box every launch (default).
;   On  = always enable, no prompt.   Off = never enable, no prompt.
; LINUX / PROTON: the Ask prompt is NOT supported and is skipped (PhantomUnleashed stays off).
;   You MUST set Mode=On or Mode=Off manually on Proton.
; IMPORTANT: while enabled you can ONLY connect with other players who also have
;   PhantomUnleashed enabled. Disabled = vanilla matchmaking with everyone.
Mode=Ask
; Total player slots in your world (stock is 4). KEEP THIS AT 18 for a stable >4 session:
; the Stage 2 offset-shift trampolines are calibrated for 18. Other values (4-32) apply
; only the Stage 1 cap + pool segregation and will NOT be a stable large session.
MaxPhantoms=18
; Matchmaking pool key (1 byte). The game only connects players whose NetworkVersion
; matches, so this is what segregates you from the vanilla pool. Vanilla retail = 0x2E.
; Default 0x4D = the PhantomUnleashed pool. ALL players in a session must share the SAME
; NetworkVersion *and* MaxPhantoms. Accepts hex (0x4D) or decimal (77). Set 0x2E to
; deliberately rejoin the vanilla pool (no segregation).
NetworkVersion=0x4D
; Game internal memory pool, in MB. Stock DS1 allocates only ~10 MB, which is sized for 4
; players and runs out once many phantoms load their models/gear/animations. Raised so an
; 18-phantom session has room. Range 0-255 (0 = leave stock). 192 is a safe default.
MemoryPoolMB=192
; SAFETY/DIAGNOSTIC: 0 = apply the patches when enabled (normal). 1 = only write the offset
;   self-check to PhantomUnleashed.log and never modify the game (use if you suspect a bad exe).
VerifyOnly=0

[HideSoulCounter]
; Hides the NUMBER on the bottom-right HUD soul counter. The soul icon and the rest of
; the HUD stay; only the digits stop being drawn. Reversible (reverts on game close).
; How it works: a single JZ->JMP byte flip in the F20 soul_param widget, located by a
; signature that is unique in the exe -- so it's safe across relocation. It only forces a
; code path the game already runs every frame your souls aren't changing.
; Enabled: 0 = off, 1 = on (default).
Enabled=1
; HideGainPopup: also suppress the transient "+N souls gained" popup that flashes on load-in
;   and when you pick up souls. 1 = hide it too (default), 0 = leave it.
HideGainPopup=1
; HideBox: hide the ENTIRE bottom-right soul display -- box/plate + soul icon + number + the
;   "+N" popup -- leaving the corner empty. Works by clearing the soul dialog's own draw-enable
;   byte every frame (the soul widget's per-frame update has the dialog object in hand), so the
;   dialog draws none of its children. Per-object, so no other HUD element or menu is affected;
;   no DSFix and no texture edits. When 1 it supersedes the number/popup hides above (a hidden
;   dialog draws neither). 0 = keep the box, hide only the number/popup; 1 = hide all (default).
HideBox=1
; HideRegion: the robust way to hide the WHOLE bottom-right soul counter (box + number + popup)
;   with no DSFix and no texture edits. Link wraps the D3D9 device; when this is on it drops the
;   game's 2D HUD draws (pre-transformed XYZRHW quads) whose every vertex lands in the bottom-
;   right rectangle below. No render capture/recomposite, so unlike DSFix HUD Mod it does NOT go
;   boxy during fades. 0 = off (default), 1 = on. (Your own overlay is drawn separately and is
;   never affected.)
HideRegion=0
; RegionX / RegionY: top-left corner of that kill rectangle, as a fraction of screen width/height
;   (the rect runs from here to the bottom-right corner). Defaults 0.78 / 0.78 cover the soul
;   counter only. Raise toward 1.0 to shrink the rect if it clips something else; lower to grow it.
RegionX=0.78
RegionY=0.78
; SAFETY/DIAGNOSTIC: 1 = only write the self-check to HideSoulCounter.log, never modify the
;   game. Default is 0 so the enabled hide above actually applies; set to 1 to dry-run it.
VerifyOnly=0

[Controller]
; First-launch controller helper. We run under Steam appid 480 (Spacewar), whose
; stock "Official Configuration" doesn't map to a real pad, so controllers look
; dead until you apply Steam's "Gamepad" template. When enabled, on the first
; launch that finds a connected controller we pop the Steam binding panel once
; (Browse Configs -> Templates -> Gamepad), then never again (a marker file
; records it). Keyboard/mouse users are never nudged.
; Requires a modern steam_api.dll shipped beside d3d9.dll as BindingNudgeModule
; (PTDE's own steam_api.dll is too old to open the panel).
BindingNudge=1
; Re-show every launch, ignoring the once-done marker (testing only).
BindingNudgeForce=0
; Filename of the modern Steam DLL we drive (ships next to d3d9.dll).
BindingNudgeModule=mctde_input.dll
; Steam interface version strings. These MUST match the SDK that BindingNudgeModule
; was built from (its flat wrappers call a vtable slot baked for that version).
; The shipped mctde_input.dll uses SteamInput002 / SteamClient020 -- only change
; these if you swap in a different steam_api.dll build.
BindingNudgeInputVersion=SteamInput002
BindingNudgeClientVersion=SteamClient020
; Delay (ms) after overlay start before nudging, so Steam's overlay/input settle.
BindingNudgeWaitMs=9000
; How long (ms) to wait for a controller to appear before giving up for this launch.
BindingNudgeControllerTimeoutMs=6000
; Optional manual re-trigger key (Windows virtual-key code; 0 = off). Opens the
; binding panel on demand if the first-launch timing missed. e.g. F10 = 0x79.
BindingNudgeKey=0

[Compatibility]
ChainloadFolder=mctde-Link_Chainload

[DLLs]
GenericDLL0=
GenericDLL1=
GenericDLL2=
GenericDLL3=
GenericDLL4=
GenericDLL5=
GenericDLL6=
GenericDLL7=
GenericDLL8=
GenericDLL9=

[Render]
; Backend = d3d (in-frame overlay, no stutter; drawn inside d3d9.dll itself --
;   no companion DLL needed) or gdi (old separate-window fallback).
; NOTE: the old mctde_overlay.dll companion is obsolete as of 0.1.3. If one is
;   left over in your ChainloadFolder it is ignored automatically -- you can delete it.
Backend=d3d
; How often (ms) the overlay bitmap is refreshed (16-500). 66 = ~15 Hz.
SubmitMs=66
; --- gdi-backend-only option (ignored when Backend=d3d) ---
; GDI-window repaint interval ms (66 = ~15Hz; lower = smoother but more DWM cost).
RepaintMs=66

[Overlay]
ShowHeader=1
MarkerGutterExtra=8
FontFace=Tahoma
FontHeight=24
HpFontHeight=24
LineHeight=20
Corner=bottom_right
PaddingX=5
PaddingY=97
UseDsFont=1
RefreshMs=1000
HideLocal=1
ForceTopmost=0
; --- Master on/off hotkey ---
; Show/hide the whole overlay. Fires only while the game window is focused.
; Default is Shift+F3 (ToggleModifier=0x10 Shift, ToggleKey=0x72 F3) to avoid DSFix binds.
; Values are Windows virtual-key codes, decimal or hex.
;   Keys:      F3=0x72  F7=0x76  F8=0x77  F9=0x78  H=0x48  Insert=0x2D  ScrollLock=0x91
;   Modifiers: Shift=0x10  Ctrl=0x11  Alt=0x12  (set ToggleModifier=0 for no modifier)
ToggleModifier=0x10
ToggleKey=0x72
; --- Per-element display toggles (1=show, 0=hide) ---
; These hide elements without affecting the underlying systems; changes hot-reload ~1s.
; ShowHp also requires [HP] Enabled=1 (that switch gates HP polling entirely).
ShowHp=1
; HpBars: draw each player's HP as a Souls-style filled gauge (green->amber->red as it drops)
;   instead of a number. 0 = numbers (default), 1 = bars. Needs a readable max HP for that row
;   (falls back to the number when max HP isn't known, e.g. some remote players).
HpBars=1
; HpBarStyle: sub-style used when HpBars=1 (ignored when HpBars=0):
;   0 = minimal  : plain bar.
;   1 = damage   : the amount just lost is printed inside the bar in yellow (moves to the right half
;                  once current HP < half). Numbers linger for DamageLingerMs, same as the chip.
;   2 = detailed : like damage (yellow amount-lost inside the bar), plus the current HP printed in
;                  white beside the name (left of the name, or right when the overlay is left-aligned).
HpBarStyle=1
ShowPing=1
ShowName=1
ShowLocalMarker=1
; When a player leaves the session WITHOUT dying, keep their row as "Disconnected  ---MS  Name"
; (greyed out) until a newcomer joins, who then replaces it. Set 0 to just drop the row instead.
ShowDisconnected=1
; --- Spacewar controller-setup instructions ---
; Shows a step-by-step panel for setting up a controller via Steam's Spacewar config.
; Visible by default (1). Pressing the hide bind (default Shift+F2, while the game window is
; focused) hides the panel AND writes ShowControllerSetup=0 here, so it stays gone next launch.
; Set back to 1 by hand to bring the instructions back.
ShowControllerSetup=1
ControllerSetupHideModifier=0x10
ControllerSetupHideKey=0x71

[HP]
Enabled=1
CurrentOffset=724
MaxOffset=728
OneHpLingerMs=500
; DamageLingerMs: with [Overlay] HpBars=1, how long (ms) the yellow "just lost" chip lingers
;   on an HP bar after a hit before it recedes to the new (green) HP level. This also governs how
;   long the damage/detailed HpBarStyle numbers stay on screen. Default 1500 (1.5s).
DamageLingerMs=1500
PollMs=33

[Debug]
DumpOverlayData=0
DebugP2PBridge=0

[WebSocket]
Enabled=0
Port=39876
SendMs=33

[TruePing]
UseHighResTimer=0
PollSleepMs=33
DisplayMode=2
BestWindow=8
Enabled=1
Debug=0
PreferOverlay=1
SendEnabled=1
ReceiveEnabled=1
Channel=63
AllowGameChannel=0
SendType=2
SendMs=1000
HelloMs=500
StaleMs=4000

[Migration]
; Stamps which one-time default migrations have already run, so the overlay never re-forces a
; recommended default over a value you later changed yourself. Fresh installs start already-stamped.
SoFreshDefaults=1
)INI";

// Set true when EnsureIniSeeded force-overwrote an EXISTING ini because its ConfigVersion was stale
// (an upgrade from an older release). Used to tell the player their settings were reset. A fresh
// seed of a missing ini does not set this -- there were no settings to reset.
static bool g_iniWasReset = false;
// Set true when EnsureIniSeeded wrote the ini because there was none: a first run, with no earlier
// version to have updated from.
static bool g_iniFreshSeed = false;

// Seed or reset mctde-link.ini to the full documented default.
//   * Missing ini (first run, or the user deleted it): write the complete default silently.
//   * Existing ini whose [Launcher] ConfigVersion != INI_CONFIG_VERSION: this release changed the
//     baked-in defaults, so overwrite the whole file with the new default and flag g_iniWasReset
//     so we notify the player. This is a deliberate full reset (covers upgrades from older builds).
//   * Existing ini already on the current ConfigVersion: left untouched -- the per-key writers and
//     the in-game MigrateIni handle partial/legacy files from here.
static void EnsureIniSeeded() {
    const std::wstring ini = PathIn(L"mctde-link.ini");
    if (!FileExists(ini)) {
        g_iniFreshSeed = true;
        WriteFileUtf8(ini, kDefaultIni);
        return;
    }
    wchar_t cv[32] = {0};
    GetPrivateProfileStringW(L"Launcher", L"ConfigVersion", L"", cv, 32, ini.c_str());
    if (wcscmp(cv, INI_CONFIG_VERSION) != 0) {
        // A full reset to kDefaultIni would drop [Compatibility], where the user's renderer
        // choice (RealD3D9Path) and chainload folder live -- kDefaultIni has no such section.
        // Carry those two across the reset so an upgrade never silently turns Vulkan off or
        // breaks DLL chaining. (mctde-Link re-adds any other [Compatibility] defaults itself.)
        wchar_t realD3D9[512] = {0}, chainFolder[256] = {0};
        GetPrivateProfileStringW(L"Compatibility", L"RealD3D9Path",   L"", realD3D9,    512, ini.c_str());
        GetPrivateProfileStringW(L"Compatibility", L"ChainloadFolder", L"", chainFolder, 256, ini.c_str());
        // Auto-Update is off by default, but someone who had it on keeps it on across the reset.
        wchar_t au[8] = {0};
        GetPrivateProfileStringW(L"Launcher", L"AutoUpdate", L"", au, 8, ini.c_str());
        const bool hadAutoUpdate = wcscmp(au, L"1") == 0;
        // An ini with neither key was never written by a launcher: it is the one that comes with
        // mctde-Link (a new install), so there is no earlier launcher to have updated from.
        if (cv[0] == L'\0' && au[0] == L'\0') g_iniFreshSeed = true;
        WriteFileUtf8(ini, kDefaultIni);
        g_iniWasReset = true;
        if (hadAutoUpdate) WritePrivateProfileStringW(L"Launcher", L"AutoUpdate", L"1", ini.c_str());
        if (realD3D9[0])    WritePrivateProfileStringW(L"Compatibility", L"RealD3D9Path",   realD3D9,    ini.c_str());
        if (chainFolder[0]) WritePrivateProfileStringW(L"Compatibility", L"ChainloadFolder", chainFolder, ini.c_str());
    }
}

// Trim leading whitespace, return first token (the key) of a config line; "" if comment/blank.
static std::string LineKey(const std::string& line) {
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i >= line.size() || line[i] == '#' || line[i] == '\r' || line[i] == '\n') return "";
    size_t j = i;
    while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' && line[j] != '\n') ++j;
    return line.substr(i, j - i);
}
static std::string DsfixGet(const std::string& text, const std::string& key, const std::string& def) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        if (LineKey(line) != key) continue;
        // value is the token after the key
        size_t i = line.find(key) + key.size();
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r' && line[j] != '\n') ++j;
        if (j > i) return line.substr(i, j - i);
        return def;
    }
    return def;
}
// Update key in-place (preserving comments/order) or append it. Returns new text.
static std::string DsfixSet(const std::string& text, const std::string& key, const std::string& value) {
    std::istringstream in(text);
    std::string line, out;
    bool found = false;
    bool crlf = text.find("\r\n") != std::string::npos;
    const std::string nl = crlf ? "\r\n" : "\n";
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!found && LineKey(line) == key) {
            out += key + " " + value + nl;
            found = true;
        } else {
            out += line + nl;
        }
    }
    if (!found) out += key + " " + value + nl;
    return out;
}

// ------------------------------------------------------------ launching the game
// The launcher runs the game as Steam appid 480 (Spacewar) so Steam Input / controllers work.
// PTDE's online matchmaking is keyed on that same appid, so EVERY install must agree on it: an
// install left on PTDE's real appid (211420) lands in a pool with no other mctde players and
// "can't connect to anyone". steam_appid.txt takes precedence over Steam's own env var, so we
// force it to 480 here. Overwrite only when it isn't already 480 (avoid needless disk writes).
static void EnsureSteamAppId() {
    const std::wstring p = PathIn(L"steam_appid.txt");
    std::string cur = FileExists(p) ? ReadFileUtf8(p) : std::string();
    const size_t a = cur.find_first_not_of(" \t\r\n");
    const size_t b = cur.find_last_not_of(" \t\r\n");
    const std::string val = (a == std::string::npos) ? std::string() : cur.substr(a, b - a + 1);
    if (val != "480")
        WriteFileUtf8(p, "480");
}

// ============================================================ DSFont bitmap cache (Steam-name coverage)
// Bakes the game's OWN DSFont24 UI font (DATA\font\<lang>\DSFont24.tpf + .ccm) into a merged glyph
// blob that mctde_overlay.dll loads into its ImGui atlas. English is the base UI font; Japanese/
// Korean/TChinese glyphs are merged in (deduped, English wins ties) so arbitrary Steam names render
// instead of turning into boxes. Generated from the user's own files on first launch -- nothing
// copyrighted ships. Output: <ChainloadDir>\mctde_dsfont.bin (cached; regenerated only when the
// source font files change). All binary parsing here (TPF DDS scan, BC3 alpha decode, CCM v1) was
// validated byte-exact against texconv/SoulsFormats before porting.
namespace dsfont {

static const uint32_t BLOB_VERSION = 1;

static uint32_t rdU32(const uint8_t* p){ return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24); }
static int16_t  rdS16(const uint8_t* p){ return (int16_t)((uint16_t)p[0]|((uint16_t)p[1]<<8)); }
static float    rdF32(const uint8_t* p){ uint32_t u=rdU32(p); float f; memcpy(&f,&u,4); return f; }

static std::vector<uint8_t> ReadAll(const std::wstring& path){
    std::vector<uint8_t> v;
    HANDLE h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return v;
    LARGE_INTEGER sz;
    if(GetFileSizeEx(h,&sz) && sz.QuadPart>0 && sz.QuadPart < (LONGLONG)200*1024*1024){
        v.resize((size_t)sz.QuadPart); size_t done=0; DWORD rd=0;
        while(done<v.size()){ if(!ReadFile(h,v.data()+done,(DWORD)(v.size()-done),&rd,nullptr)||rd==0){v.clear();break;} done+=rd; }
    }
    CloseHandle(h); return v;
}

struct Glyph { uint32_t code; int x,y,w,h,pre,adv,tex; };

// Decode a WxH DXT5 page's ALPHA channel (RGB is white) into out[W*H], row-major. Verified
// byte-exact vs texconv across all 262144 px of page 0.
static void DecodeBC3Alpha(const uint8_t* dds, int W, int H, std::vector<uint8_t>& out){
    out.assign((size_t)W*H,0);
    const uint8_t* blk=dds+0x80; int bpr=W/4;   // 128-byte DDS header
    for(int by=0;by<H/4;++by) for(int bx=0;bx<bpr;++bx){
        const uint8_t* b=blk+((size_t)(by*bpr+bx)*16);
        int a0=b[0],a1=b[1],pal[8]; pal[0]=a0; pal[1]=a1;
        if(a0>a1){ for(int i=1;i<=6;++i) pal[i+1]=((7-i)*a0+i*a1+3)/7; }
        else{ for(int i=1;i<=4;++i) pal[i+1]=((5-i)*a0+i*a1+2)/5; pal[6]=0; pal[7]=255; }
        uint32_t lo=(uint32_t)b[2]|((uint32_t)b[3]<<8)|((uint32_t)b[4]<<16);
        uint32_t hi=(uint32_t)b[5]|((uint32_t)b[6]<<8)|((uint32_t)b[7]<<16);
        for(int t=0;t<16;++t){ int idx = t<8 ? (int)((lo>>(3*t))&7) : (int)((hi>>(3*(t-8)))&7);
            int px=bx*4+(t&3), py=by*4+(t>>2); out[(size_t)py*W+px]=(uint8_t)pal[idx]; }
    }
}

// A DS1 .tpf embeds one full DDS per page; scan for the "DDS " magic and decode each (page order
// == CCM TexIndex order).
static bool LoadTpfPages(const std::wstring& path, std::vector<std::vector<uint8_t>>& pages, int& W, int& H){
    std::vector<uint8_t> d=ReadAll(path); if(d.size()<0x80) return false; W=H=0;
    for(size_t i=0;i+0x80<=d.size();){
        if(!(d[i]=='D'&&d[i+1]=='D'&&d[i+2]=='S'&&d[i+3]==' ')){ ++i; continue; }
        if(i+0x58>d.size()) break;
        int h=(int)rdU32(&d[i+0x0C]), w=(int)rdU32(&d[i+0x10]);
        if(w<=0||h<=0||w>4096||h>4096||(w&3)||(h&3)){ ++i; continue; }
        if(!(d[i+0x54]=='D'&&d[i+0x55]=='X'&&d[i+0x56]=='T'&&d[i+0x57]=='5')){ ++i; continue; }
        size_t topBytes=(size_t)(w/4)*(h/4)*16;
        if(i+0x80+topBytes>d.size()){ ++i; continue; }
        if(W==0){ W=w; H=h; }
        std::vector<uint8_t> a; DecodeBC3Alpha(&d[i],w,h,a); pages.push_back(std::move(a));
        i += 0x80+topBytes;   // skip this page (incl. its mip chain remainder is re-scanned harmlessly)
    }
    return !pages.empty();
}

// SoulsFormats CCM v1 (DS1): normalized-UV glyph rects resolved through code groups.
static bool LoadCcm(const std::wstring& path, std::vector<Glyph>& out){
    std::vector<uint8_t> d=ReadAll(path); if(d.size()<0x20) return false;
    uint32_t fsize=rdU32(&d[4]);
    int texW=rdS16(&d[0x0A]), texH=rdS16(&d[0x0C]);
    int cg=rdS16(&d[0x10]); uint32_t goff=rdU32(&d[0x18]);
    if(goff<0x20 || goff>d.size() || texW<=0 || texH<=0) return false;
    int gcount=(int)((fsize-goff)/24);
    if(gcount<=0 || goff+(size_t)gcount*24>d.size()) return false;
    std::vector<Glyph> gl((size_t)gcount);
    for(int i=0;i<gcount;++i){ const uint8_t* p=&d[goff+(size_t)24*i];
        float u1x=rdF32(p),u1y=rdF32(p+4),u2x=rdF32(p+8),u2y=rdF32(p+12);
        Glyph g; g.code=0;
        g.x=(int)(u1x*texW+0.5f); g.y=(int)(u1y*texH+0.5f);
        g.w=(int)((u2x-u1x)*texW+0.5f); g.h=(int)((u2y-u1y)*texH+0.5f);
        g.pre=rdS16(p+16); g.adv=rdS16(p+20); g.tex=rdS16(p+22);
        gl[(size_t)i]=g;
    }
    for(int i=0;i<cg;++i){ const uint8_t* p=&d[0x20+(size_t)12*i];
        int s=(int)rdU32(p), e=(int)rdU32(p+4), gi=(int)rdU32(p+8);
        if(e<s || e-s>0x20000) continue;
        for(int c=s;c<=e;++c){ int idx=gi+(c-s); if(idx>=0&&idx<gcount){ Glyph g=gl[(size_t)idx]; g.code=(uint32_t)c; out.push_back(g);} }
    }
    return true;
}

// FNV-1a over (size, mtime) of each present source file -> staleness key.
static uint32_t SourceSignature(const std::wstring& fontDir, const wchar_t* const* langs, int nlang){
    uint32_t hsh=2166136261u;
    auto mix=[&](const void* pp,size_t n){ const uint8_t* p=(const uint8_t*)pp; for(size_t i=0;i<n;++i){ hsh^=p[i]; hsh*=16777619u; } };
    for(int i=0;i<nlang;++i) for(int k=0;k<2;++k){
        std::wstring f=fontDir+langs[i]+(k?L"\\DSFont24.ccm":L"\\DSFont24.tpf");
        WIN32_FILE_ATTRIBUTE_DATA fa;
        if(GetFileAttributesExW(f.c_str(),GetFileExInfoStandard,&fa)){
            mix(&fa.nFileSizeLow,4); mix(&fa.nFileSizeHigh,4); mix(&fa.ftLastWriteTime,sizeof(FILETIME));
        }
    }
    hsh ^= BLOB_VERSION*2654435761u;
    return hsh;
}

// Extract + merge all glyphs, write the blob. Returns true on success.
static bool Generate(const std::wstring& fontDir, const std::wstring& blobPath){
    const wchar_t* langs[]={L"english",L"japanese",L"korean",L"tchinese"};
    const int NL=4;

    struct Out { uint32_t code; int w,h,xoff,adv; std::vector<uint8_t> bmp; };
    std::vector<Out> out; out.reserve(12000);
    std::unordered_set<uint32_t> seen; seen.reserve(24000);
    int maxH=0; bool anyEnglish=false;

    for(int li=0; li<NL; ++li){
        std::wstring lb=fontDir+langs[li];
        std::vector<Glyph> glyphs;
        if(!LoadCcm(lb+L"\\DSFont24.ccm", glyphs)) continue;
        std::vector<std::vector<uint8_t>> pages; int W=0,H=0;
        if(!LoadTpfPages(lb+L"\\DSFont24.tpf", pages, W, H)) continue;
        if(li==0) anyEnglish=true;
        for(const Glyph& g : glyphs){
            if(g.code==0 || seen.count(g.code)) continue;
            if(g.tex<0 || g.tex>=(int)pages.size()) continue;
            if(g.w<=0||g.h<=0||g.x<0||g.y<0||g.x+g.w>W||g.y+g.h>H) continue;
            Out o; o.code=g.code; o.w=g.w; o.h=g.h; o.xoff=g.pre; o.adv=(g.adv>0?g.adv:g.pre+g.w);
            o.bmp.resize((size_t)g.w*g.h);
            const std::vector<uint8_t>& pg=pages[(size_t)g.tex];
            for(int r=0;r<g.h;++r) memcpy(&o.bmp[(size_t)r*g.w], &pg[(size_t)(g.y+r)*W+g.x], (size_t)g.w);
            if(g.h>maxH) maxH=g.h;
            seen.insert(g.code); out.push_back(std::move(o));
        }
    }
    if(!anyEnglish || out.empty()) return false;

    int lineHeight=maxH+3, baseY=(maxH>=5?maxH-5:maxH);

    std::vector<uint8_t> blob; blob.reserve(9u*1024*1024);
    auto pushN =[&](const void* p,size_t n){ const uint8_t* b=(const uint8_t*)p; blob.insert(blob.end(),b,b+n); };
    auto pushU32=[&](uint32_t v){ pushN(&v,4); };
    auto pushU16=[&](uint16_t v){ pushN(&v,2); };
    auto pushS16=[&](int16_t v){ pushN(&v,2); };
    pushN("MCTDEFNT",8);
    pushU32(BLOB_VERSION);
    pushU32(SourceSignature(fontDir,langs,NL));
    pushU16((uint16_t)lineHeight); pushU16((uint16_t)baseY); pushU16((uint16_t)maxH); pushU16(0);
    pushU32((uint32_t)out.size());
    for(const Out& o : out){
        pushU32(o.code);
        pushU16((uint16_t)o.w); pushU16((uint16_t)o.h);
        pushS16((int16_t)o.xoff); pushS16((int16_t)(maxH-o.h)); pushS16((int16_t)o.adv); pushU16(0);
        pushN(o.bmp.data(), o.bmp.size());
    }

    std::wstring tmp=blobPath+L".tmp";
    HANDLE h=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return false;
    size_t done=0; DWORD wr=0; bool ok=true;
    while(done<blob.size()){ if(!WriteFile(h,blob.data()+done,(DWORD)(blob.size()-done),&wr,nullptr)||wr==0){ok=false;break;} done+=wr; }
    CloseHandle(h);
    if(!ok){ DeleteFileW(tmp.c_str()); return false; }
    MoveFileExW(tmp.c_str(),blobPath.c_str(),MOVEFILE_REPLACE_EXISTING);

    // sidecar log so a first-run generation is auditable
    char buf[256]; int n=wsprintfA(buf,"glyphs=%u maxH=%d lineHeight=%d base=%d bytes=%u\r\n",
        (unsigned)out.size(),maxH,lineHeight,baseY,(unsigned)blob.size());
    HANDLE lh=CreateFileW((blobPath+L".log").c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(lh!=INVALID_HANDLE_VALUE){ DWORD w2; WriteFile(lh,buf,(DWORD)n,&w2,nullptr); CloseHandle(lh); }
    return true;
}

// (Re)generate the cache if missing or the source fonts changed. Cheap no-op when current.
static void GenerateFontCacheIfNeeded(const std::wstring& dataDir, const std::wstring& blobPath){
    std::wstring fontDir=dataDir+L"font\\";
    const wchar_t* langs[]={L"english",L"japanese",L"korean",L"tchinese"};
    uint32_t sig=SourceSignature(fontDir,langs,4);
    std::vector<uint8_t> cur=ReadAll(blobPath);
    if(cur.size()>=16 && memcmp(cur.data(),"MCTDEFNT",8)==0
       && rdU32(&cur[8])==BLOB_VERSION && rdU32(&cur[12])==sig)
        return;  // up to date
    Generate(fontDir, blobPath);
}

} // namespace dsfont

// ============================================================ DS covenant icon cache (classic mode)
// Bakes 8 covenant/role icons out of the game's own icon atlases (menu\menu_0-tpf\Icon20.dds and
// Icon40.dds) into mctde_dsicons.bin, which mctde_overlay draws next to phantom names in Classic
// Font mode. Icon positions come straight from the params (EquipParamGoods/Accessory iconId), so
// they are exact. Generated from the user's own files -- nothing copyrighted ships.
namespace dsicons {

static const uint32_t ICO_VERSION = 6;   // 6: + LB/RB/LT/RT button labels (indices 11-14)
static const int ICO_SZ = 28;   // baked square size; overlay scales to line height
static const int ICO_COUNT = 15;

// type index -> (atlas 0=Icon20 / 1=Icon40 / 2=Icon30 / 3=Menu04_2 / 4=Menu11, source cell rect on that atlas)
// Atlas 4 entries are copied at native size (not squashed to ICO_SZ): they're wide button labels.
struct IcoDef { int atlas, x0, y0, x1, y1; };
static const IcoDef ICO[ICO_COUNT] = {
    { 0,   0,   0,  81,  92 },  // 0 White Summon   : White Sign Soapstone (Icon20 cell0)
    { 0,  81,   0, 163,  92 },  // 1 Red Summon     : Red Sign Soapstone   (cell1)
    { 0, 163,   0, 246,  92 },  // 2 Red Invader    : Red Eye Orb          (cell2)
    { 0, 819,   0, 901,  92 },  // 3 Darkmoon       : Blue Eye Orb         (cell10)
    { 0, 246, 644, 328, 735 },  // 4 Gravelord      : Eye of Death         (cell87)
    { 1, 409, 277, 491, 368 },  // 5 Forest Hunter  : Cat Covenant Ring    (Icon40 cell41)
    { 0, 901, 184,1003, 277 },  // 6 Sun Summon     : Sunlight Medal       (cell35)
    { 0, 901,   0,1003,  92 },  // 7 Dragon phantom : Dragon Eye           (cell11)
    { 0, 410, 828, 492, 920 },  // 8 Host (human)   : Twin Humanities / Split Humanity (Icon20 col5,row9)
    { 0, 328, 828, 410, 920 },  // 9 Host (hollow)  : Humanity                         (Icon20 col4,row9)
    { 3, 126, 430, 168, 472 },  //10 Local marker   : gold lightning framed tile        (Menu04_2 col1,rowB)
    // The game's Xbox 360 shoulder/trigger labels from the in-menu tab hints ("LB<" ">RB" "LT<" ">RT"),
    // cropped to exclude the arrows. Link draws them in the controller-setup panel's hide line.
    { 4, 230, 131, 269, 156 },  //11 LB
    { 4, 240, 160, 283, 185 },  //12 RB
    { 4, 230, 197, 269, 222 },  //13 LT
    { 4, 240, 228, 284, 253 },  //14 RT
};

// Decode a DXT5 (BC3) DDS to full RGBA.
static void DecodeBC3RGBA(const uint8_t* dds, int W, int H, std::vector<uint8_t>& out){
    out.assign((size_t)W*H*4, 0);
    const uint8_t* blk = dds + 0x80; int bpr = W/4;
    for(int by=0;by<H/4;++by) for(int bx=0;bx<bpr;++bx){
        const uint8_t* b = blk + ((size_t)(by*bpr+bx)*16);
        int a0=b[0],a1=b[1],ap[8]; ap[0]=a0; ap[1]=a1;
        if(a0>a1){ for(int i=1;i<=6;++i) ap[i+1]=((7-i)*a0+i*a1+3)/7; }
        else{ for(int i=1;i<=4;++i) ap[i+1]=((5-i)*a0+i*a1+2)/5; ap[6]=0; ap[7]=255; }
        uint32_t alo=(uint32_t)b[2]|((uint32_t)b[3]<<8)|((uint32_t)b[4]<<16);
        uint32_t ahi=(uint32_t)b[5]|((uint32_t)b[6]<<8)|((uint32_t)b[7]<<16);
        uint16_t c0=(uint16_t)(b[8]|(b[9]<<8)), c1=(uint16_t)(b[10]|(b[11]<<8));
        int r[4],g[4],bl[4];
        r[0]=((c0>>11)&0x1f)*255/31; g[0]=((c0>>5)&0x3f)*255/63; bl[0]=(c0&0x1f)*255/31;
        r[1]=((c1>>11)&0x1f)*255/31; g[1]=((c1>>5)&0x3f)*255/63; bl[1]=(c1&0x1f)*255/31;
        r[2]=(2*r[0]+r[1])/3; g[2]=(2*g[0]+g[1])/3; bl[2]=(2*bl[0]+bl[1])/3;
        r[3]=(r[0]+2*r[1])/3; g[3]=(g[0]+2*g[1])/3; bl[3]=(bl[0]+2*bl[1])/3;
        uint32_t ci=(uint32_t)b[12]|((uint32_t)b[13]<<8)|((uint32_t)b[14]<<16)|((uint32_t)b[15]<<24);
        for(int t=0;t<16;++t){
            int ai = t<8 ? (int)((alo>>(3*t))&7) : (int)((ahi>>(3*(t-8)))&7);
            int cx = (int)((ci>>(2*t))&3);
            int px=bx*4+(t&3), py=by*4+(t>>2); size_t o=((size_t)py*W+px)*4;
            out[o]=(uint8_t)r[cx]; out[o+1]=(uint8_t)g[cx]; out[o+2]=(uint8_t)bl[cx]; out[o+3]=(uint8_t)ap[ai];
        }
    }
}

// mask -> right-shift (trailing zero bits)
static int MaskShift(uint32_t m){ if(!m) return 0; int s=0; while(!(m&1)){ m>>=1; ++s; } return s; }

// Extract the raw DDS bytes of a named texture out of a DS1 PTDE .tpf. Entries are 0x14 bytes
// (dataOffset, dataSize, format/type/mip/flags, nameOffset, unk); names are null-terminated ASCII at
// nameOffset. Matches on the basename (case-insensitive) so "Icon20" finds it regardless of any path.
// Validates the DDS magic before returning. This is how normal (UDSFM-only, not Yabber-unpacked)
// installs are read -- the loose DDS path is just a fast pre-check for further-unpacked installs.
static bool TpfExtractDDS(const std::wstring& tpfPath, const char* texName, std::vector<uint8_t>& out){
    std::vector<uint8_t> d = dsfont::ReadAll(tpfPath);
    if(d.size()<0x10 || !(d[0]=='T'&&d[1]=='P'&&d[2]=='F'&&d[3]==0)) return false;   // magic is "TPF\0"
    uint32_t count = dsfont::rdU32(&d[8]);
    if(count==0 || count>4096) return false;
    const size_t ENT=0x14;
    if(0x10+(size_t)count*ENT > d.size()) return false;
    for(uint32_t i=0;i<count;++i){
        const uint8_t* e=&d[0x10+(size_t)i*ENT];
        uint32_t off=dsfont::rdU32(e), sz=dsfont::rdU32(e+4), noff=dsfont::rdU32(e+0x0C);
        if(noff>=d.size()) continue;
        size_t maxn=d.size()-noff, nl=0; while(nl<maxn && d[noff+nl]) ++nl;
        std::string name((const char*)&d[noff], nl);
        size_t slash=name.find_last_of("\\/"); const char* base = (slash==std::string::npos)? name.c_str() : name.c_str()+slash+1;
        if(_stricmp(base, texName)!=0) continue;
        if((size_t)off+sz > d.size() || sz<0x80) return false;
        if(!(d[off]=='D'&&d[off+1]=='D'&&d[off+2]=='S'&&d[off+3]==' ')) return false;
        out.assign(d.begin()+off, d.begin()+off+sz);
        return true;
    }
    return false;
}

// Parse a DDS (DXT5 or uncompressed 32-bit) already in memory to RGBA. Returns false if unsupported.
static bool LoadDDSBytes(const std::vector<uint8_t>& d, std::vector<uint8_t>& rgba, int& W, int& H){
    if(d.size()<0x80 || !(d[0]=='D'&&d[1]=='D'&&d[2]=='S'&&d[3]==' ')) return false;
    H = (int)dsfont::rdU32(&d[0x0C]); W = (int)dsfont::rdU32(&d[0x10]);
    if(W<=0||H<=0||W>8192||H>8192) return false;

    if(d[0x54]=='D'&&d[0x55]=='X'&&d[0x56]=='T'&&d[0x57]=='5'){        // BC3 / DXT5
        if((W&3)||(H&3)) return false;
        if((size_t)0x80 + (size_t)(W/4)*(H/4)*16 > d.size()) return false;
        DecodeBC3RGBA(d.data(), W, H, rgba);
        return true;
    }
    // Uncompressed 32bpp (some atlases, e.g. Icon40, ship as raw A8R8G8B8, odd widths allowed).
    uint32_t bits = dsfont::rdU32(&d[0x58]);
    if(bits == 32){
        if((size_t)0x80 + (size_t)W*H*4 > d.size()) return false;
        uint32_t rm=dsfont::rdU32(&d[0x5C]), gm=dsfont::rdU32(&d[0x60]), bm=dsfont::rdU32(&d[0x64]), am=dsfont::rdU32(&d[0x68]);
        if(!rm&&!gm&&!bm){ rm=0x00FF0000; gm=0x0000FF00; bm=0x000000FF; am=0xFF000000; }  // assume A8R8G8B8
        int rs=MaskShift(rm), gs=MaskShift(gm), bs=MaskShift(bm), as=MaskShift(am);
        rgba.assign((size_t)W*H*4, 0);
        const uint8_t* px = &d[0x80];
        for(size_t i=0; i<(size_t)W*H; ++i){
            uint32_t v = dsfont::rdU32(px + i*4);
            rgba[i*4+0]=(uint8_t)((v&rm)>>rs);
            rgba[i*4+1]=(uint8_t)((v&gm)>>gs);
            rgba[i*4+2]=(uint8_t)((v&bm)>>bs);
            rgba[i*4+3]= am ? (uint8_t)((v&am)>>as) : 255;
        }
        return true;
    }
    return false;
}

static bool LoadDDS(const std::wstring& path, std::vector<uint8_t>& rgba, int& W, int& H){
    std::vector<uint8_t> d = dsfont::ReadAll(path);
    return LoadDDSBytes(d, rgba, W, H);
}

// Load a source atlas by texture name: prefer the loose DDS (Yabber-unpacked installs), otherwise
// pull it straight out of the packed .tpf (the normal UDSFM-only layout most users have).
static bool LoadAtlas(const std::wstring& looseDdsPath, const std::wstring& tpfPath, const char* texName,
                      std::vector<uint8_t>& rgba, int& W, int& H){
    if(LoadDDS(looseDdsPath, rgba, W, H)) return true;
    std::vector<uint8_t> dds;
    if(TpfExtractDDS(tpfPath, texName, dds) && LoadDDSBytes(dds, rgba, W, H)) return true;
    return false;
}

// Alpha-weighted box downscale of a source rect into an SZ x SZ RGBA icon.
static void ExtractIcon(const std::vector<uint8_t>& src, int W, int H, const IcoDef& r, std::vector<uint8_t>& out){
    out.assign((size_t)ICO_SZ*ICO_SZ*4, 0);
    int sw=r.x1-r.x0, sh=r.y1-r.y0; if(sw<=0||sh<=0) return;
    for(int dy=0;dy<ICO_SZ;++dy) for(int dx=0;dx<ICO_SZ;++dx){
        int sx0=r.x0+dx*sw/ICO_SZ, sx1=r.x0+(dx+1)*sw/ICO_SZ; if(sx1<=sx0)sx1=sx0+1;
        int sy0=r.y0+dy*sh/ICO_SZ, sy1=r.y0+(dy+1)*sh/ICO_SZ; if(sy1<=sy0)sy1=sy0+1;
        long ar=0,ag=0,ab=0,aa=0,n=0;
        for(int sy=sy0;sy<sy1;++sy) for(int sx=sx0;sx<sx1;++sx){
            if(sx<0||sy<0||sx>=W||sy>=H) continue; size_t o=((size_t)sy*W+sx)*4; int al=src[o+3];
            ar+=(long)src[o]*al; ag+=(long)src[o+1]*al; ab+=(long)src[o+2]*al; aa+=al; n++;
        }
        size_t o=((size_t)dy*ICO_SZ+dx)*4;
        if(aa>0){ out[o]=(uint8_t)(ar/aa); out[o+1]=(uint8_t)(ag/aa); out[o+2]=(uint8_t)(ab/aa); out[o+3]=(uint8_t)(aa/(n>0?n:1)); }
    }
}

// Straight copy of a source rect at native size (for the non-square button labels).
static void CopyRect(const std::vector<uint8_t>& src, int W, int H, const IcoDef& r, std::vector<uint8_t>& out, int& ow, int& oh){
    ow = r.x1 - r.x0; oh = r.y1 - r.y0; if(ow<=0||oh<=0){ ow=oh=0; out.clear(); return; }
    out.assign((size_t)ow*oh*4, 0);
    for(int y=0;y<oh;++y) for(int x=0;x<ow;++x){
        int sx=r.x0+x, sy=r.y0+y; if(sx<0||sy<0||sx>=W||sy>=H) continue;
        memcpy(&out[((size_t)y*ow+x)*4], &src[((size_t)sy*W+sx)*4], 4);
    }
}

static uint32_t IconSignature(const std::wstring& dataDir){
    uint32_t hsh=2166136261u;
    auto mix=[&](const void* pp,size_t n){ const uint8_t* p=(const uint8_t*)pp; for(size_t i=0;i<n;++i){ hsh^=p[i]; hsh*=16777619u; } };
    auto stat=[&](const std::wstring& path){ WIN32_FILE_ATTRIBUTE_DATA fa;
        if(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&fa)){ mix(&fa.nFileSizeLow,4); mix(&fa.ftLastWriteTime,sizeof(FILETIME)); } };
    std::wstring m0=dataDir+L"menu\\menu_0-tpf\\", m1=dataDir+L"menu\\menu_1-tpf\\";
    stat(m0+L"Icon20.dds"); stat(m0+L"Icon40.dds"); stat(m0+L"Icon30.dds"); stat(m1+L"Menu04_2.dds"); stat(m1+L"Menu11.dds");  // loose (if unpacked)
    stat(dataDir+L"menu\\menu_0.tpf"); stat(dataDir+L"menu\\menu_1.tpf");                                // packed (normal layout)
    hsh ^= ICO_VERSION*2654435761u; return hsh;
}

static void GenerateIconCacheIfNeeded(const std::wstring& dataDir, const std::wstring& blobPath){
    std::wstring menuDir  = dataDir + L"menu\\menu_0-tpf\\";   // loose DDS if this install unpacked the TPFs
    std::wstring menu1Dir = dataDir + L"menu\\menu_1-tpf\\";   // Menu04_2 (framed item tiles) lives here
    std::wstring tpf0 = dataDir + L"menu\\menu_0.tpf";         // packed source (Icon atlases)
    std::wstring tpf1 = dataDir + L"menu\\menu_1.tpf";         // packed source (Menu screens)
    uint32_t sig = IconSignature(dataDir);
    std::vector<uint8_t> cur = dsfont::ReadAll(blobPath);
    if(cur.size()>=16 && memcmp(cur.data(),"MCTDEICO",8)==0
       && dsfont::rdU32(&cur[8])==ICO_VERSION && dsfont::rdU32(&cur[12])==sig)
        return; // up to date

    std::vector<uint8_t> a20, a40, a30, aM042; int w20=0,h20=0,w40=0,h40=0,w30=0,h30=0,wM042=0,hM042=0;
    bool ok20 = LoadAtlas(menuDir+L"Icon20.dds",   tpf0, "Icon20",   a20, w20, h20);
    bool ok40 = LoadAtlas(menuDir+L"Icon40.dds",   tpf0, "Icon40",   a40, w40, h40);
    bool ok30 = LoadAtlas(menuDir+L"Icon30.dds",   tpf0, "Icon30",   a30, w30, h30);
    bool okM042 = LoadAtlas(menu1Dir+L"Menu04_2.dds", tpf1, "Menu04_2", aM042, wM042, hM042);
    std::vector<uint8_t> aM11; int wM11=0, hM11=0;
    bool okM11 = LoadAtlas(menu1Dir+L"Menu11.dds", tpf1, "Menu11", aM11, wM11, hM11);
    if(!ok20) return;   // Icon20 required; Icon40 / Icon30 / Menu04_2 optional

    std::vector<uint8_t> blob; blob.reserve((size_t)ICO_COUNT*ICO_SZ*ICO_SZ*4 + 64);
    auto pushN=[&](const void* p,size_t n){ const uint8_t* b=(const uint8_t*)p; blob.insert(blob.end(),b,b+n); };
    auto pU32=[&](uint32_t v){ pushN(&v,4); }; auto pU16=[&](uint16_t v){ pushN(&v,2); };
    pushN("MCTDEICO",8); pU32(ICO_VERSION); pU32(sig); pU16((uint16_t)ICO_SZ); pU16((uint16_t)ICO_COUNT);
    for(int i=0;i<ICO_COUNT;++i){
        std::vector<uint8_t> ic;
        if(ICO[i].atlas==4){                 // button label: native size, its own w x h
            int bw=0, bh=0;
            if(okM11) CopyRect(aM11,wM11,hM11,ICO[i],ic,bw,bh);
            if(bw<=0||bh<=0){ bw=ICO[i].x1-ICO[i].x0; bh=ICO[i].y1-ICO[i].y0; ic.assign((size_t)bw*bh*4,0); }  // missing -> blank
            pU16((uint16_t)bw); pU16((uint16_t)bh);
            pushN(ic.data(), ic.size());
            continue;
        }
        if(ICO[i].atlas==0)                  ExtractIcon(a20,w20,h20,ICO[i],ic);
        else if(ICO[i].atlas==1 && ok40)     ExtractIcon(a40,w40,h40,ICO[i],ic);
        else if(ICO[i].atlas==2 && ok30)     ExtractIcon(a30,w30,h30,ICO[i],ic);
        else if(ICO[i].atlas==3 && okM042)   ExtractIcon(aM042,wM042,hM042,ICO[i],ic);
        else                                 ic.assign((size_t)ICO_SZ*ICO_SZ*4,0);   // source atlas missing -> blank
        pU16((uint16_t)ICO_SZ); pU16((uint16_t)ICO_SZ);
        pushN(ic.data(), ic.size());
    }
    std::wstring tmp=blobPath+L".tmp";
    HANDLE h=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return;
    DWORD wr=0; size_t done=0; bool okw=true;
    while(done<blob.size()){ if(!WriteFile(h,blob.data()+done,(DWORD)(blob.size()-done),&wr,nullptr)||wr==0){okw=false;break;} done+=wr; }
    CloseHandle(h);
    if(okw) MoveFileExW(tmp.c_str(),blobPath.c_str(),MOVEFILE_REPLACE_EXISTING); else DeleteFileW(tmp.c_str());
}

} // namespace dsicons

// ============================================================ HP gauge frame cache (Souls-style bar)
// Bakes the game's OWN segmented HP-gauge frame out of menu\menu_1-tpf\Menu08.dds into
// mctde_dsgauge.bin, which the overlay blits over its red fill so the phantom-list HP bar matches the
// in-game gauge (black ruler frame: divider + minor ticks + a bold right end-cap). Two RGBA slices are
// stored: a 52x18 middle tile that tiles horizontally at native scale (its own left edge is a divider,
// so it doubles as the left border), and an 8x18 right end-cap. Slice rects were measured pixel-exact
// from the atlas. Generated from the user's own files -- nothing copyrighted ships.
namespace dsgauge {

static const uint32_t GAU_VERSION = 4;
struct Rect { int x, y, w, h; };
// The HP-gauge ruler frame is the finer band at y438-451 (NOT the coarser one lower in the atlas).
// The tile starts at y438 (the solid top bar); y437 above it is a speckly dashed row -- excluded so
// no semi-transparent junk hangs above the bar.
static const Rect GAU_TILE = { 124, 438, 51, 14 };  // divider + 4 minor ticks + continuous top/bottom bars
static const Rect GAU_CAP  = { 123, 438,  4, 14 };  // clean divider closing the bar's right edge

// Copy an RGBA sub-rect out of a decoded atlas (src is W*H RGBA).
static void ExtractRect(const std::vector<uint8_t>& src, int W, int H, const Rect& r, std::vector<uint8_t>& out){
    out.assign((size_t)r.w*r.h*4, 0);
    for(int j=0;j<r.h;++j) for(int i=0;i<r.w;++i){
        int sx=r.x+i, sy=r.y+j; if(sx<0||sy<0||sx>=W||sy>=H) continue;
        size_t s=((size_t)sy*W+sx)*4, d=((size_t)j*r.w+i)*4;
        out[d]=src[s]; out[d+1]=src[s+1]; out[d+2]=src[s+2]; out[d+3]=src[s+3];
    }
}

static uint32_t GaugeSignature(const std::wstring& dataDir){
    uint32_t hsh=2166136261u;
    auto mix=[&](const void* pp,size_t n){ const uint8_t* p=(const uint8_t*)pp; for(size_t i=0;i<n;++i){ hsh^=p[i]; hsh*=16777619u; } };
    auto stat=[&](const std::wstring& path){ WIN32_FILE_ATTRIBUTE_DATA fa;
        if(GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&fa)){ mix(&fa.nFileSizeLow,4); mix(&fa.ftLastWriteTime,sizeof(FILETIME)); } };
    stat(dataDir+L"menu\\menu_1-tpf\\Menu08.dds");   // loose (if unpacked)
    stat(dataDir+L"menu\\menu_1.tpf");               // packed (normal layout)
    hsh ^= GAU_VERSION*2654435761u; return hsh;
}

static void GenerateGaugeCacheIfNeeded(const std::wstring& dataDir, const std::wstring& blobPath){
    uint32_t sig = GaugeSignature(dataDir);
    std::vector<uint8_t> cur = dsfont::ReadAll(blobPath);
    if(cur.size()>=16 && memcmp(cur.data(),"MCTDEGAU",8)==0
       && dsfont::rdU32(&cur[8])==GAU_VERSION && dsfont::rdU32(&cur[12])==sig)
        return; // up to date

    std::vector<uint8_t> atlas; int W=0,H=0;
    if(!dsicons::LoadAtlas(dataDir+L"menu\\menu_1-tpf\\Menu08.dds", dataDir+L"menu\\menu_1.tpf", "Menu08", atlas, W, H)) return;
    if(GAU_TILE.x+GAU_TILE.w>W || GAU_TILE.y+GAU_TILE.h>H ||
       GAU_CAP.x+GAU_CAP.w>W || GAU_CAP.y+GAU_CAP.h>H) return;

    std::vector<uint8_t> tile, cap;
    ExtractRect(atlas, W, H, GAU_TILE, tile);
    ExtractRect(atlas, W, H, GAU_CAP,  cap);

    std::vector<uint8_t> blob; blob.reserve(tile.size()+cap.size()+64);
    auto pushN=[&](const void* p,size_t n){ const uint8_t* b=(const uint8_t*)p; blob.insert(blob.end(),b,b+n); };
    auto pU32=[&](uint32_t v){ pushN(&v,4); }; auto pU16=[&](uint16_t v){ pushN(&v,2); };
    pushN("MCTDEGAU",8); pU32(GAU_VERSION); pU32(sig);
    pU16((uint16_t)GAU_TILE.w); pU16((uint16_t)GAU_TILE.h);
    pU16((uint16_t)GAU_CAP.w);  pU16((uint16_t)GAU_CAP.h);
    pushN(tile.data(), tile.size());
    pushN(cap.data(),  cap.size());

    std::wstring tmp=blobPath+L".tmp";
    HANDLE h=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return;
    DWORD wr=0; size_t done=0; bool okw=true;
    while(done<blob.size()){ if(!WriteFile(h,blob.data()+done,(DWORD)(blob.size()-done),&wr,nullptr)||wr==0){okw=false;break;} done+=wr; }
    CloseHandle(h);
    if(okw) MoveFileExW(tmp.c_str(),blobPath.c_str(),MOVEFILE_REPLACE_EXISTING); else DeleteFileW(tmp.c_str());
}

} // namespace dsgauge

static bool LaunchGame() {
    // Mark the game process as launcher-spawned so mctde-Link's launcher guard lets it run
    // (the child inherits this env var). Without it, the mod relaunches the launcher and quits.
    SetEnvironmentVariableW(L"MCTDE_VIA_LAUNCHER", L"1");

    // Keep this install on the shared mctde matchmaking appid before the game's Steam init runs.
    EnsureSteamAppId();

    // Bake the game's own DSFont24 UI font (+ CJK from the other language packs, for Steam names)
    // into the overlay's font cache. First launch does the extraction; later launches no-op unless
    // the source fonts changed. Blocks briefly here by design -- must exist before the overlay loads.
    {
        std::wstring cld = ChainloadDir();
        CreateDirectoryW(cld.c_str(), nullptr);
        dsfont::GenerateFontCacheIfNeeded(g_dir, cld + L"mctde_dsfont.bin");
        dsicons::GenerateIconCacheIfNeeded(g_dir, cld + L"mctde_dsicons.bin");
        dsgauge::GenerateGaugeCacheIfNeeded(g_dir, cld + L"mctde_dsgauge.bin");
    }

    // Unless the user opted into AA via the DSFix config's Advanced Options, force antialiasing
    // off in dsfix.ini before launch -- SMAA/SSAO collide with the overlay and corrupt the world
    // render. Only rewrites when it's actually on; harmless if DSFix isn't installed.
    if (!AaOptIn() && FileExists(DsfixIniPath())) {
        std::string ini = ReadFileUtf8(DsfixIniPath());
        if (DsfixGet(ini, "aaType", "SMAA") != "none")
            WriteFileUtf8(DsfixIniPath(), DsfixSet(ini, "aaType", "none"));
    }

    // Linux / Proton: the game already renders on Vulkan through Proton's own DXVK, so
    // forcing mctde-Link to load our bundled Windows DXVK on top of that is redundant and
    // can glitch. If RealD3D9Path points at our bundled d3d9_dxvk.dll, clear it here so the
    // "real" d3d9 is Proton's DXVK. dxvk.conf still applies (Proton's DXVK reads it). A
    // user's own custom RealD3D9Path (pointing elsewhere) is left untouched.
    if (RunningUnderWine()) {
        std::wstring mlini = PathIn(L"mctde-link.ini");
        wchar_t cur[512] = {0};
        GetPrivateProfileStringW(L"Compatibility", L"RealD3D9Path", L"", cur, 512, mlini.c_str());
        std::wstring v = cur;
        size_t slash = v.find_last_of(L"\\/");
        std::wstring base = (slash == std::wstring::npos) ? v : v.substr(slash + 1);
        if (!base.empty() && _wcsicmp(base.c_str(), L"d3d9_dxvk.dll") == 0)
            WritePrivateProfileStringW(L"Compatibility", L"RealD3D9Path", nullptr, mlini.c_str());
    }

    const wchar_t* exes[] = { L"DARKSOULS.exe", L"DATA.exe" };
    for (const wchar_t* exe : exes) {
        std::wstring full = PathIn(exe);
        if (!FileExists(full)) continue;
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi = {0};
        std::wstring cmd = L"\"" + full + L"\"";
        std::vector<wchar_t> cmdbuf(cmd.begin(), cmd.end());
        cmdbuf.push_back(0);
        if (CreateProcessW(full.c_str(), cmdbuf.data(), nullptr, nullptr, FALSE,
                           0, nullptr, g_dir.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return true;
        }
    }
    MessageBoxW(nullptr,
        L"Could not find DARKSOULS.exe (or DATA.exe) next to the launcher.\n"
        L"Place mctde_launcher.exe in your Dark Souls PTDE DATA folder.",
        L"mctde Launcher", MB_OK | MB_ICONERROR);
    return false;
}

// ------------------------------------------------------------ DSFix config dialog

// Comboboxes and trackbars normally grab the mouse wheel and change their value when the
// pointer merely hovers over them -- so scrolling the settings page silently edits settings.
// Subclass them to forward the wheel to the scrolling parent instead; a combobox keeps the
// wheel only while its list is actually dropped open (so the open list still scrolls).
static LRESULT CALLBACK NoWheelProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC orig = (WNDPROC)GetPropW(h, L"mctdeOrigProc");
    if (m == WM_MOUSEWHEEL) {
        wchar_t cls[32] = {0}; GetClassNameW(h, cls, 32);
        bool combo = (_wcsicmp(cls, L"ComboBox") == 0);
        if (!combo || !SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0)) {
            if (HWND p = GetParent(h)) SendMessageW(p, WM_MOUSEWHEEL, w, l);
            return 0;
        }
    }
    if (m == WM_NCDESTROY) {
        LRESULT r = CallWindowProcW(orig, h, m, w, l);
        RemovePropW(h, L"mctdeOrigProc");
        return r;
    }
    return CallWindowProcW(orig, h, m, w, l);
}
static void NoWheel(HWND h) {
    WNDPROC orig = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)NoWheelProc);
    SetPropW(h, L"mctdeOrigProc", (HANDLE)orig);
}

static HWND DsMakeLabel(HWND parent, const wchar_t* text, int x, int y, int w) {
    HWND h = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, w, 18, parent, nullptr, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    return h;
}
// A clean, semibold, accent section header (ThemeHandle colours any g_hdrFont control with ThAccent).
static HWND DsMakeHeader(HWND parent, const wchar_t* text, int x, int y, int w) {
    HWND h = CreateWindowW(L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                           x, y, w, 18, parent, nullptr, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)(g_hdrFont ? g_hdrFont : g_uiFont), TRUE);
    return h;
}
static HWND DsMakeEdit(HWND parent, int id, const std::string& val, int x, int y, int w) {
    std::wstring wv(val.begin(), val.end());
    HWND h = CreateWindowW(L"EDIT", wv.c_str(), WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                           x, y, w, 22, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    return h;
}
static void MakeComboFlat(HWND h);   // defined just below
static HWND DsMakeCombo(HWND parent, int id, int x, int y, int w,
                        const std::vector<std::wstring>& items, const std::string& current) {
    HWND h = CreateWindowW(L"COMBOBOX", L"",
                           WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
                           x, y, w, 200, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    std::wstring cur(current.begin(), current.end());
    int sel = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)items[i].c_str());
        if (_wcsicmp(items[i].c_str(), cur.c_str()) == 0) sel = (int)i;
    }
    SendMessageW(h, CB_SETCURSEL, sel, 0);
    NoWheel(h);
    MakeComboFlat(h);
    return h;
}
// ---- flat, modern combobox ----
// We custom-paint the closed field (flat fill + text + chevron + rounded border) and theme the
// drop-down list items, so the dropdowns stop looking like Win98 native combos.
static void DrawComboListItem(LPDRAWITEMSTRUCT di) {
    if ((int)di->itemID < 0) { return; }
    bool sel = (di->itemState & ODS_SELECTED) != 0;
    HBRUSH bb = CreateSolidBrush(sel ? ThAccent() : ThField()); FillRect(di->hDC, &di->rcItem, bb); DeleteObject(bb);
    wchar_t txt[160] = {0}; SendMessageW(di->hwndItem, CB_GETLBTEXT, di->itemID, (LPARAM)txt);
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, sel ? (g_dark ? RGB(28,22,10) : RGB(255,250,242)) : ThText());
    HFONT of = (HFONT)SelectObject(di->hDC, g_uiFont);
    RECT tr = di->rcItem; tr.left += 9;
    DrawTextW(di->hDC, txt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(di->hDC, of);
}
static LRESULT CALLBACK ComboProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    WNDPROC orig = (WNDPROC)GetPropW(h, L"mctdeCombo");
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        bool enabled = IsWindowEnabled(h) != 0;
        bool focused = (GetFocus() == h);
        HBRUSH fb = CreateSolidBrush(enabled ? ThField() : ThBtn()); FillRect(dc, &rc, fb); DeleteObject(fb);
        int sel = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
        wchar_t txt[160] = {0}; if (sel >= 0) SendMessageW(h, CB_GETLBTEXT, sel, (LPARAM)txt);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, enabled ? ThText() : (g_dark ? RGB(120,120,120) : RGB(150,150,150)));
        HFONT of = (HFONT)SelectObject(dc, g_uiFont);
        RECT tr = rc; tr.left += 9; tr.right -= 22;
        DrawTextW(dc, txt, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, of);
        Gdiplus::Graphics g(dc); g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen cp(GpC(ThText(), 190), 1.6f);
        float cx = rc.right - 13.0f, cy = (rc.top + rc.bottom) / 2.0f - 1.0f;
        g.DrawLine(&cp, cx - 4, cy - 1.0f, cx, cy + 3.0f);
        g.DrawLine(&cp, cx, cy + 3.0f, cx + 4, cy - 1.0f);
        // Pass the full outer rect + pen width; GpStrokeRound insets by pw/2 itself, so the border
        // is an even thickness on all four sides (the old double-inset made it look uneven/broken).
        float bw = focused ? 2.0f : 1.0f;
        GpStrokeRound(g, 0.0f, 0.0f, (float)rc.right, (float)rc.bottom, 5.0f,
                      GpC(focused ? ThAccent() : ThBorder(), focused ? 255 : 170), bw);
        EndPaint(h, &ps);
        return 0;
    }
    LRESULT r = CallWindowProcW(orig, h, m, w, l);
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS || m == CB_SETCURSEL) InvalidateRect(h, nullptr, FALSE);
    return r;
}
static void MakeComboFlat(HWND h) {
    SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, 22);   // closed field height
    SendMessageW(h, CB_SETITEMHEIGHT, 0, 22);            // drop-down row height
    WNDPROC prev = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)ComboProc);
    SetPropW(h, L"mctdeCombo", (HANDLE)prev);
}
static HWND DsMakeCheck(HWND parent, int id, const wchar_t* text, bool checked) {
    HWND h = CreateWindowW(L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                           0, 0, 10, 22, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    SendMessageW(h, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
    MakeToggle(h);   // render as a modern slide switch
    return h;
}
// small helpers to read control state
static bool   CtlChecked(HWND h) { return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static std::string CtlText(HWND h) {
    wchar_t b[128] = {0}; GetWindowTextW(h, b, 128);
    std::wstring w(b); return std::string(w.begin(), w.end());
}
static std::string CtlCombo(HWND h) {
    int s = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
    wchar_t b[64] = {0}; SendMessageW(h, CB_GETLBTEXT, s, (LPARAM)b);
    std::wstring w(b); return std::string(w.begin(), w.end());
}

// DLLs in the DATA folder that could be chainloaded by DSFix's dinput8dllWrapper --
// excludes DSFix's own dinput8.dll, the d3d9.dll proxy, and DLLs that are core to the
// vanilla game (chaining those would do nothing useful or break the game). "none" leads.
static bool IsCoreDll(const wchar_t* n) {
    static const wchar_t* core[] = {
        L"dinput8.dll", L"d3d9.dll", L"fmodex.dll", L"fmod_event.dll",
        L"steam_api.dll", L"steam_api64.dll"
    };
    for (auto c : core) if (_wcsicmp(n, c) == 0) return true;
    return false;
}
static std::vector<std::wstring> DetectChainDlls() {
    std::vector<std::wstring> out;
    out.push_back(L"none");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g_dir + L"*.dll").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (IsCoreDll(fd.cFileName)) continue;
            out.push_back(fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

// A chain dropdown listing the detected DLLs (+ "none"), keeping a configured-but-absent
// value selectable so it isn't silently lost.
static HWND MakeChainCombo(HWND parent, int id, const std::string& cur) {
    std::vector<std::wstring> items = DetectChainDlls();
    std::wstring cw(cur.begin(), cur.end());
    bool present = false;
    for (auto& s : items) if (_wcsicmp(s.c_str(), cw.c_str()) == 0) { present = true; break; }
    if (!present && !cur.empty()) items.push_back(cw);
    return DsMakeCombo(parent, id, 0, 0, 240, items, cur);
}

// Combos whose visible label differs from the value stored in dsfix.ini.
static const std::vector<std::wstring> AAQ_LBL  = { L"Low", L"Medium", L"High", L"Ultra" };
static const std::vector<std::string>  AAQ_VAL  = { "1", "2", "3", "4" };
static const std::vector<std::wstring> SSAO_LBL = { L"Off", L"Medium", L"High", L"Ultra" };
static const std::vector<std::string>  SSAO_VAL = { "0", "1", "2", "3" };
static const std::vector<std::wstring> FILT_LBL = { L"None", L"Bilinear", L"Anisotropic" };
static const std::vector<std::string>  FILT_VAL = { "0", "1", "2" };
// DSFix logLevel 0-11 (higher = more logging = more per-frame disk I/O). 0 = off, recommended
// for play; the higher levels are debug-only and can cause frametime spikes.
static const std::vector<std::wstring> LOG_LBL = {
    L"Off (0)", L"1", L"2", L"3", L"4", L"5", L"6", L"7", L"8", L"9", L"10", L"11" };
static const std::vector<std::string>  LOG_VAL = {
    "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11" };

static HWND MakeMappedCombo(HWND parent, int id, int w,
                            const std::vector<std::wstring>& labels,
                            const std::vector<std::string>& values, const std::string& cur) {
    HWND h = CreateWindowW(L"COMBOBOX", L"",
                           WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
                           0, 0, w, 200, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    int sel = 0;
    for (size_t i = 0; i < labels.size(); ++i) {
        SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)labels[i].c_str());
        if (values[i] == cur) sel = (int)i;
    }
    SendMessageW(h, CB_SETCURSEL, sel, 0);
    NoWheel(h);
    MakeComboFlat(h);
    return h;
}
static std::string MappedValue(HWND h, const std::vector<std::string>& values) {
    int s = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
    if (s < 0 || s >= (int)values.size()) s = 0;
    return values[s];
}
// Select the combo entry whose visible label matches (case-insensitive). No-op if absent.
static void SetCombo(HWND h, const wchar_t* label) {
    int n = (int)SendMessageW(h, CB_GETCOUNT, 0, 0);
    for (int i = 0; i < n; ++i) {
        wchar_t b[64] = {0}; SendMessageW(h, CB_GETLBTEXT, i, (LPARAM)b);
        if (_wcsicmp(b, label) == 0) { SendMessageW(h, CB_SETCURSEL, i, 0); return; }
    }
}

static std::string g_dsText;        // loaded dsfix.ini contents, edited on save
static bool g_advanced = false;     // Advanced Options toggle (per-open, not persisted)
static bool g_fpsStabInit = false;  // initial basic-mode "FPS Stabilizer" state (for change detection)
static bool g_defDofInit = false;   // initial basic-mode "Original DoF" state (for change detection)
// HUD Mod values live here; the HUD sub-window edits them, the main Save writes them.
static std::string g_hudEn, g_hudMin, g_hudScale, g_hudOpacity;

// Every config control we need to lay out / read back.
struct DsUi {
    HWND adv, hdrVideo;
    HWND lblRes, rw, resX, rh;
    HWND lblOut, pw, outX, ph;
    HWND lblAA, aaType, lblAAQ, aaQual;
    HWND lblSSAO, ssao, lblFilter, filter;
    HWND border;
    HWND hudMod;
    HWND hdrCursor, capCur, disCur;
    HWND hdrOther, skipIntro, lblLog, logLvl;
    HWND hdrDinput, dinput[10];
    HWND hdrDof, lblDofRes, dofRes, disDofScale, lblDofBlur, dofBlur, defDof;
    HWND hdrFps, unlockFps, lblFpsLimit, fpsLimit, lblFpsThresh, fpsThresh, fpsStab;
    HWND hdrBackup, enBackup, lblBkpInt, bkpInt, lblBkpMax, bkpMax;
    HWND hdrNotReady, forceWin, enVsync, lblFsHz, fsHz;
    HWND credit, editIni, revert;
};
static DsUi U;

// Shared client width for the tabbed Settings window and both of its panels.
static const int SET_CW = 500;
static int g_dsScroll = 0;   // DSFix panel scroll offset (its content can exceed the viewport)

// ---------------- HUD Mod sub-window ----------------
// Everything except the master "Enable HUD Mod" checkbox is greyed out when it's unchecked.
static void HudSetGroupEnabled(HWND w, bool en) {
    EnableWindow(GetDlgItem(w, IDC_HUD_MIN), en);
    EnableWindow(GetDlgItem(w, IDC_HUD_LBL_SCALE), en);
    EnableWindow(GetDlgItem(w, IDC_HUD_SCALE), en);
    EnableWindow(GetDlgItem(w, IDC_HUD_LBL_OP), en);
    EnableWindow(GetDlgItem(w, IDC_HUD_OP), en);
}

static LRESULT CALLBACK HudWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        int lx = 16, fx = 180, y = 16, dy = 30;
        DsMakeCheck(hWnd, IDC_HUD_EN,  L"Enable HUD Mod",     g_hudEn == "1");
        SetWindowPos(GetDlgItem(hWnd, IDC_HUD_EN), nullptr, lx, y, 250, 22, SWP_NOZORDER); y += dy;
        DsMakeCheck(hWnd, IDC_HUD_MIN, L"Minimal HUD",        g_hudMin == "1");
        SetWindowPos(GetDlgItem(hWnd, IDC_HUD_MIN), nullptr, lx, y, 250, 22, SWP_NOZORDER); y += dy;
        HWND ls = CreateWindowW(L"STATIC", L"HUD scale factor", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                lx, y + 3, 150, 18, hWnd, (HMENU)IDC_HUD_LBL_SCALE, g_inst, nullptr);
        SendMessageW(ls, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        DsMakeEdit(hWnd, IDC_HUD_SCALE, g_hudScale, fx, y, 70); y += dy;
        HWND lo = CreateWindowW(L"STATIC", L"Opacity (0-1)", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                lx, y + 3, 150, 18, hWnd, (HMENU)IDC_HUD_LBL_OP, g_inst, nullptr);
        SendMessageW(lo, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        DsMakeEdit(hWnd, IDC_HUD_OP, g_hudOpacity, fx, y, 70); y += dy + 6;
        HWND s = CreateWindowW(L"BUTTON", L"Save", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | BS_OWNERDRAW,
                               fx, y, 70, 28, hWnd, (HMENU)IDC_HUD_SAVE, g_inst, nullptr);
        HWND c = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                               fx + 80, y, 70, 28, hWnd, (HMENU)IDC_HUD_CANCEL, g_inst, nullptr);
        SendMessageW(s, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        HudSetGroupEnabled(hWnd, g_hudEn == "1");   // initial grey-out state
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_HUD_EN) {
            HudSetGroupEnabled(hWnd, CtlChecked(GetDlgItem(hWnd, IDC_HUD_EN)));
            return 0;
        }
        if (LOWORD(wParam) == IDC_HUD_SAVE) {
            g_hudEn      = CtlChecked(GetDlgItem(hWnd, IDC_HUD_EN)) ? "1" : "0";
            g_hudMin     = CtlChecked(GetDlgItem(hWnd, IDC_HUD_MIN)) ? "1" : "0";
            g_hudScale   = CtlText(GetDlgItem(hWnd, IDC_HUD_SCALE));
            g_hudOpacity = CtlText(GetDlgItem(hWnd, IDC_HUD_OP));
            DestroyWindow(hWnd);
            return 0;
        }
        if (LOWORD(wParam) == IDC_HUD_CANCEL) { DestroyWindow(hWnd); return 0; }
        return 0;
    case WM_CLOSE: DestroyWindow(hWnd); return 0;
    case WM_DESTROY:
        if (HWND owner = GetWindow(hWnd, GW_OWNER)) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void OpenHudConfig(HWND owner) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = HudWndProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"mctdeHudConfig";
        RegisterClassW(&wc);
        registered = true;
    }
    RECT rc; GetWindowRect(owner, &rc);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"mctdeHudConfig", L"HUD Mod",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        rc.left + 50, rc.top + 60, 360, 215, owner, nullptr, g_inst, nullptr);
    EnableWindow(owner, FALSE);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (!IsWindow(dlg)) break;
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
}

// ---------------- layout (depends on g_advanced) ----------------
// position helper (default height suits single-line labels) + visibility helper.
// mv() subtracts the panel scroll offset so the whole form scrolls as a unit.
static void mv(HWND h, int x, int y, int w, int ht = 18) { SetWindowPos(h, nullptr, x, y - g_dsScroll, w, ht, SWP_NOZORDER); }
static void sh(HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); }

// Lay the DSFix controls out inside the panel's client area and return the total content
// height (the Settings host uses it to size the vertical scrollbar). No longer resizes any
// window: the panel is a fixed-size, scrolling child of the tabbed Settings dialog.
static int DsfixLayout(HWND hWnd) {
    const bool adv = g_advanced;
    const int LX = 16, FX = 178, ROW = 30, HDR = 28;   // looser row pitch + header gap for breathing room
    RECT cr; GetClientRect(hWnd, &cr);
    const int CWp = max(360, (int)cr.right);   // panel client width (excludes the scrollbar)
    int y = 16;

    mv(U.adv, LX, y, 250, 22);
    mv(U.editIni, CWp - 126, y, 110, 24);   // top-right: open dsfix.ini in the default editor
    y += 30;

    // --- Video ---
    mv(U.hdrVideo, LX, y, 250, 18); y += HDR;
    mv(U.lblRes, LX, y + 3, 150); mv(U.rw, FX, y, 56, 22); mv(U.resX, FX + 60, y + 3, 10, 18); mv(U.rh, FX + 74, y, 56, 22); y += ROW;
    mv(U.lblOut, LX, y + 3, 150); mv(U.pw, FX, y, 56, 22); mv(U.outX, FX + 60, y + 3, 10, 18); mv(U.ph, FX + 74, y, 56, 22); y += ROW;
    // AA is Advanced-only: by default the launcher forces it off before every launch (overlay
    // collision), so it's hidden in basic mode and surfaced under Advanced for deliberate opt-in.
    sh(U.lblAA, adv); sh(U.aaType, adv); sh(U.lblAAQ, adv); sh(U.aaQual, adv);
    if (adv) {
        mv(U.lblAA, LX, y + 3, 28); mv(U.aaType, 48, y, 96, 200); mv(U.lblAAQ, 150, y + 3, 66); mv(U.aaQual, 220, y, 80, 200); y += ROW;
    }
    mv(U.lblSSAO, LX, y + 3, 40); mv(U.ssao, 58, y, 78, 200); mv(U.lblFilter, 150, y + 3, 110); mv(U.filter, 262, y, 110, 200); y += ROW;
    mv(U.border, LX, y, 250, 22); y += ROW;        // normal left checkbox
    // HUD Mod is Advanced-only: its sub-window recomposites the whole HUD off the 3D scene
    // (boxy/glitchy on cutscene fades), so it's a niche, opt-in tweak.
    sh(U.hudMod, adv);
    if (adv) { mv(U.hudMod, LX, y, 250, 22); y += ROW; }

    // --- Cursor ---
    mv(U.hdrCursor, LX, y, 250, 18); y += HDR;
    mv(U.capCur, LX, y, 180, 22); mv(U.disCur, 200, y, 180, 22); y += ROW;

    // --- Other ---
    mv(U.hdrOther, LX, y, 250, 18); y += HDR;
    mv(U.skipIntro, LX, y, 180, 22); mv(U.lblLog, 200, y + 3, 66); mv(U.logLvl, 270, y, 96, 200); y += ROW;

    // --- Depth of Field ---
    mv(U.hdrDof, LX, y, 250, 18); y += HDR;
    sh(U.lblDofRes, adv); sh(U.dofRes, adv); sh(U.disDofScale, adv); sh(U.lblDofBlur, adv); sh(U.dofBlur, adv);
    sh(U.defDof, !adv);
    if (adv) {
        mv(U.lblDofRes, LX, y + 3, 150); mv(U.dofRes, FX, y, 60, 22); y += ROW;
        mv(U.disDofScale, LX, y, 250, 22); y += ROW;
        mv(U.lblDofBlur, LX, y + 3, 150); mv(U.dofBlur, FX, y, 60, 22); y += ROW;
    } else {
        mv(U.defDof, LX, y, 250, 22); y += ROW;
    }

    // --- Framerate ---
    mv(U.hdrFps, LX, y, 250, 18); y += HDR;
    sh(U.unlockFps, adv); sh(U.lblFpsLimit, adv); sh(U.fpsLimit, adv); sh(U.lblFpsThresh, adv); sh(U.fpsThresh, adv);
    sh(U.fpsStab, !adv);
    if (adv) {
        mv(U.unlockFps, LX, y, 250, 22); y += ROW;
        mv(U.lblFpsLimit, LX, y + 3, 110); mv(U.fpsLimit, 122, y, 56, 22);
        mv(U.lblFpsThresh, 196, y + 3, 92); mv(U.fpsThresh, 292, y, 56, 22); y += ROW;
    } else {
        mv(U.fpsStab, LX, y, 250, 22); y += ROW;
    }

    // --- Save Game Backups (advanced only) ---
    sh(U.hdrBackup, adv); sh(U.enBackup, adv); sh(U.lblBkpInt, adv); sh(U.bkpInt, adv); sh(U.lblBkpMax, adv); sh(U.bkpMax, adv);
    if (adv) {
        mv(U.hdrBackup, LX, y, 280, 18); y += HDR;
        mv(U.enBackup, LX, y, 250, 22); y += ROW;
        mv(U.lblBkpInt, LX, y + 3, 150); mv(U.bkpInt, FX, y, 60, 22); y += ROW;
        mv(U.lblBkpMax, LX, y + 3, 150); mv(U.bkpMax, FX, y, 60, 22); y += ROW;
    }

    // --- Not-ready-to-use section (advanced only) ---
    sh(U.hdrNotReady, adv); sh(U.forceWin, adv); sh(U.enVsync, adv); sh(U.lblFsHz, adv); sh(U.fsHz, adv);
    if (adv) {
        mv(U.hdrNotReady, LX, y, 360, 18); y += HDR;
        mv(U.forceWin, LX, y, 210, 22); mv(U.enVsync, 230, y, 150, 22); y += ROW;
        mv(U.lblFsHz, LX, y + 3, 150); mv(U.fsHz, FX, y, 60, 22); y += ROW;
    }

    // --- Dinput DLL Chaining (advanced only): cascading dropdowns ---
    sh(U.hdrDinput, adv);
    if (adv) {
        mv(U.hdrDinput, LX, y, 280, 18); y += HDR;
        bool prevInUse = true;   // first dropdown always shows; each next appears once the prior is used
        for (int i = 0; i < 10; ++i) {
            sh(U.dinput[i], prevInUse);
            if (prevInUse) { mv(U.dinput[i], LX, y, 240, 200); y += ROW; }
            std::string v = CtlCombo(U.dinput[i]);
            prevInUse = prevInUse && v != "none" && !v.empty();
        }
    } else {
        for (int i = 0; i < 10; ++i) sh(U.dinput[i], false);
    }

    mv(U.credit, LX, y + 4, 370, 16); y += 26;
    mv(U.revert, LX, y, 130, 28); y += 40;
    return y;
}

// Fit the Settings host window to the active tab's content (defined with the host, below). The
// DSFix panel calls it when a toggle changes its content height so the window grows/shrinks.
static void SettingsApplySize();

// Re-lay out the DSFix panel and refresh its vertical scrollbar (content height can change
// when Advanced is toggled or a dinput chain dropdown cascades a new row into view).
static void DsfixRelayout(HWND panel) {
    RECT cr; GetClientRect(panel, &cr);
    int viewH = cr.bottom;
    int contentH = DsfixLayout(panel);
    int maxS = max(0, contentH - viewH);
    if (g_dsScroll > maxS) { g_dsScroll = maxS; DsfixLayout(panel); }
    SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0; si.nMax = contentH; si.nPage = viewH; si.nPos = g_dsScroll;
    SetScrollInfo(panel, SB_VERT, &si, TRUE);
    ShowScrollBar(panel, SB_VERT, maxS > 0);   // no greyed-out bar when everything fits
    RedrawWindow(panel, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// Scroll by blitting the already-laid-out children (no per-tick re-layout), mirroring the
// mctde panel's viewport so scrolling stays smooth and trail-free.
static void DsfixScrollTo(HWND panel, int pos) {
    SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_RANGE | SIF_PAGE; GetScrollInfo(panel, SB_VERT, &si);
    int maxS = max(0, (int)si.nMax - (int)si.nPage);
    pos = max(0, min(pos, maxS));
    int dy = pos - g_dsScroll;
    if (dy == 0) return;
    g_dsScroll = pos;
    SetScrollPos(panel, SB_VERT, pos, TRUE);
    ScrollWindowEx(panel, 0, -dy, nullptr, nullptr, nullptr, nullptr,
                   SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    UpdateWindow(panel);
}

static LRESULT CALLBACK DsfixWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        g_dsText = ReadFileUtf8(DsfixIniPath());
        g_advanced = false;
        g_dsScroll = 0;
        auto G = [&](const char* k, const char* d) { return DsfixGet(g_dsText, k, d); };

        // HUD values cached for the sub-window + save
        g_hudEn      = G("enableHudMod", "0");
        g_hudMin     = G("enableMinimalHud", "0");
        g_hudScale   = G("hudScaleFactor", "1.0");
        g_hudOpacity = G("hudOpacity", "1.0");

        U.adv = DsMakeCheck(hWnd, IDC_DS_ADV, L"Enable Advanced Options", false);
        U.hdrVideo = DsMakeHeader(hWnd, L"Video", 0, 0, 250);

        U.lblRes = DsMakeLabel(hWnd, L"Internal resolution (W x H)", 0, 0, 150);
        U.rw = DsMakeEdit(hWnd, IDC_DS_RW, G("renderWidth", "1920"), 0, 0, 56);
        U.resX = DsMakeLabel(hWnd, L"x", 0, 0, 10);
        U.rh = DsMakeEdit(hWnd, IDC_DS_RH, G("renderHeight", "1080"), 0, 0, 56);

        U.lblOut = DsMakeLabel(hWnd, L"Output resolution (W x H)", 0, 0, 150);
        U.pw = DsMakeEdit(hWnd, IDC_DS_PW, G("presentWidth", "1920"), 0, 0, 56);
        U.outX = DsMakeLabel(hWnd, L"x", 0, 0, 10);
        U.ph = DsMakeEdit(hWnd, IDC_DS_PH, G("presentHeight", "1080"), 0, 0, 56);

        // Reflect the effective AA state: when the user hasn't opted in, the launch-time
        // force-off keeps it at none regardless of what dsfix.ini currently says, so show none.
        std::string aaInit = AaOptIn() ? G("aaType", "SMAA") : std::string("none");
        U.lblAA = DsMakeLabel(hWnd, L"AA", 0, 0, 28);
        U.aaType = DsMakeCombo(hWnd, IDC_DS_AATYPE, 0, 0, 96, { L"none", L"SMAA", L"FXAA" }, aaInit);
        U.lblAAQ = DsMakeLabel(hWnd, L"AA Quality", 0, 0, 66);
        U.aaQual = MakeMappedCombo(hWnd, IDC_DS_AAQUAL, 80, AAQ_LBL, AAQ_VAL, G("aaQuality", "4"));

        U.lblSSAO = DsMakeLabel(hWnd, L"SSAO", 0, 0, 40);
        U.ssao = MakeMappedCombo(hWnd, IDC_DS_SSAO, 80, SSAO_LBL, SSAO_VAL, G("ssaoStrength", "0"));
        U.lblFilter = DsMakeLabel(hWnd, L"Texture Filtering", 0, 0, 110);
        U.filter = MakeMappedCombo(hWnd, IDC_DS_FILTER, 110, FILT_LBL, FILT_VAL, G("filteringOverride", "0"));

        U.border = DsMakeCheck(hWnd, IDC_DS_BORDER, L"Borderless Fullscreen", G("borderlessFullscreen", "0") == "1");
        U.hudMod = DsMakeCheck(hWnd, IDC_DS_HUDMOD, L"HUD Mod (opens options)", g_hudEn == "1");
        // (Hide Soul Counter moved out of DSFix Config -> it's an mctde-Link feature, configured
        //  in the "mctde Settings" dialog off the main launcher, not here.)
        // AA Quality is meaningless when antialiasing is off.
        if (aaInit == "none") EnableWindow(U.aaQual, FALSE);

        U.hdrOther = DsMakeHeader(hWnd, L"Other", 0, 0, 250);
        U.skipIntro = DsMakeCheck(hWnd, IDC_DS_SKIP, L"Skip intro", G("skipIntro", "1") == "1");
        U.lblLog = DsMakeLabel(hWnd, L"Log Level", 0, 0, 66);
        U.logLvl = MakeMappedCombo(hWnd, IDC_DS_LOG, 96, LOG_LBL, LOG_VAL, G("logLevel", "6"));

        U.hdrCursor = DsMakeHeader(hWnd, L"Cursor", 0, 0, 250);
        U.capCur = DsMakeCheck(hWnd, IDC_DS_CAPCUR, L"Capture cursor", G("captureCursor", "1") == "1");
        U.disCur = DsMakeCheck(hWnd, IDC_DS_DISCUR, L"Disable cursor", G("disableCursor", "1") == "1");

        // Dinput DLL chaining (Advanced): a cascading list of dropdowns. The first holds
        // DSFix's dinput8dllWrapper; extras are stored in dinputChain1..9 (DSFix ignores them).
        U.hdrDinput = DsMakeHeader(hWnd, L"Dinput DLL Chaining", 0, 0, 280);
        for (int i = 0; i < 10; ++i) {
            std::string cur = (i == 0) ? G("dinput8dllWrapper", "none")
                                       : G(("dinputChain" + std::to_string(i)).c_str(), "none");
            U.dinput[i] = MakeChainCombo(hWnd, IDC_DS_DINPUT + i, cur);
        }

        // DoF
        U.hdrDof = DsMakeHeader(hWnd, L"Depth of Field", 0, 0, 250);
        U.lblDofRes = DsMakeLabel(hWnd, L"DOF override resolution", 0, 0, 150);
        U.dofRes = DsMakeEdit(hWnd, IDC_DS_DOFRES, G("dofOverrideResolution", "540"), 0, 0, 60);
        U.disDofScale = DsMakeCheck(hWnd, IDC_DS_DISDOFSCL, L"Disable DOF scaling", G("disableDofScaling", "1") == "1");
        U.lblDofBlur = DsMakeLabel(hWnd, L"DOF additional blur", 0, 0, 150);
        U.dofBlur = DsMakeEdit(hWnd, IDC_DS_DOFBLUR, G("dofBlurAmount", "1"), 0, 0, 60);
        U.defDof = DsMakeCheck(hWnd, IDC_DS_DEFDOF, L"Original DoF", false);

        // Framerate
        U.hdrFps = DsMakeHeader(hWnd, L"Framerate", 0, 0, 250);
        U.unlockFps = DsMakeCheck(hWnd, IDC_DS_UNLOCKFPS, L"Unlock FPS", G("unlockFPS", "1") == "1");
        U.lblFpsLimit = DsMakeLabel(hWnd, L"FPS limit", 0, 0, 110);
        U.fpsLimit = DsMakeEdit(hWnd, IDC_DS_FPSLIMIT, G("FPSlimit", "30"), 0, 0, 56);
        U.lblFpsThresh = DsMakeLabel(hWnd, L"FPS threshold", 0, 0, 92);
        U.fpsThresh = DsMakeEdit(hWnd, IDC_DS_FPSTHRESH, G("FPSthreshold", "28"), 0, 0, 56);
        U.fpsStab = DsMakeCheck(hWnd, IDC_DS_FPSSTAB, L"FPS Stabilizer (causes microstutters)", G("unlockFPS", "1") != "0");
        // Snapshot the basic-mode toggle states so Save can tell whether the user changed them.
        g_fpsStabInit = CtlChecked(U.fpsStab);
        g_defDofInit = CtlChecked(U.defDof);

        // Backups (advanced)
        U.hdrBackup = DsMakeHeader(hWnd, L"Save Game Backup Options", 0, 0, 280);
        U.enBackup = DsMakeCheck(hWnd, IDC_DS_ENBACKUP, L"Enable backups", G("enableBackups", "1") == "1");
        U.lblBkpInt = DsMakeLabel(hWnd, L"Backup interval", 0, 0, 150);
        U.bkpInt = DsMakeEdit(hWnd, IDC_DS_BKPINT, G("backupInterval", "10"), 0, 0, 60);
        U.lblBkpMax = DsMakeLabel(hWnd, L"Max backups", 0, 0, 150);
        U.bkpMax = DsMakeEdit(hWnd, IDC_DS_BKPMAX, G("maxBackups", "10"), 0, 0, 60);

        // Not-ready section (advanced)
        U.hdrNotReady = DsMakeHeader(hWnd, L"Not ready to use", 0, 0, 360);
        U.forceWin = DsMakeCheck(hWnd, IDC_DS_FORCEWIN, L"ForceWindowed/ForceFullscreen", G("forceWindowed", "0") == "1");
        U.enVsync = DsMakeCheck(hWnd, IDC_DS_ENVSYNC, L"Enable Vsync", G("enableVsync", "0") == "1");
        U.lblFsHz = DsMakeLabel(hWnd, L"Fullscreen Hz", 0, 0, 150);
        U.fsHz = DsMakeEdit(hWnd, IDC_DS_FSHZ, G("fullscreenHz", "60"), 0, 0, 60);

        U.credit = CreateWindowW(L"STATIC",
            L"DSFix by Durante - GPL-3.0. Source: github.com/PeterTh/dsfix",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 370, 16, hWnd, nullptr, g_inst, nullptr);
        SendMessageW(U.credit, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        U.editIni = CreateWindowW(L"BUTTON", L"Edit dsfix.ini", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                                 0, 0, 110, 24, hWnd, (HMENU)IDC_DS_EDITINI, g_inst, nullptr);
        SendMessageW(U.editIni, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        U.revert = CreateWindowW(L"BUTTON", L"Revert to Defaults", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                                 0, 0, 130, 28, hWnd, (HMENU)IDC_DS_REVERT, g_inst, nullptr);
        SendMessageW(U.revert, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        // Save / Cancel live on the shared button bar of the tabbed Settings host, not here.

        DsfixRelayout(hWnd);
        return 0;
    }
    case WM_MOUSEWHEEL: DsfixScrollTo(hWnd, g_dsScroll + (GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -48 : 48)); return 0;
    case WM_VSCROLL: {
        SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_ALL; GetScrollInfo(hWnd, SB_VERT, &si);
        int pos = si.nPos, page = si.nPage;
        switch (LOWORD(wParam)) {
        case SB_LINEUP: pos -= 24; break; case SB_LINEDOWN: pos += 24; break;
        case SB_PAGEUP: pos -= page; break; case SB_PAGEDOWN: pos += page; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        }
        DsfixScrollTo(hWnd, pos);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (HIWORD(wParam) == CBN_SELCHANGE) {
            if (id == IDC_DS_AATYPE) { EnableWindow(U.aaQual, CtlCombo(U.aaType) != "none"); return 0; }
            if (id >= IDC_DS_DINPUT && id < IDC_DS_DINPUT + 10) { SettingsApplySize(); return 0; }
        }
        if (id == IDC_DS_ADV) {
            bool checked = CtlChecked(U.adv);
            if (checked && !g_advanced) {
                int r = MessageBoxW(hWnd,
                    L"Experimenting with advanced features could result in unpredictable behavior.",
                    L"Enable Advanced Options", MB_YESNO | MB_ICONWARNING);
                if (r != IDYES) { SendMessageW(U.adv, BM_SETCHECK, BST_UNCHECKED, 0); return 0; }
                g_advanced = true; g_dsScroll = 0; SettingsApplySize();
            } else if (!checked && g_advanced) {
                g_advanced = false; g_dsScroll = 0; SettingsApplySize();
            }
            return 0;
        }
        if (id == IDC_DS_EDITINI) {
            // Open dsfix.ini in the user's default text editor. Note: this dialog's Save will
            // rewrite the keys it manages, so hand-edits land cleanly only after the dialog is
            // closed with Cancel (or edits to keys the dialog doesn't touch).
            ShellExecuteW(hWnd, L"open", DsfixIniPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == IDC_DS_HUDMOD) {
            if (CtlChecked(U.hudMod)) {
                // Own the HUD sub-window with the top-level Settings host so it goes modal over
                // the whole dialog (this panel is only a child of that host now).
                OpenHudConfig(GetAncestor(hWnd, GA_ROOT));
                SendMessageW(U.hudMod, BM_SETCHECK, g_hudEn == "1" ? BST_CHECKED : BST_UNCHECKED, 0);
            } else {
                g_hudEn = "0";
            }
            return 0;
        }
        // The basic "FPS Stabilizer" and advanced "Unlock FPS" checkboxes are two faces of
        // the same unlockFPS key. Keep them in lockstep so flipping one (then switching modes
        // or saving) doesn't leave the other showing the stale ini value and silently winning.
        if (id == IDC_DS_FPSSTAB) {
            bool on = CtlChecked(U.fpsStab);
            SendMessageW(U.unlockFps, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
            SetWindowTextW(U.fpsLimit, L"30");   // basic mode pins the limit at 30 either way
            return 0;
        }
        if (id == IDC_DS_UNLOCKFPS) {
            SendMessageW(U.fpsStab, BM_SETCHECK,
                         CtlChecked(U.unlockFps) ? BST_CHECKED : BST_UNCHECKED, 0);
            return 0;
        }
        if (id == IDC_DS_REVERT) {
            if (MessageBoxW(hWnd,
                    L"Reset all DSFix settings to the launcher defaults?\n"
                    L"Nothing is written to disk until you click Save.",
                    L"Revert to Defaults", MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            auto setChk = [&](HWND h, bool on) {
                SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
            };
            // Fill the visible form with the defaults.
            SetWindowTextW(U.rw, L"1920"); SetWindowTextW(U.rh, L"1080");
            SetWindowTextW(U.pw, L"0");    SetWindowTextW(U.ph, L"0");
            SetCombo(U.aaType, L"none");   SetCombo(U.aaQual, L"Low");
            SetCombo(U.ssao, L"Off");      SetCombo(U.filter, L"None");
            setChk(U.border, true);
            setChk(U.hudMod, false);
            setChk(U.capCur, false);       setChk(U.disCur, true);
            setChk(U.skipIntro, true);     SetCombo(U.logLvl, L"Off (0)");
            SetWindowTextW(U.dofRes, L"540"); setChk(U.disDofScale, true); SetWindowTextW(U.dofBlur, L"1");
            setChk(U.defDof, false);
            setChk(U.unlockFps, false);    SetWindowTextW(U.fpsLimit, L"30"); SetWindowTextW(U.fpsThresh, L"28");
            setChk(U.fpsStab, false);
            setChk(U.enBackup, false);     SetWindowTextW(U.bkpInt, L"1500"); SetWindowTextW(U.bkpMax, L"10");
            setChk(U.forceWin, false);     setChk(U.enVsync, false); SetWindowTextW(U.fsHz, L"60");
            for (int i = 0; i < 10; ++i) SetCombo(U.dinput[i], L"none");
            EnableWindow(U.aaQual, FALSE);   // AA none => quality is meaningless
            // HUD Mod sub-window values (the main Save writes these from the globals).
            g_hudEn = "0"; g_hudMin = "0"; g_hudScale = "1.0"; g_hudOpacity = "1.0";
            // Also stamp the defaults straight into the loaded ini text. Save only writes a key
            // when the form value differs from g_dsText, and basic mode skips DoF/FPS unless their
            // toggle changed; seeding g_dsText here guarantees a Save lands the full default set
            // regardless of which mode the dialog is in, while leaving unrelated keys untouched.
            g_dsText = DsfixSet(g_dsText, "renderWidth", "1920");
            g_dsText = DsfixSet(g_dsText, "renderHeight", "1080");
            g_dsText = DsfixSet(g_dsText, "presentWidth", "0");
            g_dsText = DsfixSet(g_dsText, "presentHeight", "0");
            g_dsText = DsfixSet(g_dsText, "aaType", "none");
            g_dsText = DsfixSet(g_dsText, "aaQuality", "1");
            g_dsText = DsfixSet(g_dsText, "ssaoStrength", "0");
            g_dsText = DsfixSet(g_dsText, "filteringOverride", "0");
            g_dsText = DsfixSet(g_dsText, "borderlessFullscreen", "1");
            g_dsText = DsfixSet(g_dsText, "captureCursor", "0");
            g_dsText = DsfixSet(g_dsText, "disableCursor", "1");
            g_dsText = DsfixSet(g_dsText, "skipIntro", "1");
            g_dsText = DsfixSet(g_dsText, "logLevel", "0");
            g_dsText = DsfixSet(g_dsText, "enableHudMod", "0");
            g_dsText = DsfixSet(g_dsText, "enableMinimalHud", "0");
            g_dsText = DsfixSet(g_dsText, "hudScaleFactor", "1.0");
            g_dsText = DsfixSet(g_dsText, "hudOpacity", "1.0");
            g_dsText = DsfixSet(g_dsText, "dofOverrideResolution", "540");
            g_dsText = DsfixSet(g_dsText, "disableDofScaling", "1");
            g_dsText = DsfixSet(g_dsText, "dofBlurAmount", "1");
            g_dsText = DsfixSet(g_dsText, "unlockFPS", "0");
            g_dsText = DsfixSet(g_dsText, "FPSlimit", "30");
            g_dsText = DsfixSet(g_dsText, "FPSthreshold", "28");
            g_dsText = DsfixSet(g_dsText, "enableBackups", "0");
            g_dsText = DsfixSet(g_dsText, "backupInterval", "1500");
            g_dsText = DsfixSet(g_dsText, "maxBackups", "10");
            g_dsText = DsfixSet(g_dsText, "forceWindowed", "0");
            g_dsText = DsfixSet(g_dsText, "enableVsync", "0");
            g_dsText = DsfixSet(g_dsText, "fullscreenHz", "60");
            g_dsText = DsfixSet(g_dsText, "dinput8dllWrapper", "none");
            for (int i = 1; i < 10; ++i)
                g_dsText = DsfixSet(g_dsText, ("dinputChain" + std::to_string(i)).c_str(), "none");
            // Keep the change-detection snapshots in step with the reverted checkbox states so a
            // basic-mode Save doesn't see a phantom toggle.
            g_defDofInit = CtlChecked(U.defDof);
            g_fpsStabInit = CtlChecked(U.fpsStab);
            SetAaOptIn(false);               // defaults are AA off
            SettingsApplySize();             // collapse now-"none" chain dropdowns; refit the window
            return 0;
        }
        return 0;
    }
    case WM_DESTROY: return 0;   // a child panel of the Settings host; nothing to tear down
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// Write the DSFix controls back to dsfix.ini. Called by the Settings host's shared Save.
// Preserves the user's existing dsfix.ini: only writes a key when the chosen value actually
// differs from what was loaded, so untouched settings stay exactly as-is.
static void DsfixApplySave() {
    {
            std::string t = g_dsText;
            // Preserve the user's existing dsfix.ini: only write a key when the chosen value
            // actually differs from what was loaded, so untouched settings stay exactly as-is.
            auto put = [&](const char* k, const char* def, const std::string& v) {
                if (v != DsfixGet(g_dsText, k, def)) t = DsfixSet(t, k, v);
            };
            auto chk = [&](HWND h) { return std::string(CtlChecked(h) ? "1" : "0"); };

            put("renderWidth", "1920", CtlText(U.rw));   put("renderHeight", "1080", CtlText(U.rh));
            put("presentWidth", "1920", CtlText(U.pw));  put("presentHeight", "1080", CtlText(U.ph));
            // Antialiasing is Advanced-only. In basic mode AA isn't shown and we don't touch it
            // or the opt-in flag (so a power user's prior opt-in survives a basic-mode save); the
            // launch-time force-off handles it. Only when the user is in Advanced do we write their
            // AA choice and record whether they've opted in, which the force-off then respects.
            if (g_advanced) {
                std::string aa = CtlCombo(U.aaType);
                put("aaType", "SMAA", aa);
                put("aaQuality", "4", aa == "none" ? std::string("0") : MappedValue(U.aaQual, AAQ_VAL));
                SetAaOptIn(aa != "none");
            }
            put("ssaoStrength", "0", MappedValue(U.ssao, SSAO_VAL));
            put("filteringOverride", "0", MappedValue(U.filter, FILT_VAL));
            put("borderlessFullscreen", "0", chk(U.border));
            put("captureCursor", "1", chk(U.capCur));
            put("disableCursor", "1", chk(U.disCur));
            put("skipIntro", "1", chk(U.skipIntro));
            put("logLevel", "6", MappedValue(U.logLvl, LOG_VAL));

            put("enableHudMod", "0", g_hudEn);
            put("enableMinimalHud", "0", g_hudMin);
            put("hudScaleFactor", "1.0", g_hudScale);
            put("hudOpacity", "1.0", g_hudOpacity);

            // Depth of Field
            if (g_advanced) {
                put("dofOverrideResolution", "540", CtlText(U.dofRes));
                put("disableDofScaling", "1", chk(U.disDofScale));
                put("dofBlurAmount", "1", CtlText(U.dofBlur));
            } else if (CtlChecked(U.defDof) != g_defDofInit) {   // basic: only if user toggled it
                bool orig = CtlChecked(U.defDof);                // "Original DoF" => vanilla DoF (all zero)
                t = DsfixSet(t, "dofOverrideResolution", orig ? "0" : "540");
                t = DsfixSet(t, "disableDofScaling",     orig ? "0" : "1");
                t = DsfixSet(t, "dofBlurAmount",         orig ? "0" : "1");
            }

            // Framerate
            if (g_advanced) {
                put("unlockFPS", "1", chk(U.unlockFps));
                put("FPSlimit", "30", CtlText(U.fpsLimit));
                put("FPSthreshold", "28", CtlText(U.fpsThresh));
            } else if (CtlChecked(U.fpsStab) != g_fpsStabInit) { // basic: only if user toggled it
                bool stab = CtlChecked(U.fpsStab);
                t = DsfixSet(t, "unlockFPS", stab ? "1" : "0");
                t = DsfixSet(t, "FPSlimit", "30");
            }

            // Advanced-only sections.
            if (g_advanced) {
                put("dinput8dllWrapper", "none", CtlCombo(U.dinput[0]));
                for (int i = 1; i < 10; ++i)
                    put(("dinputChain" + std::to_string(i)).c_str(), "none", CtlCombo(U.dinput[i]));
                put("enableBackups", "1", chk(U.enBackup));
                put("backupInterval", "10", CtlText(U.bkpInt));
                put("maxBackups", "10", CtlText(U.bkpMax));
                put("forceWindowed", "0", chk(U.forceWin));
                put("enableVsync", "0", chk(U.enVsync));
                put("fullscreenHz", "60", CtlText(U.fsHz));
            }

            WriteFileUtf8(DsfixIniPath(), t);
    }
}

// ============================================================ mctde Settings dialog
// A themed, scrolling panel that round-trips mctde-link.ini. Curated settings show up
// front; raw/diagnostic ones live behind an "Advanced Options" toggle. The Overlay group
// gets bespoke widgets (font dropdown, padding sliders) and a live preview that mirrors
// placement + font + scale + the show-toggles.
static const int MC_CLIENTW = 500;

// ---- narrow/wide helpers (ini keys/values are ASCII) ----
static std::wstring WideOf(const std::string& s) { return std::wstring(s.begin(), s.end()); }
static std::string  NarrowOf(const std::wstring& s) { return std::string(s.begin(), s.end()); }
static std::wstring MlPath() { return PathIn(L"mctde-link.ini"); }
static std::wstring MlGetW(const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[512] = {0};
    GetPrivateProfileStringW(sec, key, def, buf, 512, MlPath().c_str());
    return buf;
}
static int MlGetInt(const wchar_t* sec, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(sec, key, def, MlPath().c_str());
}
static void MlSet(const wchar_t* sec, const wchar_t* key, const std::wstring& val) {
    WritePrivateProfileStringW(sec, key, val.c_str(), MlPath().c_str());
}
static std::wstring CtlTextW(HWND h)  { wchar_t b[256] = {0}; GetWindowTextW(h, b, 256); return b; }
static std::wstring CtlComboW(HWND h) {
    int s = (int)SendMessageW(h, CB_GETCURSEL, 0, 0);
    if (s < 0) return CtlTextW(h);
    wchar_t b[128] = {0}; SendMessageW(h, CB_GETLBTEXT, s, (LPARAM)b); return b;
}

// ---- installed-font enumeration (sorted, de-duped, no @vertical faces) ----
static int CALLBACK FontEnumCb(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lp) {
    auto* v = reinterpret_cast<std::vector<std::wstring>*>(lp);
    if (lf->lfFaceName[0] == L'@') return 1;
    std::wstring n = lf->lfFaceName;
    for (auto& e : *v) if (_wcsicmp(e.c_str(), n.c_str()) == 0) return 1;
    v->push_back(n);
    return 1;
}
static std::vector<std::wstring> EnumInstalledFonts() {
    std::vector<std::wstring> v;
    HDC dc = GetDC(nullptr);
    LOGFONTW lf = {0}; lf.lfCharSet = DEFAULT_CHARSET;
    EnumFontFamiliesExW(dc, &lf, FontEnumCb, (LPARAM)&v, 0);
    ReleaseDC(nullptr, dc);
    std::sort(v.begin(), v.end(), [](const std::wstring& a, const std::wstring& b) {
        return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    return v;
}

// ---- data-driven settings table (everything except the special Overlay widgets) ----
// kind: 0 header, 1 checkbox, 2 int edit, 3 text edit, 4 combo
struct McDef { int kind; const wchar_t* label; const wchar_t* sec; const wchar_t* key;
               const wchar_t* def; bool adv; const wchar_t** items; int nItems; };
static const wchar_t* IT_MODE[]    = { L"Ask", L"On", L"Off" };
static const wchar_t* IT_BACKEND[] = { L"d3d", L"gdi" };
static const wchar_t* IT_ICONS[]   = { L"Xbox", L"PlayStation", L"Switch" };
static McDef g_def[] = {
    {0,L"General",                       0,0,0,false,0,0},
    {4,L"Controller button icons",       L"Launcher",L"ControllerIcons",L"Xbox",false,IT_ICONS,3},
    {1,L"Hide soul counter (entire bottom-right)", L"HideSoulCounter",L"Enabled",L"1",false,0,0},
    {1,L"Enable overlay logging",        L"Settings",L"EnableLogging",L"0",false,0,0},
    {1,L"Quit game cleanly on window close", L"Settings",L"ExitWithGame",L"1",false,0,0},
    {1,L"Require launcher to start the game", L"Launcher",L"RequireLauncher",L"1",false,0,0},
    {0,L"Multiplayer overlay",            0,0,0,false,0,0},
    {1,L"Show HP readout",               L"HP",L"Enabled",L"1",false,0,0},
    {0,L"Overlay rendering",              0,0,0,true,0,0},
    {4,L"Overlay backend",               L"Render",L"Backend",L"d3d",true,IT_BACKEND,2},
    {2,L"Overlay refresh (ms)",          L"Render",L"SubmitMs",L"66",true,0,0},
    // -------- advanced --------
    {0,L"Overlay (advanced)",        0,0,0,true,0,0},
    {2,L"Line height",                   L"Overlay",L"LineHeight",L"20",true,0,0},
    {2,L"Overlay data poll (ms)",        L"Overlay",L"RefreshMs",L"1000",true,0,0},
    {1,L"Hide your own row",             L"Overlay",L"HideLocal",L"0",true,0,0},
    {1,L"Show local marker",             L"Overlay",L"ShowLocalMarker",L"1",true,0,0},
    {1,L"Show disconnected rows",        L"Overlay",L"ShowDisconnected",L"1",true,0,0},
    {3,L"Toggle modifier (VK hex)",      L"Overlay",L"ToggleModifier",L"0x10",true,0,0},
    {3,L"Toggle key (VK hex)",           L"Overlay",L"ToggleKey",L"0x72",true,0,0},
    {0,L"HP readout (advanced)",     0,0,0,true,0,0},
    {2,L"Current-HP offset",             L"HP",L"CurrentOffset",L"724",true,0,0},
    {2,L"Max-HP offset",                 L"HP",L"MaxOffset",L"728",true,0,0},
    {2,L"1-HP linger (ms)",              L"HP",L"OneHpLingerMs",L"500",true,0,0},
    {2,L"HP poll (ms)",                  L"HP",L"PollMs",L"33",true,0,0},
    {0,L"Ping / TruePing (advanced)",0,0,0,true,0,0},
    {1,L"Enable true ping measurement",  L"TruePing",L"Enabled",L"1",true,0,0},
    {2,L"Ping display mode",             L"TruePing",L"DisplayMode",L"2",true,0,0},
    {1,L"Prefer overlay ping source",    L"TruePing",L"PreferOverlay",L"1",true,0,0},
    {2,L"Ping channel",                  L"TruePing",L"Channel",L"63",true,0,0},
    {2,L"Ping send interval (ms)",       L"TruePing",L"SendMs",L"1000",true,0,0},
    {2,L"Ping stale timeout (ms)",       L"TruePing",L"StaleMs",L"4000",true,0,0},
    {0,L"WebSocket feed (advanced)", 0,0,0,true,0,0},
    {1,L"Enable WebSocket feed",         L"WebSocket",L"Enabled",L"0",true,0,0},
    {2,L"WebSocket port",                L"WebSocket",L"Port",L"39876",true,0,0},
    {2,L"WebSocket send (ms)",           L"WebSocket",L"SendMs",L"33",true,0,0},
    {0,L"Debug (advanced)",          0,0,0,true,0,0},
    // DumpOverlayData (a verbose per-frame data dump that only writes when EnableLogging=1) is a
    // dev-only diagnostic -- set [Debug] DumpOverlayData=1 by hand via the Edit mctde-link.ini button.
    {1,L"Debug P2P bridge",              L"Debug",L"DebugP2PBridge",L"0",true,0,0},
    {0,L"Controller (advanced)",     0,0,0,true,0,0},
    {1,L"First-launch binding nudge",    L"Controller",L"BindingNudge",L"1",true,0,0},
    {1,L"Force binding nudge (testing)", L"Controller",L"BindingNudgeForce",L"0",true,0,0},
    {3,L"Manual nudge key (VK hex)",     L"Controller",L"BindingNudgeKey",L"0",true,0,0},
    {0,L"Compatibility (advanced)",  0,0,0,true,0,0},
    {3,L"Chainload folder",              L"Compatibility",L"ChainloadFolder",L"mctde-Link_Chainload",true,0,0},
};
static const int MC_NDEF = (int)(sizeof(g_def) / sizeof(g_def[0]));

struct McUi {
    HWND view, adv, save, cancel, editIni;
    HWND hdrOv, classicFont, lblFont, font, lblSize, size, lblHpSize, hpSize, lblCorner, corner, lblPadX, padX, lblPadY, padY;
    HWND lblHpDisp, hpDisp, showPing, showName, forceTop, preview;
    HWND ctl[64], lbl[64];      // data-driven table (>= MC_NDEF)
};
static McUi M;
static int  g_mcScroll = 0;
static bool g_mcAdv = false;

// HP Display dropdown: one control replaces the old Show-HP + HP-as-a-bar checkboxes.
// Index 0 = numeric readout; 1..3 = bar with sub-style minimal/damage/detailed.
static const wchar_t* const kHpDisplayItems[] = {
    L"Numeric Value", L"Health Bar (minimal)", L"Health Bar (damage)", L"Health Bar (detailed)"
};
static const int kHpDisplayCount = (int)(sizeof(kHpDisplayItems) / sizeof(kHpDisplayItems[0]));
// Map the saved [Overlay] HpBars / HpBarStyle pair to a dropdown index (0..3).
static int HpDisplayIndex(bool bars, int barStyle) {
    if (!bars) return 0;
    if (barStyle < 0) barStyle = 0; if (barStyle > 2) barStyle = 2;
    return 1 + barStyle;
}

// live preview state, refreshed from the controls by McSync()
struct McPv { std::wstring font; int size, hpSize, corner, padX, padY; bool hdr, hp, bars, ping, name; int barStyle; };
static McPv g_pv = { L"Tahoma", 24, 48, 0, 5, 5, false, true, false, true, true, 0 };

static bool McIsHeader(HWND h) {
    if (h == M.hdrOv) return true;   // the special "Overlay" header isn't in the data-driven table
    for (int i = 0; i < MC_NDEF; ++i)
        if (g_def[i].kind == 0 && M.ctl[i] == h) return true;
    return false;
}

static void McSync() {
    g_pv.font   = CtlComboW(M.font);
    g_pv.size   = max(6, _wtoi(CtlTextW(M.size).c_str()));
    g_pv.hpSize = max(6, (int)SendMessageW(M.hpSize, TBM_GETPOS, 0, 0));
    g_pv.corner = max(0, (int)SendMessageW(M.corner, CB_GETCURSEL, 0, 0));
    g_pv.padX   = (int)SendMessageW(M.padX, TBM_GETPOS, 0, 0);
    g_pv.padY   = (int)SendMessageW(M.padY, TBM_GETPOS, 0, 0);
    int hd      = max(0, (int)SendMessageW(M.hpDisp, CB_GETCURSEL, 0, 0));
    g_pv.hp     = true;                         // every HP Display mode shows HP in some form
    g_pv.bars   = (hd != 0);                    // 0 = numeric, 1..3 = bar styles
    g_pv.barStyle = (hd <= 1) ? 0 : (hd - 1);   // 0 minimal, 1 damage, 2 detailed
    g_pv.ping   = CtlChecked(M.showPing);
    g_pv.name   = CtlChecked(M.showName);
    if (M.preview) InvalidateRect(M.preview, nullptr, TRUE);
}

// ---- the live overlay preview window ----
static LRESULT CALLBACK McPreviewProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        int W = rc.right, H = rc.bottom;
        HBRUSH bg = CreateSolidBrush(ThField()); FillRect(dc, &rc, bg); DeleteObject(bg);
        // a 16:9 "screen" centred inside the control
        int sw = W - 4, sh = (int)(sw * 9.0 / 16.0);
        if (sh > H - 4) { sh = H - 4; sw = (int)(sh * 16.0 / 9.0); }
        int sx = (W - sw) / 2, sy = (H - sh) / 2;
        RECT scr = { sx, sy, sx + sw, sy + sh };
        HBRUSH sb = CreateSolidBrush(RGB(44, 48, 56)); FillRect(dc, &scr, sb); DeleteObject(sb);
        HPEN pen = CreatePen(PS_SOLID, 1, ThBorder());
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, scr.left, scr.top, scr.right, scr.bottom);
        SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);

        double scale = (double)sw / 1920.0;
        int fpx = max(6, (int)(g_pv.size * scale + 0.5));
        int hpFpx = max(6, (int)(g_pv.hpSize * scale + 0.5));
        HFONT f = CreateFontW(-fpx, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, g_pv.font.c_str());
        HFONT hf = CreateFontW(-hpFpx, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, g_pv.font.c_str());
        HFONT of = (HFONT)SelectObject(dc, f);
        SetBkMode(dc, TRANSPARENT);
        int lh = max((int)(fpx * 1.3), (int)(hpFpx * 1.3)) + 1;

        struct Row { const wchar_t* ping; const wchar_t* name; };
        static const Row rows[] = { { L"42ms", L"Solaire" }, { L"88ms", L"Lautrec" }, { L"120ms", L"Siegmeyer" } };
        int nRows = (int)(sizeof(rows) / sizeof(rows[0]));
        const wchar_t* hpSample = L"1650HP";
        // Per-row sample numbers for the bar sub-styles: HP fills 100% / 66% / 33% down the list,
        // and the middle row is the one "taking damage" (it carries the yellow chip).
        static const wchar_t* const hpNums[] = { L"1650", L"1100", L"550" };
        const wchar_t* dmgSample = L"240";
        int hpW = 0, hpGap = 0;
        if (g_pv.hp) {
            if (g_pv.bars) hpW = (int)(hpFpx * 5.2);          // bars are 2x wide
            else { SelectObject(dc, hf); SIZE z; GetTextExtentPoint32W(dc, hpSample, 6, &z); SelectObject(dc, f); hpW = z.cx; }
            hpGap = max(3, fpx / 3);
        }

        // measure the widest row + header
        int blockW = 0;
        if (g_pv.hdr) { SIZE z; GetTextExtentPoint32W(dc, L"mctde", 5, &z); blockW = max(blockW, (int)z.cx); }
        for (int i = 0; i < nRows; ++i) {
            int rw = hpW + hpGap;
            if (g_pv.ping) { SIZE z; GetTextExtentPoint32W(dc, rows[i].ping, (int)wcslen(rows[i].ping), &z); rw += z.cx + max(3, fpx / 3); }
            if (g_pv.name) { SIZE z; GetTextExtentPoint32W(dc, rows[i].name, (int)wcslen(rows[i].name), &z); rw += z.cx; }
            blockW = max(blockW, rw);
        }
        int blockH = lh * (nRows + (g_pv.hdr ? 1 : 0));
        if (blockW < fpx) blockW = fpx;

        int px = (int)(g_pv.padX * scale + 0.5), py = (int)(g_pv.padY * scale + 0.5);
        bool right = (g_pv.corner == 1 || g_pv.corner == 3);
        bool bottom = (g_pv.corner == 2 || g_pv.corner == 3);
        int bx = right ? (scr.right - px - blockW) : (scr.left + px);
        int by = bottom ? (scr.bottom - py - blockH) : (scr.top + py);
        bx = max(scr.left + 2, min(bx, scr.right - blockW - 2));
        by = max(scr.top + 2, min(by, scr.bottom - blockH - 2));

        bool rightAlign = (g_pv.corner == 1 || g_pv.corner == 3);
        int blockRight = bx + blockW;     // right edge of the content block
        int ty = by;
        if (g_pv.hdr) {
            SetTextColor(dc, ThAccent());
            SIZE hz; GetTextExtentPoint32W(dc, L"mctde", 5, &hz);
            TextOutW(dc, rightAlign ? (blockRight - hz.cx) : bx, ty, L"mctde", 5);
            ty += lh;
        }
        for (int i = 0; i < nRows; ++i) {
            int nameW = 0, pingW = 0;
            if (g_pv.name) { SIZE z; GetTextExtentPoint32W(dc, rows[i].name, (int)wcslen(rows[i].name), &z); nameW = z.cx; }
            if (g_pv.ping) { SIZE z; GetTextExtentPoint32W(dc, rows[i].ping, (int)wcslen(rows[i].ping), &z); pingW = z.cx; }
            int gap = max(3, fpx / 3);

            // yellow-on-black damage number centred vertically in the bar, left- or right-hugging
            auto drawInBar = [&](int xx, int barY, int barH, const wchar_t* s, bool onRight) {
                SelectObject(dc, f);
                int n = (int)wcslen(s); SIZE z; GetTextExtentPoint32W(dc, s, n, &z);
                int tx = onRight ? (xx + hpW - z.cx - 3) : (xx + 3);
                int tyv = barY + (barH - z.cy) / 2;
                SetTextColor(dc, RGB(0, 0, 0)); TextOutW(dc, tx + 1, tyv + 1, s, n);
                SetTextColor(dc, RGB(230, 205, 55)); TextOutW(dc, tx, tyv, s, n);
            };
            auto drawHP = [&](int xx) {
                if (g_pv.bars) {
                    int barH = max(3, (int)(hpFpx * 0.7)); int barY = ty + (lh - barH) / 2;
                    RECT br = { xx, barY, xx + hpW, barY + barH };
                    HBRUSH hb = CreateSolidBrush(RGB(58, 16, 16)); FillRect(dc, &br, hb); DeleteObject(hb);
                    int curW = (hpW * (3 - i)) / 3, ghostW = (hpW * 3) / 4;
                    if (i == 1) { RECT yr = { xx + curW, barY, xx + ghostW, barY + barH }; HBRUSH yb = CreateSolidBrush(RGB(230, 205, 55)); FillRect(dc, &yr, yb); DeleteObject(yb); }
                    RECT bf = { xx, barY, xx + curW, barY + barH }; HBRUSH gb = CreateSolidBrush(RGB(95, 175, 75)); FillRect(dc, &bf, gb); DeleteObject(gb);
                    bool lowHp = (3 - i) * 2 < 3;   // current fill below half -> number hugs the right
                    // Both damage and detailed print the just-lost damage inside the bar (the middle
                    // row is the one taking damage / carrying the yellow chip).
                    if ((g_pv.barStyle == 1 || g_pv.barStyle == 2) && i == 1)
                        drawInBar(xx, barY, barH, dmgSample, lowHp);
                    SelectObject(dc, f);
                } else {
                    SelectObject(dc, hf); SetTextColor(dc, RGB(220, 220, 225));
                    TextOutW(dc, xx, ty + (lh - hpFpx) / 2, hpSample, 6); SelectObject(dc, f);
                }
            };
            auto drawPing = [&](int xx) { SetTextColor(dc, RGB(170, 200, 235)); TextOutW(dc, xx, ty, rows[i].ping, (int)wcslen(rows[i].ping)); };
            int nameDrawX = -1;
            auto drawName = [&](int xx) { nameDrawX = xx; SetTextColor(dc, RGB(232, 232, 236)); TextOutW(dc, xx, ty, rows[i].name, (int)wcslen(rows[i].name)); };

            // right-justify the row against the block's right edge on right-side corners
            int nEl = (g_pv.hp ? 1 : 0) + (g_pv.ping ? 1 : 0) + (g_pv.name ? 1 : 0);
            int rowW = (g_pv.hp ? hpW : 0) + (g_pv.ping ? pingW : 0) + (g_pv.name ? nameW : 0) + (nEl > 1 ? gap * (nEl - 1) : 0);
            int cx = rightAlign ? (blockRight - rowW) : bx;
            if (!rightAlign) {
                if (g_pv.hp)   { drawHP(cx);   cx += hpW + gap; }
                if (g_pv.ping) { drawPing(cx); cx += pingW + gap; }
                if (g_pv.name) { drawName(cx); }
            } else {
                if (g_pv.name) { drawName(cx); cx += nameW + gap; }
                if (g_pv.ping) { drawPing(cx); cx += pingW + gap; }
                if (g_pv.hp)   { drawHP(cx); }
            }
            // Detailed style: the HP number in white, on the outer side of the name (left of the
            // name when right-anchored, else to its right). Persistent, shown on every row.
            if (g_pv.bars && g_pv.barStyle == 2 && g_pv.name && nameDrawX >= 0) {
                SelectObject(dc, f);
                const wchar_t* s = hpNums[i];
                int n = (int)wcslen(s); SIZE z; GetTextExtentPoint32W(dc, s, n, &z);
                int dx = rightAlign ? (nameDrawX - gap - z.cx) : (nameDrawX + nameW + gap);
                SetTextColor(dc, RGB(0, 0, 0)); TextOutW(dc, dx + 1, ty + 1, s, n);
                SetTextColor(dc, RGB(255, 255, 255)); TextOutW(dc, dx, ty, s, n);
            }
            ty += lh;
        }
        SelectObject(dc, of); DeleteObject(f); DeleteObject(hf);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND McSlider(HWND parent, int id, int minv, int maxv, int val) {
    HWND h = CreateWindowExW(0, TRACKBAR_CLASSW, L"",
        WS_CHILD | WS_VISIBLE | TBS_HORZ | TBS_NOTICKS, 0, 0, 150, 26,
        parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, TBM_SETRANGE, TRUE, MAKELONG(minv, maxv));
    SendMessageW(h, TBM_SETPOS, TRUE, val);
    NoWheel(h);
    return h;
}

// Owner-drawn font picker: each entry (and the selected field) is rendered in its own face,
// so the dropdown is itself a preview of how the overlay text will look.
static HWND McFontCombo(HWND parent, int id, int w, const std::vector<std::wstring>& items,
                        const std::wstring& cur) {
    HWND h = CreateWindowW(L"COMBOBOX", L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS,
        0, 0, w, 320, parent, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    int sel = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        SendMessageW(h, CB_ADDSTRING, 0, (LPARAM)items[i].c_str());
        if (_wcsicmp(items[i].c_str(), cur.c_str()) == 0) sel = (int)i;
    }
    SendMessageW(h, CB_SETCURSEL, sel, 0);
    NoWheel(h);
    return h;
}
// Draw one owner-drawn font-combo item in that font's own typeface.
static void McDrawFontItem(LPDRAWITEMSTRUCT di) {
    if ((int)di->itemID < 0) return;
    wchar_t name[128] = {0};
    SendMessageW(di->hwndItem, CB_GETLBTEXT, di->itemID, (LPARAM)name);
    bool sel = (di->itemState & ODS_SELECTED) != 0;
    HBRUSH b = CreateSolidBrush(sel ? ThAccent() : ThField());
    FillRect(di->hDC, &di->rcItem, b); DeleteObject(b);
    HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, name);
    HFONT of = (HFONT)SelectObject(di->hDC, f);
    SetBkMode(di->hDC, TRANSPARENT);
    SetTextColor(di->hDC, sel ? RGB(20, 20, 20) : ThText());
    RECT tr = di->rcItem; tr.left += 5;
    DrawTextW(di->hDC, name, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(di->hDC, of); DeleteObject(f);
}

// lay out every control at (content-Y - scroll); advance Y only for visible rows.
// returns total content height.
static int McLayout() {
    RECT vr; GetClientRect(M.view, &vr);
    const int CW = max(300, (int)vr.right);   // viewport client width (excludes the scrollbar)
    const int LX = 14, FX = 116, ROW = 30, HDRH = 28, PVX = 264, PVH = 168;   // looser spacing
    const int PVW = max(150, CW - PVX - 10);
    int y = 8;
    int s = g_mcScroll;
    auto P = [&](HWND h, int x, int yy, int w, int ht) { SetWindowPos(h, nullptr, x, yy - s, w, ht, SWP_NOZORDER); };

    // ---- Overlay group (special widgets) + live preview on the right ----
    SetWindowPos(M.hdrOv, nullptr, LX, y - s, 240, 18, SWP_NOZORDER); y += HDRH;
    int ovTop = y;
    P(M.classicFont, LX, y, 260, 22); y += 27;
    // Control column aligned with the data-driven table below (FX), so the longer labels
    // ("Screen corner", "HP Display") no longer get overpainted by their control. WIDE caps a
    // control's width so it still clears the live preview pinned on the right.
    const int CX = FX, LBLW = CX - LX - 4;
    const int WIDE = max(120, PVX - CX - 6);
    // Classic Font uses the baked DS bitmap font at a fixed size, so the system-font picker and
    // the Font-size / HP-size controls have no effect -- hide all three rows in that mode.
    // Everything below (corner, padding, HP display, ping, names, topmost) still applies.
    bool classicFont = CtlChecked(M.classicFont);
    if (classicFont) {
        ShowWindow(M.lblFont, SW_HIDE);   ShowWindow(M.font, SW_HIDE);
        ShowWindow(M.lblSize, SW_HIDE);   ShowWindow(M.size, SW_HIDE);
        ShowWindow(M.lblHpSize, SW_HIDE); ShowWindow(M.hpSize, SW_HIDE);
    } else {
        ShowWindow(M.lblFont, SW_SHOW);   ShowWindow(M.font, SW_SHOW);
        ShowWindow(M.lblSize, SW_SHOW);   ShowWindow(M.size, SW_SHOW);
        ShowWindow(M.lblHpSize, SW_SHOW); ShowWindow(M.hpSize, SW_SHOW);
        P(M.lblFont,   LX, y + 3, LBLW, 18); P(M.font,   CX, y, WIDE, 200); y += ROW;
        P(M.lblSize,   LX, y + 3, LBLW, 18); P(M.size,   CX, y, 56, 22);    y += ROW;
        P(M.lblHpSize, LX, y + 3, LBLW, 18); P(M.hpSize, CX, y, WIDE, 26);  y += ROW;
    }
    P(M.lblCorner, LX, y + 3, LBLW, 18); P(M.corner, CX, y, 130, 200); y += ROW;
    P(M.lblPadX,   LX, y + 3, LBLW, 18); P(M.padX,   CX, y, WIDE, 26);  y += ROW;
    P(M.lblPadY,   LX, y + 3, LBLW, 18); P(M.padY,   CX, y, WIDE, 26);  y += ROW;
    P(M.lblHpDisp, LX, y + 3, LBLW, 18); P(M.hpDisp, CX, y, WIDE, 220); y += ROW;
    P(M.showPing,   LX, y, 240, 22); y += 27;
    P(M.showName,   LX, y, 240, 22); y += 27;
    P(M.forceTop,   LX, y, 240, 22); y += 27;
    // preview pinned at the top-right of the overlay group
    SetWindowPos(M.preview, nullptr, PVX, ovTop - s, PVW, PVH, SWP_NOZORDER);
    if (y < ovTop + PVH + 4) y = ovTop + PVH + 4;
    y += 6;

    // ---- data-driven table ----
    for (int i = 0; i < MC_NDEF; ++i) {
        McDef& d = g_def[i];
        bool vis = !d.adv || g_mcAdv;
        if (!vis) { ShowWindow(M.ctl[i], SW_HIDE); if (M.lbl[i]) ShowWindow(M.lbl[i], SW_HIDE); continue; }
        ShowWindow(M.ctl[i], SW_SHOW); if (M.lbl[i]) ShowWindow(M.lbl[i], SW_SHOW);
        if (d.kind == 0) {                       // section header
            P(M.ctl[i], LX, y + 4, CW - 2 * LX, 18); y += HDRH + 2;
        } else if (d.kind == 1) {                // checkbox
            P(M.ctl[i], LX, y, CW - 2 * LX, 22); y += 28;
        } else {                                 // labelled edit/combo
            // The table's labels (the longest is "Manual nudge key (VK hex)", 131px) run wider than
            // the overlay group's, and nothing is pinned to their right, so give them their own
            // wider column than FX and start the field further right. Otherwise the trailing
            // "(ms)" / "(VK hex)" clips and wraps onto the next row.
            const int TFX = 160;
            P(M.lbl[i], LX, y + 3, TFX - LX - 6, 18);
            if (d.kind == 4) P(M.ctl[i], TFX, y, 150, 200);
            else             P(M.ctl[i], TFX, y, 90, 22);
            y += ROW;
        }
    }
    return y + 6;
}

static void McRelayout() {
    RECT vr; GetClientRect(M.view, &vr);
    int viewH = vr.bottom;
    int contentH = McLayout();
    int maxS = max(0, contentH - viewH);
    if (g_mcScroll > maxS) { g_mcScroll = maxS; McLayout(); }
    SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    si.nMin = 0; si.nMax = contentH; si.nPage = viewH; si.nPos = g_mcScroll;
    SetScrollInfo(M.view, SB_VERT, &si, TRUE);
    ShowScrollBar(M.view, SB_VERT, maxS > 0);   // no greyed-out bar when everything fits
    RedrawWindow(M.view, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// mctde content height (the scrolling viewport's full height), for sizing the host window.
static int McContentHeight() { return McLayout(); }

// Scroll by shifting the already-laid-out children with ScrollWindowEx -- it blits the
// retained area and invalidates only the newly exposed strip, so there are no repaint trails.
static void McScrollTo(int pos) {
    SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_RANGE | SIF_PAGE; GetScrollInfo(M.view, SB_VERT, &si);
    int maxS = max(0, (int)si.nMax - (int)si.nPage);
    pos = max(0, min(pos, maxS));
    int dy = pos - g_mcScroll;
    if (dy == 0) return;
    g_mcScroll = pos;
    SetScrollPos(M.view, SB_VERT, pos, TRUE);
    ScrollWindowEx(M.view, 0, -dy, nullptr, nullptr, nullptr, nullptr,
                   SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE);
    UpdateWindow(M.view);
}
static void McScrollBy(int dy) { McScrollTo(g_mcScroll + dy); }

// ---- the scrolling viewport: hosts every setting control + the preview ----
static LRESULT CALLBACK McViewProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (msg == WM_CTLCOLORSTATIC && McIsHeader((HWND)lParam)) {   // accent section headers
        SetTextColor((HDC)wParam, ThAccent());
        SetBkColor((HDC)wParam, ThBg());
        SetBkMode((HDC)wParam, OPAQUE);
        return (LRESULT)(g_dark ? g_brBg : GetSysColorBrush(COLOR_BTNFACE));
    }
    if (msg == WM_MEASUREITEM) {                                   // taller rows for the font list
        LPMEASUREITEMSTRUCT mi = (LPMEASUREITEMSTRUCT)lParam;
        if (mi->CtlID == IDC_MC_FONT) { mi->itemHeight = 20; return TRUE; }
    }
    if (msg == WM_DRAWITEM) {                                      // font items, each in its own face
        LPDRAWITEMSTRUCT di = (LPDRAWITEMSTRUCT)lParam;
        if (di->CtlType == ODT_COMBOBOX && di->CtlID == IDC_MC_FONT) { McDrawFontItem(di); return TRUE; }
    }
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_COMMAND:
        // Classic Font toggles the system-font picker's relevance; re-lay out to hide/show that
        // row (McLayout reads the checkbox), then refresh the preview.
        if (LOWORD(wParam) == IDC_MC_CLASSICFONT) McRelayout();
        McSync(); return 0;                                        // any change -> refresh preview
    case WM_HSCROLL:   McSync(); return 0;                         // padding sliders
    case WM_MOUSEWHEEL: McScrollBy(GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -48 : 48); return 0;
    case WM_VSCROLL: {
        SCROLLINFO si = { sizeof(si) }; si.fMask = SIF_ALL; GetScrollInfo(hWnd, SB_VERT, &si);
        int pos = si.nPos, page = si.nPage;
        switch (LOWORD(wParam)) {
        case SB_LINEUP: pos -= 24; break; case SB_LINEDOWN: pos += 24; break;
        case SB_PAGEUP: pos -= page; break; case SB_PAGEDOWN: pos += page; break;
        case SB_THUMBTRACK: case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        }
        McScrollTo(pos);
        return 0;
    }
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void McSave() {
    for (int i = 0; i < MC_NDEF; ++i) {
        McDef& d = g_def[i];
        if (d.kind == 0) continue;
        std::wstring val;
        if (d.kind == 1)      val = CtlChecked(M.ctl[i]) ? L"1" : L"0";
        else if (d.kind == 4) val = CtlComboW(M.ctl[i]);
        else                  val = CtlTextW(M.ctl[i]);
        MlSet(d.sec, d.key, val);
        // Hide-soul-counter checkbox drives its companion keys (the actual hide is HideBox=1).
        if (!wcscmp(d.sec, L"HideSoulCounter") && !wcscmp(d.key, L"Enabled")) {
            bool on = (val == L"1");
            MlSet(L"HideSoulCounter", L"VerifyOnly",    on ? L"0" : L"1");
            MlSet(L"HideSoulCounter", L"HideGainPopup", L"1");
            MlSet(L"HideSoulCounter", L"HideBox",       on ? L"1" : L"0");
        }
    }
    // overlay specials
    MlSet(L"Overlay", L"FontFace",  CtlComboW(M.font));
    MlSet(L"Overlay", L"UseDsFont", CtlChecked(M.classicFont) ? L"1" : L"0");
    MlSet(L"Overlay", L"FontHeight",CtlTextW(M.size));
    MlSet(L"Overlay", L"HpFontHeight", std::to_wstring((int)SendMessageW(M.hpSize, TBM_GETPOS, 0, 0)));
    MlSet(L"Overlay", L"Corner",    CtlComboW(M.corner));
    MlSet(L"Overlay", L"PaddingX",  std::to_wstring((int)SendMessageW(M.padX, TBM_GETPOS, 0, 0)));
    MlSet(L"Overlay", L"PaddingY",  std::to_wstring((int)SendMessageW(M.padY, TBM_GETPOS, 0, 0)));
    // HP Display dropdown -> the three underlying keys. Every mode shows HP, so ShowHp stays 1
    // (hiding the HP column entirely is still done via "Show HP readout" = [HP] Enabled).
    {
        int hd = max(0, (int)SendMessageW(M.hpDisp, CB_GETCURSEL, 0, 0));
        MlSet(L"Overlay", L"ShowHp",     L"1");
        MlSet(L"Overlay", L"HpBars",     hd == 0 ? L"0" : L"1");
        MlSet(L"Overlay", L"HpBarStyle", std::to_wstring(hd <= 1 ? 0 : hd - 1));
    }
    MlSet(L"Overlay", L"ShowPing",  CtlChecked(M.showPing)   ? L"1" : L"0");
    MlSet(L"Overlay", L"ShowName",  CtlChecked(M.showName)   ? L"1" : L"0");
    MlSet(L"Overlay", L"ForceTopmost", CtlChecked(M.forceTop) ? L"1" : L"0");
}

static LRESULT CALLBACK McDialogProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        g_mcScroll = 0; g_mcAdv = false;
        RECT cr; GetClientRect(hWnd, &cr);
        int bottom = cr.bottom, right = cr.right;
        M.adv = DsMakeCheck(hWnd, IDC_MC_ADV, L"Advanced Options", false);
        SetWindowPos(M.adv, nullptr, 14, 9, 200, 22, SWP_NOZORDER);
        M.editIni = CreateWindowW(L"BUTTON", L"Edit mctde-link.ini", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                                  right - 164, 7, 150, 24, hWnd, (HMENU)IDC_MC_EDITINI, g_inst, nullptr);
        SendMessageW(M.editIni, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        // Save / Cancel live on the shared button bar of the tabbed Settings host, not here.

        // scrolling viewport from below the top toggle down to the panel's bottom edge
        M.view = CreateWindowExW(0, L"mctdeSetView", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPCHILDREN,
            0, 38, right, bottom - 38, hWnd, nullptr, g_inst, nullptr);

        // --- special Overlay widgets (children of the viewport) ---
        M.hdrOv     = DsMakeLabel(M.view, L"Overlay", 0, 0, 240);
        M.classicFont = DsMakeCheck(M.view, IDC_MC_CLASSICFONT, L"Classic Font (Dark Souls in-game font)",
                                    MlGetInt(L"Overlay", L"UseDsFont", 0) != 0);
        M.lblFont   = DsMakeLabel(M.view, L"Font", 0, 0, 96);
        std::vector<std::wstring> fonts = EnumInstalledFonts();
        M.font      = McFontCombo(M.view, IDC_MC_FONT, 188, fonts, MlGetW(L"Overlay", L"FontFace", L"Tahoma"));
        // Classic Font uses the baked DS bitmap font, so the system-font picker doesn't apply --
        // McLayout hides the whole Font row while Classic Font is ticked.
        M.lblSize   = DsMakeLabel(M.view, L"Font size", 0, 0, 96);
        M.size      = DsMakeEdit(M.view, IDC_MC_SIZE, NarrowOf(MlGetW(L"Overlay", L"FontHeight", L"24")), 0, 0, 56);
        M.lblHpSize = DsMakeLabel(M.view, L"HP size", 0, 0, 96);
        M.hpSize    = McSlider(M.view, IDC_MC_HPSIZE, 12, 80, MlGetInt(L"Overlay", L"HpFontHeight", 48));
        M.lblCorner = DsMakeLabel(M.view, L"Screen corner", 0, 0, 96);
        M.corner    = DsMakeCombo(M.view, IDC_MC_CORNER, 0, 0, 130,
                                  { L"top_left", L"top_right", L"bottom_left", L"bottom_right" },
                                  NarrowOf(MlGetW(L"Overlay", L"Corner", L"top_left")));
        M.lblPadX   = DsMakeLabel(M.view, L"Padding X", 0, 0, 56);
        M.padX      = McSlider(M.view, IDC_MC_PADX, 0, 400, MlGetInt(L"Overlay", L"PaddingX", 5));
        M.lblPadY   = DsMakeLabel(M.view, L"Padding Y", 0, 0, 56);
        M.padY      = McSlider(M.view, IDC_MC_PADY, 0, 400, MlGetInt(L"Overlay", L"PaddingY", 5));
        M.lblHpDisp = DsMakeLabel(M.view, L"HP Display", 0, 0, 70);
        {
            std::vector<std::wstring> hpItems(kHpDisplayItems, kHpDisplayItems + kHpDisplayCount);
            int hd = HpDisplayIndex(MlGetInt(L"Overlay", L"HpBars", 0) != 0, MlGetInt(L"Overlay", L"HpBarStyle", 0));
            M.hpDisp = DsMakeCombo(M.view, IDC_MC_HPDISP, 0, 0, 188, hpItems, NarrowOf(kHpDisplayItems[hd]));
        }
        M.showPing  = DsMakeCheck(M.view, IDC_MC_SHOWPING, L"Show ping", MlGetInt(L"Overlay", L"ShowPing", 1) != 0);
        M.showName  = DsMakeCheck(M.view, IDC_MC_SHOWNAME, L"Show names", MlGetInt(L"Overlay", L"ShowName", 1) != 0);
        M.forceTop  = DsMakeCheck(M.view, IDC_MC_FORCETOP, L"Force overlay always-on-top", MlGetInt(L"Overlay", L"ForceTopmost", 0) != 0);
        M.preview   = CreateWindowExW(0, L"mctdePreview", L"", WS_CHILD | WS_VISIBLE,
                                      0, 0, 200, 168, M.view, (HMENU)IDC_MC_PREVIEW, g_inst, nullptr);

        // --- data-driven table controls ---
        for (int i = 0; i < MC_NDEF; ++i) {
            McDef& d = g_def[i]; int id = IDC_MC_DYN + i;
            M.lbl[i] = nullptr; M.ctl[i] = nullptr;
            if (d.kind == 0) {
                M.ctl[i] = DsMakeLabel(M.view, d.label, 0, 0, MC_CLIENTW - 28);
            } else if (d.kind == 1) {
                M.ctl[i] = DsMakeCheck(M.view, id, d.label, MlGetInt(d.sec, d.key, _wtoi(d.def)) != 0);
            } else if (d.kind == 4) {
                M.lbl[i] = DsMakeLabel(M.view, d.label, 0, 0, 150);
                std::vector<std::wstring> it; for (int k = 0; k < d.nItems; ++k) it.push_back(d.items[k]);
                M.ctl[i] = DsMakeCombo(M.view, id, 0, 0, 150, it, NarrowOf(MlGetW(d.sec, d.key, d.def)));
            } else {
                M.lbl[i] = DsMakeLabel(M.view, d.label, 0, 0, 150);
                M.ctl[i] = DsMakeEdit(M.view, id, NarrowOf(MlGetW(d.sec, d.key, d.def)), 0, 0, 90);
            }
        }
        McSync();
        McRelayout();
        return 0;
    }
    case WM_SIZE:
        // Keep the scrolling viewport filling the panel below the top toggle bar, then re-fit.
        // Re-place the top-bar controls too (the resize's background erase can blank them, and
        // nothing else repaints them) so the "Advanced Options" checkbox doesn't vanish.
        if (M.view) {
            RECT c; GetClientRect(hWnd, &c);
            SetWindowPos(M.editIni, nullptr, c.right - 164, 7, 150, 24, SWP_NOZORDER);
            SetWindowPos(M.view, nullptr, 0, 38, c.right, max(40, (int)c.bottom - 38), SWP_NOZORDER);
            McRelayout();
            InvalidateRect(M.adv, nullptr, TRUE);
            InvalidateRect(M.editIni, nullptr, TRUE);
        }
        return 0;
    case WM_MOUSEWHEEL: McScrollBy(GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? -48 : 48); return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_MC_ADV:    g_mcAdv = CtlChecked(M.adv); g_mcScroll = 0; SettingsApplySize(); return 0;
        case IDC_MC_EDITINI:
            // Open mctde-link.ini in the user's default text editor. Note: Save in this dialog
            // rewrites the keys it manages, so hand-edits land cleanly only after closing with
            // Cancel (or edits to keys the dialog doesn't touch).
            ShellExecuteW(hWnd, L"open", MlPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        return 0;
    case WM_DESTROY: return 0;   // a child panel of the Settings host; nothing to tear down
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ============================================================ Vulkan (DXVK) config panel
// A third Settings tab. Two jobs:
//   * On/off: point mctde-Link at the bundled DXVK by writing [Compatibility] RealD3D9Path in
//     mctde-link.ini (delete the key = native D3D9). This is the "choose Vulkan vs D3D9" switch.
//   * Tuning: edit dxvk.conf (present interval / frame latency / HUD), which DXVK reads from the
//     game's working directory -- on Windows for our bundled DXVK, and on Proton for Proton's own.
// Under Proton the on/off switch is greyed out (Proton already renders on Vulkan via its own DXVK);
// the tuning rows stay, since Proton's DXVK honours the same dxvk.conf.

static std::wstring DxvkConfPath() { return PathIn(L"dxvk.conf"); }

// The default dxvk.conf we write if the folder has none (matches the installer's bundled one).
static const char* const kDxvkConfDefault =
    "# DXVK config for PTDE (read from the game's working directory).\n"
    "# The mctde launcher's \"Vulkan\" tab edits this file for you.\n\n"
    "d3d9.presentInterval = 2\n";

// Read the active (uncommented) value of a dxvk.conf key ("key = value"); "" if absent/commented.
static std::string DxvkConfGet(const std::string& text, const std::string& key) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        size_t a = line.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) continue;
        std::string s = line.substr(a);
        if (s[0] == '#') continue;                         // a comment
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        std::string k = s.substr(0, eq);
        size_t ke = k.find_last_not_of(" \t");
        k = (ke == std::string::npos) ? "" : k.substr(0, ke + 1);
        if (k != key) continue;
        std::string v = s.substr(eq + 1);
        size_t va = v.find_first_not_of(" \t");
        size_t ve = v.find_last_not_of(" \t\r\n");
        return (va == std::string::npos) ? "" : v.substr(va, ve - va + 1);
    }
    return "";
}

// Set a dxvk.conf key. A non-empty value writes an uncommented `key = value`, replacing any
// existing (commented or not) line for that key, else appending. An empty value comments out any
// active line for the key, so DXVK falls back to its default. Preserves the rest of the file.
static std::string DxvkConfSet(const std::string& text, const std::string& key, const std::string& value) {
    std::vector<std::string> lines;
    { std::istringstream in(text); std::string l;
      while (std::getline(in, l)) { if (!l.empty() && l.back() == '\r') l.pop_back(); lines.push_back(l); } }
    auto keyOf = [](const std::string& raw, bool& commented) -> std::string {
        size_t a = raw.find_first_not_of(" \t");
        if (a == std::string::npos) return "";
        std::string s = raw.substr(a);
        commented = false;
        if (s[0] == '#') { commented = true; size_t b = s.find_first_not_of(" \t", 1);
                           if (b == std::string::npos) return ""; s = s.substr(b); }
        size_t eq = s.find('=');
        if (eq == std::string::npos) return "";
        std::string k = s.substr(0, eq);
        size_t ke = k.find_last_not_of(" \t");
        return (ke == std::string::npos) ? "" : k.substr(0, ke + 1);
    };
    const std::string newline = key + " = " + value;
    bool done = false;
    for (auto& l : lines) {
        bool commented = false;
        if (keyOf(l, commented) != key) continue;
        if (!value.empty()) {
            if (!done) { l = newline; done = true; }
            else if (!commented) l = "# " + l;             // comment out stray duplicates
        } else if (!commented) {
            l = "# " + l;                                   // default requested: deactivate the key
        }
    }
    if (!value.empty() && !done) {
        if (!lines.empty() && !lines.back().empty()) lines.push_back("");
        lines.push_back(newline);
    }
    std::string out;
    for (const auto& l : lines) { out += l; out += "\n"; }
    return out;
}

// Vulkan on = mctde-Link's RealD3D9Path points at our bundled d3d9_dxvk.dll.
static bool VulkanEnabled() {
    if (!DxvkInstalled()) return false;
    std::wstring v = MlGetW(L"Compatibility", L"RealD3D9Path", L"");
    if (v.empty()) return false;
    size_t slash = v.find_last_of(L"\\/");
    std::wstring base = (slash == std::wstring::npos) ? v : v.substr(slash + 1);
    return _wcsicmp(base.c_str(), L"d3d9_dxvk.dll") == 0;
}
static void SetVulkanEnabled(bool on) {
    if (on) MlSet(L"Compatibility", L"RealD3D9Path", DxvkDllPath());
    else    WritePrivateProfileStringW(L"Compatibility", L"RealD3D9Path", nullptr, MlPath().c_str());
}

// present interval / max frame latency: visible label <-> dxvk.conf value.
static const std::vector<std::wstring> VK_PRESENT_LBL = { L"App-controlled", L"Off", L"On (vsync)", L"Half-rate (30 fps)" };
static const std::vector<std::string>  VK_PRESENT_VAL = { "-1", "0", "1", "2" };
static const std::vector<std::wstring> VK_MAXLAT_LBL  = { L"Default", L"1 (lowest latency)", L"2", L"3" };
static const std::vector<std::string>  VK_MAXLAT_VAL  = { "0", "1", "2", "3" };

struct VkUi {
    HWND hdr, enable, note;
    HWND lblPresent, present;
    HWND lblMaxLat, maxLat;
    HWND hud, editConf, credit;
};
static VkUi V;
static std::string g_vkText;      // loaded dxvk.conf, edited on save
static bool g_vkProton = false;   // RunningUnderWine() captured when the panel is built
static bool g_vkNote = false;     // whether the explanatory note line is shown

static HWND g_setTabVk  = nullptr;
static HWND g_setVkPanel = nullptr;
static bool g_setVkAvail = false;

static int VkLayout(HWND hWnd) {
    RECT cr; GetClientRect(hWnd, &cr);
    const int CWp = max(360, (int)cr.right);
    const int LX = 16, FX = 200, ROW = 30, HDR = 28;
    auto P = [&](HWND h, int x, int y, int w, int ht) { SetWindowPos(h, nullptr, x, y, w, ht, SWP_NOZORDER); };
    auto S = [&](HWND h, bool v) { ShowWindow(h, v ? SW_SHOW : SW_HIDE); };
    int y = 16;

    P(V.hdr, LX, y, CWp - 32, 18); y += HDR;

    // On/off switch. Always shown; greyed out under Proton (Proton's own DXVK is always in play,
    // so the switch is meaningless there) or when DXVK isn't installed in this folder.
    S(V.enable, true);
    P(V.enable, LX, y, 320, 22);
    EnableWindow(V.enable, !g_vkProton && DxvkInstalled());
    y += ROW;
    // Explanatory note (Proton, or DXVK-not-installed on Windows).
    S(V.note, g_vkNote);
    if (g_vkNote) { P(V.note, LX, y, CWp - 32, 36); y += 42; }

    P(V.lblPresent, LX, y + 3, FX - LX - 6, 18); P(V.present, FX, y, 170, 200); y += ROW;
    P(V.lblMaxLat,  LX, y + 3, FX - LX - 6, 18); P(V.maxLat,  FX, y, 170, 200); y += ROW;
    P(V.hud, LX, y, 320, 22); y += ROW + 6;

    P(V.editConf, LX, y, 130, 24); y += 34;
    P(V.credit, LX, y, CWp - 32, 16); y += 22;
    return y + 6;
}
static int VkContentHeight() { return g_setVkPanel ? VkLayout(g_setVkPanel) : 180; }
static void VkRelayout(HWND panel) {
    VkLayout(panel);
    RedrawWindow(panel, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

static void VkSave() {
    // Renderer choice (Windows only; the switch is greyed under Proton).
    if (!g_vkProton && DxvkInstalled())
        SetVulkanEnabled(CtlChecked(V.enable));
    // dxvk.conf tuning. Seed a default file if there wasn't one, then apply the three keys.
    std::string t = g_vkText.empty() ? std::string(kDxvkConfDefault) : g_vkText;
    t = DxvkConfSet(t, "d3d9.presentInterval", MappedValue(V.present, VK_PRESENT_VAL));
    t = DxvkConfSet(t, "d3d9.maxFrameLatency", MappedValue(V.maxLat,  VK_MAXLAT_VAL));
    t = DxvkConfSet(t, "dxvk.hud", CtlChecked(V.hud) ? "fps,frametimes" : "");
    WriteFileUtf8(DxvkConfPath(), t);
    g_vkText = t;
}

static void SettingsApplySize();   // defined with the host, below

static LRESULT CALLBACK VkWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        g_vkProton = RunningUnderWine();
        g_vkText = ReadFileUtf8(DxvkConfPath());

        V.hdr = DsMakeHeader(hWnd, L"Vulkan Renderer (DXVK)", 0, 0, 320);
        V.enable = DsMakeCheck(hWnd, IDC_VK_ENABLE, L"Enable Vulkan (DXVK)", VulkanEnabled());

        const wchar_t* noteText = nullptr;
        if (g_vkProton)
            noteText = L"Linux/Proton already renders on Vulkan via Proton's own DXVK, so this "
                       L"switch isn't needed here. The settings below still apply.";
        else if (!DxvkInstalled())
            noteText = L"DXVK isn't installed in this folder. Reinstall mctde to add Vulkan support; "
                       L"the settings below still apply once it is.";
        g_vkNote = (noteText != nullptr);
        V.note = CreateWindowW(L"STATIC", noteText ? noteText : L"",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 10, 36, hWnd, nullptr, g_inst, nullptr);
        SendMessageW(V.note, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        std::string pi = DxvkConfGet(g_vkText, "d3d9.presentInterval");
        std::string ml = DxvkConfGet(g_vkText, "d3d9.maxFrameLatency");
        V.lblPresent = DsMakeLabel(hWnd, L"Vsync / present interval", 0, 0, 170);
        V.present = MakeMappedCombo(hWnd, IDC_VK_PRESENT, 170, VK_PRESENT_LBL, VK_PRESENT_VAL,
                                    pi.empty() ? "-1" : pi);
        V.lblMaxLat = DsMakeLabel(hWnd, L"Max frame latency", 0, 0, 170);
        V.maxLat = MakeMappedCombo(hWnd, IDC_VK_MAXLAT, 170, VK_MAXLAT_LBL, VK_MAXLAT_VAL,
                                   ml.empty() ? "0" : ml);
        V.hud = DsMakeCheck(hWnd, IDC_VK_HUD, L"Show DXVK HUD (fps + frametimes)",
                            !DxvkConfGet(g_vkText, "dxvk.hud").empty());

        V.editConf = CreateWindowW(L"BUTTON", L"Edit dxvk.conf", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
                                   0, 0, 130, 24, hWnd, (HMENU)IDC_VK_EDITCONF, g_inst, nullptr);
        SendMessageW(V.editConf, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        V.credit = CreateWindowW(L"STATIC",
            L"DXVK by Philip Rebohle and contributors - zlib/libpng license. github.com/doitsujin/dxvk",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 440, 16, hWnd, nullptr, g_inst, nullptr);
        SendMessageW(V.credit, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

        VkLayout(hWnd);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDC_VK_EDITCONF) {
            if (!FileExists(DxvkConfPath()))
                WriteFileUtf8(DxvkConfPath(), g_vkText.empty() ? std::string(kDxvkConfDefault) : g_vkText);
            ShellExecuteW(hWnd, L"open", DxvkConfPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        return 0;
    case WM_DESTROY: return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// ============================================================ tabbed Settings host
// One window with two tabs -- "DSFix" and "mctde" -- that hosts the DSFix and mctde config
// panels (each a scrolling child) and a single shared Save / Cancel bar. Save writes both
// inis (whichever panels are present); Cancel discards everything.
static HWND g_setTabDs = nullptr, g_setTabMc = nullptr;
static HWND g_setHost = nullptr;   // the Settings host window while open (for controller tab-switch)
static HWND g_setDsPanel = nullptr, g_setMcPanel = nullptr;  // tab bodies (real panels or placeholders)
static bool g_setDsAvail = false;                            // dsfix.ini present -> DSFix panel is a real editor
static bool g_setMcAvail = false;                            // mctde-link.ini present -> mctde panel is real
static int  g_setTab = 0;                                    // 0 = DSFix, 1 = mctde

// Shared layout metrics for the host: tab strip, then the panel, then the Save/Cancel bar.
static const int SET_PANELY = 42, SET_BTNBAR = 44, SET_TOPCAP = 680;

// Available panel height for a tab at this screen size (the mctde panel and a scrolling
// DSFix panel use the full amount; a short DSFix basic view uses only what it needs).
static int SettingsMaxPanelH() {
    RECT wa = {0}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int maxClientH = min(SET_TOPCAP, (int)(wa.bottom - wa.top - 40));
    return max(160, maxClientH - SET_PANELY - SET_BTNBAR);
}

// Fit the host window (and the active panel + button bar) to the active tab's content, so a
// short page like DSFix-basic doesn't leave a big empty gap above Save/Cancel.
static void SettingsApplySize() {
    if (!g_setTabDs) return;
    HWND dlg = GetParent(g_setTabDs);
    if (!dlg) return;
    RECT wa = {0}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int maxPanelH = SettingsMaxPanelH();
    HWND panel = (g_setTab == 0 ? g_setDsPanel : g_setTab == 1 ? g_setMcPanel : g_setVkPanel);
    int panelH;
    if (g_setTab == 0 && g_setDsAvail) {
        int contentH = DsfixLayout(panel);                 // fit DSFix to its content...
        panelH = max(160, min(contentH + 2, maxPanelH));    // ...but cap + scroll if it's tall
    } else if (g_setTab == 1 && g_setMcAvail) {
        int contentH = McContentHeight() + 38;             // + the top toggle bar above the viewport
        panelH = max(160, min(contentH + 2, maxPanelH));    // fit mctde too; scroll only when tall
    } else if (g_setTab == 2 && g_setVkAvail) {
        int contentH = VkContentHeight();                  // Vulkan panel is short; fit it exactly
        panelH = max(160, min(contentH + 2, maxPanelH));
    } else {
        panelH = 180;                                       // a "not found" placeholder
    }
    int clientH = SET_PANELY + panelH + SET_BTNBAR;
    RECT wr = { 0, 0, SET_CW, clientH };
    DWORD style = (DWORD)GetWindowLongPtrW(dlg, GWL_STYLE);
    DWORD ex    = (DWORD)GetWindowLongPtrW(dlg, GWL_EXSTYLE);
    AdjustWindowRectEx(&wr, style, FALSE, ex);
    int winW = wr.right - wr.left, winH = wr.bottom - wr.top;
    RECT cur; GetWindowRect(dlg, &cur);
    int left = cur.left, top = cur.top;
    if (top + winH > wa.bottom) top = max((LONG)wa.top, wa.bottom - winH);
    SetWindowPos(dlg, nullptr, left, top, winW, winH, SWP_NOZORDER);
    RECT cc; GetClientRect(dlg, &cc);
    int CW = cc.right, CH = cc.bottom, btnY = CH - 36;
    SetWindowPos(panel, nullptr, 0, SET_PANELY, CW, panelH, SWP_NOZORDER);
    SetWindowPos(GetDlgItem(dlg, IDC_SET_SAVE),   nullptr, CW - 164, btnY, 70, 28, SWP_NOZORDER);
    SetWindowPos(GetDlgItem(dlg, IDC_SET_CANCEL), nullptr, CW - 86,  btnY, 70, 28, SWP_NOZORDER);
    if (g_setTab == 2 && g_setVkAvail)      VkRelayout(panel);      // Vulkan panel (no scroll)
    else if (g_setTab == 0 && g_setDsAvail) DsfixRelayout(panel);   // scrollbar for the (possibly capped) height
    else if (g_setTab == 1 && g_setMcAvail) McRelayout();           // same for mctde, even if size didn't change
    InvalidateRect(dlg, nullptr, TRUE);
}

static void XiFocusFirstIn(HWND panel);   // defined with the XInput nav block; lands focus on a panel's first control

static void SettingsSelectTab(int tab) {
    g_setTab = tab;
    ShowWindow(g_setDsPanel, tab == 0 ? SW_SHOW : SW_HIDE);
    ShowWindow(g_setMcPanel, tab == 1 ? SW_SHOW : SW_HIDE);
    if (g_setVkPanel) ShowWindow(g_setVkPanel, tab == 2 ? SW_SHOW : SW_HIDE);
    SettingsApplySize();                         // refit the window to this tab's content
    InvalidateRect(g_setTabDs, nullptr, TRUE);   // repaint the strip so active/inactive styling updates
    InvalidateRect(g_setTabMc, nullptr, TRUE);
    if (g_setTabVk) InvalidateRect(g_setTabVk, nullptr, TRUE);
    XiFocusFirstIn(tab == 0 ? g_setDsPanel : tab == 1 ? g_setMcPanel : g_setVkPanel);   // first field
}

// A tab button: the active one gets the field fill + a 2px accent border; the rest look like
// a normal themed button. (Intercepted before ThemeHandle's generic button drawer.)
static void SettingsDrawTab(LPDRAWITEMSTRUCT d, bool active) {
    RECT r = d->rcItem;
    int W = r.right - r.left, H = r.bottom - r.top;
    bool focused = (d->itemState & ODS_FOCUS) != 0;   // the tab the controller/keyboard is on
    bool hot = active || focused;
    { HBRUSH bb = CreateSolidBrush(g_dark ? ThBg() : GetSysColor(COLOR_BTNFACE)); FillRect(d->hDC, &r, bb); DeleteObject(bb); }
    {
        Gdiplus::Graphics g(d->hDC);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        // Active tab is accent-filled (pill); an inactive one is a subtle neutral chip.
        COLORREF face = active ? ThAccent() : ThBtn();
        GpFillRound(g, r.left + 0.5f, r.top + 0.5f, W - 1.0f, H - 1.0f, 7.0f, GpC(face));
        if (!active)
            GpStrokeRound(g, r.left + 0.5f, r.top + 0.5f, W - 1.0f, H - 1.0f, 7.0f, GpC(ThBorder(), 150), 1.0f);
        if (focused)
            GpStrokeRound(g, r.left + 2.0f, r.top + 2.0f, W - 4.0f, H - 4.0f, 6.0f,
                          GpC(active ? (g_dark ? RGB(255,235,170) : RGB(255,255,255)) : ThAccent()), 1.8f);
    }
    wchar_t txt[64] = {0}; GetWindowTextW(d->hwndItem, txt, 64);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, active ? (g_dark ? RGB(28,22,10) : RGB(255,250,242)) : (hot ? ThAccent() : ThText()));
    HFONT of = (HFONT)SelectObject(d->hDC, g_uiFont);
    DrawTextW(d->hDC, txt, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(d->hDC, of);
    if (focused && g_xiConnected) {
        int sz = 18, cx = r.right - 13, cy = (r.top + r.bottom) / 2;
        RECT bg = { cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2 };
        DrawGlyphInto(d->hDC, bg);
    }
}

static LRESULT CALLBACK SettingsWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (msg == WM_DRAWITEM) {
        LPDRAWITEMSTRUCT d = (LPDRAWITEMSTRUCT)lParam;
        if (d->CtlType == ODT_BUTTON &&
            (d->CtlID == IDC_SET_TAB_DS || d->CtlID == IDC_SET_TAB_MC || d->CtlID == IDC_SET_TAB_VK)) {
            UINT activeId = g_setTab == 0 ? IDC_SET_TAB_DS : g_setTab == 1 ? IDC_SET_TAB_MC : IDC_SET_TAB_VK;
            SettingsDrawTab(d, d->CtlID == activeId);
            return TRUE;
        }
    }
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_SET_TAB_DS: SettingsSelectTab(0); return 0;
        case IDC_SET_TAB_MC: SettingsSelectTab(1); return 0;
        case IDC_SET_TAB_VK: SettingsSelectTab(2); return 0;
        case IDC_SET_SAVE:
            if (g_setDsAvail) DsfixApplySave();   // write dsfix.ini from the DSFix panel
            if (g_setMcAvail) McSave();           // write mctde-link.ini from the mctde panel
            if (g_setVkAvail) VkSave();           // write dxvk.conf + RealD3D9Path from the Vulkan panel
            DestroyWindow(hWnd);
            return 0;
        case IDC_SET_CANCEL: DestroyWindow(hWnd); return 0;
        }
        return 0;
    case WM_CLOSE: DestroyWindow(hWnd); return 0;
    case WM_DESTROY:
        if (HWND owner = GetWindow(hWnd, GW_OWNER)) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

// initialTab: 0 = DSFix, 1 = mctde (auto-corrected if that tab's ini is missing).
static void OpenSettings(HWND owner, int initialTab) {
    bool dsAvail = FileExists(DsfixIniPath());
    bool mcAvail = FileExists(MlPath());
    if (!dsAvail && !mcAvail) {
        MessageBoxW(owner, L"Neither mctde-link.ini nor dsfix.ini was found next to the launcher.",
                    L"Settings", MB_OK | MB_ICONWARNING);
        return;
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.hInstance = g_inst; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpfnWndProc = SettingsWndProc; wc.lpszClassName = L"mctdeSettingsHost"; RegisterClassW(&wc);
        wc.lpfnWndProc = DsfixWndProc;    wc.lpszClassName = L"mctdeDsfixConfig";  RegisterClassW(&wc);
        wc.lpfnWndProc = McDialogProc;    wc.lpszClassName = L"mctdeSettings";     RegisterClassW(&wc);
        wc.lpfnWndProc = McViewProc;      wc.lpszClassName = L"mctdeSetView";      RegisterClassW(&wc);
        wc.lpfnWndProc = McPreviewProc;   wc.lpszClassName = L"mctdePreview";      RegisterClassW(&wc);
        wc.lpfnWndProc = VkWndProc;       wc.lpszClassName = L"mctdeVulkanConfig"; RegisterClassW(&wc);
        registered = true;
    }

    RECT wa = {0}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int maxPanelH = SettingsMaxPanelH();
    int Hclient = SET_PANELY + maxPanelH + SET_BTNBAR;   // tallest case; SettingsApplySize trims it
    RECT wr = { 0, 0, SET_CW, Hclient };
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    AdjustWindowRectEx(&wr, style, FALSE, WS_EX_DLGMODALFRAME);
    int winW = wr.right - wr.left, winH = wr.bottom - wr.top;
    RECT rc; GetWindowRect(owner, &rc);
    int x = rc.left + 30, y = rc.top + 10;
    if (y + winH > wa.bottom) y = max((LONG)wa.top, wa.bottom - winH);
    if (x + winW > wa.right)  x = max((LONG)wa.left, wa.right - winW);

    // Created hidden; shown only after SettingsApplySize has trimmed it to the active tab.
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"mctdeSettingsHost", L"Settings",
        style, x, y, winW, winH, owner, nullptr, g_inst, nullptr);

    RECT cc; GetClientRect(dlg, &cc);
    int CW = cc.right, CH = cc.bottom;
    const int TABH = 28, TABW = 96, TABX = 12, TABGAP = 2, TABY = SET_PANELY - TABH - 6;
    int btnY = CH - 36;

    g_setTabDs = CreateWindowW(L"BUTTON", L"DSFix", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        TABX, TABY, TABW, TABH, dlg, (HMENU)IDC_SET_TAB_DS, g_inst, nullptr);
    g_setTabMc = CreateWindowW(L"BUTTON", L"mctde", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        TABX + TABW + TABGAP, TABY, TABW, TABH, dlg, (HMENU)IDC_SET_TAB_MC, g_inst, nullptr);
    g_setTabVk = CreateWindowW(L"BUTTON", L"Vulkan", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
        TABX + 2 * (TABW + TABGAP), TABY, TABW, TABH, dlg, (HMENU)IDC_SET_TAB_VK, g_inst, nullptr);
    HWND save = CreateWindowW(L"BUTTON", L"Save", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | BS_OWNERDRAW,
        CW - 164, btnY, 70, 28, dlg, (HMENU)IDC_SET_SAVE, g_inst, nullptr);
    HWND cancel = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW,
        CW - 86, btnY, 70, 28, dlg, (HMENU)IDC_SET_CANCEL, g_inst, nullptr);
    for (HWND h : { g_setTabDs, g_setTabMc, g_setTabVk, save, cancel }) SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);

    // Both panels are built at the full viewport height; SettingsApplySize sizes the window to
    // whichever tab is showing (DSFix basic stays short; mctde and tall DSFix pages scroll).
    g_setMcAvail = mcAvail;
    if (mcAvail) {
        g_setMcPanel = CreateWindowExW(WS_EX_CONTROLPARENT, L"mctdeSettings", L"", WS_CHILD | WS_CLIPCHILDREN,
            0, SET_PANELY, CW, maxPanelH, dlg, nullptr, g_inst, nullptr);
    } else {
        g_setMcPanel = CreateWindowW(L"STATIC", L"mctde-link.ini was not found next to the launcher.",
            WS_CHILD | SS_CENTER, 20, SET_PANELY + 40, CW - 40, 40, dlg, nullptr, g_inst, nullptr);
        SendMessageW(g_setMcPanel, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    }
    // DSFix tab body (DSFix is user-installed, so dsfix.ini may be absent)
    g_setDsAvail = dsAvail;
    if (dsAvail) {
        g_setDsPanel = CreateWindowExW(WS_EX_CONTROLPARENT, L"mctdeDsfixConfig", L"", WS_CHILD | WS_VSCROLL | WS_CLIPCHILDREN,
            0, SET_PANELY, CW, maxPanelH, dlg, nullptr, g_inst, nullptr);
    } else {
        g_setDsPanel = CreateWindowW(L"STATIC",
            L"dsfix.ini was not found next to the launcher.\r\nInstall DSFix into this folder to configure it.",
            WS_CHILD | SS_CENTER, 20, SET_PANELY + 40, CW - 40, 60, dlg, nullptr, g_inst, nullptr);
        SendMessageW(g_setDsPanel, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
    }
    // Vulkan tab body. Always a real panel: it manages dxvk.conf (and can create one), and shows a
    // note when DXVK isn't installed or we're on Proton. Short, so no scrollbar.
    g_setVkAvail = true;
    g_setVkPanel = CreateWindowExW(WS_EX_CONTROLPARENT, L"mctdeVulkanConfig", L"", WS_CHILD | WS_CLIPCHILDREN,
        0, SET_PANELY, CW, maxPanelH, dlg, nullptr, g_inst, nullptr);

    if (!dsAvail && initialTab == 0) initialTab = 1;   // don't open on an empty DSFix tab
    if (!mcAvail && initialTab == 1) initialTab = 0;
    SettingsSelectTab(initialTab);                     // fits + positions everything
    g_setHost = dlg;                                   // let the controller poll switch tabs (LB/RB)
    // Show focus rectangles from the start so keyboard/controller navigation is visible.
    SendMessageW(dlg, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
    ShowWindow(dlg, SW_SHOWNORMAL);
    SetForegroundWindow(dlg);

    EnableWindow(owner, FALSE);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        HWND panel = (g_setTab == 0 ? g_setDsPanel : g_setTab == 1 ? g_setMcPanel : g_setVkPanel);
        // Give the active panel first crack at dialog keys (Tab/arrows within its fields), then
        // the host (tab strip + Save/Cancel), before falling back to normal dispatch.
        if (!(panel && IsDialogMessageW(panel, &msg)) && !IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if (!IsWindow(dlg)) break;
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    g_setHost = nullptr;
    g_setTabDs = g_setTabMc = g_setTabVk = g_setDsPanel = g_setMcPanel = g_setVkPanel = nullptr;
}

// ------------------------------------------------------------ main window
// ------------------------------------------------------------ Changelog window
static std::string LoadTextResource(int id) {
    HRSRC r = FindResourceW(g_inst, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return "";
    HGLOBAL g = LoadResource(g_inst, r);
    if (!g) return "";
    const char* p = (const char*)LockResource(g);
    DWORD n = SizeofResource(g_inst, r);
    return p ? std::string(p, p + n) : std::string();
}
static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

// One changelog as a CRLF-normalized wide string (what a multiline EDIT wants).
static std::wstring ChangelogText(const std::string& md) {
    std::string norm; norm.reserve(md.size() + 128);
    for (char c : md) { if (c == '\r') continue; if (c == '\n') norm += "\r\n"; else norm += c; }
    return Utf8ToWide(norm);
}

// The Changelog window's tabs: mctde-Launcher, mctde-Link, mctde-Installer. Each has its
// embedded copy (shown at once, and the offline fallback) and a live copy on GitHub.
static const int CL_TABS = 3;
struct ChangelogSource { const wchar_t* title; const wchar_t* path; int res; UINT tabId; };
static const ChangelogSource kChangelogs[CL_TABS] = {
    { L"mctde-Launcher",  L"/McRoodyPoo/mctde-Launcher/main/CHANGELOG.md",  IDR_CHANGELOG_LAUNCHER,  IDC_CL_TAB_LAUNCHER },
    { L"mctde-Link",      L"/McRoodyPoo/mctde-Link/main/CHANGELOG.md",      IDR_CHANGELOG_MCTDELINK, IDC_CL_TAB_LINK },
    { L"mctde-Installer", L"/McRoodyPoo/mctde-Installer/main/CHANGELOG.md", IDR_CHANGELOG_INSTALLER, IDC_CL_TAB_INSTALLER },
};
static std::wstring g_clText[CL_TABS];   // what each tab shows (embedded, then live once fetched)
static HWND g_clHost = nullptr;          // the Changelog window while open (for controller LB/RB)
static int  g_clTab = 0;

// GET an HTTPS URL into a string with short timeouts. false on any failure (offline/timeout/non-200).
static bool HttpsGet(const wchar_t* host, const wchar_t* path, std::string& out) {
    out.clear();
    HINTERNET hS = WinHttpOpen(L"mctde-launcher/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hS) return false;
    WinHttpSetTimeouts(hS, 3000, 3000, 4000, 4000);   // resolve/connect/send/receive
    bool ok = false;
    HINTERNET hC = WinHttpConnect(hS, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (hC) {
        HINTERNET hR = WinHttpOpenRequest(hC, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hR) {
            if (WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hR, NULL)) {
                DWORD status = 0, sz = sizeof(status);
                WinHttpQueryHeaders(hR, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
                if (status == 200) {
                    DWORD avail = 0;
                    do {
                        if (!WinHttpQueryDataAvailable(hR, &avail)) break;
                        if (!avail) break;
                        std::vector<char> buf(avail);
                        DWORD got = 0;
                        if (WinHttpReadData(hR, buf.data(), avail, &got) && got > 0) out.append(buf.data(), got);
                        else break;
                    } while (avail > 0);
                    ok = !out.empty();
                }
            }
            WinHttpCloseHandle(hR);
        }
        WinHttpCloseHandle(hC);
    }
    WinHttpCloseHandle(hS);
    return ok;
}

// GET an HTTPS URL straight into a file, for downloads too big to hold in memory (this is a 32-bit
// process). `progress(got, total, ctx)` is called as data arrives; total is 0 when the server
// sends no Content-Length. A partial file is deleted, and a download shorter than its
// Content-Length counts as failed.
typedef void (*DownloadProgress)(unsigned long long got, unsigned long long total, void* ctx);
static bool HttpsGetToFile(const wchar_t* host, const wchar_t* path, const std::wstring& outFile,
                           DownloadProgress progress, void* ctx) {
    HINTERNET hS = WinHttpOpen(L"mctde-launcher/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hS) return false;
    WinHttpSetTimeouts(hS, 5000, 8000, 10000, 30000);   // resolve/connect/send/receive
    bool ok = false;
    HINTERNET hC = WinHttpConnect(hS, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (hC) {
        HINTERNET hR = WinHttpOpenRequest(hC, L"GET", path, NULL, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
        if (hR) {
            DWORD status = 0, sz = sizeof(status);
            if (WinHttpSendRequest(hR, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(hR, NULL) &&
                WinHttpQueryHeaders(hR, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX) &&
                status == 200) {
                unsigned long long total = 0, got = 0;
                wchar_t len[32] = {0}; DWORD lenSz = sizeof(len);
                if (WinHttpQueryHeaders(hR, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                        len, &lenSz, WINHTTP_NO_HEADER_INDEX))
                    total = _wcstoui64(len, nullptr, 10);
                HANDLE f = CreateFileW(outFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
                if (f != INVALID_HANDLE_VALUE) {
                    std::vector<char> buf(256 * 1024);
                    bool readOk = true;
                    for (;;) {
                        DWORD n = 0, wrote = 0;
                        if (!WinHttpReadData(hR, buf.data(), (DWORD)buf.size(), &n)) { readOk = false; break; }
                        if (n == 0) break;   // end of the body
                        if (!WriteFile(f, buf.data(), n, &wrote, nullptr) || wrote != n) { readOk = false; break; }
                        got += n;
                        if (progress) progress(got, total, ctx);
                    }
                    CloseHandle(f);
                    ok = readOk && got > 0 && (total == 0 || got == total);
                    if (!ok) DeleteFileW(outFile.c_str());
                }
            }
            WinHttpCloseHandle(hR);
        }
        WinHttpCloseHandle(hC);
    }
    WinHttpCloseHandle(hS);
    return ok;
}

// Fetch the live changelogs from GitHub (per-file fallback to the embedded copy), then hand
// them back to the window via WM_CHANGELOG_READY. Runs off the UI thread so the dialog opens
// instantly and never blocks when offline.
static DWORD WINAPI ChangelogFetchThread(LPVOID param) {
    HWND wnd = (HWND)param;
    std::wstring* texts = new std::wstring[CL_TABS];
    for (int i = 0; i < CL_TABS; ++i) {
        std::string md;
        if (!HttpsGet(L"raw.githubusercontent.com", kChangelogs[i].path, md))
            md = LoadTextResource(kChangelogs[i].res);
        texts[i] = ChangelogText(md);
    }
    if (!IsWindow(wnd) || !PostMessageW(wnd, WM_CHANGELOG_READY, 0, (LPARAM)texts))
        delete[] texts;   // window already closed -> drop it
    return 0;
}

static void ChangelogSelectTab(HWND hWnd, int tab) {
    g_clTab = tab;
    if (HWND ed = GetDlgItem(hWnd, IDC_CL_TEXT)) {
        SetWindowTextW(ed, g_clText[tab].c_str());
        SendMessageW(ed, EM_SETSEL, 0, 0);       // start at the top, no selection
        SendMessageW(ed, EM_SCROLLCARET, 0, 0);
    }
    for (const ChangelogSource& c : kChangelogs)  // repaint the strip so active/inactive styling updates
        InvalidateRect(GetDlgItem(hWnd, c.tabId), nullptr, TRUE);
}

static LRESULT CALLBACK ChangelogWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (msg == WM_DRAWITEM) {   // the tab strip, drawn like the Settings tabs
        LPDRAWITEMSTRUCT d = (LPDRAWITEMSTRUCT)lParam;
        for (int i = 0; i < CL_TABS; ++i)
            if (d->CtlType == ODT_BUTTON && d->CtlID == kChangelogs[i].tabId) {
                SettingsDrawTab(d, i == g_clTab);
                return TRUE;
            }
    }
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        RECT rc; GetClientRect(hWnd, &rc);
        const int TABH = 28, TABW = 128, TABX = 10, TABGAP = 2, TABY = 8, TEXTY = TABY + TABH + 6;
        for (int i = 0; i < CL_TABS; ++i) {
            HWND t = CreateWindowW(L"BUTTON", kChangelogs[i].title, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
                TABX + i * (TABW + TABGAP), TABY, TABW, TABH, hWnd, (HMENU)(UINT_PTR)kChangelogs[i].tabId, g_inst, nullptr);
            SendMessageW(t, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        }
        HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            10, TEXTY, rc.right - 20, rc.bottom - TEXTY - 46, hWnd, (HMENU)IDC_CL_TEXT, g_inst, nullptr);
        SendMessageW(ed, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        // Show the embedded copies instantly (also the offline fallback)...
        for (int i = 0; i < CL_TABS; ++i) g_clText[i] = ChangelogText(LoadTextResource(kChangelogs[i].res));
        ChangelogSelectTab(hWnd, g_clTab);       // the tab OpenChangelog asked for
        // ...then refresh from GitHub in the background and swap them in if they arrive.
        HANDLE th = CreateThread(NULL, 0, ChangelogFetchThread, hWnd, 0, NULL);
        if (th) CloseHandle(th);
        HWND close = CreateWindowW(L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON | BS_OWNERDRAW,
            rc.right - 90, rc.bottom - 38, 80, 28, hWnd, (HMENU)IDCANCEL, g_inst, nullptr);
        SendMessageW(close, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        return 0;
    }
    case WM_CHANGELOG_READY: {
        std::wstring* texts = (std::wstring*)lParam;
        if (texts) {
            for (int i = 0; i < CL_TABS; ++i) g_clText[i] = texts[i];
            delete[] texts;
            if (HWND ed = GetDlgItem(hWnd, IDC_CL_TEXT)) {   // refresh the open tab, keeping the scroll spot
                int top = (int)SendMessageW(ed, EM_GETFIRSTVISIBLELINE, 0, 0);
                SetWindowTextW(ed, g_clText[g_clTab].c_str());
                SendMessageW(ed, EM_LINESCROLL, 0, top);
            }
        }
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL) { DestroyWindow(hWnd); return 0; }
        for (int i = 0; i < CL_TABS; ++i)
            if (LOWORD(wParam) == kChangelogs[i].tabId) { ChangelogSelectTab(hWnd, i); return 0; }
        return 0;
    case WM_CLOSE: DestroyWindow(hWnd); return 0;
    case WM_DESTROY:
        if (HWND owner = GetWindow(hWnd, GW_OWNER)) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void OpenChangelog(HWND owner, int tab = 0) {
    g_clTab = (tab >= 0 && tab < CL_TABS) ? tab : 0;
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = ChangelogWndProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"mctdeChangelog";
        RegisterClassW(&wc);
        registered = true;
    }
    RECT rc; GetWindowRect(owner, &rc);
    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"mctdeChangelog", L"Changelog",
        WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
        rc.left + 30, rc.top + 20, 580, 560, owner, nullptr, g_inst, nullptr);
    g_clHost = dlg;   // let the controller poll switch tabs (LB/RB)
    EnableWindow(owner, FALSE);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(dlg, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (!IsWindow(dlg)) break;
    }
    g_clHost = nullptr;
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
}

// Themed header: title text top-left + a large Artorias filling the dead space on the right.
// Both are drawn in the theme's foreground colour (light on dark / dark on light).
static void DrawHeader(HWND hWnd, HDC hdc) {
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, ThText());
    HFONT old = (HFONT)SelectObject(hdc, g_titleFont);
    TextOutW(hdc, 16, 10, L"DARK SOULS", 10);
    SelectObject(hdc, g_subFont);
    TextOutW(hdc, 18, 52, L"Prepare To Die Edition", 22);
    SelectObject(hdc, g_mctdeFont);
    TextOutW(hdc, 18, 76, L"mctde", 5);
    SelectObject(hdc, old);

    if (g_artorias) {
        BITMAP bm; GetObjectW(g_artorias, sizeof(bm), &bm);
        // Fit (preserving aspect) into the right-side dead space, clear of the controls.
        const int boxL = 250, boxT = 2, boxR = 520, boxB = 248;
        double s = (double)(boxR - boxL) / bm.bmWidth;
        double s2 = (double)(boxB - boxT) / bm.bmHeight;
        if (s2 < s) s = s2;
        int w = (int)(bm.bmWidth * s), h = (int)(bm.bmHeight * s);
        int x = boxR - w, y = boxT + ((boxB - boxT) - h) / 2;
        HDC mem = CreateCompatibleDC(hdc);
        HGDIOBJ o = SelectObject(mem, g_artorias);
        SetStretchBltMode(hdc, HALFTONE);
        SetBrushOrgEx(hdc, 0, 0, nullptr);
        // white-on-black source. Dark: OR (DSo) -> figure stays white, black blends into the
        // dark bg. Light: DSna (dest AND NOT src) -> figure becomes black, bg is left untouched.
        StretchBlt(hdc, x, y, w, h, mem, 0, 0, bm.bmWidth, bm.bmHeight, g_dark ? SRCPAINT : 0x00220326u);
        SelectObject(mem, o);
        DeleteDC(mem);
    }
}

// ------------------------------------------------------------ versions + auto-update
// Installed mctde-Link version, read from d3d9.dll's file-version resource ("" if not present).
static std::string LinkInstalledVersion() {
    std::wstring dll = PathIn(L"d3d9.dll");
    DWORD ignored = 0;
    DWORD sz = GetFileVersionInfoSizeW(dll.c_str(), &ignored);
    if (!sz) return "";
    std::vector<BYTE> buf(sz);
    if (!GetFileVersionInfoW(dll.c_str(), 0, sz, buf.data())) return "";
    VS_FIXEDFILEINFO* ffi = nullptr; UINT len = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (void**)&ffi, &len) || !ffi) return "";
    char v[64];
    sprintf_s(v, sizeof(v), "%u.%u.%u",
              HIWORD(ffi->dwFileVersionMS), LOWORD(ffi->dwFileVersionMS), HIWORD(ffi->dwFileVersionLS));
    return v;
}

static bool AutoUpdateEnabled() {
    return GetPrivateProfileIntW(L"Launcher", L"AutoUpdate", 0, PathIn(L"mctde-link.ini").c_str()) != 0;   // off unless the ini says 1
}
static void SetAutoUpdate(bool on) {
    WritePrivateProfileStringW(L"Launcher", L"AutoUpdate", on ? L"1" : L"0", PathIn(L"mctde-link.ini").c_str());
}
static bool AutoPlayEnabled() {
    return GetPrivateProfileIntW(L"Launcher", L"AutoPlay", 0, PathIn(L"mctde-link.ini").c_str()) != 0;
}
static void SetAutoPlay(bool on) {
    WritePrivateProfileStringW(L"Launcher", L"AutoPlay", on ? L"1" : L"0", PathIn(L"mctde-link.ini").c_str());
}
// Controller icon set shown on focused controls: Xbox (default) | PlayStation | Switch.
static int ReadGlyphStyle() {
    wchar_t b[16] = {0};
    GetPrivateProfileStringW(L"Launcher", L"ControllerIcons", L"Xbox", b, 16, PathIn(L"mctde-link.ini").c_str());
    if (_wcsicmp(b, L"PlayStation") == 0) return 1;
    if (_wcsicmp(b, L"Switch") == 0)      return 2;
    return 0;
}

static std::string TrimStr(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n"); if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n"); return s.substr(a, b - a + 1);
}
static std::string ParseKv(const std::string& text, const std::string& key) {
    std::istringstream in(text); std::string line;
    while (std::getline(in, line)) {
        size_t h = line.find('#'); if (h != std::string::npos) line = line.substr(0, h);
        size_t eq = line.find('='); if (eq == std::string::npos) continue;
        if (TrimStr(line.substr(0, eq)) == key) return TrimStr(line.substr(eq + 1));
    }
    return "";
}
// >0 if a>b, <0 if a<b, 0 equal (dotted-numeric compare)
static int CmpVer(const std::string& a, const std::string& b) {
    std::istringstream as(a), bs(b); std::string p;
    std::vector<int> av, bv;
    while (std::getline(as, p, '.')) av.push_back(atoi(p.c_str()));
    while (std::getline(bs, p, '.')) bv.push_back(atoi(p.c_str()));
    size_t n = av.size() > bv.size() ? av.size() : bv.size();
    for (size_t i = 0; i < n; ++i) {
        int x = i < av.size() ? av[i] : 0, y = i < bv.size() ? bv[i] : 0;
        if (x != y) return x - y;
    }
    return 0;
}

// HTTPS GET to a file. WinHTTP follows GitHub's release->CDN redirects automatically.
static bool DownloadToFile(const wchar_t* host, const wchar_t* path, const std::wstring& outFile, bool requirePE) {
    std::string body;
    if (!HttpsGet(host, path, body) || body.size() < 1024) return false;
    if (requirePE && (body.size() < 2 || body[0] != 'M' || body[1] != 'Z')) return false;  // must be a PE
    std::ofstream o(outFile.c_str(), std::ios::binary | std::ios::trunc);
    if (!o.is_open()) return false;
    o.write(body.data(), (std::streamsize)body.size());
    return o.good();
}

// ------------------------------------------------------------ minimal zip reader (mctde-Link.zip)
// mctde-Link releases ship d3d9.dll inside mctde-Link.zip (since 0.4.7 there's no standalone
// d3d9.dll asset), so the updater has to unzip. This is self-contained on purpose: the launcher is
// a static, dependency-free build that also runs under Wine/Proton, where tar.exe / PowerShell /
// the Shell zip folder aren't available. Supports stored and deflated entries (RFC 1951), checks
// the entry's CRC-32 and size; no ZIP64, encryption or multi-disk (not needed for release zips).
namespace minizip {

static uint32_t Crc32(const uint8_t* p, size_t n) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// ---- inflate (canonical-Huffman decoder, in the style of tinf)
struct Huff { uint16_t counts[16]; uint16_t symbols[320]; };

struct Inflater {
    const uint8_t* src; size_t srcLen; size_t pos = 0;
    uint32_t bitBuf = 0; int bitCnt = 0;
    std::vector<uint8_t>& out;
    bool err = false;
    Inflater(const uint8_t* s, size_t n, std::vector<uint8_t>& o) : src(s), srcLen(n), out(o) {}

    int Bit() {
        if (bitCnt == 0) {
            if (pos >= srcLen) { err = true; return 0; }
            bitBuf = src[pos++]; bitCnt = 8;
        }
        int b = bitBuf & 1; bitBuf >>= 1; --bitCnt;
        return b;
    }
    uint32_t Bits(int n) {   // LSB-first
        uint32_t v = 0;
        for (int i = 0; i < n; ++i) v |= (uint32_t)Bit() << i;
        return v;
    }
    static bool Build(Huff& h, const uint8_t* lengths, int n) {
        uint16_t offs[16];
        memset(h.counts, 0, sizeof(h.counts));
        for (int i = 0; i < n; ++i) h.counts[lengths[i]]++;
        h.counts[0] = 0;
        int left = 1;   // reject over-subscribed codes
        for (int i = 1; i < 16; ++i) { left <<= 1; left -= h.counts[i]; if (left < 0) return false; }
        uint16_t sum = 0;
        for (int i = 0; i < 16; ++i) { offs[i] = sum; sum += h.counts[i]; }
        for (int i = 0; i < n; ++i) if (lengths[i]) h.symbols[offs[lengths[i]]++] = (uint16_t)i;
        return true;
    }
    int Decode(const Huff& h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= Bit();
            int count = h.counts[len];
            if (code - first < count) return h.symbols[index + code - first];
            index += count; first += count; first <<= 1; code <<= 1;
            if (err) return -1;
        }
        err = true;
        return -1;
    }
    bool Codes(const Huff& lit, const Huff& dist) {
        static const uint16_t lenBase[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
        static const uint8_t  lenExtra[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
        static const uint16_t distBase[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
        static const uint8_t  distExtra[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
        for (;;) {
            int sym = Decode(lit);
            if (err || sym < 0) return false;
            if (sym < 256) { out.push_back((uint8_t)sym); continue; }
            if (sym == 256) return true;
            sym -= 257;
            if (sym >= 29) return false;
            size_t len = lenBase[sym] + Bits(lenExtra[sym]);
            int ds = Decode(dist);
            if (err || ds < 0 || ds >= 30) return false;
            size_t d = distBase[ds] + Bits(distExtra[ds]);
            if (d > out.size()) return false;
            size_t from = out.size() - d;
            for (size_t i = 0; i < len; ++i) out.push_back(out[from + i]);
            if (out.size() > (size_t)256 * 1024 * 1024) return false;   // sanity cap
        }
    }
    bool Stored() {
        bitBuf = 0; bitCnt = 0;   // align to byte
        if (pos + 4 > srcLen) return false;
        uint16_t len = (uint16_t)(src[pos] | src[pos + 1] << 8), nlen = (uint16_t)(src[pos + 2] | src[pos + 3] << 8);
        pos += 4;
        if ((uint16_t)~nlen != len || pos + len > srcLen) return false;
        out.insert(out.end(), src + pos, src + pos + len);
        pos += len;
        return true;
    }
    bool Fixed() {
        static Huff lit, dist; static bool built = false;
        if (!built) {
            uint8_t l[288];
            for (int i = 0; i < 144; ++i) l[i] = 8;
            for (int i = 144; i < 256; ++i) l[i] = 9;
            for (int i = 256; i < 280; ++i) l[i] = 7;
            for (int i = 280; i < 288; ++i) l[i] = 8;
            Build(lit, l, 288);
            uint8_t d[30]; for (int i = 0; i < 30; ++i) d[i] = 5;
            Build(dist, d, 30);
            built = true;
        }
        return Codes(lit, dist);
    }
    bool Dynamic() {
        static const uint8_t order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
        int hlit = (int)Bits(5) + 257, hdist = (int)Bits(5) + 1, hclen = (int)Bits(4) + 4;
        if (hlit > 286 || hdist > 30) return false;
        uint8_t lengths[320] = {0};
        for (int i = 0; i < hclen; ++i) lengths[order[i]] = (uint8_t)Bits(3);
        Huff cl;
        if (!Build(cl, lengths, 19)) return false;
        memset(lengths, 0, sizeof(lengths));
        for (int i = 0; i < hlit + hdist;) {
            int sym = Decode(cl);
            if (err || sym < 0) return false;
            if (sym < 16) { lengths[i++] = (uint8_t)sym; continue; }
            int rep = 0; uint8_t val = 0;
            if (sym == 16) { if (i == 0) return false; val = lengths[i - 1]; rep = 3 + (int)Bits(2); }
            else if (sym == 17) rep = 3 + (int)Bits(3);
            else rep = 11 + (int)Bits(7);
            if (i + rep > hlit + hdist) return false;
            while (rep--) lengths[i++] = val;
        }
        if (lengths[256] == 0) return false;
        Huff lit, dist;
        if (!Build(lit, lengths, hlit) || !Build(dist, lengths + hlit, hdist)) return false;
        return Codes(lit, dist);
    }
    bool Run() {
        int last;
        do {
            last = Bit();
            int type = (int)Bits(2);
            bool ok = type == 0 ? Stored() : type == 1 ? Fixed() : type == 2 ? Dynamic() : false;
            if (!ok || err) return false;
        } while (!last);
        return true;
    }
};

static uint16_t U16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t U32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

// Extract the first entry whose file name (ignoring any folders in the zip) is `base`,
// case-insensitive. Returns false if it's missing, damaged, or uses an unsupported method.
static bool ExtractByName(const std::string& zip, const char* base, std::vector<uint8_t>& out) {
    const uint8_t* z = (const uint8_t*)zip.data();
    const size_t n = zip.size();
    if (n < 22) return false;
    // End-of-central-directory record: within the last 64 KiB + 22 bytes (trailing comment).
    size_t eocd = std::string::npos;
    for (size_t i = n - 22 + 1; i-- > 0 && n - i <= 65557;)
        if (U32(z + i) == 0x06054b50) { eocd = i; break; }
    if (eocd == std::string::npos) return false;
    uint16_t entries = U16(z + eocd + 10);
    size_t cd = U32(z + eocd + 16);
    for (uint16_t e = 0; e < entries; ++e) {
        if (cd + 46 > n || U32(z + cd) != 0x02014b50) return false;
        uint16_t method = U16(z + cd + 10), flags = U16(z + cd + 8);
        uint32_t crc = U32(z + cd + 16), csize = U32(z + cd + 20), usize = U32(z + cd + 24);
        uint16_t nameLen = U16(z + cd + 28), extraLen = U16(z + cd + 30), commentLen = U16(z + cd + 32);
        size_t local = U32(z + cd + 42);
        if (cd + 46 + nameLen > n) return false;
        std::string name((const char*)z + cd + 46, nameLen);
        cd += 46 + nameLen + extraLen + commentLen;
        size_t slash = name.find_last_of("/\\");
        std::string b = slash == std::string::npos ? name : name.substr(slash + 1);
        if (_stricmp(b.c_str(), base) != 0) continue;

        if ((flags & 1) || local + 30 > n || U32(z + local) != 0x04034b50) return false;   // encrypted / bad header
        size_t data = local + 30 + U16(z + local + 26) + U16(z + local + 28);
        if (data + csize > n || usize > (uint32_t)256 * 1024 * 1024) return false;
        out.clear();
        out.reserve(usize);
        if (method == 0) out.assign(z + data, z + data + csize);
        else if (method == 8) { Inflater inf(z + data, csize, out); if (!inf.Run()) return false; }
        else return false;
        return out.size() == usize && Crc32(out.data(), out.size()) == crc;
    }
    return false;
}

// ---- whole-archive extraction from a zip file on disk (the mctde download, ~150 MB)
// The zip is memory-mapped one entry at a time instead of read whole: this is a 32-bit process and
// one entry of mctde alone is 127 MB unpacked.
struct FileView {
    void* base = nullptr;
    const uint8_t* p = nullptr;
    bool Open(HANDLE map, unsigned long long off, size_t len) {
        Close();
        SYSTEM_INFO si; GetSystemInfo(&si);
        const unsigned long long start = off - off % si.dwAllocationGranularity;
        base = MapViewOfFile(map, FILE_MAP_READ, (DWORD)(start >> 32), (DWORD)start, (size_t)(off - start) + len);
        if (!base) return false;
        p = (const uint8_t*)base + (size_t)(off - start);
        return true;
    }
    void Close() { if (base) UnmapViewOfFile(base); base = nullptr; p = nullptr; }
    ~FileView() { Close(); }
};

// An entry name as a safe relative path with '/' separators: no drive, no leading slash, no ".."
// or empty parts. false for anything that could land outside the destination folder.
static bool SafeRelPath(const std::string& name, std::string& rel) {
    rel = name;
    for (char& c : rel) if (c == '\\') c = '/';
    if (rel.empty() || rel[0] == '/' || rel.find(':') != std::string::npos) return false;
    size_t i = 0;
    while (i < rel.size()) {
        size_t j = rel.find('/', i);
        if (j == std::string::npos) j = rel.size();
        const std::string part = rel.substr(i, j - i);
        if (part == ".." || part == "." || (part.empty() && j != rel.size())) return false;
        i = j + 1;
    }
    return true;
}

static void MakeDirsFor(const std::wstring& file) {   // every folder on the way to `file`
    for (size_t i = 0; i < file.size(); ++i)
        if ((file[i] == L'\\' || file[i] == L'/') && i > 0 && file[i - 1] != L':')
            CreateDirectoryW(file.substr(0, i).c_str(), nullptr);
}

// Extract every file of the zip at `zipPath`. `target(rel)` gives the full path an entry is
// written to, or "" to leave that entry out. Each file is checked against its CRC-32 and size
// before it replaces what is on disk (written beside it, then moved over it), so a damaged
// download or an interrupted run never leaves a half-written file. Stops at the first failure
// with `err` saying what went wrong. `progress(done, total)` counts unpacked bytes.
static bool ExtractAll(const std::wstring& zipPath,
                       const std::function<std::wstring(const std::string&)>& target,
                       const std::function<void(unsigned long long, unsigned long long)>& progress,
                       std::wstring& err) {
    struct Handles {
        HANDLE f = INVALID_HANDLE_VALUE, map = nullptr;
        ~Handles() { if (map) CloseHandle(map); if (f != INVALID_HANDLE_VALUE) CloseHandle(f); }
    } h;
    const wchar_t* damaged = L"The download is damaged or incomplete.";
    h.f = CreateFileW(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                      FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER fsz; fsz.QuadPart = 0;
    if (h.f == INVALID_HANDLE_VALUE || !GetFileSizeEx(h.f, &fsz) || fsz.QuadPart < 22) { err = damaged; return false; }
    const unsigned long long n = (unsigned long long)fsz.QuadPart;
    h.map = CreateFileMappingW(h.f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!h.map) { err = damaged; return false; }

    // End-of-central-directory record, then the central directory itself (copied out).
    std::vector<uint8_t> cd;
    uint16_t entries = 0;
    {
        const size_t tailLen = (size_t)(n < 65557 ? n : 65557);
        FileView tail;
        if (!tail.Open(h.map, n - tailLen, tailLen)) { err = damaged; return false; }
        size_t eocd = std::string::npos;
        for (size_t i = tailLen - 22 + 1; i-- > 0;)
            if (U32(tail.p + i) == 0x06054b50) { eocd = i; break; }
        if (eocd == std::string::npos) { err = damaged; return false; }
        entries = U16(tail.p + eocd + 10);
        const unsigned long long cdSize = U32(tail.p + eocd + 12), cdOff = U32(tail.p + eocd + 16);
        if (entries == 0 || cdSize < 46 || cdOff + cdSize > n) { err = damaged; return false; }
        FileView v;
        if (!v.Open(h.map, cdOff, (size_t)cdSize)) { err = damaged; return false; }
        cd.assign(v.p, v.p + (size_t)cdSize);
    }

    struct Entry { std::string rel; uint16_t method, flags; uint32_t crc, csize, usize; unsigned long long local; };
    std::vector<Entry> list;
    unsigned long long total = 0, done = 0;
    for (size_t p = 0, e = 0; e < entries; ++e) {
        if (p + 46 > cd.size() || U32(&cd[p]) != 0x02014b50) { err = damaged; return false; }
        Entry en;
        en.flags = U16(&cd[p + 8]); en.method = U16(&cd[p + 10]);
        en.crc = U32(&cd[p + 16]); en.csize = U32(&cd[p + 20]); en.usize = U32(&cd[p + 24]);
        const uint16_t nameLen = U16(&cd[p + 28]), extraLen = U16(&cd[p + 30]), commentLen = U16(&cd[p + 32]);
        en.local = U32(&cd[p + 42]);
        if (p + 46 + nameLen > cd.size()) { err = damaged; return false; }
        const std::string name((const char*)&cd[p + 46], nameLen);
        p += 46 + (size_t)nameLen + extraLen + commentLen;
        if (name.empty() || name.back() == '/' || name.back() == '\\') continue;   // a folder
        if (!SafeRelPath(name, en.rel)) { err = L"The download holds an unsafe file path."; return false; }
        if ((en.flags & 1) || (en.method != 0 && en.method != 8) || en.usize > (uint32_t)256 * 1024 * 1024) {
            err = damaged; return false;
        }
        total += en.usize;
        list.push_back(en);
    }
    if (list.empty()) { err = damaged; return false; }

    std::vector<uint8_t> out;
    for (const Entry& en : list) {
        const std::wstring dest = target(en.rel);
        if (dest.empty()) { done += en.usize; if (progress) progress(done, total); continue; }
        const std::wstring shown = Utf8ToWide(en.rel);

        FileView lh;
        if (en.local + 30 > n || !lh.Open(h.map, en.local, 30) || U32(lh.p) != 0x04034b50) { err = damaged; return false; }
        const unsigned long long data = en.local + 30 + U16(lh.p + 26) + U16(lh.p + 28);
        lh.Close();
        if (data + en.csize > n) { err = damaged; return false; }

        out.clear();
        if (en.csize > 0) {
            FileView v;
            if (!v.Open(h.map, data, en.csize)) { err = L"Ran out of memory unpacking " + shown + L"."; return false; }
            try {
                out.reserve(en.usize);
                if (en.method == 0) out.assign(v.p, v.p + en.csize);
                else { Inflater inf(v.p, en.csize, out); if (!inf.Run()) { err = damaged; return false; } }
            } catch (const std::bad_alloc&) {
                err = L"Ran out of memory unpacking " + shown + L"."; return false;
            }
        }
        if (out.size() != en.usize || Crc32(out.data(), out.size()) != en.crc) { err = damaged; return false; }

        MakeDirsFor(dest);
        const std::wstring tmp = dest + L".mctde-new";
        bool wrote = false;
        HANDLE o = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (o != INVALID_HANDLE_VALUE) {
            wrote = true;
            for (size_t off = 0; wrote && off < out.size();) {
                const DWORD chunk = (DWORD)((out.size() - off) < (size_t)(4 * 1024 * 1024) ? (out.size() - off) : (size_t)(4 * 1024 * 1024));
                DWORD w = 0;
                if (!WriteFile(o, out.data() + off, chunk, &w, nullptr) || w != chunk) wrote = false;
                off += chunk;
            }
            CloseHandle(o);
        }
        if (!wrote) {
            DeleteFileW(tmp.c_str());
            err = L"Could not write " + shown + L". Is the disk full?";
            return false;
        }
        const DWORD attr = GetFileAttributesW(dest.c_str());   // a read-only original can't be replaced
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY))
            SetFileAttributesW(dest.c_str(), attr & ~FILE_ATTRIBUTE_READONLY);
        if (!MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str());
            err = L"Could not replace " + shown + L". Close Dark Souls (and anything else using the game's files), then try again.";
            return false;
        }
        done += en.usize;
        if (progress) progress(done, total);
    }
    return true;
}

} // namespace minizip

// Replace the installed d3d9.dll with the latest mctde-Link release build. Releases ship it inside
// mctde-Link.zip (the same asset mctde-Link's in-game updater uses; from 0.4.7 on there is no
// standalone d3d9.dll asset, so fetching releases/latest/download/d3d9.dll 404s). Only d3d9.dll is
// taken from the zip -- the player's mctde-link.ini is left alone. Safe because the game (which
// loads d3d9.dll) is not running while the launcher is up, so the file isn't locked.
static bool UpdateLink() {
    std::string zip;
    if (!HttpsGet(L"github.com", L"/McRoodyPoo/mctde-Link/releases/latest/download/mctde-Link.zip", zip))
        return false;
    std::vector<uint8_t> dll;
    if (!minizip::ExtractByName(zip, "d3d9.dll", dll)) return false;
    if (dll.size() < 1024 || dll[0] != 'M' || dll[1] != 'Z') return false;   // must be a PE
    std::wstring tmp = PathIn(L"d3d9.dll.new");
    {
        std::ofstream o(tmp.c_str(), std::ios::binary | std::ios::trunc);
        if (!o.is_open()) return false;
        o.write((const char*)dll.data(), (std::streamsize)dll.size());
        if (!o.good()) { o.close(); DeleteFileW(tmp.c_str()); return false; }
    }
    return MoveFileExW(tmp.c_str(), PathIn(L"d3d9.dll").c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// The new launcher exe, from mctde-launcher-windows.zip on the latest release (each release carries
// one zip per OS; this is the Windows build, so it takes the Windows zip). Falls back to the bare
// mctde_launcher.exe asset that releases before 0.6.0 carried.
static bool DownloadNewLauncher(const std::wstring& outFile) {
    std::string zip;
    std::vector<uint8_t> exe;
    if (HttpsGet(L"github.com", L"/McRoodyPoo/mctde-Launcher/releases/latest/download/mctde-launcher-windows.zip", zip) &&
        minizip::ExtractByName(zip, "mctde_launcher.exe", exe) &&   // CRC-checked
        exe.size() >= 1024 && exe[0] == 'M' && exe[1] == 'Z') {
        std::ofstream o(outFile.c_str(), std::ios::binary | std::ios::trunc);
        if (!o.is_open()) return false;
        o.write((const char*)exe.data(), (std::streamsize)exe.size());
        if (o.good()) return true;
        o.close();
        DeleteFileW(outFile.c_str());
        return false;
    }
    return DownloadToFile(L"github.com", L"/McRoodyPoo/mctde-Launcher/releases/latest/download/mctde_launcher.exe",
                          outFile, true);
}

// Self-update: download the new launcher, rename the running exe aside, move the new one into
// place, and relaunch. A rename failure rolls back (so a failed update never bricks the exe).
// Sets MCTDE_SKIP_UPDATE on the child so the relaunched instance can't loop.
static void UpdateLauncherAndRelaunch() {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring selfPath = self, newPath = selfPath + L".new", oldPath = selfPath + L".old";
    if (!DownloadNewLauncher(newPath))
        return;
    DeleteFileW(oldPath.c_str());
    if (!MoveFileExW(selfPath.c_str(), oldPath.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(newPath.c_str()); return; }
    if (!MoveFileExW(newPath.c_str(), selfPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileW(oldPath.c_str(), selfPath.c_str());   // rollback
        return;
    }
    SetEnvironmentVariableW(L"MCTDE_SKIP_UPDATE", L"1");
    STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi = {0};
    std::wstring cmd = L"\"" + selfPath + L"\"";
    std::vector<wchar_t> cb(cmd.begin(), cmd.end()); cb.push_back(0);
    if (CreateProcessW(selfPath.c_str(), cb.data(), nullptr, nullptr, FALSE, 0, nullptr, g_dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
    ExitProcess(0);
}

// Refresh the top-left date/time line from the system clock, using the user's locale formats.
static void SetClockLabel() {
    if (!g_lblClock) return;
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t date[80] = {0}, time[80] = {0};
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_LONGDATE, &st, nullptr, date, 80);
    GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &st, nullptr, time, 80);
    std::wstring s = std::wstring(date) + L"    " + time;
    SetWindowTextW(g_lblClock, s.c_str());
}

// ---- which mctde is installed: what mctde-version.txt says, or the last version from before
// that file existed.
// A first line that is a word instead of a version (say "dev") marks a copy that is being worked
// on: the launcher shows that word, never calls mctde out of date there, and so never offers to
// replace the mod's files with the released ones.
static std::string MctdeInstalledVersion(bool* own = nullptr) {
    if (own) *own = false;
    std::ifstream in(PathIn(MCTDE_VERSION_FILE).c_str());
    std::string v;
    if (in.is_open()) std::getline(in, v);
    while (!v.empty() && (v.back() == '\r' || v.back() == ' ' || v.back() == '\t')) v.pop_back();
    if (v.empty() || v.size() > 16) return MCTDE_UNMARKED_VERSION;
    if (isdigit((unsigned char)v[0]) && v.find_first_not_of("0123456789.") == std::string::npos) return v;
    for (char c : v) if (!isalnum((unsigned char)c) && c != '.' && c != '-' && c != '_') return MCTDE_UNMARKED_VERSION;
    if (own) *own = true;
    return v;
}

// ---- what is out of date, going by latest.txt (nothing is, until the update thread has read it)
struct UpdateNeeds {
    bool link, launcher, mctde;
    bool mctdeHere;   // ...and this launcher's download link holds a newer mctde than the installed one
};
static UpdateNeeds CurrentNeeds() {
    bool ownMctde = false;   // a copy being worked on: never out of date
    const std::string link = LinkInstalledVersion(), mctde = MctdeInstalledVersion(&ownMctde);
    UpdateNeeds n;
    n.link     = !g_latestLink.empty() && !link.empty() && CmpVer(g_latestLink, link) > 0;
    n.launcher = !g_latestLauncher.empty() && CmpVer(g_latestLauncher, LAUNCHER_VERSION) > 0;
    n.mctde    = !ownMctde && !g_latestMctde.empty() && CmpVer(g_latestMctde, mctde) > 0;
    // A launcher that is itself out of date may carry an old link: then the launcher is updated
    // first, and the new one fetches mctde.
    n.mctdeHere = n.mctde && CmpVer(MCTDE_VERSION, mctde) > 0;
    return n;
}

// ---- the version line: "Launcher 0.7.2   Link 0.4.15   mctde 0.88", under the date/time.
// An entry that is out of date gets an exclamation mark and turns into a link: to its source on
// GitHub, or for mctde to its NexusMods page. Painted by hand (each entry has its own colour and
// hit box) over the matching slice of the banner.
struct VerItem { std::wstring text; bool outdated; const wchar_t* url; RECT hit; };
static VerItem g_verItems[3];
static const int VER_ITEM_GAP = 14;

static void BuildVersionItems() {
    const UpdateNeeds n = CurrentNeeds();
    std::string link = LinkInstalledVersion(); if (link.empty()) link = "?";
    const std::string text[3] = { std::string("Launcher ") + LAUNCHER_VERSION, "Link " + link,
                                  "mctde " + MctdeInstalledVersion() };
    const bool outdated[3] = { n.launcher, n.link, n.mctde };
    const wchar_t* const url[3] = { LAUNCHER_SOURCE_URL, LINK_SOURCE_URL, MCTDE_NEXUS_URL };
    for (int i = 0; i < 3; ++i) {
        g_verItems[i].text.assign(text[i].begin(), text[i].end());
        g_verItems[i].outdated = outdated[i];
        g_verItems[i].url = url[i];
        SetRectEmpty(&g_verItems[i].hit);   // set when painted
    }
}

static void PaintVersionLine(HWND h, HDC dc) {
    RECT rc; GetClientRect(h, &rc);
    if (BgActive(g_hMain)) PaintBgSlice(h, dc, rc.right, rc.bottom);
    else { HBRUSH b = CreateSolidBrush(ThBg()); FillRect(dc, &rc, b); DeleteObject(b); }
    SetBkMode(dc, TRANSPARENT);
    const UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX;
    HFONT of = (HFONT)SelectObject(dc, g_uiFont);
    int x = 0;
    for (VerItem& it : g_verItems) {
        SelectObject(dc, it.outdated ? g_linkFont : g_uiFont);
        SetTextColor(dc, !it.outdated ? ThText() : g_dark ? RGB(90, 160, 250) : RGB(0, 90, 200));
        SIZE ts = {0, 0}; GetTextExtentPoint32W(dc, it.text.c_str(), (int)it.text.size(), &ts);
        RECT tr = { x, 0, x + ts.cx, rc.bottom };
        DrawTextW(dc, it.text.c_str(), (int)it.text.size(), &tr, fmt);
        int right = tr.right;
        if (it.outdated) {                       // the mark: bold, in a warning colour, not underlined
            SelectObject(dc, g_hdrFont);
            SetTextColor(dc, g_dark ? RGB(255, 170, 60) : RGB(196, 72, 0));
            SIZE es = {0, 0}; GetTextExtentPoint32W(dc, L"!", 1, &es);
            RECT er = { right + 3, 0, right + 3 + es.cx, rc.bottom };
            DrawTextW(dc, L"!", 1, &er, fmt);
            right = er.right;
            SetRect(&it.hit, x, 0, right, rc.bottom);
        } else {
            SetRectEmpty(&it.hit);               // an up-to-date entry is plain text
        }
        x = right + VER_ITEM_GAP;
    }
    SelectObject(dc, of);
}

// Index of the out-of-date entry under a client point, or -1.
static int VersionItemAt(POINT pt) {
    for (int i = 0; i < 3; ++i)
        if (g_verItems[i].outdated && PtInRect(&g_verItems[i].hit, pt)) return i;
    return -1;
}

static void CancelAutoPlay();   // defined with Auto-Play below
static LRESULT CALLBACK VersionLineProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {   // double-buffered, like the toggles
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ ob = SelectObject(mem, bmp);
        PaintVersionLine(h, mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, ob); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETCURSOR: {
        POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
        if (VersionItemAt(pt) >= 0) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    }
    case WM_LBUTTONDOWN:
        CancelAutoPlay();   // a click anywhere stops the auto-launch countdown
        return 0;
    case WM_LBUTTONUP: {
        POINT pt = { (short)LOWORD(l), (short)HIWORD(l) };
        int i = VersionItemAt(pt);
        if (i >= 0) ShellExecuteW(GetParent(h), L"open", g_verItems[i].url, nullptr, nullptr, SW_SHOWNORMAL);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}
static HWND CreateVersionLine(HWND parent, int x, int y, int w, int hgt) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc = {0};
        wc.lpfnWndProc = VersionLineProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = L"mctdeVersionLine";
        RegisterClassW(&wc);
        registered = true;
    }
    return CreateWindowW(L"mctdeVersionLine", L"", WS_CHILD | WS_VISIBLE, x, y, w, hgt,
                         parent, nullptr, g_inst, nullptr);
}

// ---- the Update button
// With Auto-Update off nothing updates by itself, so when something is out of date the Auto-Update
// toggle gives its place to a button: "Update Link" / "Update Launcher" / "Update mctde", or
// "Update All" for more than one. The toggle comes back once nothing is left to update. mctde is
// downloaded from the project's R2 bucket (MCTDE_MOD_HOST/PATH). Should this launcher's link not
// hold the newest mctde and the launcher itself be current (a release out of step), the button
// opens mctde's NexusMods page instead; after that mctde stops counting for this run, so the
// toggle stays reachable, and only its link in the version line remains.
static void RefreshUpdateButton() {
    if (!g_btnUpdate || !g_chkAutoUpdate) return;
    const UpdateNeeds n = CurrentNeeds();
    const bool mctde = n.mctde && (n.mctdeHere || n.launcher || !g_mctdeVisited);
    const int count = (n.link ? 1 : 0) + (n.launcher ? 1 : 0) + (mctde ? 1 : 0);
    const bool show = g_updateBusy || (!AutoUpdateEnabled() && count > 0);
    wchar_t busy[32];
    const LONG pct = g_updatePct;
    if (pct >= 0) wsprintfW(busy, L"Updating %d%%", (int)pct); else lstrcpyW(busy, L"Updating...");
    const wchar_t* label = g_updateBusy ? busy : count > 1 ? L"Update All"
                         : n.link ? L"Update Link" : n.launcher ? L"Update Launcher" : L"Update mctde";
    // WS_VISIBLE, not IsWindowVisible: that is false for every child until the main window shows.
    const bool shown = (GetWindowLongW(g_btnUpdate, GWL_STYLE) & WS_VISIBLE) != 0;
    wchar_t cur[32] = {0}; GetWindowTextW(g_btnUpdate, cur, 32);
    if (show == shown && (!show || wcscmp(cur, label) == 0)) return;
    if (show) SetWindowTextW(g_btnUpdate, label);
    if (show == shown) { InvalidateRect(g_btnUpdate, nullptr, FALSE); return; }   // new label only
    if (show != shown) {
        HWND from = show ? g_chkAutoUpdate : g_btnUpdate, to = show ? g_btnUpdate : g_chkAutoUpdate;
        const bool hadFocus = (GetFocus() == from);
        ShowWindow(from, SW_HIDE);
        ShowWindow(to, SW_SHOW);
        if (hadFocus) SetFocus(to);
        RepaintOverBg(from);   // the two don't cover the same pixels: clear what the old one leaves
    }
    RepaintOverBg(g_btnUpdate);
    InvalidateRect(show ? g_btnUpdate : g_chkAutoUpdate, nullptr, TRUE);
}

static void SetVersionLabel(HWND hWnd) {
    BuildVersionItems();
    if (g_lblVersion) InvalidateRect(g_lblVersion, nullptr, FALSE);
    RefreshUpdateButton();
}

// latest.txt on mctde-Link's main branch: the newest version of every component.
static bool FetchLatestManifest(std::string& manifest) {
#ifdef MCTDE_TEST_MANIFEST   // test builds only: MCTDE_TEST_MANIFEST=<file> stands in for latest.txt
    wchar_t path[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"MCTDE_TEST_MANIFEST", path, MAX_PATH) > 0) {
        std::ifstream in(path, std::ios::binary);
        if (!in.is_open()) return false;
        manifest.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        return !manifest.empty();
    }
#endif
    return HttpsGet(L"raw.githubusercontent.com", L"/McRoodyPoo/mctde-Link/main/latest.txt", manifest);
}
// Background: read latest.txt, refresh the version label, and (if Auto-Update is on) update
// mctde-Link and/or the launcher when out of date.
static void UpdateThreadBody(HWND main) {
#ifdef MCTDE_TEST_MANIFEST   // test builds only: MCTDE_TEST_SLOW_UPDATE=<ms> stretches the check so it can be observed
    wchar_t slow[16] = {0};
    if (GetEnvironmentVariableW(L"MCTDE_TEST_SLOW_UPDATE", slow, 16) > 0) Sleep((DWORD)_wtoi(slow));
#endif

    // Self-heal: if mctde-Link's d3d9.dll is missing entirely (deleted, or never installed),
    // pull the latest release so the mod can load. Done first, before anything else: it's
    // unconditional (a missing core dll breaks the overlay/phantom features completely, so this
    // ignores the Auto-Update toggle) and independent of latest.txt (it hits releases/latest).
    if (!FileExists(PathIn(L"d3d9.dll")) && UpdateLink() && IsWindow(main))
        PostMessageW(main, WM_VERSIONS_READY, 0, 0);

    std::string manifest;
    if (!FetchLatestManifest(manifest))
        return;
    g_latestLink = ParseKv(manifest, "mctde-link");
    g_latestLauncher = ParseKv(manifest, "mctde-launcher");
    g_latestMctde = ParseKv(manifest, "mctde");
    if (IsWindow(main)) PostMessageW(main, WM_VERSIONS_READY, 0, 0);

    wchar_t skip[8] = {0};
    bool justRelaunched = GetEnvironmentVariableW(L"MCTDE_SKIP_UPDATE", skip, 8) > 0;
    if (!AutoUpdateEnabled() || justRelaunched) return;

    std::string instLink = LinkInstalledVersion();
    bool linkOut = !g_latestLink.empty() && !instLink.empty() && CmpVer(g_latestLink, instLink) > 0;
    bool launcherOut = !g_latestLauncher.empty() && CmpVer(g_latestLauncher, LAUNCHER_VERSION) > 0;

    if (linkOut && UpdateLink() && IsWindow(main)) PostMessageW(main, WM_VERSIONS_READY, 0, 0);
    if (launcherOut) UpdateLauncherAndRelaunch();   // may relaunch + exit
}
// Whatever way it ends (up to date, updated, offline, failed), the window is told, so PLAY, held
// back while Auto-Update works, is released.
static DWORD WINAPI UpdateThread(LPVOID param) {
    HWND main = (HWND)param;
    UpdateThreadBody(main);
    if (IsWindow(main)) PostMessageW(main, WM_AUTOUPDATE_DONE, 0, 0);
    return 0;
}

// Update mctde-Link to its latest release in the background, used when the Auto-Update box is
// ticked at runtime (so checking the box updates Link right away, like the Auto-Launch DSCM box
// acts on tick). Fetches latest.txt if the startup check hasn't populated it yet, then swaps
// d3d9.dll only when the installed Link is actually older. The launcher's own self-update stays
// on the startup path -- replacing the running exe mid-session would force an immediate relaunch.
static DWORD WINAPI LinkUpdateThread(LPVOID param) {
    HWND main = (HWND)param;
    if (g_latestLink.empty()) {
        std::string manifest;
        if (FetchLatestManifest(manifest)) {
            g_latestLink = ParseKv(manifest, "mctde-link");
            g_latestLauncher = ParseKv(manifest, "mctde-launcher");
            g_latestMctde = ParseKv(manifest, "mctde");
        }
    }
    std::string instLink = LinkInstalledVersion();
    bool linkOut = !g_latestLink.empty() && !instLink.empty() && CmpVer(g_latestLink, instLink) > 0;
    if (linkOut && UpdateLink() && IsWindow(main)) PostMessageW(main, WM_VERSIONS_READY, 0, 0);
    if (IsWindow(main)) PostMessageW(main, WM_AUTOUPDATE_DONE, 0, 0);
    return 0;
}

// ---- mctde update: download the mod zip from the R2 bucket and unpack it over the game folder,
// the way mctde-Installer installs it (the zip is laid out relative to the game exe).
// Left alone when already there, because they are the player's own:
//   DSfix.ini, DSfixKeys.ini  their DSFix settings and key bindings (the installer keeps DSfix.ini too)
//   DSCM.exe                  it updates itself in place; the zip's copy would be a step back
// DSFix switched off with the launcher's toggle stays off: its DINPUT8.dll is parked as
// dinput8.dll.off, and the new one goes to that name.
static std::wstring MctdeTarget(const std::string& rel) {
    std::string low = rel;
    for (char& c : low) c = (char)tolower((unsigned char)c);
    std::wstring w = Utf8ToWide(rel);
    for (wchar_t& c : w) if (c == L'/') c = L'\\';
    const std::wstring dest = PathIn(w.c_str());
    if ((low == "dsfix.ini" || low == "dsfixkeys.ini" || low == "dscm.exe") && FileExists(dest))
        return L"";
    if (low == "dinput8.dll" && !FileExists(dest) && FileExists(PathIn(L"dinput8.dll.off")))
        return PathIn(L"dinput8.dll.off");
    return dest;
}

struct MctdeProgress { HWND main; int from, to; LONG last; };
static void MctdeReport(MctdeProgress& p, unsigned long long done, unsigned long long total) {
    if (!total) return;
    const LONG pct = p.from + (LONG)((p.to - p.from) * (done > total ? total : done) / total);
    if (pct == p.last) return;
    p.last = pct;
    g_updatePct = pct;
    if (IsWindow(p.main)) PostMessageW(p.main, WM_UPDATE_PROGRESS, 0, 0);
}
static void MctdeDownloadProgress(unsigned long long got, unsigned long long total, void* ctx) {
    MctdeReport(*(MctdeProgress*)ctx, got, total);
}

static bool GameRunning();   // defined with the DSCM helpers below
static bool UpdateMctde(HWND main, std::wstring& err) {
    const wchar_t* path = MCTDE_MOD_PATH;
#ifdef MCTDE_TEST_MANIFEST   // test builds only: MCTDE_TEST_MOD_PATH=<path on the bucket> to rehearse a failed download
    wchar_t testPath[260] = {0};
    if (GetEnvironmentVariableW(L"MCTDE_TEST_MOD_PATH", testPath, 260) > 0) path = testPath;
    wchar_t ignoreGame[4] = {0};   // ...and MCTDE_TEST_IGNORE_GAME=1 to test in a scratch folder while the game is open elsewhere
    const bool checkGame = GetEnvironmentVariableW(L"MCTDE_TEST_IGNORE_GAME", ignoreGame, 4) == 0;
#else
    const bool checkGame = true;
#endif
    if (checkGame && GameRunning()) {
        err = L"Dark Souls is running. Close it, then update mctde.";
        return false;
    }
    const std::wstring zip = PathIn(L"_mctde_mod.zip");   // mctde-Installer's name for the same download
    MctdeProgress dl = { main, 0, 60, -1 };
    bool got = false;
#ifdef MCTDE_TEST_MANIFEST   // ...and MCTDE_TEST_LOCAL_ZIP=<file> to unpack a prepared (say, damaged) zip instead of downloading
    wchar_t localZip[MAX_PATH] = {0};
    if (GetEnvironmentVariableW(L"MCTDE_TEST_LOCAL_ZIP", localZip, MAX_PATH) > 0)
        got = CopyFileW(localZip, zip.c_str(), FALSE) != 0;
#endif
    for (int attempt = 0; attempt < 3 && !got; ++attempt) {
        if (attempt) Sleep(2000 * attempt);
        got = HttpsGetToFile(MCTDE_MOD_HOST, path, zip, MctdeDownloadProgress, &dl);
    }
    if (!got) {
        err = L"mctde could not be downloaded. Check your connection and that there is about 400 MB "
              L"of free space, then try again.";
        return false;
    }
    MctdeProgress ex = { main, 60, 100, -1 };
    const bool ok = minizip::ExtractAll(zip, MctdeTarget,
        [&](unsigned long long done, unsigned long long total) { MctdeReport(ex, done, total); }, err);
    DeleteFileW(zip.c_str());
    if (!ok) {
        err = L"mctde could not be fully updated.\n\n" + err + L"\n\nPress Update again to finish it.";
        return false;
    }
    std::ofstream v(PathIn(MCTDE_VERSION_FILE).c_str(), std::ios::trunc);
    v << MCTDE_VERSION << "\n";
    v.close();
    if (!v.good()) {
        err = L"mctde was updated, but " MCTDE_VERSION_FILE L" could not be written, so it will still show as out of date.";
        return false;
    }
    return true;
}

// The Update button's work, off the UI thread: mctde-Link first, then mctde, then the launcher
// itself (which relaunches and never returns when it works). Reports back with WM_UPDATE_DONE;
// wParam 1 = all of it went through. g_updateError says more when there is more to say.
static bool g_updateMctdeToo = false;   // the player agreed to have mctde's files replaced
static DWORD WINAPI ManualUpdateThread(LPVOID param) {
    HWND main = (HWND)param;
    const UpdateNeeds n = CurrentNeeds();
    bool ok = true;
    if (n.link && !UpdateLink()) ok = false;
    if (n.mctdeHere && g_updateMctdeToo && !UpdateMctde(main, g_updateError)) ok = false;
    g_updatePct = -1;
    if (n.launcher) { UpdateLauncherAndRelaunch(); ok = false; }   // back here = it failed
    if (IsWindow(main)) PostMessageW(main, WM_UPDATE_DONE, ok ? 1 : 0, 0);
    return 0;
}

// ---- Changelog after an update
// The first time the launcher opens after it or mctde-Link moved to a newer version, open the
// Changelog on that component's tab. Whether Auto-Update or the Update button did it makes no
// difference: [Launcher] LastSeenLauncher / LastSeenLink remember what was installed last time.
// A launcher from before this existed left no LastSeenLauncher, which also counts as "updated";
// a first run on a freshly written ini doesn't.
static void ShowChangelogIfUpdated(HWND hWnd) {
    const std::wstring ini = PathIn(L"mctde-link.ini");
    auto seen = [&](const wchar_t* key) {
        wchar_t b[32] = {0};
        GetPrivateProfileStringW(L"Launcher", key, L"", b, 32, ini.c_str());
        std::wstring w(b);
        return std::string(w.begin(), w.end());
    };
    auto remember = [&](const wchar_t* key, const std::string& v) {
        WritePrivateProfileStringW(L"Launcher", key, std::wstring(v.begin(), v.end()).c_str(), ini.c_str());
    };
    const std::string link = LinkInstalledVersion();
    const std::string seenLauncher = seen(L"LastSeenLauncher"), seenLink = seen(L"LastSeenLink");
    const bool launcherUp = seenLauncher.empty() ? !g_iniFreshSeed : CmpVer(LAUNCHER_VERSION, seenLauncher) > 0;
    const bool linkUp = !seenLink.empty() && !link.empty() && CmpVer(link, seenLink) > 0;
    if (seenLauncher != LAUNCHER_VERSION) remember(L"LastSeenLauncher", LAUNCHER_VERSION);
    if (!link.empty() && seenLink != link) remember(L"LastSeenLink", link);
    if (launcherUp || linkUp) OpenChangelog(hWnd, launcherUp ? 0 : 1);   // tab 0 Launcher, 1 Link
}

// ------------------------------------------------------------ DSCM (Dark Souls Connectivity Mod / DaS-PC-MPChan)
// DSCM.exe is the connectivity mod's launcher, and it self-updates in place. So we never copy
// it into the DATA folder (a stale copy would just run the un-updated base build); instead we
// launch it WHERE IT LIVES, with its own folder as the working directory, so its updater keeps
// working. We learn that path from a running instance the first time DSCM is up, remember it in
// mctde-link.ini, and reuse it on later starts. Until a path is known the row stays greyed as
// "Searching for DSCM..." and a timer keeps re-scanning so starting DSCM by hand lights it up.
static const wchar_t* DSCM_EXE = L"DSCM.exe";

static bool AutoLaunchDscmEnabled() {
    return GetPrivateProfileIntW(L"Launcher", L"AutoLaunchDSCM", 0, PathIn(L"mctde-link.ini").c_str()) != 0;
}
static void SetAutoLaunchDscm(bool on) {
    WritePrivateProfileStringW(L"Launcher", L"AutoLaunchDSCM", on ? L"1" : L"0", PathIn(L"mctde-link.ini").c_str());
}
// Remembered full path to the user's real DSCM.exe (where it self-updates).
static std::wstring DscmSavedPath() {
    wchar_t buf[MAX_PATH] = {0};
    GetPrivateProfileStringW(L"Launcher", L"DscmPath", L"", buf, MAX_PATH, PathIn(L"mctde-link.ini").c_str());
    return buf;
}
static void SetDscmSavedPath(const std::wstring& p) {
    WritePrivateProfileStringW(L"Launcher", L"DscmPath", p.c_str(), PathIn(L"mctde-link.ini").c_str());
}

// Find a running DSCM.exe and return its full image path. false if none is running.
static bool FindDscmProcess(std::wstring& outPath) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = { sizeof(pe) };
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, DSCM_EXE) != 0) continue;
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!h) continue;
            wchar_t buf[MAX_PATH] = {0}; DWORD n = MAX_PATH;
            if (QueryFullProcessImageNameW(h, 0, buf, &n)) { outPath = buf; found = true; }
            CloseHandle(h);
            if (found) break;
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}
static bool DscmRunning() { std::wstring p; return FindDscmProcess(p); }

// True if a process with this exe name is running.
static bool ProcessRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe = { sizeof(pe) };
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do { if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; } }
        while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}
static bool GameRunning() { return ProcessRunning(L"DARKSOULS.exe") || ProcessRunning(L"DATA.exe"); }

// The path we'd launch DSCM from, in priority order:
//   1. a running instance (also captured as the saved path),
//   2. the remembered path if it still exists,
//   3. a DSCM.exe sitting in the DATA folder next to the launcher.
// Empty if we still don't know where DSCM is. We never copy/move DSCM into the
// DATA folder (it self-updates in place), but if the user keeps it there we can
// still find and launch it from there when nothing is running.
static std::wstring DscmLaunchPath() {
    std::wstring running;
    if (FindDscmProcess(running) && !running.empty()) {
        if (_wcsicmp(running.c_str(), DscmSavedPath().c_str()) != 0) SetDscmSavedPath(running);
        return running;
    }
    std::wstring saved = DscmSavedPath();
    if (!saved.empty() && FileExists(saved)) return saved;
    std::wstring inData = PathIn(DSCM_EXE);
    if (FileExists(inData)) return inData;
    return L"";
}

// Place a launched DSCM's top-level window directly behind the launcher in z-order.
static BOOL CALLBACK SinkDscmBehindProc(HWND hwnd, LPARAM) {
    DWORD pid = 0; GetWindowThreadProcessId(hwnd, &pid);
    if (pid == g_dscmPid && GetWindow(hwnd, GW_OWNER) == nullptr && IsWindowVisible(hwnd))
        SetWindowPos(hwnd, g_hMain, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return TRUE;
}

// Launch DSCM from its own folder, at normal size but WITHOUT activating it (DSCM mis-renders if
// created minimized, so it must come up normal). Its window appears a beat later and lands on
// top, so the caller starts IDT_DSCM_FRONT to sink it behind the launcher for a few seconds.
static void LaunchDscmInPlace(const std::wstring& exe) {
    g_dscmPid = 0;
    if (exe.empty() || !FileExists(exe)) return;
    std::wstring dir = exe.substr(0, exe.find_last_of(L"\\/") + 1);
    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE;          // normal size + layout; don't steal focus
    PROCESS_INFORMATION pi = {0};
    std::wstring cmd = L"\"" + exe + L"\"";
    std::vector<wchar_t> cb(cmd.begin(), cmd.end()); cb.push_back(0);
    if (CreateProcessW(exe.c_str(), cb.data(), nullptr, nullptr, FALSE, 0, nullptr,
                       dir.empty() ? nullptr : dir.c_str(), &si, &pi)) {
        g_dscmPid = pi.dwProcessId;
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    }
}

// Refresh the row's enabled state + label from the current detection result.
static void RefreshDscmRow(HWND hWnd) {
    bool was = g_dscmReady;
    g_dscmReady = !DscmLaunchPath().empty();
    EnableWindow(g_chkDscm, g_dscmReady ? TRUE : FALSE);
    SetWindowTextW(g_chkDscm, g_dscmReady ? L"Auto-Launch DSCM" : L"Searching for DSCM...");
    SendMessageW(g_chkDscm, BM_SETCHECK,
        (g_dscmReady && AutoLaunchDscmEnabled()) ? BST_CHECKED : BST_UNCHECKED, 0);
    if (g_dscmReady != was) RepaintOverBg(g_chkDscm);
}

// Closing while the Update button's download is still being installed stops it partway (each file
// is replaced whole, and Update finishes the job next time): ask first.
static bool OkToLeaveUpdate(HWND hWnd) {
    if (!g_updateBusy) return true;
    return MessageBoxW(hWnd, L"An update is still being installed.\n\nExit anyway? You can finish it "
                             L"later with the Update button.",
                       L"Update", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

static void ApplyAnd(HWND hWnd, bool launch) {
    SetPhantom(SendMessageW(g_chkPhantom, BM_GETCHECK, 0, 0) == BST_CHECKED);
    SetAutoUpdate(SendMessageW(g_chkAutoUpdate, BM_GETCHECK, 0, 0) == BST_CHECKED);
    SetDarkMode(g_dark);
    if (IsWindowEnabled(g_chkDsfix))
        ApplyDsfix(SendMessageW(g_chkDsfix, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (IsWindowEnabled(g_chkPractice))
        ApplyPractice(SendMessageW(g_chkPractice, BM_GETCHECK, 0, 0) == BST_CHECKED);
    // Only persist DSCM when detected -- don't clobber a saved "on" while it's undetected.
    if (IsWindowEnabled(g_chkDscm))
        SetAutoLaunchDscm(SendMessageW(g_chkDscm, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (launch) {
        if (LaunchGame()) DestroyWindow(hWnd);
    } else {
        DestroyWindow(hWnd);
    }
}

// ---- Auto-Play: when enabled, count down from 5 on launch, then start the game automatically.
// While counting down the PLAY button reads "STOP (5)" ... -- pressing it (or any key / click /
// controller input) stops the countdown, and the button goes back to "PLAY" with no countdown
// until the next relaunch.
//
// Loop safety: the launcher guard ([Launcher] RequireLauncher) bounces a direct DARKSOULS.exe start
// back to the launcher, but LaunchGame marks its child with MCTDE_VIA_LAUNCHER so a launcher-started
// game is let through and never bounces -- that handshake is what stops Auto-Play ping-ponging with
// the guard. On top of that we skip Auto-Play entirely when the game is already running, so it can
// never stack a second instance.
static void CancelAutoPlay() {
    g_autoPlayPending = false;
    if (!g_autoActive) return;
    g_autoActive = false;
    KillTimer(g_hMain, IDT_AUTOPLAY);
    if (g_btnPlay) { SetWindowTextW(g_btnPlay, L"PLAY"); InvalidateRect(g_btnPlay, nullptr, TRUE); }
}
static void AutoPlayTick(HWND hWnd) {
    if (!g_autoActive) return;
    if (--g_autoCount <= 0) {
        g_autoActive = false;
        KillTimer(hWnd, IDT_AUTOPLAY);
        if (g_btnPlay) SetWindowTextW(g_btnPlay, L"PLAY");
        ApplyAnd(hWnd, true);                 // apply saved toggles + launch
        return;
    }
    wchar_t t[16]; wsprintfW(t, L"STOP (%d)", g_autoCount);
    if (g_btnPlay) { SetWindowTextW(g_btnPlay, t); InvalidateRect(g_btnPlay, nullptr, TRUE); }
}
// PLAY is unavailable while files are being replaced: by the Update button, or by Auto-Update's own
// check and update (only when Auto-Update is on; with it off nothing is replaced behind your back).
static void RefreshPlayHold() {
    if (!g_btnPlay) return;
    const bool hold = g_updateBusy || g_autoUpdating;
    if ((IsWindowEnabled(g_btnPlay) != 0) == !hold) return;
    EnableWindow(g_btnPlay, !hold);
    if (!hold && !g_autoActive) SetWindowTextW(g_btnPlay, L"PLAY");
    InvalidateRect(g_btnPlay, nullptr, TRUE);
}
// Auto-Update is on and about to check/update in the background: hold PLAY until WM_AUTOUPDATE_DONE.
static void BeginAutoUpdateHold() {
    g_autoUpdating = true;
    RefreshPlayHold();
}

static void StartAutoPlay(HWND hWnd) {
    if (!AutoPlayEnabled()) return;
    if (g_autoUpdating) { g_autoPlayPending = true; return; }   // the countdown starts when the update is done
    if (GameRunning()) return;                // the game's already up -- don't launch a second copy
    g_autoActive = true; g_autoCount = 5;
    wchar_t t[16]; wsprintfW(t, L"STOP (%d)", g_autoCount);
    if (g_btnPlay) { SetWindowTextW(g_btnPlay, t); InvalidateRect(g_btnPlay, nullptr, TRUE); }
    SetTimer(hWnd, IDT_AUTOPLAY, 1000, nullptr);
}

// ------------------------------------------------------------ gamepad (XInput) UI navigation
// Lets a controller drive the launcher without a mouse. XInput is loaded dynamically (so a
// missing DLL never breaks launch, and it works under Proton/Wine where XInput bridges to the
// pad). The stick/d-pad and face buttons are translated into the same keystrokes the dialog
// manager already handles (every window loop runs IsDialogMessageW), so the whole existing UI
// becomes controller-navigable with no rewrite. Synthesised input only goes out while one of our
// own windows is foreground, so holding the stick never leaks keys into the game or other apps.
typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger;
                 SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XiGamepad;
typedef struct { DWORD dwPacketNumber; XiGamepad Gamepad; } XiState;
typedef DWORD (WINAPI *XiGetState_t)(DWORD, XiState*);
enum { XIB_UP=0x0001, XIB_DOWN=0x0002, XIB_LEFT=0x0004, XIB_RIGHT=0x0008,
       XIB_START=0x0010, XIB_BACK=0x0020, XIB_LB=0x0100, XIB_RB=0x0200,
       XIB_A=0x1000, XIB_B=0x2000, XIB_X=0x4000, XIB_Y=0x8000 };

static XiGetState_t g_xiGetState = nullptr;
static WORD  g_xiPrevBtn = 0;
static int   g_navDir = 0;        // latched nav direction (0 none, 1 up, 2 down, 3 left, 4 right)
static DWORD g_navRepeatAt = 0;   // next auto-repeat tick for the latched direction
static HWND  g_comboOpen = nullptr;   // a dropdown the controller opened (Up/Down pick, A commits)
static int   g_comboOrigSel = 0;      // selection before opening, for B (cancel) to restore

static void XInputInit() {
    const wchar_t* dlls[] = { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" };
    for (const wchar_t* d : dlls) {
        HMODULE m = LoadLibraryW(d);
        if (m) { g_xiGetState = (XiGetState_t)GetProcAddress(m, "XInputGetState");
                 if (g_xiGetState) return; }
    }
}

static bool XiOurForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0; GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// The top-level window of ours that currently has activation (the main window, or the Settings
// host while it is modal). Focus stepping and the default-action button resolve against it.
static HWND XiActiveTop() {
    HWND a = GetActiveWindow();   // active window on our (foreground) thread
    return a ? a : g_hMain;
}
// TEMP controller debug -> mctde_xinput.log next to the exe. Stripped before release.
static void XiLog(const std::string& s) {
    HANDLE h = CreateFileW(PathIn(L"mctde_xinput.log").c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    std::string line = s + "\r\n"; DWORD wr;
    WriteFile(h, line.data(), (DWORD)line.size(), &wr, nullptr); CloseHandle(h);
}
static std::string XiFocusDesc() {
    HWND f = GetFocus();
    if (!f) return "<none>";
    wchar_t cls[32] = {0}; GetClassNameW(f, cls, 32);
    wchar_t txt[48] = {0}; GetWindowTextW(f, txt, 48);
    char buf[128]; wsprintfA(buf, "id=%d cls=%S '%S'", GetDlgCtrlID(f),
                             cls, (txt[0] ? txt : L""));
    return buf;
}

// Collect the focusable controls under a window (any depth). We do our own walk + SetFocus rather
// than GetNextDlgTabItem / synthesised Tab, because the launcher's controls are created WITHOUT
// WS_TABSTOP, so the dialog manager's tab traversal finds nothing. SetFocus works regardless.
static BOOL CALLBACK XiCollectProc(HWND h, LPARAM lp) {
    if (!IsWindowVisible(h) || !IsWindowEnabled(h)) return TRUE;
    wchar_t cls[32] = {0}; GetClassNameW(h, cls, 32);
    if (_wcsicmp(cls, L"Button") == 0 || _wcsicmp(cls, L"ComboBox") == 0 ||
        _wcsicmp(cls, L"Edit")   == 0 || _wcsicmp(cls, L"msctls_trackbar32") == 0 ||
        _wcsicmp(cls, L"ListBox") == 0)
        ((std::vector<HWND>*)lp)->push_back(h);
    return TRUE;
}
// Spatial (TV/console-style) 4-direction navigation for the Settings window (and any window without
// a hand-authored map): move focus to the nearest focusable control in the pressed direction, so
// Up/Down/Left/Right all follow the visual layout without a per-control map.
// Scroll the Settings panel (if the control lives in one) so a newly-focused control is on-screen.
static void XiEnsureVisible(HWND ctl) {
    if (!ctl) return;
    HWND panel = GetParent(ctl);
    bool isDs = (panel == g_setDsPanel), isMc = (M.view && panel == M.view);
    if (!isDs && !isMc) return;                      // tabs / Save / Cancel don't scroll
    RECT cr, pr; GetWindowRect(ctl, &cr); GetWindowRect(panel, &pr);
    int relTop = cr.top - pr.top, relBot = cr.bottom - pr.top, viewH = pr.bottom - pr.top;
    const int MARGIN = 14;
    int pos = isDs ? g_dsScroll : g_mcScroll;
    if (relTop < MARGIN)              pos += relTop - MARGIN;
    else if (relBot > viewH - MARGIN) pos += relBot - (viewH - MARGIN);
    else return;                                     // already fully visible
    if (pos < 0) pos = 0;
    if (isDs) DsfixScrollTo(panel, pos); else McScrollTo(pos);
}
// Put focus on the top-left-most focusable control inside a panel (used when a Settings tab opens,
// so navigation starts on the first field rather than the tab strip or an unfocusable panel window).
static void XiFocusFirstIn(HWND panel) {
    if (!panel) return;
    std::vector<HWND> v;
    EnumChildWindows(panel, XiCollectProc, (LPARAM)&v);
    if (v.empty()) { SetFocus(panel); return; }
    HWND best = v[0]; RECT br; GetWindowRect(best, &br);
    for (HWND h : v) { RECT r; GetWindowRect(h, &r);
        if (r.top < br.top - 8 || (r.top <= br.top + 8 && r.left < br.left)) { best = h; br = r; } }
    SetFocus(best); XiEnsureVisible(best);
}
// Reading-order grid navigation for the Settings window (and any window without a hand-authored
// map). Controls are grouped into rows by their vertical centre (ROWTOL tolerance) and ordered
// left-to-right within a row. Up/Down step to the nearest control in the adjacent row (matched by
// horizontal centre); Left/Right step to the next control in the SAME row. This moves the way the
// eye reads the form -- top to bottom, left to right -- instead of jumping to whatever centroid
// happened to score nearest, which is what made the old spatial nav skip rows unpredictably.
static void XiSpatialNav(int dir) {   // 0 up, 1 down, 2 left, 3 right
    HWND top = XiActiveTop();
    std::vector<HWND> v;
    EnumChildWindows(top, XiCollectProc, (LPARAM)&v);
    if (v.empty()) return;
    struct Item { HWND h; int cx, cy; };
    std::vector<Item> it; it.reserve(v.size());
    for (HWND h : v) { RECT r; GetWindowRect(h, &r);
        it.push_back({ h, (int)(r.left + r.right) / 2, (int)(r.top + r.bottom) / 2 }); }
    auto iabs = [](int x) { return x < 0 ? -x : x; };

    HWND cur = GetFocus(); int me = -1;
    for (int i = 0; i < (int)it.size(); ++i) if (it[i].h == cur) { me = i; break; }
    if (me < 0) {   // nothing focused yet -> land on the top-left-most control
        int b = 0;
        for (int i = 1; i < (int)it.size(); ++i)
            if (it[i].cy < it[b].cy - 8 || (iabs(it[i].cy - it[b].cy) <= 8 && it[i].cx < it[b].cx)) b = i;
        SetFocus(it[b].h); XiEnsureVisible(it[b].h); return;
    }
    const int ROWTOL = 14;
    int mcx = it[me].cx, mcy = it[me].cy, best = -1;
    if (dir == 2 || dir == 3) {                          // nearest control in the same row, that side
        for (int i = 0; i < (int)it.size(); ++i) {
            if (i == me || iabs(it[i].cy - mcy) > ROWTOL) continue;
            bool side = (dir == 3) ? it[i].cx > mcx : it[i].cx < mcx;
            if (side && (best < 0 || iabs(it[i].cx - mcx) < iabs(it[best].cx - mcx))) best = i;
        }
    } else {                                             // closest adjacent row, nearest by x
        int tcy = 0; bool found = false;
        for (auto& x : it) {
            if (dir == 1 && x.cy > mcy + ROWTOL) { if (!found || x.cy < tcy) { tcy = x.cy; found = true; } }
            if (dir == 0 && x.cy < mcy - ROWTOL) { if (!found || x.cy > tcy) { tcy = x.cy; found = true; } }
        }
        if (found)
            for (int i = 0; i < (int)it.size(); ++i)
                if (iabs(it[i].cy - tcy) <= ROWTOL &&
                    (best < 0 || iabs(it[i].cx - mcx) < iabs(it[best].cx - mcx))) best = i;
    }
    if (best >= 0) { SetFocus(it[best].h); XiEnsureVisible(it[best].h); }
}

// Explicit D-pad navigation map for the main window: one step per press between named controls,
// fully reversible (every edge's opposite direction walks back). Laid out as specified: the left
// column of toggles, into the Changelog -> Settings -> Exit row, then the Auto-Play / Auto-Update /
// Play / Exit cluster (a little clockwise loop). 0 = no neighbour in that direction.
struct NavNode { int id, up, down, left, right; };
static const NavNode kMainNav[] = {
  //  id,                 up,                 down,               left,               right
    { IDC_CHK_PHANTOM,     0,                  IDC_CHK_PRACTICE,   0,                  0 },
    { IDC_CHK_PRACTICE,    IDC_CHK_PHANTOM,    IDC_CHK_DSFIX,      0,                  0 },
    { IDC_CHK_DSFIX,       IDC_CHK_PRACTICE,   IDC_CHK_DSCM,       0,                  0 },
    { IDC_CHK_DSCM,        IDC_CHK_DSFIX,      IDC_CHK_DARK,       0,                  0 },
    { IDC_CHK_DARK,        IDC_CHK_DSCM,       IDC_BTN_CHANGELOG,  0,                  0 },
    { IDC_BTN_CHANGELOG,   IDC_CHK_DARK,       0,                  0,                  IDC_BTN_MCTDE },
    { IDC_BTN_MCTDE,       0,                  0,                  IDC_BTN_CHANGELOG,  IDC_BTN_EXIT },
    { IDC_BTN_EXIT,        IDC_CHK_AUTOPLAY,   0,                  IDC_BTN_MCTDE,      IDC_BTN_PLAY },
    { IDC_CHK_AUTOPLAY,    0,                  IDC_BTN_EXIT,       0,                  IDC_CHK_AUTOUPDATE },
    { IDC_CHK_AUTOUPDATE,  0,                  IDC_BTN_PLAY,       IDC_CHK_AUTOPLAY,   0 },
    { IDC_BTN_PLAY,        IDC_CHK_AUTOUPDATE, 0,                  IDC_BTN_EXIT,       0 },
};
// Step one control in a direction on the main window, skipping any control that is hidden or
// disabled (e.g. DSFix / Practice when not installed) so a press never lands on a dead control.
static void XiMainNav(int dir) {   // 0 up, 1 down, 2 left, 3 right
    HWND f = GetFocus();
    int cur = f ? GetDlgCtrlID(f) : 0;
    // The Update button stands in for the Auto-Update toggle: same spot in the map.
    const bool updShown = g_btnUpdate && IsWindowVisible(g_btnUpdate);
    if (cur == IDC_BTN_UPDATE) cur = IDC_CHK_AUTOUPDATE;
    for (int guard = 0; guard < 16; ++guard) {
        const NavNode* node = nullptr;
        for (const NavNode& n : kMainNav) if (n.id == cur) { node = &n; break; }
        if (!node) { HWND h = GetDlgItem(g_hMain, IDC_BTN_PLAY); if (h) SetFocus(h); return; }  // reset to Play
        int next = (dir == 0) ? node->up : (dir == 1) ? node->down : (dir == 2) ? node->left : node->right;
        if (!next) return;                       // edge of the map in this direction -> stay put
        HWND h = GetDlgItem(g_hMain, (next == IDC_CHK_AUTOUPDATE && updShown) ? IDC_BTN_UPDATE : next);
        if (h && IsWindowVisible(h) && IsWindowEnabled(h)) { SetFocus(h); return; }
        cur = next;                              // skip a hidden/disabled control, keep walking
    }
}

// One directional press. The main window uses the explicit map. Everywhere else (Settings) uses
// spatial navigation, except Left/Right on a focused slider, which nudges its value. Dropdowns are
// navigated by opening them (A) and using Up/Down, so Left/Right stays pure navigation for a combo.
static void XiNav(int dir) {   // 0 up, 1 down, 2 left, 3 right
    if (XiActiveTop() == g_hMain) { XiMainNav(dir); return; }
    if (dir == 2 || dir == 3) {
        HWND h = GetFocus();
        wchar_t cls[32] = {0}; if (h) GetClassNameW(h, cls, 32);
        int delta = (dir == 3) ? 1 : -1;
        if (h && _wcsicmp(cls, L"msctls_trackbar32") == 0) {
            int lo = (int)SendMessageW(h, TBM_GETRANGEMIN, 0, 0);
            int hi = (int)SendMessageW(h, TBM_GETRANGEMAX, 0, 0);
            int step = max(1, (hi - lo) / 20);
            int pos = (int)SendMessageW(h, TBM_GETPOS, 0, 0) + delta * step;
            if (pos < lo) pos = lo; if (pos > hi) pos = hi;
            SendMessageW(h, TBM_SETPOS, TRUE, pos);
            SendMessageW(GetParent(h), WM_HSCROLL, MAKEWPARAM(SB_THUMBPOSITION, pos), (LPARAM)h);
            return;
        }
    }
    XiSpatialNav(dir);
}

// Drive an open dropdown with the key the keyboard would send, so the combo's own state machine
// owns the selection: VK_UP/DOWN moves the list highlight (live-previewing the field), VK_RETURN
// commits the highlighted item, VK_ESCAPE cancels back to the original. This keeps the list caret
// and the committed value in lockstep -- programmatic CB_SETCURSEL left them out of sync, so a
// commit reverted to the pre-open value.
static void XiComboKey(WORD vk) {
    if (!g_comboOpen) return;
    SendMessageW(g_comboOpen, WM_KEYDOWN, vk, 0x00000001);
    SendMessageW(g_comboOpen, WM_KEYUP,   vk, 0xC0000001);
}
static void XiComboMove(int dir) { XiComboKey(dir == 0 ? VK_UP : VK_DOWN); }   // 0 up, 1 down
// Route a directional press: into an open dropdown if one is open, else normal focus navigation.
static void XiDirAct(int d) {
    if (g_comboOpen) { if (d == 0 || d == 1) XiComboMove(d); }   // Left/Right do nothing in an open list
    else XiNav(d);
}

static void XInputPoll() {
    if (!g_xiGetState) return;
    // Probing an empty XInput slot is comparatively costly, so when no pad is connected we only
    // check ~once a second; once one is present we poll every tick for responsiveness.
    static bool connected = false;
    static int  idleTick = 0;
    if (!connected && (++idleTick % 30) != 0) return;
    XiState st = {};
    DWORD rc = g_xiGetState(0, &st);
    if (rc != 0) {   // ERROR_SUCCESS == 0; nonzero = no pad on port 0
        connected = false; g_xiConnected = false; g_xiPrevBtn = 0; g_navDir = 0; return;
    }
    connected = true; g_xiConnected = true;
    if (!XiOurForeground()) {            // never drive the game or another app
        g_xiPrevBtn = st.Gamepad.wButtons; g_navDir = 0; return;
    }
    const WORD b = st.Gamepad.wButtons;
    const WORD pressed = (WORD)(b & ~g_xiPrevBtn);   // rising edges this poll
    // Record the button state BEFORE acting on it. An A press can open a modal box (MessageBox,
    // e.g. the Advanced Options warning), whose modal loop keeps dispatching our IDT_XINPUT timer,
    // so this function re-enters while the outer call is still inside BM_CLICK. If g_xiPrevBtn
    // were only updated at the end, the re-entrant poll would see the same A as a new press and
    // click the box's default button, dismissing the warning instantly. Updating it here means
    // the box stays up until A is released and pressed again.
    g_xiPrevBtn = b;

    // Any controller input cancels the Auto-Play countdown, and is swallowed so the same press
    // doesn't also navigate.
    if (g_autoActive && (b != 0 ||
        st.Gamepad.sThumbLX > 16000 || st.Gamepad.sThumbLX < -16000 ||
        st.Gamepad.sThumbLY > 16000 || st.Gamepad.sThumbLY < -16000)) {
        CancelAutoPlay(); g_xiPrevBtn = b; return;
    }

    // Directional nav from the d-pad OR the left stick, with keyboard-style auto-repeat.
    const SHORT DZ = 16000;
    bool dir[4] = {
        (b & XIB_UP)    || st.Gamepad.sThumbLY >  DZ,
        (b & XIB_DOWN)  || st.Gamepad.sThumbLY < -DZ,
        (b & XIB_LEFT)  || st.Gamepad.sThumbLX < -DZ,
        (b & XIB_RIGHT) || st.Gamepad.sThumbLX >  DZ,
    };
    // Single-direction latch: latch only a CLEAN one-axis press, repeat it while held, and keep the
    // latch until the stick/d-pad returns to neutral. A d-pad press often smears into a diagonal
    // (two axes at once); latching the first clean axis and ignoring the smear stops the erratic,
    // wrong-direction navigation.
    if (g_comboOpen && !SendMessageW(g_comboOpen, CB_GETDROPPEDSTATE, 0, 0)) g_comboOpen = nullptr;  // closed elsewhere

    DWORD now = GetTickCount();
    int active = (dir[0]?1:0) + (dir[1]?1:0) + (dir[2]?1:0) + (dir[3]?1:0);
    { static int lastA = -1; static WORD lastDp = 0xFFFF;
      if (active != lastA || (WORD)(b & 0x000F) != lastDp) { lastA = active; lastDp = (WORD)(b & 0x000F);
        char buf[184]; wsprintfA(buf, "dpad btn=0x%04X lx=%d ly=%d U%dD%dL%dR%d active=%d latch=%d combo=%d",
            b, (int)st.Gamepad.sThumbLX, (int)st.Gamepad.sThumbLY, dir[0], dir[1], dir[2], dir[3], active, g_navDir, g_comboOpen?1:0);
        XiLog(buf); } }
    if (active == 0) {
        g_navDir = 0;                                    // released -> ready for the next press
    } else if (g_navDir == 0) {
        if (active == 1) {                               // latch a clean single direction
            int d = dir[0] ? 0 : dir[1] ? 1 : dir[2] ? 2 : 3;
            g_navDir = d + 1; XiDirAct(d); g_navRepeatAt = now + 420;
            XiLog(std::string("  latch d=") + std::to_string(d) + " -> " + XiFocusDesc());
        }                                                // ambiguous diagonal -> latch nothing yet
    } else if (dir[g_navDir - 1]) {                      // still holding the latched axis -> repeat
        if ((int)(now - g_navRepeatAt) >= 0) { XiDirAct(g_navDir - 1); g_navRepeatAt = now + 170;
            XiLog(std::string("  repeat d=") + std::to_string(g_navDir - 1) + " -> " + XiFocusDesc()); }
    }

    // A: open a focused dropdown; commit an open one; else click the focused button.
    if (pressed & XIB_A) {
        XiLog(std::string("A on ") + XiFocusDesc() + (g_comboOpen ? " [combo open]" : ""));
        if (g_comboOpen) { XiComboKey(VK_RETURN); g_comboOpen = nullptr; }  // commit the highlighted item
        else {
            HWND f = GetFocus(); wchar_t c[32] = {0}; if (f) GetClassNameW(f, c, 32);
            if (f && _wcsicmp(c, L"Button") == 0) SendMessageW(f, BM_CLICK, 0, 0);
            else if (f && _wcsicmp(c, L"ComboBox") == 0) {
                g_comboOpen = f; g_comboOrigSel = (int)SendMessageW(f, CB_GETCURSEL, 0, 0);
                SendMessageW(f, CB_SHOWDROPDOWN, TRUE, 0);
            }
        }
    }
    // B: cancel an open dropdown (Escape reverts to the original), else close the dialog.
    if (pressed & XIB_B) {
        if (g_comboOpen) {
            XiComboKey(VK_ESCAPE); g_comboOpen = nullptr;
        } else {
            HWND top = XiActiveTop();
            if (top && top != g_hMain) SendMessageW(top, WM_CLOSE, 0, 0);
        }
    }
    if (!g_comboOpen) {   // Start / shoulders are suspended while a dropdown is open
        if (pressed & XIB_START) {
            HWND top = XiActiveTop();
            if (top == g_hMain)                     PostMessageW(g_hMain, WM_COMMAND, IDC_BTN_PLAY, 0);
            else if (g_setHost && top == g_setHost) PostMessageW(g_setHost, WM_COMMAND, IDC_SET_SAVE, 0);
        }
        // LB / RB cycle through the three Settings tabs (DSFix, mctde, Vulkan).
        if ((pressed & (XIB_LB | XIB_RB)) && g_setHost) {
            int t = (pressed & XIB_LB) ? (g_setTab + 2) % 3 : (g_setTab + 1) % 3;
            UINT id = t == 0 ? IDC_SET_TAB_DS : t == 1 ? IDC_SET_TAB_MC : IDC_SET_TAB_VK;
            PostMessageW(g_setHost, WM_COMMAND, id, 0);
        }
        // ...and the three Changelog tabs (mctde-Launcher, mctde-Link, mctde-Installer).
        if ((pressed & (XIB_LB | XIB_RB)) && g_clHost) {
            int t = (pressed & XIB_LB) ? (g_clTab + CL_TABS - 1) % CL_TABS : (g_clTab + 1) % CL_TABS;
            PostMessageW(g_clHost, WM_COMMAND, kChangelogs[t].tabId, 0);
        }
    }

    g_xiPrevBtn = b;
}

static LRESULT CALLBACK MainWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT _tr = 0;
    if (ThemeHandle(hWnd, msg, wParam, lParam, &_tr)) return _tr;
    switch (msg) {
    case WM_CREATE: {
        g_hMain = hWnd;
        // "Settings" button -- opens the tabbed Settings window (a DSFix tab for dsfix.ini and an
        // mctde tab for mctde-link.ini: overlay placement/font/preview, Hide Soul Counter, etc.).
        // Sits in the bottom button row, between Changelog (x 16..116) and Exit (x 300..380).
        HWND btnMctde = CreateWindowW(L"BUTTON", L"Settings",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW, 130, 300, 150, 30,
            hWnd, (HMENU)IDC_BTN_MCTDE, g_inst, nullptr);
        // Widths are sized to the text so the controls' opaque background doesn't paint over
        // the Artorias silhouette on the right.
        g_chkPhantom = CreateWindowW(L"BUTTON", L"PhantomUnleashed (uncommon)",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 58, 288, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_PHANTOM, g_inst, nullptr);
        g_chkPractice = CreateWindowW(L"BUTTON", L"Eloise's PTDE Practice Tool",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 102, 260, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_PRACTICE, g_inst, nullptr);
        // DSFix enable checkbox. (Its config now lives on the DSFix tab of the Settings window,
        // so there's no separate "Config" button here anymore.)
        g_chkDsfix = CreateWindowW(L"BUTTON", L"DSFix",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 146, 130, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_DSFIX, g_inst, nullptr);
        // Auto-Launch DSCM (Dark Souls Connectivity Mod). Greyed as "Searching for DSCM..."
        // until DSCM.exe is found in the DATA folder (or copied in from a running instance).
        g_chkDscm = CreateWindowW(L"BUTTON", L"Searching for DSCM...",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 190, 288, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_DSCM, g_inst, nullptr);
        // Live date/time in the empty top-left corner (the banner art sits top-right).
        g_lblClock = CreateWindowW(L"STATIC", L"",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 14, 10, 300, 16,
            hWnd, nullptr, g_inst, nullptr);
        // Version line, just under the date/time. Paints transparently over the banner
        // with the theme text colour, same as the date/time line.
        g_lblVersion = CreateVersionLine(hWnd, 14, 27, 330, 18);
        // Auto-Update checkbox, left-aligned with the PLAY button below it.
        g_chkAutoUpdate = CreateWindowW(L"BUTTON", L"Auto-Update",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 404, 262, 120, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_AUTOUPDATE, g_inst, nullptr);
        g_chkDark = CreateWindowW(L"BUTTON", L"Dark Mode",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 234, 160, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_DARK, g_inst, nullptr);
        // Auto-Play: when ticked, the launcher counts down from 5 and starts the game by itself.
        g_chkAutoPlay = CreateWindowW(L"BUTTON", L"Auto-Play",
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 300, 262, 100, TOGGLE_ROW_H,
            hWnd, (HMENU)IDC_CHK_AUTOPLAY, g_inst, nullptr);
        HWND chlog = CreateWindowW(L"BUTTON", L"Changelog",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW, 16, 300, 100, 30,
            hWnd, (HMENU)IDC_BTN_CHANGELOG, g_inst, nullptr);
        HWND exit = CreateWindowW(L"BUTTON", L"Exit",
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_OWNERDRAW, 300, 300, 80, 30,
            hWnd, (HMENU)IDC_BTN_EXIT, g_inst, nullptr);
        HWND play = CreateWindowW(L"BUTTON", L"PLAY",
            WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON | BS_OWNERDRAW, 404, 296, 100, 40,
            hWnd, (HMENU)IDC_BTN_PLAY, g_inst, nullptr);
        g_btnPlay = play;

        for (HWND h : { btnMctde, g_chkPhantom, g_chkDsfix, g_chkPractice, g_chkDscm,
                        g_chkAutoUpdate, g_chkAutoPlay, g_chkDark, g_lblVersion, g_lblClock, chlog, exit, play })
            SendMessageW(h, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        for (HWND c : { g_chkPhantom, g_chkDsfix, g_chkPractice, g_chkDscm,
                        g_chkAutoUpdate, g_chkAutoPlay, g_chkDark })
            MakeToggle(c);   // render the main-window checkboxes as slide switches
        // Widen any left-column toggle whose label + controller badge wouldn't fit.
        for (HWND c : { g_chkPhantom, g_chkDsfix, g_chkPractice, g_chkDscm, g_chkDark }) {
            RECT r; GetWindowRect(c, &r); MapWindowPoints(HWND_DESKTOP, hWnd, (POINT*)&r, 2);
            int need = ToggleNeedWidth(c);
            if (r.right - r.left < need)
                SetWindowPos(c, nullptr, 0, 0, need, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
        }
        // Auto-Update hugs the right edge (it sits on the banner's dark half) and Auto-Play sits
        // left of it. Keep their usual spots above PLAY / Exit, but shift left just enough that the
        // label and controller badge fit inside the 524px client.
        {
            int needU = ToggleNeedWidth(g_chkAutoUpdate), needP = ToggleNeedWidth(g_chkAutoPlay);
            int xU = min(404, 524 - needU);
            int wU = max(120, needU); if (xU + wU > 524) wU = 524 - xU;
            int xP = min(300, xU - 4 - needP);
            int wP = xU - 4 - xP;
            SetWindowPos(g_chkAutoUpdate, nullptr, xU, 262, wU, TOGGLE_ROW_H, SWP_NOZORDER);
            SetWindowPos(g_chkAutoPlay,   nullptr, xP, 262, wP, TOGGLE_ROW_H, SWP_NOZORDER);
            // The Update button takes the Auto-Update toggle's place when Auto-Update is off and
            // something is out of date (RefreshUpdateButton). Created hidden, over the same spot.
            g_btnUpdate = CreateWindowW(L"BUTTON", L"Update All",
                WS_CHILD | BS_PUSHBUTTON | BS_OWNERDRAW, xU, 261, 520 - xU, 28,
                hWnd, (HMENU)IDC_BTN_UPDATE, g_inst, nullptr);
            SendMessageW(g_btnUpdate, WM_SETFONT, (WPARAM)g_uiFont, TRUE);
        }

        SendMessageW(g_chkAutoUpdate, BM_SETCHECK, AutoUpdateEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(g_chkAutoPlay,  BM_SETCHECK, AutoPlayEnabled()  ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(g_chkDark, BM_SETCHECK, g_dark ? BST_CHECKED : BST_UNCHECKED, 0);
        SetVersionLabel(hWnd);   // installed versions immediately; refreshed when latest.txt lands
        SetClockLabel();         // show the time at once, then tick it every second
        SetTimer(hWnd, IDT_CLOCK, 1000, nullptr);
        // Controller navigation: load XInput, poll the pad ~30x/sec, show focus cues, start on PLAY.
        g_glyphStyle = ReadGlyphStyle();
        XInputInit();
        SetTimer(hWnd, IDT_XINPUT, 33, nullptr);
        SendMessageW(hWnd, WM_CHANGEUISTATE, MAKEWPARAM(UIS_CLEAR, UISF_HIDEFOCUS | UISF_HIDEACCEL), 0);
        SetFocus(play);
        if (AutoUpdateEnabled()) BeginAutoUpdateHold();   // PLAY waits until the launcher is up to date
        if (HANDLE ut = CreateThread(NULL, 0, UpdateThread, hWnd, 0, NULL)) CloseHandle(ut);
        else { g_autoUpdating = false; RefreshPlayHold(); }

        // initial state from disk
        SendMessageW(g_chkPhantom, BM_SETCHECK, PhantomEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);
        if (DsfixInstalled()) {
            SendMessageW(g_chkDsfix, BM_SETCHECK, DsfixEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);
        } else {
            // DSFix not detected in this folder -- nothing to toggle or configure, so grey it out.
            // (The launcher is standalone and never ships DSFix; the user installs it separately.)
            SendMessageW(g_chkDsfix, BM_SETCHECK, BST_UNCHECKED, 0);
            EnableWindow(g_chkDsfix, FALSE);
        }
        if (PracticeInstalled()) {
            // Reflect real state; unchecked by default because the tool ships parked (.off).
            SendMessageW(g_chkPractice, BM_SETCHECK, PracticeEnabled() ? BST_CHECKED : BST_UNCHECKED, 0);
        } else {
            // Practice tool not bundled -- keep a greyed (disabled) checkbox, but turn the row's
            // text into a link to the latest release so the user can go download it.
            SendMessageW(g_chkPractice, BM_SETCHECK, BST_UNCHECKED, 0);
            SetWindowTextW(g_chkPractice, L"");                       // box only, no label
            // Wide enough for the whole 30px pill (an 18px box clipped it to a lone half-circle).
            SetWindowPos(g_chkPractice, nullptr, 0, 0, TOGGLE_LABEL_X - 2, TOGGLE_ROW_H, SWP_NOMOVE | SWP_NOZORDER);
            EnableWindow(g_chkPractice, FALSE);

            g_lnkPractice = CreateWindowW(L"STATIC", L"Eloise's PTDE Practice Tool",
                WS_CHILD | WS_VISIBLE | SS_NOTIFY, 16 + TOGGLE_LABEL_X, 102 + (TOGGLE_ROW_H - 20) / 2, 248, 20,
                hWnd, (HMENU)IDC_LNK_PRACTICE, g_inst, nullptr);
            SendMessageW(g_lnkPractice, WM_SETFONT, (WPARAM)g_linkFont, TRUE);
            g_origStaticProc = (WNDPROC)SetWindowLongPtrW(g_lnkPractice, GWLP_WNDPROC, (LONG_PTR)LinkProc);
        }

        // DSCM: detect its real location, then auto-start it minimized in place if enabled and
        // not already up. If we don't know where it is yet, keep polling for a running instance.
        RefreshDscmRow(hWnd);
        if (g_dscmReady && AutoLaunchDscmEnabled() && !DscmRunning()) {
            LaunchDscmInPlace(DscmLaunchPath());
            if (g_dscmPid) { g_dscmFrontTicks = 0; SetTimer(hWnd, IDT_DSCM_FRONT, 300, nullptr); }
        }
        if (!g_dscmReady)
            SetTimer(hWnd, IDT_DSCM_POLL, 2000, nullptr);
        return 0;
    }
    case WM_TIMER:
        if (wParam == IDT_XINPUT) { XInputPoll(); return 0; }
        if (wParam == IDT_AUTOPLAY) { AutoPlayTick(hWnd); return 0; }
        if (wParam == IDT_DSCM_POLL) {
            if (!g_dscmReady) RefreshDscmRow(hWnd);
            if (g_dscmReady) KillTimer(hWnd, IDT_DSCM_POLL);
            return 0;
        }
        if (wParam == IDT_CLOCK) {
            SetClockLabel();
            RepaintOverBg(g_lblClock);   // clear any ghost of the previous time over the banner
            return 0;
        }
        if (wParam == IDT_DSCM_FRONT) {
            // DSCM's window can appear (and re-raise itself) during startup -- keep sinking it
            // behind the launcher for ~3s, then stop.
            if (g_dscmPid) EnumWindows(SinkDscmBehindProc, 0);
            if (++g_dscmFrontTicks >= 10) KillTimer(hWnd, IDT_DSCM_FRONT);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        CancelAutoPlay();   // any key or click stops the auto-launch countdown
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        // In dark mode the banner background already carries the title + figure, so the
        // programmatic header would only double it up -- draw it in light mode only.
        if (!BgActive(hWnd)) DrawHeader(hWnd, hdc);
        EndPaint(hWnd, &ps);
        return 0;
    }
    case WM_VERSIONS_READY:
        SetVersionLabel(hWnd);         // also swaps the Auto-Update toggle / Update button
        if (g_autoUpdating && g_btnPlay) {   // something is being downloaded: say so on the held PLAY
            const UpdateNeeds n = CurrentNeeds();
            if (n.link || n.launcher) { SetWindowTextW(g_btnPlay, L"UPDATING"); InvalidateRect(g_btnPlay, nullptr, TRUE); }
        }
        return 0;
    case WM_AUTOUPDATE_DONE: {         // Auto-Update's check/update is over, however it went
        g_autoUpdating = false;
        RefreshPlayHold();
        const bool startCountdown = g_autoPlayPending;
        g_autoPlayPending = false;
        if (startCountdown) StartAutoPlay(hWnd);
        return 0;
    }
    case WM_UPDATE_PROGRESS:           // the Update button's percentage moved
        RefreshUpdateButton();
        return 0;
    case WM_UPDATE_DONE:               // the Update button's download finished (wParam 1 = worked)
        g_updateBusy = false;
        g_updatePct = -1;
        RefreshPlayHold();
        SetVersionLabel(hWnd);
        if (!wParam)
            MessageBoxW(hWnd, !g_updateError.empty() ? g_updateError.c_str()
                              : L"The update couldn't be installed.\n\nCheck your connection, close "
                                L"Dark Souls if it's running, and try again.",
                        L"Update", MB_OK | MB_ICONWARNING);
        return 0;
    case WM_COMMAND: {
        bool wasCountingDown = g_autoActive;   // if the PLAY button was showing "STOP (n)"
        CancelAutoPlay();   // any button/checkbox interaction stops the auto-launch countdown
        // Checkboxes paint transparently over the banner; clear ghosts behind the toggled box.
        if (BgActive(hWnd) && lParam && HIWORD(wParam) == BN_CLICKED)
            RepaintOverBg((HWND)lParam);
        switch (LOWORD(wParam)) {
        case IDC_BTN_MCTDE:
            OpenSettings(hWnd, 0);
            g_glyphStyle = ReadGlyphStyle();   // a changed icon set applies right away
            InvalidateRect(hWnd, nullptr, TRUE);
            return 0;
        case IDC_BTN_CHANGELOG: OpenChangelog(hWnd);   return 0;
        case IDC_BTN_PLAY:
            if (wasCountingDown) return 0;     // it was STOP: countdown cancelled, don't launch
            if (g_updateBusy || g_autoUpdating) return 0;   // files are being replaced (a controller's A still reaches a greyed-out PLAY)
            ApplyAnd(hWnd, true);  return 0;
        case IDC_BTN_EXIT:
            if (!OkToLeaveUpdate(hWnd)) return 0;
            ApplyAnd(hWnd, false); return 0;
        case IDC_CHK_AUTOUPDATE:
            // Persist the toggle immediately, and on enable kick a background mctde-Link update so
            // ticking the box updates Link right away instead of waiting for the next launch.
            SetAutoUpdate(CtlChecked(g_chkAutoUpdate));
            if (CtlChecked(g_chkAutoUpdate) && !g_autoUpdating) {
                BeginAutoUpdateHold();   // switched on: PLAY waits while mctde-Link is brought up to date
                HANDLE t = CreateThread(nullptr, 0, LinkUpdateThread, hWnd, 0, nullptr);
                if (t) CloseHandle(t);
                else { g_autoUpdating = false; RefreshPlayHold(); }
            }
            RefreshUpdateButton();   // switched off with something out of date: the button takes over
            return 0;
        case IDC_BTN_UPDATE: {
            if (g_updateBusy) return 0;
            const UpdateNeeds n = CurrentNeeds();
            if (n.mctde && !n.mctdeHere && !n.launcher && !g_mctdeVisited) {
                // This launcher is current, yet its link doesn't hold the newest mctde (a release
                // out of step): the NexusMods page is the way to get it.
                ShellExecuteW(hWnd, L"open", MCTDE_NEXUS_URL, nullptr, nullptr, SW_SHOWNORMAL);
                g_mctdeVisited = true;
            }
            // mctde replaces the mod's files in this folder: never without a clear yes. Saying no
            // still lets the rest (Link, the launcher) go ahead.
            g_updateMctdeToo = false;
            if (n.mctdeHere) {
                std::wstring q = L"Update mctde to " + Utf8ToWide(MCTDE_VERSION) +
                    L"?\n\nThis downloads mctde (about 150 MB) and replaces the mod's files in this "
                    L"folder with the released ones:\n\n" + g_dir +
                    L"\n\nAny changes you made to those files yourself will be lost. Your DSFix "
                    L"settings and key bindings are kept.";
                g_updateMctdeToo = MessageBoxW(hWnd, q.c_str(), L"Update mctde",
                                               MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
                if (!g_updateMctdeToo && !n.link && !n.launcher) return 0;
            }
            if (n.link || n.launcher || g_updateMctdeToo) {
                g_updateBusy = true;
                g_updatePct = -1;
                g_updateError.clear();
                RefreshPlayHold();                // no starting the game while its files are replaced
                HANDLE t = CreateThread(nullptr, 0, ManualUpdateThread, hWnd, 0, nullptr);
                if (t) CloseHandle(t);
                else { g_updateBusy = false; RefreshPlayHold(); }
            }
            RefreshUpdateButton();
            return 0;
        }
        case IDC_CHK_AUTOPLAY:
            SetAutoPlay(CtlChecked(g_chkAutoPlay));   // persisted; takes effect on next launch
            return 0;
        case IDC_CHK_DSCM:
            // Ticking the box starts DSCM right away (if it isn't already running).
            if (CtlChecked(g_chkDscm) && !DscmRunning()) {
                LaunchDscmInPlace(DscmLaunchPath());
                if (g_dscmPid) { g_dscmFrontTicks = 0; SetTimer(hWnd, IDT_DSCM_FRONT, 300, nullptr); }
            }
            return 0;
        case IDC_CHK_DARK:
            g_dark = (SendMessageW(g_chkDark, BM_GETCHECK, 0, 0) == BST_CHECKED);
            ApplyTheme();
            RedrawWindow(hWnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            return 0;
        case IDC_LNK_PRACTICE:
            if (HIWORD(wParam) == STN_CLICKED)
                ShellExecuteW(hWnd, L"open", PRACTICE_RELEASE_URL, nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        if (!OkToLeaveUpdate(hWnd)) return 0;
        DestroyWindow(hWnd); return 0;
    case WM_DESTROY: PostQuitMessage(0);  return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    g_inst = hInst;
    g_dir = ModuleDir();

#ifdef MCTDE_TEST_MANIFEST   // test builds only: "--test-update-mctde" runs the mctde update with no
    // window at all (nothing to take focus from a running game) and writes how it went to
    // mctde_test_result.txt beside the exe.
    if (wcsstr(GetCommandLineW(), L"--test-update-mctde")) {
        std::wstring err;
        const DWORD t0 = GetTickCount();
        const bool ok = UpdateMctde(nullptr, err);
        std::ofstream r(PathIn(L"mctde_test_result.txt").c_str(), std::ios::trunc);
        std::string e; for (wchar_t c : err) e += (c < 128 ? (char)c : '?');
        r << (ok ? "OK" : "FAILED") << " in " << (GetTickCount() - t0) / 1000 << "s, last percent " << (long)g_updatePct
          << ", installed now " << MctdeInstalledVersion() << "\n" << e << "\n";
        return ok ? 0 : 1;
    }
    // "--test-needs" writes what the launcher takes to be installed and out of date, same file.
    if (wcsstr(GetCommandLineW(), L"--test-needs")) {
        EnsureIniSeeded();
        {
            std::ofstream s(PathIn(L"mctde_test_ini.txt").c_str(), std::ios::trunc);
            s << "auto-update=" << AutoUpdateEnabled() << " first-run=" << g_iniFreshSeed << " reset=" << g_iniWasReset << "\n";
        }
        std::string manifest;
        if (FetchLatestManifest(manifest)) {
            g_latestLink = ParseKv(manifest, "mctde-link");
            g_latestLauncher = ParseKv(manifest, "mctde-launcher");
            g_latestMctde = ParseKv(manifest, "mctde");
        }
        bool own = false;
        const std::string shown = MctdeInstalledVersion(&own);
        const UpdateNeeds n = CurrentNeeds();
        std::ofstream r(PathIn(L"mctde_test_result.txt").c_str(), std::ios::trunc);
        r << "shows 'mctde " << shown << "' own=" << own << " | out of date: link=" << n.link << " launcher=" << n.launcher
          << " mctde=" << n.mctde << " | mctde from this launcher's link=" << n.mctdeHere << "\n";
        return 0;
    }
#endif

    // Regenerate a full, documented mctde-link.ini if it's missing, BEFORE anything reads or
    // writes a key (a key-at-a-time write would otherwise leave a bare-bones file).
    EnsureIniSeeded();

    // Headless font-cache build: `mctde_launcher.exe --genfont` extracts the DSFont blob and exits
    // (no window). Used for testing/first-run priming without launching the game.
    if (wcsstr(GetCommandLineW(), L"--genfont")) {
        std::wstring cld = ChainloadDir();
        CreateDirectoryW(cld.c_str(), nullptr);
        dsfont::GenerateFontCacheIfNeeded(g_dir, cld + L"mctde_dsfont.bin");
        dsicons::GenerateIconCacheIfNeeded(g_dir, cld + L"mctde_dsicons.bin");
        dsgauge::GenerateGaugeCacheIfNeeded(g_dir, cld + L"mctde_dsgauge.bin");
        return 0;
    }

    // Trackbar (slider) class for the mctde Settings overlay-padding sliders.
    { INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_BAR_CLASSES }; InitCommonControlsEx(&icc); }

    // Clean up the previous exe left behind by a self-update.
    {
        wchar_t self[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        DeleteFileW((std::wstring(self) + L".old").c_str());
    }

    { Gdiplus::GdiplusStartupInput gi; Gdiplus::GdiplusStartup(&g_gdiplusToken, &gi, nullptr); }
    // Modern UI font (Segoe UI + ClearType) instead of the ancient stock GUI font (Tahoma).
    g_uiFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_DONTCARE, L"Segoe UI");
    g_hdrFont = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_DONTCARE, L"Segoe UI");
    g_dark = DarkModeEnabled();
    ApplyTheme();
    g_artorias = (HBITMAP)LoadImageW(hInst, MAKEINTRESOURCEW(IDB_ARTORIAS), IMAGE_BITMAP,
                                     0, 0, LR_CREATEDIBSECTION);
    g_bgDark = (HBITMAP)LoadImageW(hInst, MAKEINTRESOURCEW(IDB_BG_DARK), IMAGE_BITMAP,
                                   0, 0, LR_CREATEDIBSECTION);
    g_bgLight = (HBITMAP)LoadImageW(hInst, MAKEINTRESOURCEW(IDB_BG_LIGHT), IMAGE_BITMAP,
                                    0, 0, LR_CREATEDIBSECTION);
    // "DARK SOULS" title in OptimusPrincepsSemiBold -- the actual Dark Souls logo typeface.
    // NOTE: not a stock Windows font; must be installed on the system (or bundled + registered
    // via AddFontResourceEx) or GDI silently substitutes another serif.
    g_titleFont = CreateFontW(34, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FF_ROMAN, L"OptimusPrincepsSemiBold");
    g_subFont = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FF_ROMAN, L"Times New Roman");
    g_mctdeFont = CreateFontW(26, 0, 0, 0, FW_NORMAL, TRUE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FF_ROMAN, L"Times New Roman");
    // Underlined variant of the GUI font for the download link.
    LOGFONTW lf = {0};
    GetObjectW(g_uiFont, sizeof(lf), &lf);
    lf.lfUnderline = TRUE;
    g_linkFont = CreateFontIndirectW(&lf);

    HICON appIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APPICON));

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hIcon = appIcon;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"mctdeLauncher";
    RegisterClassW(&wc);

    // Client is 524x346 -- the size both pre-composed banners are authored/letterboxed to, so
    // each fills the background 1:1 with no stretch. The dark banner keeps its art in the
    // top-right dead space; the controls sit over the clear left/bottom.
    RECT rc = { 0, 0, 524, 346 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);
    int ww = rc.right - rc.left, wh = rc.bottom - rc.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - ww) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - wh) / 2;

    HWND hWnd = CreateWindowW(L"mctdeLauncher", L"mctde Launcher", style,
        sx, sy, ww, wh, nullptr, nullptr, hInst, nullptr);
    ShowWindow(hWnd, nCmdShow);
    UpdateWindow(hWnd);

    // One-time heads-up after an upgrade reset the ini to this release's new defaults.
    if (g_iniWasReset)
        MessageBoxW(hWnd, L"This update reset your settings to new defaults.",
                    L"Settings reset", MB_OK | MB_ICONINFORMATION);

    // First launch since the launcher or mctde-Link was updated: show what changed. Before the
    // Auto-Play countdown, so it only starts once the Changelog is closed.
    ShowChangelogIfUpdated(hWnd);

    StartAutoPlay(hWnd);   // if Auto-Play is on, begin the 5s countdown (any input cancels it)

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hWnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_artorias)  DeleteObject(g_artorias);
    if (g_bgDark)    DeleteObject(g_bgDark);
    if (g_bgLight)   DeleteObject(g_bgLight);
    if (g_titleFont) DeleteObject(g_titleFont);
    if (g_subFont)   DeleteObject(g_subFont);
    if (g_mctdeFont) DeleteObject(g_mctdeFont);
    if (g_linkFont)  DeleteObject(g_linkFont);
    if (g_brBg)      DeleteObject(g_brBg);
    if (g_brField)   DeleteObject(g_brField);
    return (int)msg.wParam;
}
