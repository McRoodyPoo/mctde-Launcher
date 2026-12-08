// linux/report.cpp -- see report.h.
#include "report.h"
#include "cli.h"
#include "version.h"
#include "../core/install.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <strings.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <vector>

namespace report {

static bool Exists(const std::string& p) { struct stat st; return stat(p.c_str(), &st) == 0; }

// The file's text, or just its last `cap` bytes when it's bigger (Proton's log can be huge).
static bool Slurp(const std::string& path, std::string& out, size_t cap = 16u << 20) {
    out.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long from = size > (long)cap ? size - (long)cap : 0;
    fseek(f, from, SEEK_SET);
    out.resize((size_t)(size - from));
    size_t n = out.empty() ? 0 : fread(&out[0], 1, out.size(), f);
    out.resize(n);
    fclose(f);
    return true;
}

static std::vector<std::string> SplitLines(const std::string& s) {
    std::vector<std::string> v;
    size_t a = 0;
    while (a < s.size()) {
        size_t b = s.find('\n', a);
        if (b == std::string::npos) b = s.size();
        std::string line = s.substr(a, b - a);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        v.push_back(line);
        a = b + 1;
    }
    return v;
}

static std::string FirstLine(const std::string& path) {
    std::string s;
    if (!Slurp(path, s, 4096)) return "";
    auto v = SplitLines(s);
    return v.empty() ? "" : v.front();
}

// A log's first `head` and last `tail` lines.
static std::string Excerpt(const std::string& path, size_t head, size_t tail) {
    std::string s;
    if (!Slurp(path, s)) return "(no such file)\n";
    auto v = SplitLines(s);
    if (v.empty()) return "(empty)\n";
    std::string out;
    if (v.size() <= head + tail) {
        for (const auto& l : v) out += l + "\n";
        return out;
    }
    for (size_t i = 0; i < head; ++i) out += v[i] + "\n";
    out += "[... " + std::to_string(v.size() - head - tail) + " lines left out ...]\n";
    for (size_t i = v.size() - tail; i < v.size(); ++i) out += v[i] + "\n";
    return out;
}

// Proton's detailed log is mostly module-load and thread-context noise; the lines that explain a
// crash (the exception, what the game printed, which non-Windows DLLs it loaded) sit in the middle,
// where a plain head-and-tail excerpt drops them. Keep the header, every telling line, and the end.
static bool Telling(const std::string& l) {
    auto has = [&l](const char* t) { return l.find(t) != std::string::npos; };
    if (has("NtGetContextThread") || has("trace:unwind:") || has("libc_addr_cb")) return false;
    if (has("trace:seh:") || has("err:") || has(":debugstr:") || has("Unhandled") || has("wine: ")) return true;
    if (has("trace:loaddll:"))   // DLLs from outside C:\windows, and any native (non-Wine) one
        return !has("C:\\\\windows\\\\") || !has(": builtin");
    return false;
}
static std::string ProtonLogExcerpt(const std::string& path) {
    std::string s;
    if (!Slurp(path, s)) return "(no such file)\n";
    auto v = SplitLines(s);
    if (v.empty()) return "(empty)\n";
    std::string out;
    size_t i = 0;
    for (int rules = 0; i < v.size() && i < 60 && rules < 2; ++i) {   // header: up to the second ==== line
        if (v[i].rfind("=====", 0) == 0) ++rules;
        out += v[i] + "\n";
    }
    std::vector<std::string> keep;
    for (; i < v.size(); ++i) if (Telling(v[i])) keep.push_back(v[i]);
    out += "[the telling lines of " + std::to_string(v.size()) + ": exceptions, errors, game messages, non-Windows DLLs]\n";
    const size_t head = 200, tail = 800;
    if (keep.size() <= head + tail) {
        for (const auto& l : keep) out += l + "\n";
    } else {
        for (size_t k = 0; k < head; ++k) out += keep[k] + "\n";
        out += "[... " + std::to_string(keep.size() - head - tail) + " lines left out ...]\n";
        for (size_t k = keep.size() - tail; k < keep.size(); ++k) out += keep[k] + "\n";
    }
    out += "[the last lines, as written]\n";
    for (size_t k = v.size() > 40 ? v.size() - 40 : 0; k < v.size(); ++k) out += v[k] + "\n";
    return out;
}

static void ReplaceAll(std::string& s, const std::string& from, const std::string& to) {
    if (from.empty()) return;
    for (size_t p = 0; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
}

// The home folder (and with it the account name) as ~, in both its Linux and its Wine spelling.
static std::string HideHome(std::string s) {
    const char* h = getenv("HOME");
    if (!h || strlen(h) < 2) return s;
    std::string home = h;
    while (home.size() > 1 && home.back() == '/') home.pop_back();
    std::string wine = home;
    std::replace(wine.begin(), wine.end(), '/', '\\');
    std::string wineEscaped = wine;            // Wine's own log lines print paths with \\ doubled
    ReplaceAll(wineEscaped, "\\", "\\\\");
    ReplaceAll(s, home, "~");
    ReplaceAll(s, wineEscaped, "~");
    ReplaceAll(s, wine, "~");
    return s;
}

static std::string Section(const std::string& title) { return "\n======== " + title + "\n"; }

static std::string System() {
    std::string out, osr, pretty;
    if (Slurp("/etc/os-release", osr, 8192))
        for (const auto& l : SplitLines(osr))
            if (l.rfind("PRETTY_NAME=", 0) == 0) { pretty = l.substr(12); ReplaceAll(pretty, "\"", ""); }
    struct utsname u;
    out += "System     " + (pretty.empty() ? std::string("(unknown distro)") : pretty);
    if (uname(&u) == 0) out += std::string(", kernel ") + u.release + ", " + u.machine;
    const char* de = getenv("XDG_CURRENT_DESKTOP");
    const char* st = getenv("XDG_SESSION_TYPE");
    out += std::string("\nDesktop    ") + (de ? de : "?") + " / " + (st ? st : "?") + "\n";
    return out;
}

// The game is a 32-bit program, so it needs the 32-bit halves of the graphics drivers too.
static std::string Graphics() {
    std::string out;
    std::string nv = FirstLine("/proc/driver/nvidia/version");
    if (!nv.empty()) out += "NVIDIA driver: " + nv + "\n";
    const char* h = getenv("HOME");
    const std::string dirs[] = { "/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d",
                                 std::string(h ? h : "") + "/.local/share/vulkan/icd.d" };
    out += "Vulkan drivers (ICD files):\n";
    bool any = false;
    for (const std::string& d : dirs) {
        DIR* dir = opendir(d.c_str());
        if (!dir) continue;
        std::vector<std::string> names;
        while (dirent* e = readdir(dir)) if (e->d_name[0] != '.') names.push_back(e->d_name);
        closedir(dir);
        std::sort(names.begin(), names.end());
        for (const std::string& n : names) {
            std::string js, lib;
            Slurp(d + "/" + n, js, 8192);
            size_t p = js.find("\"library_path\"");
            if (p != std::string::npos && (p = js.find(':', p)) != std::string::npos && (p = js.find('"', p)) != std::string::npos) {
                size_t q = js.find('"', p + 1);
                if (q != std::string::npos) lib = js.substr(p + 1, q - p - 1);
            }
            out += "  " + d + "/" + n + (lib.empty() ? "" : "  ->  " + lib) + "\n";
            any = true;
        }
    }
    if (!any) out += "  (none found)\n";
    out += "32-bit libraries:\n";
    const char* libs[] = { "libvulkan.so.1", "libGL.so.1", "libGLX_nvidia.so.0", "libvulkan_radeon.so", "libvulkan_intel.so" };
    const char* lib32[] = { "/usr/lib/i386-linux-gnu", "/usr/lib32", "/usr/lib/i686-linux-gnu" };
    for (const char* l : libs) {
        std::string where;
        for (const char* d : lib32) if (Exists(std::string(d) + "/" + l)) { where = std::string(d) + "/" + l; break; }
        out += std::string("  ") + l + ": " + (where.empty() ? "not found" : where) + "\n";
    }
    return out;
}

static std::string GameFolder(const mctde::Install& inst) {
    std::string out;
    DIR* d = opendir(inst.Dir().c_str());
    if (!d) return "(couldn't read the folder)\n";
    std::vector<std::string> rows;
    while (dirent* e = readdir(d)) {
        std::string n = e->d_name;
        size_t dot = n.find_last_of('.');
        std::string ext = dot == std::string::npos ? "" : n.substr(dot + 1);
        static const char* keep[] = { "dll", "exe", "ini", "txt", "off", "log", "asi", "bak" };
        bool want = n.rfind("mctde-launcher", 0) == 0;
        for (const char* k : keep) if (!strcasecmp(ext.c_str(), k)) want = true;
        struct stat st;
        if (!want || stat(inst.Path(n).c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        char buf[64];
        snprintf(buf, sizeof(buf), "%10lld  ", (long long)st.st_size);
        rows.push_back(buf + n);
    }
    closedir(d);
    std::sort(rows.begin(), rows.end(), [](const std::string& a, const std::string& b) {
        return strcasecmp(a.c_str() + 12, b.c_str() + 12) < 0; });
    for (const auto& r : rows) out += r + "\n";
    std::string appid = FirstLine(inst.Path("steam_appid.txt"));
    out += "steam_appid.txt says: " + (appid.empty() ? std::string("(missing or empty)") : appid) + "\n";
    return out;
}

static std::string LaunchSummary(const launch::Result* run) {
    if (!run) return "No launch was made for this report.\n";
    std::string out;
    if (!run->command.empty()) out += "Command: " + run->command + "\n";
    if (!run->started) return out + "The game couldn't be started: " + run->error + "\n";
    if (run->exitedEarly)
        out += "Proton ended " + std::to_string(run->ranSec) + " seconds after starting, with exit code " +
               std::to_string(run->exitCode) + ".\n";
    else
        out += "Still running " + std::to_string(run->ranSec) + " seconds after starting (this report was "
               "written while it runs).\n";
    return out;
}

std::string Write(const mctde::Install& inst, const launch::Result* run) {
    steam::Env env; std::string err;
    steam::Discover(env, err);

    char when[64] = "";
    time_t now = time(nullptr);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&now));

    std::string r;
    r += "mctde launcher report\n";
    r += "Send this file to the mctde developers. It holds no passwords or account names, and your\n"
         "home folder is written as ~.\n\n";
    r += std::string("Launcher   ") + MCTDE_LINUX_VERSION + " (Linux)\n";
    r += std::string("Written    ") + when + "\n";
    r += System();

    r += Section("Launch");
    r += LaunchSummary(run);

    r += Section("Launcher status");
    r += StatusText(inst);
    if (!env.protonDir.empty()) r += "Proton version file: " + FirstLine(env.protonDir + "/version") + "\n";
    r += std::string("Prefix folder exists: ") + (Exists(env.compatData + "/pfx") ? "yes" : "no") + "\n";

    r += Section("Graphics");
    r += Graphics();

    r += Section("Game folder");
    r += GameFolder(inst);

    r += Section("Proton's output (mctde_launcher_proton.log)");
    r += Excerpt(inst.Path("mctde_launcher_proton.log"), 40, 160);
    r += Section("Proton's detailed log (" + std::string(launch::PROTON_DEBUG_LOG) + ")");
    r += ProtonLogExcerpt(inst.Path(launch::PROTON_DEBUG_LOG));
    r += Section("DSCM's output (mctde_launcher_dscm.log)");
    r += Excerpt(inst.Path("mctde_launcher_dscm.log"), 20, 60);
    for (const char* small : { "SteamAPI.log", "PhantomUnleashed.log", "HideSoulCounter.log", "steam_api.ini" }) {
        r += Section(small);
        r += Excerpt(inst.Path(small), 40, 60);
    }
    r += Section("DSFix's log (DSfix.log)");
    r += Excerpt(inst.Path("DSfix.log"), 30, 90);
    r += Section("mctde-Link's log (mctde-link.log; only written with EnableLogging=1)");
    r += Excerpt(inst.Path("mctde-link.log"), 30, 150);

    const std::string path = inst.Path(FILE_NAME);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return "";
    f << HideHome(r);
    f.close();
    return f ? path : "";
}

std::string LaunchAndWrite(const mctde::Install& inst, int waitSec) {
    steam::Env env; std::string err;
    if (!steam::Discover(env, err)) return Write(inst, nullptr);   // the status section says why
    if (inst.AutoLaunchDscm()) {
        std::string dscm = launch::DscmLaunchPath(env, inst);
        if (!dscm.empty()) launch::LaunchDscm(env, inst, dscm);
    }
    launch::Result run = launch::PlayGame(env, inst, waitSec, true);
    return Write(inst, &run);
}

} // namespace report
