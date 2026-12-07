#include "util.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#define isatty _isatty
#define fileno _fileno
#else
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#if !defined(_WIN32)
extern char** environ;
#if (defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))) || defined(__APPLE__)
#define INCGRAPH_SPAWN_CHDIR 1   // posix_spawn_file_actions_addchdir_np
#endif
#endif

namespace fs = std::filesystem;

namespace ig {

#ifdef _WIN32
static const bool WINDOWS = true;
#else
static const bool WINDOWS = false;
#endif

static fs::path P(const std::string& s) { return fs::u8path(s); }
static std::string S(const fs::path& p) {
    auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

// ---------------------------------------------------------------------------------------
// formatting
// ---------------------------------------------------------------------------------------

size_t u8len(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

std::string format_impl(const char* f, const std::vector<FArg>& args) {
    std::string out;
    size_t ai = 0;
    auto next = [&]() -> const FArg& {
        static const FArg none("None");
        return ai < args.size() ? args[ai++] : none;
    };
    for (const char* p = f; *p; ++p) {
        if (*p != '%') { out += *p; continue; }
        ++p;
        if (*p == '%') { out += '%'; continue; }
        bool left = false;
        while (*p == '-') { left = true; ++p; }
        long width = 0;
        if (*p == '*') {
            width = (long)next().i;
            ++p;
        } else {
            while (*p >= '0' && *p <= '9') width = width * 10 + (*p++ - '0');
        }
        char conv = *p;
        if (!conv) break;
        const FArg& a = next();
        std::string v;
        if (conv == 'd') v = a.is_int ? std::to_string(a.i) : a.s;
        else if (conv == 'r') v = a.is_int ? std::to_string(a.i) : "'" + a.s + "'";
        else v = a.is_int ? std::to_string(a.i) : a.s;
        size_t len = u8len(v);
        if ((long)len < width) {
            std::string pad(width - len, ' ');
            v = left ? v + pad : pad + v;
        }
        out += v;
    }
    return out;
}

// ---------------------------------------------------------------------------------------
// output
// ---------------------------------------------------------------------------------------

std::ostream* g_out = &std::cout;
void say(const std::string& line) { (*g_out) << line << '\n'; }
void esay(const std::string& line) {
    std::cout.flush();
    std::cerr << line << '\n';
    std::cerr.flush();
}
void die(const std::string& msg, int code) {
    std::cout.flush();
    std::cerr << "incgraph: error: " << msg << '\n';
    std::cerr.flush();
    std::exit(code);
}

Capture::Capture() : saved_(g_out), buf_(new std::ostringstream) { g_out = buf_.get(); }
Capture::~Capture() { g_out = saved_; }
std::string Capture::str() const { return static_cast<std::ostringstream*>(buf_.get())->str(); }

bool USE_COLOR = false;
Glyphs GLYPHS{"\xe2\x94\x9c\xe2\x94\x80\xe2\x94\x80 ", "\xe2\x94\x94\xe2\x94\x80\xe2\x94\x80 ",
              "\xe2\x94\x82   ", "    ", "\xe2\x80\xa6"};
static const Glyphs ASCII_GLYPHS{"|-- ", "`-- ", "|   ", "    ", "..."};

void setup_console() {
    bool tty = isatty(fileno(stdout)) != 0;
    bool no_color = false, force = false;
    getenv_str("NO_COLOR", &no_color);
    std::string fc = getenv_str("FORCE_COLOR");
    force = !fc.empty();
    bool ascii = !getenv_str("INCGRAPH_ASCII").empty();
#ifdef _WIN32
    if (tty) {
        // Console: switch it to UTF-8 so the tree glyphs and UTF-8 paths print; fall back to ASCII glyphs.
        if (!SetConsoleOutputCP(CP_UTF8)) ascii = true;
    }
#else
    // A non-UTF-8 locale (LANG=C on old systems) can't show the glyphs.
    std::string lc = getenv_str("LC_ALL");
    if (lc.empty()) lc = getenv_str("LC_CTYPE");
    if (lc.empty()) lc = getenv_str("LANG");
    std::string l = lower(lc);
    if (tty && !lc.empty() && l != "c" && l != "posix" && l.find("utf-8") == std::string::npos &&
        l.find("utf8") == std::string::npos)
        ascii = true;
#endif
    if (ascii) GLYPHS = ASCII_GLYPHS;
    if (no_color || !tty) USE_COLOR = false;
    else if (force) USE_COLOR = true;
    else {
#ifdef _WIN32
        USE_COLOR = false;
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if (GetConsoleMode(h, &mode) && SetConsoleMode(h, mode | 0x0004 /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/))
            USE_COLOR = true;
#else
        USE_COLOR = true;
#endif
    }
    if (force && !no_color) USE_COLOR = true;
}

std::string color(const std::string& s, const std::string& code) {
    return USE_COLOR ? "\033[" + code + "m" + s + "\033[0m" : s;
}

std::string sev_color(const std::string& sev, const std::string& s) {
    const char* c = sev == "error" ? "1;31" : sev == "warning" ? "33" : sev == "note" ? "36" : "0";
    return color(s, c);
}

int sev_order(const std::string& sev) {
    if (sev == "error") return 0;
    if (sev == "warning") return 1;
    if (sev == "note") return 2;
    return 9;
}

// ---------------------------------------------------------------------------------------
// strings
// ---------------------------------------------------------------------------------------

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; }
bool is_word(unsigned char c) { return std::isalnum(c) || c == '_' || c >= 0x80; }

std::string strip(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && is_space(s[a])) ++a;
    while (b > a && is_space(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string rstrip(const std::string& s, const std::string& chars) {
    size_t b = s.size();
    while (b > 0 && chars.find(s[b - 1]) != std::string::npos) --b;
    return s.substr(0, b);
}

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        while (i < n && is_space(s[i])) ++i;
        if (i >= n) break;
        size_t j = i;
        while (j < n && !is_space(s[j])) ++j;
        out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == sep) {
            out.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

std::string join(const std::vector<std::string>& v, const std::string& sep) {
    std::string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out += sep;
        out += v[i];
    }
    return out;
}

bool starts_with(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool ends_with(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
std::string upper(std::string s) {
    for (auto& c : s) c = (char)std::toupper((unsigned char)c);
    return s;
}
std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// ---------------------------------------------------------------------------------------
// paths
// ---------------------------------------------------------------------------------------

static size_t drive_len(const std::string& p) {
    if (!WINDOWS) return 0;
    if (p.size() >= 2 && std::isalpha((unsigned char)p[0]) && p[1] == ':') return 2;
    return 0;
}

bool isabs(const std::string& p) {
    if (p.empty()) return false;
    if (p[0] == '/') return true;
    if (WINDOWS) {
        if (p[0] == '\\') return true;
        size_t d = drive_len(p);
        if (d && p.size() > d && (p[d] == '/' || p[d] == '\\')) return true;
    }
    return false;
}

std::string norm(const std::string& in) {
    if (in.empty()) return ".";
    std::string p = in;
    std::replace(p.begin(), p.end(), '\\', '/');
    std::string prefix;
    size_t d = drive_len(p);
    if (d) {
        prefix = p.substr(0, d);
        p = p.substr(d);
    }
    std::string root;
    size_t lead = 0;
    while (lead < p.size() && p[lead] == '/') ++lead;
    if (lead == 2 && !d) root = "//";
    else if (lead >= 1) root = "/";
    std::vector<std::string> comps;
    for (auto& c : split(p.substr(lead), '/')) {
        if (c.empty() || c == ".") continue;
        if (c == "..") {
            if (!comps.empty() && comps.back() != "..") comps.pop_back();
            else if (root.empty()) comps.push_back(c);
            continue;
        }
        comps.push_back(c);
    }
    std::string out = prefix + root + join(comps, "/");
    return out.empty() ? "." : out;
}

std::string pjoin(const std::string& a, const std::string& b) {
    if (isabs(b) || a.empty()) return b;
    if (a.back() == '/' || a.back() == '\\') return a + b;
    return a + "/" + b;
}

std::string dirname(const std::string& p) {
    size_t i = p.find_last_of(WINDOWS ? "/\\" : "/");
    if (i == std::string::npos) {
        size_t d = drive_len(p);
        return p.substr(0, d);
    }
    std::string head = p.substr(0, i + 1);
    size_t d = drive_len(head);
    std::string body = head.substr(d);
    bool all_sep = !body.empty() && body.find_first_not_of(WINDOWS ? "/\\" : "/") == std::string::npos;
    if (!all_sep) head = head.substr(0, d) + rstrip(body, WINDOWS ? "/\\" : "/");
    return head;
}

std::string basename(const std::string& p) {
    size_t i = p.find_last_of(WINDOWS ? "/\\" : "/");
    if (i == std::string::npos) return p.substr(drive_len(p));
    return p.substr(i + 1);
}

std::pair<std::string, std::string> splitext(const std::string& p) {
    std::string b = basename(p);
    size_t dot = b.rfind('.');
    if (dot == std::string::npos) return {p, ""};
    size_t first = b.find_first_not_of('.');
    if (first == std::string::npos || dot < first) return {p, ""};
    size_t cut = p.size() - (b.size() - dot);
    return {p.substr(0, cut), p.substr(cut)};
}

std::string cwd() {
    std::error_code ec;
    return S(fs::current_path(ec));
}

std::string abspath(const std::string& p) { return isabs(p) ? norm(p) : norm(pjoin(cwd(), p)); }

bool path_eq(const std::string& a, const std::string& b) { return WINDOWS ? lower(a) == lower(b) : a == b; }

std::string relpath(const std::string& p, const std::string& start) {
    auto comps = [](const std::string& s) {
        std::vector<std::string> out;
        for (auto& c : split(norm(s), '/'))
            if (!c.empty()) out.push_back(c);
        return out;
    };
    auto a = comps(abspath(p)), b = comps(abspath(start));
    size_t i = 0;
    while (i < a.size() && i < b.size() && path_eq(a[i], b[i])) ++i;
    std::vector<std::string> r(b.size() - i, "..");
    r.insert(r.end(), a.begin() + i, a.end());
    return r.empty() ? "." : join(r, "/");
}

bool under(const std::string& p0, const std::string& root0) {
    std::string p = WINDOWS ? lower(p0) : p0, root = WINDOWS ? lower(root0) : root0;
    root = rstrip(root, "/");
    return p == root || starts_with(p, root + "/");
}

static std::unordered_map<std::string, std::string> g_real;
static std::unordered_map<std::string, bool> g_isfile;
static std::unordered_map<std::string, std::optional<std::string>> g_hash;

std::string real(const std::string& p) {
    auto it = g_real.find(p);
    if (it != g_real.end()) return it->second;
    std::error_code ec;
    fs::path wc = fs::weakly_canonical(P(abspath(p)), ec);
    std::string r = ec ? norm(abspath(p)) : norm(S(wc));
    g_real.emplace(p, r);
    return r;
}

bool isfile(const std::string& p) {
    auto it = g_isfile.find(p);
    if (it != g_isfile.end()) return it->second;
    std::error_code ec;
    bool r = fs::is_regular_file(P(p), ec);
    g_isfile.emplace(p, r);
    return r;
}

bool isdir(const std::string& p) {
    std::error_code ec;
    return fs::is_directory(P(p), ec);
}

bool exists(const std::string& p) {
    std::error_code ec;
    return fs::exists(P(p), ec);
}

bool read_file(const std::string& p, std::string& out) {
    std::ifstream f(P(p), std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool write_file(const std::string& p, const std::string& data) {
    std::ofstream f(P(p), std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << data;
    return (bool)f;
}

bool make_dirs(const std::string& p) {
    std::error_code ec;
    fs::create_directories(P(p), ec);
    return isdir(p);
}

std::vector<std::string> list_dir(const std::string& p) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::directory_iterator it(P(p), ec), end; !ec && it != end; it.increment(ec)) {
        auto u = it->path().filename().u8string();
        out.emplace_back(u.begin(), u.end());
    }
    return out;
}

std::optional<std::string> file_hash(const std::string& p) {
    std::string r = real(p);
    auto it = g_hash.find(r);
    if (it != g_hash.end()) return it->second;
    std::string data;
    std::optional<std::string> h;
    if (read_file(p, data)) {
        // Two independent 64-bit FNV-1a variants + size: content *equality* is all that is needed.
        uint64_t a = 1469598103934665603ULL, b = 0x84222325cbf29ce4ULL;
        for (unsigned char c : data) {
            a = (a ^ c) * 1099511628211ULL;
            b = (b ^ (unsigned char)(c + 0x5b)) * 0x100000001b3ULL;
            b ^= b >> 29;
        }
        h = fmt("%s-%s-%s", std::to_string(data.size()), std::to_string(a), std::to_string(b));
    }
    g_hash.emplace(r, h);
    return h;
}

bool file_stat(const std::string& p, long long& size, long long& mtime) {
#ifdef _WIN32
    struct _stat64 st;
    std::wstring w = P(p).wstring();
    if (_wstat64(w.c_str(), &st) != 0) return false;
#else
    struct stat st;
    if (::stat(p.c_str(), &st) != 0) return false;
#endif
    size = (long long)st.st_size;
    mtime = (long long)st.st_mtime;
    return true;
}

std::string make_temp_dir() {
    std::error_code ec;
    fs::path base = fs::temp_directory_path(ec);
    std::mt19937_64 rng((uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() ^
                        (uint64_t)(uintptr_t)&rng);
    for (int i = 0; i < 100; ++i) {
        fs::path d = base / ("incgraph-" + std::to_string(rng() % 100000000ULL));
        if (fs::create_directory(d, ec)) return S(d);
    }
    die("could not create a temporary directory");
}

void remove_tree(const std::string& p) {
    std::error_code ec;
    fs::remove_all(P(p), ec);
}

bool copy_file(const std::string& from, const std::string& to) {
    std::error_code ec;
    return fs::copy_file(P(from), P(to), fs::copy_options::overwrite_existing, ec);
}

std::string getenv_str(const char* name, bool* set) {
#ifdef _WIN32
    std::wstring wn(name, name + std::strlen(name));
    DWORD n = GetEnvironmentVariableW(wn.c_str(), nullptr, 0);
    if (set) *set = n != 0;
    if (!n) return "";
    std::wstring w(n, L'\0');
    n = GetEnvironmentVariableW(wn.c_str(), &w[0], n);
    w.resize(n);
    auto u = fs::path(w).u8string();
    return std::string(u.begin(), u.end());
#else
    const char* v = std::getenv(name);
    if (set) *set = v != nullptr;
    return v ? v : "";
#endif
}

std::string self_exe() {
#if defined(_WIN32)
    std::wstring buf(32768, L'\0');
    DWORD n = GetModuleFileNameW(nullptr, &buf[0], (DWORD)buf.size());
    buf.resize(n);
    return norm(S(fs::path(buf)));
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t sz = sizeof(buf);
    if (_NSGetExecutablePath(buf, &sz) == 0) return real(buf);
    return "";
#else
    std::error_code ec;
    auto p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? "" : norm(S(p));
#endif
}

// ---------------------------------------------------------------------------------------
// processes
// ---------------------------------------------------------------------------------------

static std::string universal_newlines(std::string s) {
    s = replace_all(s, "\r\n", "\n");
    std::replace(s.begin(), s.end(), '\r', '\n');
    return s;
}

std::string shell_quote(const std::string& s) {
    if (s.empty()) return "''";
    bool safe = true;
    for (unsigned char c : s)
        if (!(std::isalnum(c) || std::strchr("@%+=:,./-_", c))) safe = false;
    if (safe) return s;
    return "'" + replace_all(s, "'", "'\"'\"'") + "'";
}

#ifdef _WIN32
static std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

// Quote one argument for CommandLineToArgvW / the MSVC runtime.
static std::wstring win_quote(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\n\v\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    for (size_t i = 0;; ++i) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { ++i; ++bs; }
        if (i == a.size()) { out.append(bs * 2, L'\\'); break; }
        if (a[i] == L'"') { out.append(bs * 2 + 1, L'\\'); out.push_back(L'"'); }
        else { out.append(bs, L'\\'); out.push_back(a[i]); }
    }
    out.push_back(L'"');
    return out;
}

static std::wstring win_cmdline(const std::vector<std::string>& cmd) {
    std::wstring line;
    for (size_t i = 0; i < cmd.size(); ++i) {
        if (i) line += L' ';
        line += win_quote(widen(cmd[i]));
    }
    return line;
}

static void read_all(HANDLE h, std::string* out) {
    char buf[65536];
    DWORD n;
    while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n) out->append(buf, n);
}

ProcResult run_capture(const std::vector<std::string>& cmd, const std::string& dir) {
    ProcResult r;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE out_r, out_w, err_r, err_w;
    CreatePipe(&out_r, &out_w, &sa, 0);
    CreatePipe(&err_r, &err_w, &sa, 0);
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    PROCESS_INFORMATION pi{};
    std::wstring line = win_cmdline(cmd), wdir = widen(dir);
    BOOL ok = CreateProcessW(nullptr, &line[0], nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                             dir.empty() ? nullptr : wdir.c_str(), &si, &pi);
    CloseHandle(out_w);
    CloseHandle(err_w);
    if (!ok) {
        CloseHandle(out_r);
        CloseHandle(err_r);
        r.rc = 127;
        r.err = "incgraph: cannot run " + (cmd.empty() ? std::string() : cmd[0]);
        return r;
    }
    std::thread t([&] { read_all(err_r, &r.err); });
    read_all(out_r, &r.out);
    t.join();
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    r.rc = (int)code;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(out_r);
    CloseHandle(err_r);
    r.out = universal_newlines(r.out);
    r.err = universal_newlines(r.err);
    return r;
}

int run_inherit(const std::vector<std::string>& cmd, bool stdout_to_stderr) {
    std::cout.flush();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(stdout_to_stderr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    std::wstring line = win_cmdline(cmd);
    if (!CreateProcessW(nullptr, &line[0], nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        esay("incgraph: cannot run " + (cmd.empty() ? std::string() : cmd[0]));
        return 127;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
#else
static std::vector<char*> argv_of(const std::vector<std::string>& cmd) {
    std::vector<char*> v;
    for (auto& s : cmd) v.push_back(const_cast<char*>(s.c_str()));
    v.push_back(nullptr);
    return v;
}

static int wait_rc(pid_t pid) {
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (WIFEXITED(st)) return WEXITSTATUS(st);
    if (WIFSIGNALED(st)) return 128 + WTERMSIG(st);
    return 1;
}

// Start `cmd` with stdout/stderr redirected (fd -1 = inherit). posix_spawn (vfork-like) where it can change
// directory itself: fork() would copy the page tables of a large analysis process for every compiler run.
static pid_t spawn(const std::vector<std::string>& cmd, const std::string& dir, int out_fd, int err_fd,
                   const std::vector<int>& close_fds) {
    auto argv = argv_of(cmd);
#ifdef INCGRAPH_SPAWN_CHDIR
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // macOS 26 renamed it; the _np name still works
#endif
    if (!dir.empty()) posix_spawn_file_actions_addchdir_np(&fa, dir.c_str());
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
    if (out_fd >= 0) posix_spawn_file_actions_adddup2(&fa, out_fd, 1);
    if (err_fd >= 0) posix_spawn_file_actions_adddup2(&fa, err_fd, 2);
    for (int fd : close_fds) posix_spawn_file_actions_addclose(&fa, fd);
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);
    return rc == 0 ? pid : -1;
#else
    pid_t pid = fork();
    if (pid == 0) {
        if (!dir.empty() && chdir(dir.c_str()) != 0) _exit(127);
        if (out_fd >= 0) dup2(out_fd, 1);
        if (err_fd >= 0) dup2(err_fd, 2);
        for (int fd : close_fds) close(fd);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    return pid;
#endif
}

ProcResult run_capture(const std::vector<std::string>& cmd, const std::string& dir) {
    ProcResult r;
    int po[2], pe[2];
    if (pipe(po) || pipe(pe)) die("pipe() failed");
    std::cout.flush();
    pid_t pid = spawn(cmd, dir, po[1], pe[1], {po[0], po[1], pe[0], pe[1]});
    if (pid < 0) {
        close(po[0]); close(po[1]); close(pe[0]); close(pe[1]);
        r.rc = 127;
        r.err = "incgraph: cannot run " + (cmd.empty() ? std::string() : cmd[0]);
        return r;
    }
    close(po[1]);
    close(pe[1]);
    struct pollfd fds[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
    std::string* dst[2] = {&r.out, &r.err};
    int open_fds = 2;
    char buf[65536];
    while (open_fds) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int k = 0; k < 2; ++k) {
            if (fds[k].fd < 0 || !(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(fds[k].fd, buf, sizeof(buf));
            if (n > 0) dst[k]->append(buf, (size_t)n);
            else if (n == 0 || errno != EINTR) {
                close(fds[k].fd);
                fds[k].fd = -1;
                --open_fds;
            }
        }
    }
    r.rc = wait_rc(pid);
    r.out = universal_newlines(r.out);
    r.err = universal_newlines(r.err);
    return r;
}

int run_inherit(const std::vector<std::string>& cmd, bool stdout_to_stderr) {
    std::cout.flush();
    std::cerr.flush();
    pid_t pid = spawn(cmd, "", stdout_to_stderr ? 2 : -1, -1, {});
    if (pid < 0) esay("incgraph: cannot run " + (cmd.empty() ? std::string() : cmd[0]));
    if (pid < 0) return 127;
    return wait_rc(pid);
}
#endif

std::vector<std::string> shlex_split(const std::string& s, bool posix, bool* ok) {
    std::vector<std::string> out;
    std::string cur;
    bool have = false;
    size_t i = 0, n = s.size();
    if (ok) *ok = true;
    while (i < n) {
        char c = s[i];
        if (is_space(c)) {
            if (have) { out.push_back(cur); cur.clear(); have = false; }
            ++i;
            continue;
        }
        have = true;
        if (posix) {
            if (c == '\\' && i + 1 < n) { cur += s[i + 1]; i += 2; continue; }
            if (c == '\'') {
                size_t j = s.find('\'', i + 1);
                if (j == std::string::npos) { if (ok) *ok = false; return split_ws(s); }
                cur += s.substr(i + 1, j - i - 1);
                i = j + 1;
                continue;
            }
            if (c == '"') {
                ++i;
                bool closed = false;
                while (i < n) {
                    if (s[i] == '\\' && i + 1 < n && std::strchr("\\\"$`\n", s[i + 1])) { cur += s[i + 1]; i += 2; continue; }
                    if (s[i] == '"') { closed = true; ++i; break; }
                    cur += s[i++];
                }
                if (!closed) { if (ok) *ok = false; return split_ws(s); }
                continue;
            }
            cur += c;
            ++i;
        } else {
            // Non-POSIX (Windows) mode: quotes group words but are kept in the token.
            if (c == '"' || c == '\'') {
                size_t j = s.find(c, i + 1);
                if (j == std::string::npos) { if (ok) *ok = false; return split_ws(s); }
                cur += s.substr(i, j - i + 1);
                i = j + 1;
                continue;
            }
            cur += c;
            ++i;
        }
    }
    if (have) out.push_back(cur);
    return out;
}

}  // namespace ig
