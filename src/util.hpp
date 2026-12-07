// Small portable helpers: string formatting, path handling, cached file-system queries, colours, processes.
#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ig {

// ---- printf-style formatting with std::string arguments ---------------------------------
struct FArg {
    bool is_int = false;
    std::string s;
    long long i = 0;
    FArg(const std::string& v) : s(v) {}
    FArg(const char* v) : s(v ? v : "None") {}
    FArg(int v) : is_int(true), i(v) {}
    FArg(long v) : is_int(true), i(v) {}
    FArg(long long v) : is_int(true), i(v) {}
    FArg(unsigned v) : is_int(true), i(v) {}
    FArg(unsigned long v) : is_int(true), i((long long)v) {}
    FArg(unsigned long long v) : is_int(true), i((long long)v) {}
};
std::string format_impl(const char* fmt, const std::vector<FArg>& args);
// Supports %s %d %r %% with '-' flag and width (number or '*'); widths count UTF-8 code points.
template <class... A>
std::string fmt(const char* f, A&&... a) { return format_impl(f, std::vector<FArg>{FArg(std::forward<A>(a))...}); }

// ---- output ----------------------------------------------------------------------------
extern std::ostream* g_out;                 // stdout, or a capture buffer
void say(const std::string& line);          // line + "\n" to g_out
void esay(const std::string& line);         // to stderr
[[noreturn]] void die(const std::string& msg, int code = 2);

struct Capture {                            // redirect say() into a string for the scope's lifetime
    Capture();
    ~Capture();
    std::string str() const;
  private:
    std::ostream* saved_;
    std::unique_ptr<std::ostream> buf_;
};

extern bool USE_COLOR;
struct Glyphs { std::string branch, last, pipe, space, ellipsis; };
extern Glyphs GLYPHS;
void setup_console();
std::string color(const std::string& s, const std::string& code);
std::string sev_color(const std::string& sev, const std::string& s);
int sev_order(const std::string& sev);      // error 0, warning 1, note 2, other 9

// ---- strings ---------------------------------------------------------------------------
std::string strip(const std::string& s);
std::string rstrip(const std::string& s, const std::string& chars = " \t\n\r\f\v");
std::vector<std::string> split_ws(const std::string& s);                 // str.split()
std::vector<std::string> split(const std::string& s, char sep);          // str.split(sep)
std::string join(const std::vector<std::string>& v, const std::string& sep);
bool starts_with(const std::string& s, const std::string& p);
bool ends_with(const std::string& s, const std::string& p);
std::string lower(std::string s);
std::string upper(std::string s);
std::string replace_all(std::string s, const std::string& from, const std::string& to);
size_t u8len(const std::string& s);
bool is_space(char c);
bool is_word(unsigned char c);

// ---- paths (always '/' separated internally) --------------------------------------------
std::string norm(const std::string& p);            // os.path.normpath + '/' separators
bool isabs(const std::string& p);
std::string pjoin(const std::string& a, const std::string& b);
std::string dirname(const std::string& p);
std::string basename(const std::string& p);
std::pair<std::string, std::string> splitext(const std::string& p);
std::string abspath(const std::string& p);
std::string relpath(const std::string& p, const std::string& start);
std::string cwd();
bool under(const std::string& p, const std::string& root);   // case-insensitive on Windows
bool path_eq(const std::string& a, const std::string& b);

std::string real(const std::string& p);            // cached realpath
bool isfile(const std::string& p);                 // cached
bool isdir(const std::string& p);
bool exists(const std::string& p);
std::optional<std::string> file_hash(const std::string& p);   // cached content hash (equality only)
bool file_stat(const std::string& p, long long& size, long long& mtime);
bool read_file(const std::string& p, std::string& out);
bool write_file(const std::string& p, const std::string& data);
bool make_dirs(const std::string& p);
std::vector<std::string> list_dir(const std::string& p);     // names, unsorted
std::string make_temp_dir();
void remove_tree(const std::string& p);
bool copy_file(const std::string& from, const std::string& to);
std::string getenv_str(const char* name, bool* set = nullptr);
std::string self_exe();

// ---- processes -------------------------------------------------------------------------
struct ProcResult { int rc = -1; std::string out, err; };
ProcResult run_capture(const std::vector<std::string>& cmd, const std::string& cwd);   // \r\n -> \n
int run_inherit(const std::vector<std::string>& cmd, bool stdout_to_stderr = false);
std::string shell_quote(const std::string& s);
// shlex.split; posix=false keeps quote characters (Windows command lines)
std::vector<std::string> shlex_split(const std::string& s, bool posix, bool* ok = nullptr);

// ---- an insertion-ordered map with string keys (Python dict semantics) ---------------------
template <class V>
class OMap {
  public:
    std::vector<std::pair<std::string, V>> items;
    V* find(const std::string& k) {
        auto it = idx_.find(k);
        return it == idx_.end() ? nullptr : &items[it->second].second;
    }
    const V* find(const std::string& k) const {
        auto it = idx_.find(k);
        return it == idx_.end() ? nullptr : &items[it->second].second;
    }
    bool contains(const std::string& k) const { return idx_.count(k) != 0; }
    V& operator[](const std::string& k) {
        auto it = idx_.find(k);
        if (it != idx_.end()) return items[it->second].second;
        idx_.emplace(k, items.size());
        items.emplace_back(k, V());
        return items.back().second;
    }
    // returns {value, inserted}
    std::pair<V*, bool> emplace(const std::string& k, V v) {
        auto it = idx_.find(k);
        if (it != idx_.end()) return {&items[it->second].second, false};
        idx_.emplace(k, items.size());
        items.emplace_back(k, std::move(v));
        return {&items.back().second, true};
    }
    size_t size() const { return items.size(); }
    bool empty() const { return items.empty(); }
    auto begin() { return items.begin(); }
    auto end() { return items.end(); }
    auto begin() const { return items.begin(); }
    auto end() const { return items.end(); }

  private:
    std::unordered_map<std::string, size_t> idx_;
};

// key builder for composite keys
inline std::string key(std::initializer_list<std::string> parts) {
    std::string k;
    for (auto& p : parts) { k += p; k += '\x1f'; }
    return k;
}

}  // namespace ig
