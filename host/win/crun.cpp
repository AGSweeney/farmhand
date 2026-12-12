// crun.exe - resumable build-and-test runs on a Windows farm host. A port of host/crun (the POSIX sh
// runner): same subcommands, arguments, output and run files, so `crun json` is schema-identical.
// Win32 API only, C++17. Build: see CMakeLists.txt next to this file. Differences: README.md and
// AGENTS.md, section "Windows hosts".
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <shellapi.h>
#include <wbemidl.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifndef CRUN_VERSION
#define CRUN_VERSION "0.0.0"
#endif

namespace {

const char *USAGE =
    "crun " CRUN_VERSION " (Windows) - resumable build-and-test runs on a farm host\n"
    "\n"
    "  crun start LABEL SRC BUILD JOBS NICE [test args...]\n"
    "       Build SRC into BUILD and run the tests in the background. NICE 0 is a foreground run: only\n"
    "       one at a time (REFUSED otherwise), and it preempts background runs. NICE > 0 is a background\n"
    "       run (below normal priority for 1-9, idle for 10+), preempted by a foreground start and\n"
    "       resumed automatically when that one ends.\n"
    "  crun submit LABEL COMMIT JOBS NICE [test args...]\n"
    "       Read a tar of the sources on stdin (git archive), unpack it to WORK/LABEL/src (replacing an\n"
    "       older copy) and start the run with BUILD = WORK/LABEL/build. Records COMMIT with the run.\n"
    "  crun queue AFTER LABEL SRC BUILD JOBS NICE [test args...]\n"
    "       Like start, but the run starts only when run AFTER is DONE (any result). State: QUEUED.\n"
    "  crun status LABEL [N]   status file, the state, and the last N log lines (default 25)\n"
    "  crun wait LABEL         blocks up to 9 minutes; returns early when the run is DONE or DIED\n"
    "  crun stop [LABEL]       stops the run (default: the live foreground run); it is not resumed\n"
    "  crun resume LABEL       continues a DIED or PREEMPTED run (ctest: only tests without a result)\n"
    "  crun boot               resumes every unfinished run after a reboot (called by the boot task)\n"
    "  crun list               every run and its state\n"
    "  crun active             the label of the live foreground run, if any\n"
    "  crun json               one JSON object: host, load, threads, memory, temperature, newest 20 runs\n"
    "  crun pack LABEL         a tar of the run's files (status, log, build log) on stdout\n"
    "  crun bench [--force]    host speed scores (1 core, all threads, compiles/min) to RUNS/bench.json;\n"
    "                          refuses while a run is live (unless --force). CRUN_BENCH_THREADS caps threads\n"
    "  crun tail LABEL [N]     the status file and the last N (200) log lines (for the monitor)\n"
    "  crun archive LABEL...   moves finished runs' files to RUNS/archive (for the monitor's Purge)\n"
    "  crun install [--dry-run] [--logon]   register `crun boot` with Task Scheduler (at startup)\n"
    "  crun uninstall [--dry-run]           remove that task\n"
    "  crun --version\n"
    "\n"
    "Commands: BUILD_CMD and TEST_CMD, from (first found) the environment of start/submit/queue as\n"
    "CRUN_BUILD_CMD / CRUN_TEST_CMD (shell: CRUN_SHELL), a file .crun.conf at the top of SRC\n"
    "(WIN_BUILD_CMD / WIN_TEST_CMD in the host's SHELL; else BUILD_CMD / TEST_CMD in bash, as they are\n"
    "sh commands), crun.conf next to crun.exe (WIN_BUILD_CMD or BUILD_CMD, in SHELL), the default\n"
    "(CMake). SHELL: cmd (default: cmd.exe /d /s /c), powershell, pwsh, bash, or a path to one. They\n"
    "run in BUILD and see %SRC% %BUILD% %JOBS% %LABEL% and the test args as %CRUN_ARGS% (PowerShell:\n"
    "also $CrunArgs; bash: \"$@\"). The commands are saved with the run, so a resume uses the same ones.\n"
    "Empty TEST_CMD (the default) means ctest, with checkpoints: a test that has a result line in\n"
    "LABEL.log is never run again; a resume rebuilds (a no-op if nothing changed) and runs the rest.\n"
    "A TEST_CMD is one unit: a resume runs the whole command again.\n"
    "Liveness: LABEL.pid holds \"pid boot_id creation_time\"; a run without DONE whose process is gone,\n"
    "or that was started in an earlier boot, is DIED. Settings: crun.conf next to crun.exe (optional).\n";

// ------------------------------------------------------------------ strings

std::wstring W(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}

std::string U(const std::wstring &w)
{
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), &s[0], n, nullptr, nullptr);
    return s;
}

std::string lower(std::string s)
{
    for (char &c : s) c = char(tolower((unsigned char)c));
    return s;
}

bool startsWith(const std::string &s, const std::string &p) { return s.compare(0, p.size(), p) == 0; }
bool endsWith(const std::string &s, const std::string &p)
{
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::string trimRight(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    return s;
}

// Lines of a text: split at \n, a trailing \r dropped, no empty last element after a final \n.
std::vector<std::string> lines(const std::string &t)
{
    std::vector<std::string> v;
    size_t b = 0;
    while (b < t.size()) {
        size_t e = t.find('\n', b);
        if (e == std::string::npos) e = t.size();
        std::string l = t.substr(b, e - b);
        if (!l.empty() && l.back() == '\r') l.pop_back();
        v.push_back(l);
        b = e + 1;
    }
    return v;
}

std::vector<std::string> words(const std::string &s)
{
    std::vector<std::string> v;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
        size_t b = i;
        while (i < s.size() && s[i] != ' ' && s[i] != '\t') ++i;
        if (i > b) v.push_back(s.substr(b, i - b));
    }
    return v;
}

std::string join(const std::vector<std::string> &v, const std::string &sep)
{
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) r += (i ? sep : "") + v[i];
    return r;
}

bool isNumber(const std::string &s)
{
    if (s.empty()) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}

// One argument quoted for CommandLineToArgvW / the MSVC runtime.
std::wstring quoteArg(const std::wstring &a, bool force = false)
{
    if (!force && !a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring r = L"\"";
    for (size_t i = 0;; ++i) {
        size_t nb = 0;
        while (i < a.size() && a[i] == L'\\') { ++i; ++nb; }
        if (i == a.size()) { r.append(nb * 2, L'\\'); break; }
        if (a[i] == L'"') { r.append(nb * 2 + 1, L'\\'); r.push_back(L'"'); }
        else { r.append(nb, L'\\'); r.push_back(a[i]); }
    }
    r.push_back(L'"');
    return r;
}

// An argument for %CRUN_ARGS% in cmd.exe: quoted if it has a space or a character cmd would act on.
std::string cmdArg(const std::string &a)
{
    if (!a.empty() && a.find_first_of(" \t\"&|<>^()%!,;=") == std::string::npos) return a;
    return U(quoteArg(W(a), true));
}

std::string base64(const unsigned char *p, size_t n)
{
    static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string r;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = unsigned(p[i]) << 16 | (i + 1 < n ? unsigned(p[i + 1]) << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        r += t[v >> 18 & 63];
        r += t[v >> 12 & 63];
        r += i + 1 < n ? t[v >> 6 & 63] : '=';
        r += i + 2 < n ? t[v & 63] : '=';
    }
    return r;
}

std::string envGet(const char *name)
{
    std::wstring n = W(name);
    DWORD sz = GetEnvironmentVariableW(n.c_str(), nullptr, 0);
    if (!sz) return std::string();
    std::wstring v(sz, L'\0');
    DWORD got = GetEnvironmentVariableW(n.c_str(), &v[0], sz);
    v.resize(got);
    return U(v);
}
bool envHas(const std::string &name) { return GetEnvironmentVariableW(W(name).c_str(), nullptr, 0) > 0; }
void envSet(const std::string &name, const std::string &v) { SetEnvironmentVariableW(W(name).c_str(), W(v).c_str()); }

// ------------------------------------------------------------------ output, errors

struct Die {
    std::string msg;
    int code;
};
[[noreturn]] void die(const std::string &m, int code = 2) { throw Die{m, code}; }

void writeHandle(HANDLE h, const std::string &s)
{
    if (!h || h == INVALID_HANDLE_VALUE || s.empty()) return;
    DWORD mode;
    if (GetConsoleMode(h, &mode)) {   // a console: UTF-16, so non-ASCII shows right
        std::wstring w = W(s);
        DWORD n;
        WriteConsoleW(h, w.data(), DWORD(w.size()), &n, nullptr);
        return;
    }
    size_t off = 0;
    while (off < s.size()) {
        DWORD n = 0;
        if (!WriteFile(h, s.data() + off, DWORD(std::min<size_t>(s.size() - off, 1 << 20)), &n, nullptr) || !n) return;
        off += n;
    }
}
void out(const std::string &s) { writeHandle(GetStdHandle(STD_OUTPUT_HANDLE), s); }
void err(const std::string &s) { writeHandle(GetStdHandle(STD_ERROR_HANDLE), s); }

// ------------------------------------------------------------------ files

// A path for the wide Win32 file functions: absolute paths get the \\?\ prefix (no MAX_PATH limit).
std::wstring lp(const std::string &p)
{
    std::wstring w = W(p);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    if (w.size() >= 3 && w[1] == L':' && w[2] == L'\\') return L"\\\\?\\" + w;
    if (w.size() >= 2 && w[0] == L'\\' && w[1] == L'\\' && (w.size() < 3 || w[2] != L'?'))
        return L"\\\\?\\UNC\\" + w.substr(2);
    return w;
}

// Absolute path with forward slashes, no trailing slash (except a drive root).
std::string absPath(const std::string &p)
{
    std::wstring w = W(p);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    DWORD n = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (n) {
        std::wstring r(n, L'\0');
        DWORD got = GetFullPathNameW(w.c_str(), n, &r[0], nullptr);
        r.resize(got);
        w = r;
    }
    std::string s = U(w);
    std::replace(s.begin(), s.end(), '\\', '/');
    while (s.size() > 3 && s.back() == '/') s.pop_back();
    return s;
}

const DWORD SHARE_ALL = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool readFile(const std::string &path, std::string &data)
{
    data.clear();
    HANDLE h = CreateFileW(lp(path).c_str(), GENERIC_READ, SHARE_ALL, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[65536];
    DWORD n;
    while (ReadFile(h, buf, sizeof buf, &n, nullptr) && n) data.append(buf, n);
    CloseHandle(h);
    return true;
}
std::string slurp(const std::string &path)
{
    std::string d;
    readFile(path, d);
    return d;
}
bool writeFile(const std::string &path, const std::string &data)
{
    HANDLE h = CreateFileW(lp(path).c_str(), GENERIC_WRITE, SHARE_ALL, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n;
    bool ok = data.empty() || WriteFile(h, data.data(), DWORD(data.size()), &n, nullptr);
    CloseHandle(h);
    return ok;
}
// An append-only handle (FILE_APPEND_DATA: every write goes to the end, also from several processes).
HANDLE openAppend(const std::string &path, bool inherit)
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, inherit ? TRUE : FALSE};
    return CreateFileW(lp(path).c_str(), FILE_APPEND_DATA | SYNCHRONIZE, SHARE_ALL, &sa, OPEN_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL, nullptr);
}
// The output handle of a build or test command: write access positioned at the end (msys/Git bash
// cannot write to an append-only handle). Its processes share one synchronous file object, so their
// writes are serialized and never overwrite each other.
HANDLE openOutput(const std::string &path)
{
    HANDLE h = CreateFileW(lp(path).c_str(), GENERIC_WRITE, SHARE_ALL, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) SetFilePointer(h, 0, nullptr, FILE_END);
    return h;
}
void appendFile(const std::string &path, const std::string &data)
{
    HANDLE h = openAppend(path, false);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(h, data.data(), DWORD(data.size()), &n, nullptr);
    CloseHandle(h);
}
DWORD attrs(const std::string &p) { return GetFileAttributesW(lp(p).c_str()); }
bool exists(const std::string &p) { return attrs(p) != INVALID_FILE_ATTRIBUTES; }
bool isFile(const std::string &p)
{
    DWORD a = attrs(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
bool isDir(const std::string &p)
{
    DWORD a = attrs(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
void removeFile(const std::string &p)
{
    std::wstring w = lp(p);
    if (!DeleteFileW(w.c_str()) && GetLastError() == ERROR_ACCESS_DENIED) {
        SetFileAttributesW(w.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(w.c_str());
    }
}
bool mkdirs(const std::string &p)
{
    if (p.empty() || isDir(p)) return true;
    size_t s = p.find_last_of('/');
    if (s != std::string::npos && s > 2) mkdirs(p.substr(0, s));
    return CreateDirectoryW(lp(p).c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}
std::vector<std::pair<std::string, bool>> listDir(const std::string &dir)   // name, is directory
{
    std::vector<std::pair<std::string, bool>> v;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((lp(dir) + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return v;
    do {
        std::wstring n = fd.cFileName;
        if (n == L"." || n == L"..") continue;
        // a directory link (junction) is removed as a link, never followed
        bool d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
        v.push_back({U(n), d});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return v;
}
bool rmTree(const std::string &p)
{
    DWORD a = attrs(p);
    if (a == INVALID_FILE_ATTRIBUTES) return true;
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { removeFile(p); return !exists(p); }
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT))
        for (auto &e : listDir(p)) {
            std::string c = p + "/" + e.first;
            if (e.second) rmTree(c);
            else if (isDir(c)) RemoveDirectoryW(lp(c).c_str());   // a directory link
            else removeFile(c);
        }
    std::wstring w = lp(p);
    SetFileAttributesW(w.c_str(), FILE_ATTRIBUTE_NORMAL);
    for (int i = 0; i < 20; ++i) {   // a virus scanner or indexer may hold a handle briefly
        if (RemoveDirectoryW(w.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        Sleep(100);
    }
    return false;
}
uint64_t mtimeOf(const std::string &p)
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(lp(p).c_str(), GetFileExInfoStandard, &d)) return 0;
    return uint64_t(d.ftLastWriteTime.dwHighDateTime) << 32 | d.ftLastWriteTime.dwLowDateTime;
}

// ------------------------------------------------------------------ time

uint64_t fileTimeNow()
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return uint64_t(ft.dwHighDateTime) << 32 | ft.dwLowDateTime;
}
int64_t epochNow() { return int64_t(fileTimeNow() / 10000000ULL) - 11644473600LL; }
std::string isoOf(int64_t ep)
{
    uint64_t ft = uint64_t(ep + 11644473600LL) * 10000000ULL;
    FILETIME f{DWORD(ft), DWORD(ft >> 32)};
    SYSTEMTIME st;
    FileTimeToSystemTime(&f, &st);
    char b[32];
    snprintf(b, sizeof b, "%04u-%02u-%02uT%02u:%02u:%02uZ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}
std::string nowIso() { return isoOf(epochNow()); }
// YYYY-MM-DDThh:mm:ss... to epoch seconds; -1 if it is not one
int64_t isoEpoch(const std::string &t)
{
    if (t.size() < 19 || t[4] != '-' || t[7] != '-' || t[10] != 'T' || t[13] != ':' || t[16] != ':') return -1;
    for (int i : {0, 1, 2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18})
        if (t[i] < '0' || t[i] > '9') return -1;
    auto num = [&](int b, int n) { return std::stoi(t.substr(b, n)); };
    int64_t y = num(0, 4), m = num(5, 2), d = num(8, 2);
    if (m > 2) m -= 3; else { m += 9; y -= 1; }
    int64_t era = y / 400, yoe = y - era * 400;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + (153 * m + 2) / 5 + d - 1;
    return (era * 146097 + doe - 719468) * 86400 + num(11, 2) * 3600 + num(14, 2) * 60 + num(17, 2);
}

// ------------------------------------------------------------------ settings

std::string g_exe, g_exeDir, g_runs, g_work, g_boot, g_cmakeArgs, g_shell = "cmd", g_ctestArgs = "-C Release", g_tar;
std::string g_buildCmd, g_testCmd;   // from crun.conf (WIN_* preferred)
int g_queuePoll = 30;

// A crun.conf / .crun.conf in sh assignment syntax: [export] KEY=VALUE, VALUE 'literal', "with
// $VAR / ${VAR} / %VAR%" or bare (expanded too, up to a blank). Other lines are ignored. Returns the
// keys; with applyEnv, an exported key or one already in the environment (PATH...) is set there too.
std::map<std::string, std::string> parseConf(const std::string &text, bool applyEnv)
{
    std::map<std::string, std::string> vars;
    auto lookup = [&](const std::string &n) -> std::string {
        auto it = vars.find(n);
        if (it != vars.end()) return it->second;
        if (envHas(n)) return envGet(n.c_str());
        if (n == "HOME") return envGet("USERPROFILE");
        return std::string();
    };
    auto isNameChar = [](char c, bool first) { return c == '_' || isalpha((unsigned char)c) || (!first && isdigit((unsigned char)c)); };
    for (std::string l : lines(text)) {
        size_t i = 0;
        while (i < l.size() && (l[i] == ' ' || l[i] == '\t')) ++i;
        bool exp = false;
        if (l.compare(i, 7, "export ") == 0) {
            exp = true;
            i += 7;
            while (i < l.size() && l[i] == ' ') ++i;
        }
        size_t nb = i;
        if (i >= l.size() || !isNameChar(l[i], true)) continue;
        while (i < l.size() && isNameChar(l[i], false)) ++i;
        if (i >= l.size() || l[i] != '=') continue;
        std::string name = l.substr(nb, i - nb), val;
        ++i;
        auto expandDollar = [&](size_t &k) {   // at '$'
            if (k + 1 < l.size() && l[k + 1] == '{') {
                size_t e = l.find('}', k + 2);
                if (e != std::string::npos) { val += lookup(l.substr(k + 2, e - k - 2)); k = e + 1; return; }
            }
            size_t s = k + 1, e = s;
            while (e < l.size() && isNameChar(l[e], e == s)) ++e;
            if (e == s) { val += '$'; ++k; return; }
            val += lookup(l.substr(s, e - s));
            k = e;
        };
        auto expandPercent = [&](size_t &k) {   // at '%'
            size_t e = l.find('%', k + 1);
            std::string n = e == std::string::npos ? std::string() : l.substr(k + 1, e - k - 1);
            bool ok = !n.empty() && std::all_of(n.begin(), n.end(), [&](char c) { return isNameChar(c, false) || c == '('; });
            if (ok && envHas(n)) { val += envGet(n.c_str()); k = e + 1; }
            else { val += '%'; ++k; }
        };
        while (i < l.size() && l[i] != ' ' && l[i] != '\t' && l[i] != ';') {
            char c = l[i];
            if (c == '\'') {
                size_t e = l.find('\'', i + 1);
                if (e == std::string::npos) e = l.size();
                val += l.substr(i + 1, e - i - 1);
                i = e + 1;
            } else if (c == '"') {
                ++i;
                while (i < l.size() && l[i] != '"') {
                    if (l[i] == '\\' && i + 1 < l.size() && strchr("\"$`\\", l[i + 1])) { val += l[i + 1]; i += 2; }
                    else if (l[i] == '$') expandDollar(i);
                    else if (l[i] == '%') expandPercent(i);
                    else val += l[i++];
                }
                ++i;
            } else if (c == '\\' && i + 1 < l.size() && strchr("\"$`' ", l[i + 1])) {
                val += l[i + 1];
                i += 2;
            } else if (c == '$') expandDollar(i);
            else if (c == '%') expandPercent(i);
            else val += l[i++];
        }
        vars[name] = val;
        if (applyEnv && (exp || envHas(name))) envSet(name, val);
    }
    return vars;
}

void loadSettings()
{
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(nullptr, buf, 32768);
    g_exe = U(std::wstring(buf, n));
    std::string fwd = g_exe;
    std::replace(fwd.begin(), fwd.end(), '\\', '/');
    g_exeDir = fwd.substr(0, fwd.find_last_of('/'));
    std::string home = envGet("USERPROFILE");
    std::replace(home.begin(), home.end(), '\\', '/');
    g_runs = home + "/farm/runs";
    g_work = home + "/farm/work";
    std::string sysdir = envGet("SystemRoot");
    g_tar = (sysdir.empty() ? std::string("C:/Windows") : sysdir) + "/System32/tar.exe";
    std::string text;
    if (readFile(g_exeDir + "/crun.conf", text)) {
        auto v = parseConf(text, true);
        auto get = [&](const char *k, std::string &dst) { auto it = v.find(k); if (it != v.end()) dst = it->second; };
        get("RUNS", g_runs);
        get("WORK", g_work);
        get("CMAKE_ARGS", g_cmakeArgs);
        get("SHELL", g_shell);
        get("CTEST_ARGS", g_ctestArgs);
        get("TAR", g_tar);
        get("BUILD_CMD", g_buildCmd);
        get("TEST_CMD", g_testCmd);
        std::string wb, wt, qp;
        get("WIN_BUILD_CMD", wb);
        get("WIN_TEST_CMD", wt);
        if (!wb.empty()) g_buildCmd = wb;
        if (!wt.empty()) g_testCmd = wt;
        get("QUEUE_POLL_S", qp);
        if (isNumber(qp) && std::stoi(qp) > 0) g_queuePoll = std::stoi(qp);
    }
    if (g_shell.empty()) g_shell = "cmd";
    g_runs = absPath(g_runs);
    g_work = absPath(g_work);
    envSet("CMAKE_ARGS", g_cmakeArgs);
    mkdirs(g_runs);
}

// Boot id: Windows' boot counter (registry), else the boot time to the minute. Stable within a boot.
std::string bootId()
{
    DWORD v = 0, sz = sizeof v;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management\\PrefetchParameters",
                     L"BootId", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS)
        return std::to_string(v);
    int64_t bt = epochNow() - int64_t(GetTickCount64() / 1000);
    return "t" + std::to_string((bt + 30) / 60 * 60);
}

// ------------------------------------------------------------------ processes

uint64_t creationTime(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(h, &c, &e, &k, &u)) return 0;
    return uint64_t(c.dwHighDateTime) << 32 | c.dwLowDateTime;
}

// Process pid's creation time from the system process list (needs no access to the process);
// 0 if there is no such process.
uint64_t creationTimeFromList(DWORD pid)
{
    struct UStr { USHORT Length, MaximumLength; PWSTR Buffer; };
    struct Spi {   // SYSTEM_PROCESS_INFORMATION, the leading fields
        ULONG NextEntryOffset, NumberOfThreads;
        LARGE_INTEGER WorkingSetPrivateSize;
        ULONG HardFaultCount, NumberOfThreadsHighWatermark;
        ULONGLONG CycleTime;
        LARGE_INTEGER CreateTime, UserTime, KernelTime;
        UStr ImageName;
        LONG BasePriority;
        HANDLE UniqueProcessId;
    };
    typedef LONG(NTAPI * Nqsi)(ULONG, PVOID, ULONG, PULONG);
    static Nqsi f = reinterpret_cast<Nqsi>(reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));
    if (!f) return 0;
    std::vector<unsigned char> buf(1 << 20);
    ULONG need = 0;
    LONG st;
    while ((st = f(5 /* SystemProcessInformation */, buf.data(), ULONG(buf.size()), &need)) == LONG(0xC0000004))
        buf.resize(std::max<size_t>(need + 65536, buf.size() * 2));
    if (st < 0) return 0;
    for (size_t off = 0;;) {
        const Spi *p = reinterpret_cast<const Spi *>(buf.data() + off);
        if (DWORD(uintptr_t(p->UniqueProcessId)) == pid) return uint64_t(p->CreateTime.QuadPart);
        if (!p->NextEntryOffset) break;
        off += p->NextEntryOffset;
    }
    return 0;
}

// true if process pid exists and (when ctime != 0) was created at ctime: pids are reused quickly.
bool processAlive(DWORD pid, uint64_t ctime)
{
    if (!pid) return false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!h) h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h) {
        DWORD code = 0;
        bool running = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
        if (running && WaitForSingleObject(h, 0) == WAIT_OBJECT_0) running = false;
        uint64_t c = creationTime(h);
        CloseHandle(h);
        return running && (!ctime || c == ctime);
    }
    if (GetLastError() != ERROR_ACCESS_DENIED) return false;
    uint64_t c = creationTimeFromList(pid);   // another user's process, or a protected one
    return c && (!ctime || c == ctime);
}

HANDLE nulHandle()
{
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    return CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
}

const DWORD NOT_STARTED = 9009;   // cmd.exe's exit code for "not recognized"

// Runs a command line with the given standard handles (duplicated as inheritable; only they are
// inherited), in job (if any), and waits. capture: stdout and stderr are collected instead.
DWORD runProc(const std::wstring &cmdline, const std::string &cwd, HANDLE in, HANDLE outH, HANDLE errH,
              HANDLE job, std::string *capture = nullptr, std::string *whyNot = nullptr)
{
    HANDLE self = GetCurrentProcess();
    std::vector<HANDLE> owned;
    auto dupInherit = [&](HANDLE h) -> HANDLE {
        if (!h || h == INVALID_HANDLE_VALUE) return nullptr;
        HANDLE d = nullptr;
        if (!DuplicateHandle(self, h, self, &d, 0, TRUE, DUPLICATE_SAME_ACCESS)) return nullptr;
        owned.push_back(d);
        return d;
    };
    HANDLE readPipe = nullptr, hin, hout, herr;
    hin = dupInherit(in);
    if (!hin) { hin = nulHandle(); owned.push_back(hin); }
    if (capture) {
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE w;
        CreatePipe(&readPipe, &w, &sa, 0);
        SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
        owned.push_back(w);
        hout = herr = w;
    } else {
        hout = dupInherit(outH);
        herr = errH == outH ? hout : dupInherit(errH);
        if (!hout) { hout = nulHandle(); owned.push_back(hout); }
        if (!herr) herr = hout;
    }
    std::vector<HANDLE> list = {hin};
    if (std::find(list.begin(), list.end(), hout) == list.end()) list.push_back(hout);
    if (std::find(list.begin(), list.end(), herr) == list.end()) list.push_back(herr);
    SIZE_T asz = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &asz);
    std::vector<unsigned char> abuf(asz);
    auto *al = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(abuf.data());
    InitializeProcThreadAttributeList(al, 1, 0, &asz);
    UpdateProcThreadAttribute(al, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list.data(), list.size() * sizeof(HANDLE), nullptr, nullptr);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = hin;
    si.StartupInfo.hStdOutput = hout;
    si.StartupInfo.hStdError = herr;
    si.lpAttributeList = al;
    PROCESS_INFORMATION pi{};
    std::wstring cl = cmdline, wcwd = W(cwd);
    std::replace(wcwd.begin(), wcwd.end(), L'/', L'\\');
    BOOL ok = CreateProcessW(nullptr, &cl[0], nullptr, nullptr, TRUE,
                             CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                             nullptr, cwd.empty() ? nullptr : wcwd.c_str(), &si.StartupInfo, &pi);
    DWORD le = GetLastError();
    DeleteProcThreadAttributeList(al);
    for (HANDLE h : owned) CloseHandle(h);
    if (!ok) {
        if (readPipe) CloseHandle(readPipe);
        if (whyNot) {
            wchar_t *msg = nullptr;
            FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, le, 0,
                           reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
            *whyNot = "crun: cannot start " + U(cmdline) + ": " + (msg ? trimRight(U(msg)) : std::to_string(le)) + "\n";
            if (msg) LocalFree(msg);
        }
        return NOT_STARTED;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    if (readPipe) {
        char buf[65536];
        DWORD n;
        while (ReadFile(readPipe, buf, sizeof buf, &n, nullptr) && n) capture->append(buf, n);
        CloseHandle(readPipe);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code;
}

// ------------------------------------------------------------------ shells

std::string sysDir()
{
    wchar_t b[MAX_PATH];
    UINT n = GetSystemDirectoryW(b, MAX_PATH);
    return U(std::wstring(b, n));
}

std::string findBash()
{
    for (const char *v : {"ProgramW6432", "ProgramFiles", "LOCALAPPDATA"}) {
        std::string base = envGet(v);
        if (base.empty()) continue;
        for (const char *sub : {"/Git/bin/bash.exe", "/Programs/Git/bin/bash.exe"})
            if (isFile(base + sub)) return base + sub;
    }
    wchar_t b[MAX_PATH];
    if (SearchPathW(nullptr, L"bash.exe", nullptr, MAX_PATH, b, nullptr)) {
        std::string p = U(b);
        if (lower(p).find("\\system32\\") == std::string::npos) return p;   // not the WSL launcher
    }
    return "bash.exe";
}

enum class ShellKind { Cmd, PowerShell, Bash };
ShellKind shellKind(const std::string &shell)
{
    std::string s = lower(shell);
    std::replace(s.begin(), s.end(), '\\', '/');
    std::string base = s.substr(s.find_last_of('/') == std::string::npos ? 0 : s.find_last_of('/') + 1);
    if (endsWith(base, ".exe")) base.resize(base.size() - 4);
    if (base == "powershell" || base == "pwsh") return ShellKind::PowerShell;
    if (base == "bash" || base == "sh") return ShellKind::Bash;
    return ShellKind::Cmd;
}

// The command line that runs cmd in shell with the test args.
std::wstring shellCommandLine(const std::string &shell, const std::string &cmd, const std::vector<std::string> &args)
{
    bool isPath = shell.find_first_of("/\\") != std::string::npos;
    switch (shellKind(shell)) {
    case ShellKind::PowerShell: {
        std::string exe = isPath ? shell : (lower(shell).find("pwsh") == 0 ? "pwsh.exe" : "powershell.exe");
        std::string a;
        for (size_t i = 0; i < args.size(); ++i) {
            std::string q = args[i];
            for (size_t p = 0; (p = q.find('\'', p)) != std::string::npos; p += 2) q.insert(p, "'");
            a += (i ? "," : "") + ("'" + q + "'");
        }
        std::string script = "$ProgressPreference = 'SilentlyContinue'\n$CrunArgs = @(" + a + ")\n$global:LASTEXITCODE = 0\n" + cmd +
                             "\nif (-not $?) { if ($LASTEXITCODE) { exit $LASTEXITCODE }; exit 1 }\nexit $LASTEXITCODE\n";
        std::wstring ws = W(script);
        std::string b64 = base64(reinterpret_cast<const unsigned char *>(ws.data()), ws.size() * 2);
        return quoteArg(W(exe)) + L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -EncodedCommand " + W(b64);
    }
    case ShellKind::Bash: {
        std::string exe = isPath ? shell : findBash();
        std::wstring r = quoteArg(W(exe)) + L" -c " + quoteArg(W(cmd), true) + L" bash";
        for (const std::string &x : args) r += L" " + quoteArg(W(x), true);
        return r;
    }
    default: {
        std::string exe = isPath ? shell : envGet("ComSpec");
        if (exe.empty()) exe = sysDir() + "\\cmd.exe";
        return quoteArg(W(exe)) + L" /d /s /c \"" + W(cmd) + L"\"";
    }
    }
}

std::string defaultBuildCmd(const std::string &shell)
{
    std::string ca = g_cmakeArgs.empty() ? "" : " " + g_cmakeArgs;
    switch (shellKind(shell)) {
    case ShellKind::PowerShell:
        return "cmake -S \"$env:SRC\" -B \"$env:BUILD\" -DCMAKE_BUILD_TYPE=Release" + ca +
               "; if ($LASTEXITCODE) { exit $LASTEXITCODE }; cmake --build \"$env:BUILD\" --config Release --parallel $env:JOBS";
    case ShellKind::Bash:
        return "cmake -S \"$SRC\" -B \"$BUILD\" -DCMAKE_BUILD_TYPE=Release" + ca + " && cmake --build \"$BUILD\" --config Release --parallel \"$JOBS\"";
    default:
        return "cmake -S \"%SRC%\" -B \"%BUILD%\" -DCMAKE_BUILD_TYPE=Release" + ca + " && cmake --build \"%BUILD%\" --config Release --parallel %JOBS%";
    }
}

// ------------------------------------------------------------------ run records

std::string P(const std::string &l, const char *ext) { return g_runs + "/" + l + "." + ext; }

void okLabel(const std::string &l)
{
    if (l.empty()) die("LABEL: letters, digits, _ . - only");
    for (char c : l)
        if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '-') die("LABEL: letters, digits, _ . - only");
}

std::string metaGet(const std::string &l, const std::string &key)
{
    for (const std::string &x : lines(slurp(P(l, "meta"))))
        if (startsWith(x, key + "=")) return x.substr(key.size() + 1);
    return std::string();
}
std::vector<std::string> statusLines(const std::string &l) { return lines(slurp(P(l, "status"))); }
std::string lastLine(const std::string &l)
{
    auto v = statusLines(l);
    return v.empty() ? std::string() : v.back();
}
bool isDone(const std::string &l)
{
    for (const std::string &x : statusLines(l))
        if (startsWith(x, "DONE")) return true;
    return false;
}

struct PidRec {
    DWORD pid = 0;
    std::string boot;
    uint64_t ctime = 0;
};
PidRec readPid(const std::string &l)
{
    PidRec r;
    auto w = words(trimRight(slurp(P(l, "pid"))));
    if (w.size() >= 1 && isNumber(w[0])) r.pid = DWORD(std::stoul(w[0]));
    if (w.size() >= 2) r.boot = w[1];
    if (w.size() >= 3 && isNumber(w[2])) r.ctime = std::stoull(w[2]);
    return r;
}
void writePid(const std::string &l, DWORD pid, uint64_t ctime)
{
    writeFile(P(l, "pid"), std::to_string(pid) + " " + g_boot + " " + std::to_string(ctime) + "\n");
}
bool alive(const std::string &l)
{
    if (!isFile(P(l, "pid"))) return false;
    PidRec r = readPid(l);
    return r.pid && r.boot == g_boot && processAlive(r.pid, r.ctime);
}
std::string state(const std::string &l)
{
    std::string done;
    for (const std::string &x : statusLines(l))
        if (startsWith(x, "DONE")) done = x;
    if (!done.empty()) return done;
    std::string last = lastLine(l);
    if (startsWith(last, "QUEUED")) return alive(l) ? "QUEUED" : "DIED";
    if (startsWith(last, "PREEMPTED")) return "PREEMPTED";
    return alive(l) ? "RUNNING" : "DIED";
}
std::vector<std::string> labels()
{
    std::vector<std::string> v;
    for (auto &e : listDir(g_runs)) {
        if (e.second || !endsWith(e.first, ".status")) continue;
        std::string l = e.first.substr(0, e.first.size() - 7);
        if (isFile(P(l, "meta"))) v.push_back(l);
    }
    std::sort(v.begin(), v.end());
    return v;
}
std::string liveForeground()
{
    for (const std::string &l : labels())
        if (state(l) == "RUNNING" && metaGet(l, "NICE") == "0") return l;
    return std::string();
}
void addStatus(const std::string &l, const std::string &line) { appendFile(P(l, "status"), line + "\n"); }

// Until the run process writes its own pid, this crun process stands in for it: so the run never
// looks DIED in the moment between a start/resumed line and the launch.
void holdPid(const std::string &l) { writePid(l, GetCurrentProcessId(), creationTime(GetCurrentProcess())); }

// Kills the run's worker; its job object (kill on close) takes the whole process tree with it.
void killRun(const std::string &l)
{
    PidRec r = readPid(l);
    if (!r.pid || r.boot != g_boot || !processAlive(r.pid, r.ctime)) return;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, r.pid);
    if (!h) return;
    if (!r.ctime || creationTime(h) == r.ctime) {
        TerminateProcess(h, 1);
        WaitForSingleObject(h, 10000);
        Sleep(300);   // the kernel ends the job's processes once the worker's handles are closed
    }
    CloseHandle(h);
}

// ------------------------------------------------------------------ detached start

// Win32_Process.Create: the new process is a child of the WMI service, outside the caller's job.
bool wmiCreate(const std::wstring &cmdline, const std::wstring &cwd, DWORD *pid)
{
    bool ok = false;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool uninit = SUCCEEDED(hr);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    IWbemLocator *loc = nullptr;
    IWbemServices *svc = nullptr;
    IWbemClassObject *cls = nullptr, *inDef = nullptr, *in = nullptr, *suCls = nullptr, *su = nullptr, *outp = nullptr;
    BSTR ns = SysAllocString(L"ROOT\\CIMV2"), cname = SysAllocString(L"Win32_Process"), mname = SysAllocString(L"Create"),
         suname = SysAllocString(L"Win32_ProcessStartup");
    VARIANT v;
    do {
        if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, reinterpret_cast<void **>(&loc)))) break;
        if (FAILED(loc->ConnectServer(ns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc))) break;
        CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
        if (FAILED(svc->GetObject(cname, 0, nullptr, &cls, nullptr))) break;
        if (FAILED(cls->GetMethod(mname, 0, &inDef, nullptr)) || FAILED(inDef->SpawnInstance(0, &in))) break;
        VariantInit(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(cmdline.c_str());
        in->Put(L"CommandLine", 0, &v, 0);
        VariantClear(&v);
        v.vt = VT_BSTR;
        v.bstrVal = SysAllocString(cwd.c_str());
        in->Put(L"CurrentDirectory", 0, &v, 0);
        VariantClear(&v);
        if (SUCCEEDED(svc->GetObject(suname, 0, nullptr, &suCls, nullptr)) && SUCCEEDED(suCls->SpawnInstance(0, &su))) {
            v.vt = VT_I4;
            v.lVal = SW_HIDE;
            su->Put(L"ShowWindow", 0, &v, 0);
            v.lVal = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP;
            su->Put(L"CreateFlags", 0, &v, 0);
            v.vt = VT_UNKNOWN;
            v.punkVal = su;
            in->Put(L"ProcessStartupInformation", 0, &v, 0);
        }
        if (FAILED(svc->ExecMethod(cname, mname, 0, nullptr, in, &outp, nullptr)) || !outp) break;
        VariantInit(&v);
        if (FAILED(outp->Get(L"ReturnValue", 0, &v, nullptr, nullptr)) || v.vt != VT_I4 || v.lVal != 0) break;
        VariantClear(&v);
        if (SUCCEEDED(outp->Get(L"ProcessId", 0, &v, nullptr, nullptr)) && (v.vt == VT_I4 || v.vt == VT_UI4)) *pid = DWORD(v.lVal);
        VariantClear(&v);
        ok = true;
    } while (false);
    for (IUnknown *p : std::initializer_list<IUnknown *>{outp, su, suCls, in, inDef, cls, svc, loc})
        if (p) p->Release();
    SysFreeString(ns);
    SysFreeString(cname);
    SysFreeString(mname);
    SysFreeString(suname);
    if (uninit) CoUninitialize();
    return ok;
}

// Starts "crun.exe MODE LABEL" so that it outlives this process and the ssh session's job object:
// CreateProcess with CREATE_BREAKAWAY_FROM_JOB; if the job does not allow that, Win32_Process.Create
// (WMI); last, a plain child (dies with the session). CRUN_LAUNCH=breakaway|wmi|plain forces one.
// Writes the pid file at once (the worker rewrites it), so a status check never sees a gap.
void launch(const std::string &mode, const std::string &l)
{
    std::wstring cl = quoteArg(W(g_exe)) + L" " + W(mode) + L" " + W(l);
    std::wstring cwd = W(g_runs);
    std::replace(cwd.begin(), cwd.end(), L'/', L'\\');
    std::string force = lower(envGet("CRUN_LAUNCH"));
    DWORD pid = 0;
    uint64_t ctime = 0;
    std::string how;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const DWORD base = CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | NORMAL_PRIORITY_CLASS;
    if (force.empty() || force == "breakaway") {
        std::wstring c = cl;
        if (CreateProcessW(W(g_exe).c_str(), &c[0], nullptr, nullptr, FALSE, base | CREATE_BREAKAWAY_FROM_JOB, nullptr, cwd.c_str(), &si, &pi)) {
            pid = pi.dwProcessId;
            ctime = creationTime(pi.hProcess);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            how = "breakaway";
        }
    }
    if (!pid && (force.empty() || force == "wmi")) {
        BOOL inJob = FALSE;
        IsProcessInJob(GetCurrentProcess(), nullptr, &inJob);
        if ((inJob || force == "wmi") && wmiCreate(cl, cwd, &pid)) {
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (h) { ctime = creationTime(h); CloseHandle(h); }
            how = "wmi";
        }
    }
    if (!pid) {
        std::wstring c = cl;
        if (!CreateProcessW(W(g_exe).c_str(), &c[0], nullptr, nullptr, FALSE, base, nullptr, cwd.c_str(), &si, &pi))
            die("cannot start the run process (error " + std::to_string(GetLastError()) + ")");
        pid = pi.dwProcessId;
        ctime = creationTime(pi.hProcess);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        how = "plain";
        BOOL inJob = FALSE;
        IsProcessInJob(GetCurrentProcess(), nullptr, &inJob);
        if (inJob) err("crun: warning: could not leave this session's job object; the run may end with the session\n");
    }
    writePid(l, pid, ctime);
    if (!envGet("CRUN_DEBUG").empty()) err("crun: launched " + mode + " " + l + " pid " + std::to_string(pid) + " via " + how + "\n");
}

void preemptBackground()
{
    for (const std::string &l : labels())
        if (state(l) == "RUNNING" && metaGet(l, "NICE") != "0") {
            killRun(l);
            addStatus(l, "PREEMPTED " + nowIso());
        }
}

// ------------------------------------------------------------------ prepare, begin

struct Cmds {
    std::string build, test, buildShell, testShell;
};

// Resolves the commands and their shells (see the usage text for the order).
Cmds resolveCommands(const std::string &src)
{
    Cmds c{g_buildCmd, g_testCmd, g_shell, g_shell};
    std::string text;
    if (readFile(src + "/.crun.conf", text)) {
        auto v = parseConf(text, false);
        auto get = [&](const char *k) { auto it = v.find(k); return it == v.end() ? std::string() : it->second; };
        std::string psh = get("SHELL").empty() ? g_shell : get("SHELL");
        if (!get("WIN_BUILD_CMD").empty()) { c.build = get("WIN_BUILD_CMD"); c.buildShell = psh; }
        else if (!get("BUILD_CMD").empty()) { c.build = get("BUILD_CMD"); c.buildShell = "bash"; }
        if (!get("WIN_TEST_CMD").empty()) { c.test = get("WIN_TEST_CMD"); c.testShell = psh; }
        else if (!get("TEST_CMD").empty()) { c.test = get("TEST_CMD"); c.testShell = "bash"; }
    }
    std::string esh = envGet("CRUN_SHELL");
    if (!envGet("CRUN_BUILD_CMD").empty()) { c.build = envGet("CRUN_BUILD_CMD"); c.buildShell = esh.empty() ? g_shell : esh; }
    if (!envGet("CRUN_TEST_CMD").empty()) { c.test = envGet("CRUN_TEST_CMD"); c.testShell = esh.empty() ? g_shell : esh; }
    if (c.build.empty()) c.build = defaultBuildCmd(c.buildShell);
    return c;
}

// Writes the run files (meta, args, commands); no start.
void prepare(const std::string &l, const std::string &src, const std::string &build, const std::string &jobs,
             const std::string &nice, const std::vector<std::string> &args, const std::string &commit, const std::string &after)
{
    if (!isNumber(jobs)) die("JOBS: a number");
    if (!isNumber(nice)) die("NICE: a number, 0 = foreground");
    if (isFile(P(l, "status")) && !isDone(l) && alive(l)) die("REFUSED: '" + l + "' is live; stop it first");
    for (const char *e : {"status", "log", "build.log", "pid", "args", "meta", "build_cmd", "test_cmd"}) removeFile(P(l, e));
    holdPid(l);
    Cmds c = resolveCommands(src);
    writeFile(P(l, "build_cmd"), c.build + "\n");
    writeFile(P(l, "test_cmd"), c.test + "\n");
    writeFile(P(l, "meta"), "SRC=" + src + "\nBUILD=" + build + "\nJOBS=" + jobs + "\nNICE=" + nice + "\nCOMMIT=" + commit +
                                "\nAFTER=" + after + "\nBUILD_SHELL=" + c.buildShell + "\nTEST_SHELL=" + c.testShell + "\n");
    std::string a;
    for (const std::string &x : args) a += x + "\n";
    writeFile(P(l, "args"), a);
    writeFile(P(l, "status"), "start " + nowIso() + " " + (c.test.empty() ? "ctest" : "cmd") + " " + join(args, " ") + "\n");
}

bool beginRun(const std::string &l)
{
    if (metaGet(l, "NICE") == "0") {
        std::string f = liveForeground();
        if (!f.empty() && f != l) {
            out("REFUSED: run '" + f + "' is still active; wait for it or stop it\n");
            return false;
        }
        preemptBackground();
    }
    launch("_run", l);
    Sleep(1000);
    return true;
}

void refuseIfForegroundBusy(const std::string &nice, const std::string &l)
{
    if (nice != "0") return;
    std::string f = liveForeground();
    if (!f.empty() && f != l) die("REFUSED: run '" + f + "' is still active; wait for it or stop it", 1);
}

// ------------------------------------------------------------------ ctest checkpoints

// The name in a ctest result line ("  1/3 Test  #1: name ......   Passed  0.1 sec"), using the last
// "Test +#N: " in the line. Empty if there is none.
std::string testNameAfterMarker(const std::string &x, size_t *after = nullptr)
{
    std::string name;
    for (size_t p = x.find("Test"); p != std::string::npos; p = x.find("Test", p + 1)) {
        size_t i = p + 4, s = i;
        while (i < x.size() && x[i] == ' ') ++i;
        if (i == s || i >= x.size() || x[i] != '#') continue;
        size_t d = ++i;
        while (i < x.size() && isdigit((unsigned char)x[i])) ++i;
        if (i == d || x.compare(i, 2, ": ") != 0) continue;
        i += 2;
        size_t nb = i;
        while (i < x.size() && x[i] != ' ') ++i;
        name = x.substr(nb, i - nb);
        if (after) *after = i;
    }
    return name;
}
bool okTestName(const std::string &n)
{
    if (n.empty()) return false;
    for (char c : n)
        if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '-') return false;
    return true;
}
// Test names with a result in the run's log (sorted, unique); failed: only the failed ones.
std::vector<std::string> resultTests(const std::string &l, bool failedOnly)
{
    std::set<std::string> s;
    for (const std::string &x : lines(slurp(P(l, "log")))) {
        if (x.find("Not Run") != std::string::npos) continue;
        size_t i = 0;
        std::string n = testNameAfterMarker(x, &i);
        if (!okTestName(n) || i >= x.size() || x[i] != ' ') continue;
        ++i;
        while (i < x.size() && x[i] == '.') ++i;
        bool failed = x.compare(i, 3, "***") == 0, passed = false;
        if (!failed) {
            size_t b = i;
            while (i < x.size() && x[i] == ' ') ++i;
            passed = i > b && x.compare(i, 6, "Passed") == 0;
        }
        if (failed || (passed && !failedOnly)) s.insert(n);
    }
    return std::vector<std::string>(s.begin(), s.end());
}

std::vector<std::string> splitArgs(const std::string &s)   // CommandLineToArgvW rules
{
    std::vector<std::string> v;
    if (trimRight(s).empty()) return v;
    int n = 0;
    LPWSTR *a = CommandLineToArgvW((L"x " + W(s)).c_str(), &n);
    for (int i = 1; a && i < n; ++i) v.push_back(U(a[i]));
    if (a) LocalFree(a);
    return v;
}

std::wstring commandLine(const std::vector<std::string> &argv)
{
    std::wstring r;
    for (size_t i = 0; i < argv.size(); ++i) r += (i ? L" " : L"") + quoteArg(W(argv[i]));
    return r;
}

// ------------------------------------------------------------------ the worker

HANDLE makeJob(int nice)
{
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    if (nice > 0) {
        li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PRIORITY_CLASS;
        li.BasicLimitInformation.PriorityClass = nice >= 10 ? IDLE_PRIORITY_CLASS : BELOW_NORMAL_PRIORITY_CLASS;
    }
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
    return job;
}

void bootAll(bool quiet);

void cmdRunWorker(const std::string &l)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);   // no dialogs (inherited)
    const std::string S = P(l, "status");
    std::string src = metaGet(l, "SRC"), build = metaGet(l, "BUILD"), jobs = metaGet(l, "JOBS"), nice = metaGet(l, "NICE");
    std::string bsh = metaGet(l, "BUILD_SHELL"), tsh = metaGet(l, "TEST_SHELL");
    if (bsh.empty()) bsh = g_shell;
    if (tsh.empty()) tsh = g_shell;
    int niceN = isNumber(nice) ? std::stoi(nice) : 0;
    writePid(l, GetCurrentProcessId(), creationTime(GetCurrentProcess()));
    HANDLE job = makeJob(niceN);
    std::vector<std::string> args = lines(slurp(P(l, "args")));
    std::string ca;
    for (const std::string &a : args) ca += (ca.empty() ? "" : " ") + cmdArg(a);
    envSet("SRC", src);
    envSet("BUILD", build);
    envSet("JOBS", jobs);
    envSet("LABEL", l);
    envSet("CRUN_ARGS", ca);
    std::string tc = trimRight(slurp(P(l, "test_cmd")));
    addStatus(l, "attempt " + nowIso() + " boot " + g_boot);
    mkdirs(build);
    std::string why;
    HANDLE blog = openOutput(P(l, "build.log"));
    DWORD b = runProc(shellCommandLine(bsh, trimRight(slurp(P(l, "build_cmd"))), {}), build, nullptr, blog, blog, job, nullptr, &why);
    if (!why.empty()) { DWORD n; WriteFile(blog, why.data(), DWORD(why.size()), &n, nullptr); }
    CloseHandle(blog);
    addStatus(l, "build exit " + std::to_string(b) + " " + nowIso());
    if (b != 0) {
        auto bl = lines(slurp(P(l, "build.log")));
        std::string t;
        for (size_t i = bl.size() > 40 ? bl.size() - 40 : 0; i < bl.size(); ++i) t += bl[i] + "\n";
        appendFile(S, t + "DONE FAILED-BUILD\n");
    } else if (!tc.empty()) {
        // one unit: the whole test command
        addStatus(l, "tests 1, with a result 0, to run 1");
        appendFile(P(l, "log"), "=== crun attempt " + nowIso() + ": test command\n");
        HANDLE lg = openOutput(P(l, "log"));
        why.clear();
        DWORD rc = runProc(shellCommandLine(tsh, tc, args), build, nullptr, lg, lg, job, nullptr, &why);
        if (!why.empty()) { DWORD n; WriteFile(lg, why.data(), DWORD(why.size()), &n, nullptr); }
        CloseHandle(lg);
        appendFile(P(l, "log"), "=== crun: test command exit " + std::to_string(rc) + "\n");
        addStatus(l, "test exit " + std::to_string(rc) + " " + nowIso());
        addStatus(l, rc == 0 ? "results: 1 of 1, failed 0, no result 0" : "results: 1 of 1, failed 1, no result 0");
        addStatus(l, rc == 0 ? "DONE PASSED" : "DONE FAILED");
    } else {
        std::vector<std::string> ctestArgs = splitArgs(g_ctestArgs);
        std::vector<std::string> listCmd = {"ctest", "-N"};
        listCmd.insert(listCmd.end(), ctestArgs.begin(), ctestArgs.end());
        listCmd.insert(listCmd.end(), args.begin(), args.end());
        std::string listing;
        runProc(commandLine(listCmd), build, nullptr, nullptr, nullptr, job, &listing);
        std::set<std::string> all;
        for (const std::string &x : lines(listing)) {   // "  Test  #1: name"
            size_t i = 0;
            while (i < x.size() && x[i] == ' ') ++i;
            if (x.compare(i, 4, "Test") != 0) continue;
            size_t e = 0;
            std::string n = testNameAfterMarker(x, &e);
            if (okTestName(n) && e == x.size()) all.insert(n);
        }
        auto fin = resultTests(l, false);
        std::vector<std::string> rem;
        for (const std::string &n : all)
            if (!std::binary_search(fin.begin(), fin.end(), n)) rem.push_back(n);
        addStatus(l, "tests " + std::to_string(all.size()) + ", with a result " + std::to_string(fin.size()) + ", to run " + std::to_string(rem.size()));
        if (!rem.empty()) {
            appendFile(P(l, "log"), "=== crun attempt " + nowIso() + ": " + std::to_string(rem.size()) + " tests\n");
            // -R "^(a|b|...)$"; a very long list is split so each command line stays within limits
            std::vector<std::string> chunks(1);
            for (const std::string &n : rem) {
                if (chunks.back().size() > 20000) chunks.emplace_back();
                chunks.back() += (chunks.back().empty() ? "" : "|") + n;
            }
            DWORD rc = 0;
            for (const std::string &c : chunks) {
                std::vector<std::string> cmd = {"ctest", "-j" + jobs, "--output-on-failure"};
                cmd.insert(cmd.end(), ctestArgs.begin(), ctestArgs.end());
                cmd.insert(cmd.end(), args.begin(), args.end());
                cmd.push_back("-R");
                cmd.push_back("^(" + c + ")$");
                HANDLE lg = openOutput(P(l, "log"));
                why.clear();
                DWORD r = runProc(commandLine(cmd), build, nullptr, lg, lg, job, nullptr, &why);
                if (!why.empty()) { DWORD n; WriteFile(lg, why.data(), DWORD(why.size()), &n, nullptr); }
                CloseHandle(lg);
                if (r) rc = r;
            }
            addStatus(l, "ctest exit " + std::to_string(rc) + " " + nowIso());
        }
        fin = resultTests(l, false);
        size_t missing = 0;
        for (const std::string &n : all)
            if (!std::binary_search(fin.begin(), fin.end(), n)) ++missing;
        size_t failed = resultTests(l, true).size();
        addStatus(l, "results: " + std::to_string(fin.size()) + " of " + std::to_string(all.size()) + ", failed " +
                         std::to_string(failed) + ", no result " + std::to_string(missing));
        addStatus(l, failed == 0 && missing == 0 ? "DONE PASSED" : "DONE FAILED");
    }
    CloseHandle(job);
    // a foreground run that ends lets preempted background runs continue
    if (niceN == 0) bootAll(true);
}

// _queue: wait until run AFTER is DONE, then become the run (same process)
void cmdQueueWorker(const std::string &l)
{
    std::string a = metaGet(l, "AFTER");
    writePid(l, GetCurrentProcessId(), creationTime(GetCurrentProcess()));
    for (;;) {
        if (!startsWith(lastLine(l), "QUEUED")) return;   // stopped meanwhile
        if (isDone(a) || !isFile(P(a, "status")))
            if (metaGet(l, "NICE") != "0" || liveForeground().empty()) break;
        Sleep(DWORD(g_queuePoll) * 1000);
    }
    addStatus(l, "dequeued after " + a + " " + nowIso());
    if (metaGet(l, "NICE") == "0") preemptBackground();
    cmdRunWorker(l);
}

// ------------------------------------------------------------------ commands

void resume(const std::string &l)
{
    okLabel(l);
    if (!isFile(P(l, "meta"))) die("no run '" + l + "'");
    if (isDone(l)) die("'" + l + "' is finished: " + state(l));
    if (alive(l)) die("'" + l + "' is live");
    if (startsWith(lastLine(l), "QUEUED")) {
        launch("_queue", l);
        Sleep(1000);
        out("re-queued run '" + l + "'\n");
        return;
    }
    if (metaGet(l, "NICE") == "0") {
        std::string f = liveForeground();
        if (!f.empty()) die("REFUSED: run '" + f + "' is active");
        preemptBackground();
    } else if (!liveForeground().empty()) {
        die("REFUSED: a foreground run is active; '" + l + "' resumes when it ends");
    }
    holdPid(l);
    addStatus(l, "resumed " + nowIso());
    launch("_run", l);
    Sleep(1000);
    out("resumed run '" + l + "'\n");
}

// queue waiters, then foreground runs, then background runs if no foreground run is live
void bootAll(bool quiet)
{
    for (int pass = 0; pass < 3; ++pass)
        for (const std::string &l : labels()) {
            try {
                if (isDone(l) || alive(l)) continue;
                std::string n = metaGet(l, "NICE");
                if (startsWith(lastLine(l), "QUEUED")) {
                    if (pass == 0) resume(l);
                    continue;
                }
                if (pass == 1 && n == "0") resume(l);
                if (pass == 2 && n != "0" && liveForeground().empty()) resume(l);
            } catch (const Die &d) {
                if (!quiet) out(d.msg + "\n");
            }
        }
}

void cmdStatus(const std::string &l, int n)
{
    okLabel(l);
    std::string s;
    if (!readFile(P(l, "status"), s)) die("no run '" + l + "'");
    out(s);
    std::string st = state(l);
    if (st == "DIED") out("DIED: not running and not finished (resume with: crun resume " + l + ")\n");
    out("--- state: " + st + "\n");
    std::string lg;
    if (readFile(P(l, "log"), lg) && n > 0) {
        size_t end = lg.size();
        if (end && lg[end - 1] == '\n') --end;
        size_t p = end;
        int k = 0;
        while (p > 0) {
            if (lg[p - 1] == '\n' && ++k == n) break;
            --p;
        }
        out(lg.substr(p));
    }
}

std::string tailLines(const std::string &t, int n)
{
    auto v = lines(t);
    std::string r;
    for (size_t i = v.size() > size_t(n) ? v.size() - n : 0; i < v.size(); ++i) r += v[i] + "\n";
    return r;
}

// ---- json

std::string js(const std::string &s)
{
    std::string r = "\"";
    for (unsigned char c : s) {
        if (c == '\t' || c == '\r' || c == '\n') r += ' ';
        else if (c < 0x20) continue;
        else if (c == '\\' || c == '"') { r += '\\'; r += char(c); }
        else r += char(c);
    }
    return r + "\"";
}
std::string jsn(const std::string &s) { return s.empty() ? "null" : js(s); }
std::string jn(const std::string &s)
{
    if (s.empty()) return "null";
    for (char c : s)
        if (!isdigit((unsigned char)c) && c != '.' && c != '-') return "null";
    return s;
}
std::string fmt(double v, int dec)
{
    char b[64];
    snprintf(b, sizeof b, "%.*f", dec, v);
    return b;
}

std::string jsonRun(const std::string &l, int64_t now)
{
    std::string st = state(l);
    if (startsWith(st, "DONE")) {
        auto w = words(st);
        st = w[0] + " " + (w.size() > 1 ? w[1] : "");
    }
    std::string start, att, last, total, mode;
    for (const std::string &x : statusLines(l)) {
        if (startsWith(x, "start ")) {
            std::string r = x.substr(6);
            size_t sp = r.find(' ');
            std::string m = sp == std::string::npos ? r : r.substr(sp + 1);
            mode = m.substr(0, m.find(' '));
            start = r.substr(0, r.find(' '));
            last = start;
        } else if (startsWith(x, "attempt ")) {
            std::string r = x.substr(8);
            att = r.substr(0, r.find(' '));
            last = att;
        } else if (startsWith(x, "tests ") && x.find(", with a result") != std::string::npos) {
            std::string r = x.substr(6);
            total = r.substr(0, r.find(','));
            total.erase(std::remove(total.begin(), total.end(), ' '), total.end());   // padded by an old macOS crun
        } else if (startsWith(x, "build exit ") || startsWith(x, "ctest exit ") || startsWith(x, "test exit ") ||
                   startsWith(x, "resumed ") || startsWith(x, "PREEMPTED ") || startsWith(x, "DONE STOPPED ") ||
                   startsWith(x, "dequeued ")) {
            last = x.substr(x.find_last_of(' ') + 1);
        }
    }
    std::string src, jobs, nc, commit, after;
    for (const std::string &x : lines(slurp(P(l, "meta")))) {
        size_t e = x.find('=');
        if (e == std::string::npos) continue;
        std::string k = x.substr(0, e), v = x.substr(e + 1);
        if (k == "SRC") src = v;
        else if (k == "JOBS") jobs = v;
        else if (k == "NICE") nc = v;
        else if (k == "COMMIT") commit = v;
        else if (k == "AFTER") after = v;
    }
    std::string args = join(lines(slurp(P(l, "args"))), " ");
    int64_t se = isoEpoch(start), ae = isoEpoch(att), le = isoEpoch(last);
    std::string el;
    bool running = false;
    if (se >= 0 && st != "QUEUED") {
        if (st == "RUNNING") { el = std::to_string(now - se); running = true; }
        else if (le >= 0) el = std::to_string(le - se);
    }
    std::string r = "{\"label\":" + js(l) + ",\"state\":" + js(st) + ",\"mode\":" + jsn(mode) + ",\"commit\":" + jsn(commit) +
                    ",\"after\":" + jsn(after) + ",\"src\":" + jsn(src) + ",\"jobs\":" + jn(jobs) + ",\"nice\":" + jn(nc) +
                    ",\"args\":" + jsn(args) + ",\"start\":" + jsn(start) + ",\"attempt\":" + jsn(att) +
                    ",\"tests_total\":" + jn(total) + ",\"elapsed_s\":" + jn(el) + ",";
    // the result lines of the log: progress, passed, failed names, the last result
    long nd = 0, np = 0, nf = 0, na = 0;
    std::string fl, lastT;
    for (const std::string &x : lines(slurp(P(l, "log")))) {
        // grep -E 'Test +#[0-9]+: |^=== crun'
        size_t marker = 0;
        testNameAfterMarker(x, &marker);
        if (!startsWith(x, "=== crun") && marker == 0) continue;
        if (startsWith(x, "=== crun attempt")) { na = 0; continue; }
        if (startsWith(x, "=== crun: test command exit")) {
            std::string rc = x.substr(x.find_last_of(' ') + 1);
            ++nd; ++na; lastT = x;
            if (rc == "0") ++np;
            else { fl += (nf ? "," : "") + js("test command (exit " + rc + ")"); ++nf; }
            continue;
        }
        if (startsWith(x, "===")) continue;
        if (x.find("Not Run") != std::string::npos) continue;
        if (x.find("***") != std::string::npos) {
            std::string n = testNameAfterMarker(x);
            fl += (nf ? "," : "") + js(n);
            ++nf;
        } else if (x.find(" Passed ") != std::string::npos) {
            ++np;
        } else {
            continue;
        }
        ++nd; ++na; lastT = x;
    }
    std::string eta = "null";
    int64_t ref = ae >= 0 ? ae : se;
    if (running && na > 0 && !total.empty() && ref >= 0) {
        long rem = std::stol(total) - nd;
        if (rem < 0) rem = 0;
        eta = std::to_string(int64_t(double(now - ref) * rem / na));
    }
    size_t f = lastT.find_first_not_of(' ');
    lastT = f == std::string::npos ? std::string() : lastT.substr(f);
    r += "\"tests_done\":" + std::to_string(nd) + ",\"passed\":" + std::to_string(np) + ",\"failed_count\":" + std::to_string(nf) +
         ",\"failed\":[" + fl + "],\"last_test\":" + (nd ? js(lastT) : std::string("null")) + ",\"eta_s\":" + eta + "}";
    return r;
}

// CPU utility (percent of all logical processors, sampled ~1 s) and the hottest ACPI thermal zone.
void sampleCpu(double *util, double *tempC)
{
    *util = -1;
    *tempC = -1000;
    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) return;
    PDH_HCOUNTER cu = nullptr, ct = nullptr;
    if (PdhAddEnglishCounterW(q, L"\\Processor Information(_Total)\\% Processor Utility", 0, &cu) != ERROR_SUCCESS)
        PdhAddEnglishCounterW(q, L"\\Processor(_Total)\\% Processor Time", 0, &cu);
    if (PdhAddEnglishCounterW(q, L"\\Thermal Zone Information(*)\\Temperature", 0, &ct) != ERROR_SUCCESS) ct = nullptr;
    PdhCollectQueryData(q);
    Sleep(1000);
    if (PdhCollectQueryData(q) == ERROR_SUCCESS) {
        PDH_FMT_COUNTERVALUE v;
        if (cu && PdhGetFormattedCounterValue(cu, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr, &v) == ERROR_SUCCESS && v.CStatus == ERROR_SUCCESS)
            *util = std::min(100.0, std::max(0.0, v.doubleValue));
        DWORD size = 0, count = 0;
        if (ct && PdhGetFormattedCounterArrayW(ct, PDH_FMT_DOUBLE, &size, &count, nullptr) == PDH_MORE_DATA) {
            std::vector<unsigned char> buf(size);
            auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buf.data());
            if (PdhGetFormattedCounterArrayW(ct, PDH_FMT_DOUBLE, &size, &count, items) == ERROR_SUCCESS)
                for (DWORD i = 0; i < count; ++i)
                    if (items[i].FmtValue.CStatus == ERROR_SUCCESS && items[i].FmtValue.doubleValue > 200)
                        *tempC = std::max(*tempC, items[i].FmtValue.doubleValue - 273.15);
        }
    }
    PdhCloseQuery(q);
}

std::string benchJson()   // RUNS/bench.json (crun bench), or null
{
    std::string b = trimRight(slurp(g_runs + "/bench.json"));
    return b.size() > 2 && b.front() == '{' && b.back() == '}' && b.find('\n') == std::string::npos ? b : std::string("null");
}

void cmdJson()
{
    int64_t now = epochNow();
    std::string nowIsoS = isoOf(now);
    int threads = int(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    double util, temp;
    sampleCpu(&util, &temp);
    // Windows has no load average: "load" is CPU utility x threads (busy threads, sampled 1 s); the
    // 5- and 15-minute figures are averages of these samples over the json calls (RUNS/.loadavg).
    std::string l1, l5, l15;
    if (util >= 0) {
        double cur = util * threads / 100.0, a5 = cur, a15 = cur;
        auto w = words(slurp(g_runs + "/.loadavg"));
        if (w.size() == 3) {
            double dt = double(now - std::stoll(w[0]));
            if (dt >= 0 && dt < 3600) {
                a5 = cur + (std::stod(w[1]) - cur) * std::exp(-dt / 300.0);
                a15 = cur + (std::stod(w[2]) - cur) * std::exp(-dt / 900.0);
            }
        }
        writeFile(g_runs + "/.loadavg", std::to_string(now) + " " + fmt(a5, 4) + " " + fmt(a15, 4) + "\n");
        l1 = fmt(cur, 2);
        l5 = fmt(a5, 2);
        l15 = fmt(a15, 2);
    }
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    std::string mt, ma;
    if (GlobalMemoryStatusEx(&m)) {
        mt = std::to_string(m.ullTotalPhys / 1024);
        ma = std::to_string(m.ullAvailPhys / 1024);
    }
    wchar_t hn[256];
    DWORD hl = 256;
    std::string host = GetComputerNameExW(ComputerNameDnsHostname, hn, &hl) ? U(std::wstring(hn, hl)) : envGet("COMPUTERNAME");
    std::string tc = temp > -273 ? fmt(temp, 1) : std::string();
    std::string o = "{\"schema\":2,\"host\":" + js(host) + ",\"time\":\"" + nowIsoS + "\",\"epoch\":" + std::to_string(now) +
                    ",\"uptime_s\":" + std::to_string(GetTickCount64() / 1000) + ",\"load\":[" + jn(l1) + "," + jn(l5) + "," + jn(l15) +
                    "],\"cpu_threads\":" + std::to_string(threads) + ",";
    o += "\"mem_total_kb\":" + jn(mt) + ",\"mem_available_kb\":" + jn(ma) + ",\"temp_c\":" + jn(tc) + ",\"bench\":" + benchJson() + ",\"runs_dir\":" + js(g_runs) + ",\"runs\":[";
    // the newest 20 status files (by modification time)
    std::vector<std::pair<uint64_t, std::string>> st;
    for (auto &e : listDir(g_runs))
        if (!e.second && endsWith(e.first, ".status")) st.push_back({mtimeOf(g_runs + "/" + e.first), e.first.substr(0, e.first.size() - 7)});
    std::sort(st.begin(), st.end(), [](const auto &a, const auto &b) { return a.first != b.first ? a.first > b.first : a.second < b.second; });
    if (st.size() > 20) st.resize(20);
    std::string sep;
    int nq = 0;
    for (auto &e : st) {
        if (!isFile(P(e.second, "meta"))) continue;
        o += sep + jsonRun(e.second, now);
        sep = ",";
        if (startsWith(lastLine(e.second), "QUEUED")) ++nq;
    }
    o += "],\"queued\":" + std::to_string(nq) + "}\n";
    out(o);
}

// ---- crun bench: host speed scores (higher is better), saved to RUNS/bench.json. The same
// workload as host/crun's bench.c (one thread per unit here instead of one process), so the scores
// of Windows and POSIX hosts compare.

const char *BENCH_C = R"BENCHC(/* crun bench: a fixed integer + floating-point workload; prints elapsed seconds.
   usage: bench work PROCS   (PROCS processes, each doing one unit of work)
          bench time CMD...  (runs CMD through the shell, prints elapsed seconds)
   Also the fixed C file of the compile rate. crun.exe runs work() natively with threads. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#ifndef _WIN32
#include <unistd.h>
#include <sys/wait.h>
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#endif

static volatile uint64_t sink;
static void work(void)
{
    enum { N = 1 << 16 };                       /* 512 KB table: L2-sized */
    static uint64_t tab[N];
    uint64_t x = 88172645463325252ull, h = 0;
    for (int i = 0; i < N; ++i) tab[i] = (uint64_t)i * 0x9E3779B97F4A7C15ull;
    double acc = 0, y = 0.5;
    for (long r = 0; r < 900000000L; ++r) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;          /* xorshift */
        uint64_t *p = &tab[x & (N - 1)];
        *p = (*p ^ x) * 0xff51afd7ed558ccdull; h += *p >> 29;
        y = y * 0.999999 + 1e-7; acc += ((y * 1.5 - 0.25) * y + 0.125) * y;   /* fp dependency chain */
    }
    sink = h + (uint64_t)acc;
}

int main(int argc, char **argv)
{
#ifndef _WIN32
    if (argc >= 3 && argv[1][0] == 'w') {
        int n = atoi(argv[2]); if (n < 1) n = 1;
        double t0 = now();
        for (int i = 0; i < n; ++i) if (fork() == 0) { work(); _exit(0); }
        while (wait(NULL) > 0) {}
        printf("%.3f\n", now() - t0);
        return 0;
    }
    if (argc >= 3 && argv[1][0] == 't') {
        double t0 = now(); int rc = system(argv[2]);
        printf("%.3f\n", now() - t0);
        return rc != 0;
    }
#else
    if (argc >= 2 && argv[1][0] == 'w') { work(); return 0; }
#endif
    fprintf(stderr, "usage: bench work PROCS | bench time CMD\n");
    return 2;
}
)BENCHC";

volatile uint64_t g_benchSink;
void benchUnit()
{
    const int N = 1 << 16;   // 512 KB table: L2-sized
    std::vector<uint64_t> tab(N);
    uint64_t x = 88172645463325252ull, h = 0;
    for (int i = 0; i < N; ++i) tab[i] = uint64_t(i) * 0x9E3779B97F4A7C15ull;
    double acc = 0, y = 0.5;
    for (long long r = 0; r < 900000000LL; ++r) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;   // xorshift
        uint64_t *p = &tab[x & (N - 1)];
        *p = (*p ^ x) * 0xff51afd7ed558ccdull; h += *p >> 29;
        y = y * 0.999999 + 1e-7; acc += ((y * 1.5 - 0.25) * y + 0.125) * y;   // fp dependency chain
    }
    g_benchSink = h + uint64_t(acc);
}

double seconds()
{
    static LARGE_INTEGER f{};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / double(f.QuadPart);
}

// Runs fn(i) for i in [0, n) on `threads` threads; returns the wall seconds.
template <class F> double timedParallel(int n, int threads, F fn)
{
    std::atomic<int> next{0};
    double t0 = seconds();
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; ++t)
        ts.emplace_back([&] { for (int i; (i = next++) < n;) fn(i); });
    for (auto &t : ts) t.join();
    return seconds() - t0;
}

std::string findOnPath(const char *name)
{
    wchar_t b[MAX_PATH];
    return SearchPathW(nullptr, W(name).c_str(), nullptr, MAX_PATH, b, nullptr) ? U(b) : std::string();
}

int cmdBench(const std::vector<std::string> &a)
{
    if (a.empty() || a[0] != "--force")
        for (const std::string &l : labels()) {
            std::string st = state(l);
            if (st == "RUNNING" || st == "QUEUED") die("REFUSED: run '" + l + "' is live (a loaded host scores low); crun bench --force benches anyway");
        }
    int thr = int(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    std::string te = envGet("CRUN_BENCH_THREADS");
    if (isNumber(te) && std::stoi(te) > 0) thr = std::stoi(te);
    out("bench: 1 core...\n");
    double s1 = timedParallel(1, 1, [](int) { benchUnit(); });
    out("bench: " + std::to_string(thr) + " threads...\n");
    double sm = timedParallel(thr, thr, [](int) { benchUnit(); });
    // the compile rate: the first compiler found (CC, cl, gcc, clang, g++); omitted if none works
    std::string d = g_runs + "/.bench", cc = envGet("CC"), ver;
    rmTree(d);
    mkdirs(d);
    writeFile(d + "/bench.c", BENCH_C);
    if (!words(cc).empty()) {   // CC: a path, or a name on the PATH
        std::string c0 = words(cc)[0];
        cc = isFile(c0) ? c0 : findOnPath((endsWith(lower(c0), ".exe") ? c0 : c0 + ".exe").c_str());
    }
    for (const char *c : {"cl.exe", "gcc.exe", "clang.exe", "g++.exe"})
        if (cc.empty()) cc = findOnPath(c);
    bool msvc = lower(cc).find("cl.exe") != std::string::npos && lower(cc).find("clang") == std::string::npos;
    auto compile = [&](int i) -> DWORD {
        std::vector<std::string> c = msvc ? std::vector<std::string>{cc, "/nologo", "/O2", "/c", "bench.c", "/Foc" + std::to_string(i) + ".obj"}
                                          : std::vector<std::string>{cc, "-O2", "-c", "bench.c", "-o", "c" + std::to_string(i) + ".o"};
        return runProc(commandLine(c), d, nullptr, nullptr, nullptr, nullptr);
    };
    std::string cpm = "null", cs = "null";
    if (!cc.empty() && compile(999) == 0) {
        std::string vo;
        runProc(commandLine(msvc ? std::vector<std::string>{cc} : std::vector<std::string>{cc, "--version"}), d, nullptr, nullptr, nullptr, nullptr, &vo);
        for (const std::string &x : lines(vo))
            if (!trimRight(x).empty()) { ver = trimRight(x); break; }
        int n = std::max(thr * 8, 16);
        out("bench: " + std::to_string(n) + " compiles, " + std::to_string(thr) + " at a time...\n");
        std::atomic<int> bad{0};
        double sc = timedParallel(n, thr, [&](int i) { if (compile(i)) ++bad; });
        if (!bad) { cpm = fmt(n * 60.0 / sc, 0); cs = fmt(sc, 3); }
    } else {
        out("bench: no working C compiler (CC, cl, gcc, clang, g++): no compile rate\n");
    }
    rmTree(d);
    std::string j = "{\"time\":\"" + nowIso() + "\",\"threads\":" + std::to_string(thr) + ",\"single\":" + fmt(100 / s1, 1) +
                    ",\"multi\":" + fmt(100.0 * thr / sm, 1) + ",\"compiles_per_min\":" + cpm + ",\"single_s\":" + fmt(s1, 3) +
                    ",\"multi_s\":" + fmt(sm, 3) + ",\"compile_s\":" + cs + ",\"cc\":" + jsn(ver.empty() ? cc : ver) + "}\n";
    writeFile(g_runs + "/bench.json.new", j);
    MoveFileExW(lp(g_runs + "/bench.json.new").c_str(), lp(g_runs + "/bench.json").c_str(), MOVEFILE_REPLACE_EXISTING);
    out(j);
    return 0;
}

// ---- submit: unpack a tar from stdin

// git archive stamps every file with the commit time: keep the old time of unchanged files, so the
// build of a reused label stays incremental.
bool sameContent(const std::string &a, const std::string &b)
{
    WIN32_FILE_ATTRIBUTE_DATA da, db;
    if (!GetFileAttributesExW(lp(a).c_str(), GetFileExInfoStandard, &da) || !GetFileAttributesExW(lp(b).c_str(), GetFileExInfoStandard, &db))
        return false;
    if (da.nFileSizeHigh != db.nFileSizeHigh || da.nFileSizeLow != db.nFileSizeLow) return false;
    HANDLE ha = CreateFileW(lp(a).c_str(), GENERIC_READ, SHARE_ALL, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    HANDLE hb = CreateFileW(lp(b).c_str(), GENERIC_READ, SHARE_ALL, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    bool same = ha != INVALID_HANDLE_VALUE && hb != INVALID_HANDLE_VALUE;
    std::vector<char> ba(1 << 16), bb(1 << 16);
    while (same) {
        DWORD na = 0, nb = 0;
        if (!ReadFile(ha, ba.data(), DWORD(ba.size()), &na, nullptr) || !ReadFile(hb, bb.data(), DWORD(bb.size()), &nb, nullptr)) { same = false; break; }
        if (na != nb || memcmp(ba.data(), bb.data(), na) != 0) { same = false; break; }
        if (!na) break;
    }
    if (ha != INVALID_HANDLE_VALUE) CloseHandle(ha);
    if (hb != INVALID_HANDLE_VALUE) CloseHandle(hb);
    return same;
}
void keepTimes(const std::string &neu, const std::string &old)
{
    for (auto &e : listDir(neu)) {
        std::string n = neu + "/" + e.first, o = old + "/" + e.first;
        if (e.second) {
            if (isDir(o)) keepTimes(n, o);
            continue;
        }
        if (!isFile(o) || !sameContent(n, o)) continue;
        WIN32_FILE_ATTRIBUTE_DATA d;
        if (!GetFileAttributesExW(lp(o).c_str(), GetFileExInfoStandard, &d)) continue;
        HANDLE h = CreateFileW(lp(n).c_str(), FILE_WRITE_ATTRIBUTES, SHARE_ALL, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        SetFileTime(h, nullptr, nullptr, &d.ftLastWriteTime);
        CloseHandle(h);
    }
}

// ---- install: Task Scheduler

std::string xmlEsc(const std::string &s)
{
    std::string r;
    for (char c : s) {
        if (c == '&') r += "&amp;";
        else if (c == '<') r += "&lt;";
        else if (c == '>') r += "&gt;";
        else if (c == '"') r += "&quot;";
        else r += c;
    }
    return r;
}

const char *TASK = "farmhand-crun-boot";

int cmdInstall(const std::vector<std::string> &a, bool uninstall)
{
    bool dry = false, logon = false;
    for (const std::string &x : a) {
        if (x == "--dry-run") dry = true;
        else if (x == "--logon") logon = true;
        else die("usage: crun install [--dry-run] [--logon] | crun uninstall [--dry-run]");
    }
    std::string schtasks = sysDir() + "\\schtasks.exe";
    if (uninstall) {
        std::vector<std::string> cmd = {schtasks, "/Delete", "/TN", TASK, "/F"};
        if (dry) { out("would run: " + U(commandLine(cmd)) + "\n"); return 0; }
        return int(runProc(commandLine(cmd), "", GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE), nullptr));
    }
    std::string user = envGet("USERDOMAIN").empty() ? envGet("USERNAME") : envGet("USERDOMAIN") + "\\" + envGet("USERNAME");
    std::string exe = g_exe, dir = g_exeDir;
    std::replace(dir.begin(), dir.end(), '/', '\\');
    std::string trigger = logon ? "    <LogonTrigger>\n      <Enabled>true</Enabled>\n      <UserId>" + xmlEsc(user) + "</UserId>\n      <Delay>PT30S</Delay>\n    </LogonTrigger>\n"
                                : "    <BootTrigger>\n      <Enabled>true</Enabled>\n      <Delay>PT1M</Delay>\n    </BootTrigger>\n";
    std::string xml =
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?>\n"
        "<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">\n"
        "  <RegistrationInfo>\n    <Description>farmhand: resume unfinished crun runs after a reboot (crun boot)</Description>\n  </RegistrationInfo>\n"
        "  <Triggers>\n" + trigger + "  </Triggers>\n"
        "  <Principals>\n    <Principal id=\"Author\">\n      <UserId>" + xmlEsc(user) + "</UserId>\n"
        "      <LogonType>" + (logon ? "InteractiveToken" : "S4U") + "</LogonType>\n      <RunLevel>LeastPrivilege</RunLevel>\n"
        "    </Principal>\n  </Principals>\n"
        "  <Settings>\n    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>\n"
        "    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>\n    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>\n"
        "    <StartWhenAvailable>true</StartWhenAvailable>\n    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>\n"
        "    <Priority>4</Priority>\n  </Settings>\n"
        "  <Actions Context=\"Author\">\n    <Exec>\n      <Command>" + xmlEsc(exe) + "</Command>\n      <Arguments>boot</Arguments>\n"
        "      <WorkingDirectory>" + xmlEsc(dir) + "</WorkingDirectory>\n    </Exec>\n  </Actions>\n"
        "</Task>\n";
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::string xf = U(tmp) + "farmhand-crun-task.xml";
    std::vector<std::string> cmd = {schtasks, "/Create", "/TN", TASK, "/XML", xf, "/F"};
    if (dry) {
        out(xml);
        out("would write the task above to " + xf + " and run: " + U(commandLine(cmd)) + "\n");
        if (!logon) out("(a boot trigger with \"run whether the user is logged on or not\" (S4U) needs an elevated prompt)\n");
        return 0;
    }
    std::wstring wx = W(xml);
    std::string bytes("\xFF\xFE", 2);
    bytes.append(reinterpret_cast<const char *>(wx.data()), wx.size() * 2);
    if (!writeFile(xf, bytes)) die("cannot write " + xf);
    DWORD rc = runProc(commandLine(cmd), "", GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE), nullptr);
    removeFile(xf);
    if (rc != 0)
        out(logon ? "schtasks failed\n"
                  : "schtasks failed: a boot task needs an elevated (administrator) prompt; or use crun install --logon (runs at your logon, no admin)\n");
    else
        out(std::string("installed task ") + TASK + ": crun boot " + (logon ? "at logon" : "at startup") + "\n");
    return int(rc);
}

// ------------------------------------------------------------------ main

int realMain(const std::vector<std::string> &argv)
{
    std::string cmd = argv.size() > 1 ? argv[1] : "";
    std::vector<std::string> a(argv.size() > 2 ? argv.begin() + 2 : argv.end(), argv.end());
    if (cmd == "--version" || cmd == "version") { out("crun " CRUN_VERSION " (Windows)\n"); return 0; }
    if (cmd.empty() || cmd == "-h" || cmd == "--help" || cmd == "help") { out(USAGE); return 2; }
    loadSettings();
    g_boot = bootId();
    if (cmd == "start") {
        if (a.size() < 5) die("usage: crun start LABEL SRC BUILD JOBS NICE [test args]");
        okLabel(a[0]);
        std::string l = a[0];
        refuseIfForegroundBusy(a[4], l);
        prepare(l, absPath(a[1]), absPath(a[2]), a[3], a[4], std::vector<std::string>(a.begin() + 5, a.end()), envGet("COMMIT"), "");
        if (!beginRun(l)) return 1;
        out("started run '" + l + "'\n");
    } else if (cmd == "submit") {
        if (a.size() < 4) die("usage: crun submit LABEL COMMIT JOBS NICE [test args] < sources.tar");
        okLabel(a[0]);
        std::string l = a[0], commit = a[1];
        refuseIfForegroundBusy(a[3], l);
        if (isFile(P(l, "status")) && !isDone(l) && alive(l)) die("REFUSED: '" + l + "' is live; stop it first");
        std::string d = g_work + "/" + l;
        if (!rmTree(d + "/src.new")) die("cannot remove " + d + "/src.new");
        mkdirs(d + "/src.new");
        std::string why;
        DWORD rc = runProc(commandLine({g_tar, "-xf", "-", "-C", d + "/src.new"}), "", GetStdHandle(STD_INPUT_HANDLE),
                           GetStdHandle(STD_ERROR_HANDLE), GetStdHandle(STD_ERROR_HANDLE), nullptr, nullptr, &why);
        if (rc != 0) die("cannot unpack the sources" + (why.empty() ? std::string() : ": " + trimRight(why)));
        if (isDir(d + "/src")) keepTimes(d + "/src.new", d + "/src");
        if (!rmTree(d + "/src")) die("cannot remove " + d + "/src (a process may have a file open in it)");
        if (!MoveFileExW(lp(d + "/src.new").c_str(), lp(d + "/src").c_str(), 0)) die("cannot rename " + d + "/src.new");
        writeFile(d + "/COMMIT", commit + "\n");
        prepare(l, d + "/src", d + "/build", a[2], a[3], std::vector<std::string>(a.begin() + 4, a.end()), commit, "");
        if (!beginRun(l)) return 1;
        out("started run '" + l + "' (commit " + commit + ") in " + d + "\n");
    } else if (cmd == "queue") {
        if (a.size() < 6) die("usage: crun queue AFTER LABEL SRC BUILD JOBS NICE [test args]");
        okLabel(a[0]);
        okLabel(a[1]);
        std::string after = a[0], l = a[1];
        if (!isFile(P(after, "status"))) die("no run '" + after + "'");
        prepare(l, absPath(a[2]), absPath(a[3]), a[4], a[5], std::vector<std::string>(a.begin() + 6, a.end()), envGet("COMMIT"), after);
        addStatus(l, "QUEUED " + nowIso() + " after " + after);
        launch("_queue", l);
        Sleep(1000);
        out("queued run '" + l + "': starts when '" + after + "' is done\n");
    } else if (cmd == "resume") {
        if (a.empty()) die("usage: crun resume LABEL");
        resume(a[0]);
    } else if (cmd == "boot") {
        bootAll(false);
    } else if (cmd == "stop") {
        std::string l = a.empty() ? liveForeground() : a[0];
        if (l.empty()) die("no active run");
        okLabel(l);
        if (!isFile(P(l, "status"))) die("no run '" + l + "'");
        if (alive(l)) killRun(l);
        if (!isDone(l)) addStatus(l, "DONE STOPPED " + nowIso());
        out("stopped '" + l + "'\n");
    } else if (cmd == "status") {
        if (a.empty()) die("usage: crun status LABEL [N]");
        cmdStatus(a[0], a.size() > 1 && isNumber(a[1]) ? std::stoi(a[1]) : 25);
    } else if (cmd == "wait") {
        if (a.empty()) die("usage: crun wait LABEL");
        okLabel(a[0]);
        if (!isFile(P(a[0], "status"))) die("no run '" + a[0] + "'");
        int waitS = 540;
        std::string ws = envGet("CRUN_WAIT_S");   // for tests
        if (isNumber(ws)) waitS = std::stoi(ws);
        for (int i = 0; i < waitS; i += 2) {
            std::string st = state(a[0]);
            if (startsWith(st, "DONE") || st == "DIED") break;
            Sleep(2000);
        }
        cmdStatus(a[0], 25);
    } else if (cmd == "active") {
        std::string f = liveForeground();
        if (!f.empty()) out(f + "\n");
    } else if (cmd == "list") {
        for (const std::string &l : labels()) {
            char b[64];
            snprintf(b, sizeof b, "%-28s ", l.c_str());
            out((l.size() >= 28 ? l + " " : std::string(b)) + state(l) + "\n");
        }
    } else if (cmd == "pack") {
        if (a.empty()) die("usage: crun pack LABEL");
        okLabel(a[0]);
        if (!isFile(P(a[0], "status"))) die("no run '" + a[0] + "'");
        std::vector<std::string> c = {g_tar, "-cf", "-"};
        for (const char *e : {"status", "log", "build.log", "meta", "args", "build_cmd", "test_cmd"})
            if (isFile(P(a[0], e))) c.push_back(a[0] + "." + e);
        return int(runProc(commandLine(c), g_runs, nullptr, GetStdHandle(STD_OUTPUT_HANDLE), GetStdHandle(STD_ERROR_HANDLE), nullptr));
    } else if (cmd == "tail") {
        if (a.empty()) die("usage: crun tail LABEL [N]");
        okLabel(a[0]);
        int n = a.size() > 1 && isNumber(a[1]) ? std::stoi(a[1]) : 200;
        std::string f = g_runs + "/" + a[0], lg;
        out("======== " + f + ".status\n" + slurp(f + ".status") + "\n======== " + f + ".log (last " + std::to_string(n) + " lines)\n" +
            (readFile(f + ".log", lg) ? tailLines(lg, n) : std::string("(no test log yet)\n")));
    } else if (cmd == "archive") {
        for (const std::string &l : a) okLabel(l);
        if (!mkdirs(g_runs + "/archive")) die("cannot create " + g_runs + "/archive");
        int n = 0;
        for (const std::string &l : a) {
            if (!startsWith(lastLine(l), "DONE")) continue;
            for (const char *e : {"all", "args", "build.log", "build_cmd", "fin", "log", "meta", "pid", "status", "test_cmd"})
                if (isFile(P(l, e)))
                    MoveFileExW(lp(P(l, e)).c_str(), lp(g_runs + "/archive/" + l + "." + e).c_str(), MOVEFILE_REPLACE_EXISTING);
            ++n;
        }
        out("archived " + std::to_string(n) + "\n");
    } else if (cmd == "bench") {
        return cmdBench(a);
    } else if (cmd == "json") {
        cmdJson();
    } else if (cmd == "install" || cmd == "uninstall") {
        return cmdInstall(a, cmd == "uninstall");
    } else if (cmd == "_run" && !a.empty()) {
        cmdRunWorker(a[0]);
    } else if (cmd == "_queue" && !a.empty()) {
        cmdQueueWorker(a[0]);
    } else {
        out(USAGE);
        return 2;
    }
    return 0;
}

}   // namespace

int main()
{
    int n = 0;
    LPWSTR *wa = CommandLineToArgvW(GetCommandLineW(), &n);
    std::vector<std::string> argv;
    for (int i = 0; i < n; ++i) argv.push_back(U(wa[i]));
    LocalFree(wa);
    try {
        return realMain(argv);
    } catch (const Die &d) {
        out(d.msg + "\n");
        return d.code;
    }
}
