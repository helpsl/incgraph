// Header parsing and include resolution with real compiler lookup rules.
#pragma once
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "model.hpp"

namespace ig {

struct Cond {
    std::string d, expr;
    bool neg = false;
};

struct Inc {
    long long line = 0;
    char kind = '"';             // '"' or '<'
    std::string name, directive;
    std::vector<Cond> conds;
};

struct FileInfo {
    std::vector<Inc> includes;
    std::string guard;           // include-guard macro, "" = none
    bool pragma_once = false;
    std::string guard_desc() const;
};

std::string strip_comments(const std::string& text);
const FileInfo& parse_file(const std::string& path);
// 1 = taken, 0 = not taken, -1 = unknown statically
int eval_conds(const std::vector<Cond>& conds, const std::string& lang, const std::set<std::string>& defines);

struct Candidate {
    std::string path;
    const SearchDir* sdir = nullptr;   // nullptr = "directory of the including file"
    bool via_includer = false;
};

struct CandResult {
    std::vector<Candidate> cands;
    std::string status, detail;
};
using CandP = std::shared_ptr<const CandResult>;

std::string severity_of(const std::string& status);
std::pair<std::string, std::string> classify(const std::vector<Candidate>& cands);

struct Edge;
using EdgeP = std::shared_ptr<Edge>;

struct Edge {
    std::string includer;
    long long line = 0;
    char kind = '"';
    std::string name, directive;
    bool conditional = false;
    CandP res;
    const Context* ctx = nullptr;
    bool via_pch = false;
    std::vector<EdgeP> children;
    bool repeat = false;
    std::vector<std::pair<std::string, std::string>> annotations;   // (severity, text)

    const std::vector<Candidate>& cands() const { return res->cands; }
    const std::string& status() const { return res->status; }
    const std::string& detail() const { return res->detail; }
    const Candidate* winner() const { return res->cands.empty() ? nullptr : &res->cands[0]; }
    std::string winner_real() const;    // "" = none
    std::string severity() const { return severity_of(res->status); }
};

std::vector<EdgeP> walk_edges(const std::vector<EdgeP>& edges);   // pre-order

extern const std::set<std::string> FRAMEWORK_KINDS;

// real path -> Edge that first included it (nullptr for roots), plus GCC #pragma once identities.
struct VisitState {
    OMap<EdgeP> seen;
    bool track_once = true;
    std::unordered_map<std::string, std::string> once;   // (size, mtime, hash) -> real path (GCC only)
    bool contains(const std::string& r) const { return seen.contains(r); }
    size_t size() const { return seen.size(); }
};

// Resolves includes in one Context. `visited` is shared across resolvers of the same TU so
// that files pulled in by forced includes / the PCH count as already included.
class Resolver {
  public:
    Resolver(const Context* ctx, VisitState* visited, bool follow_system = false, int max_depth = 64,
             bool via_pch = false, std::optional<bool> msvc = std::nullopt);
    CandP candidates(const std::string& name, char kind, const std::vector<std::string>& stack,
                     std::optional<int> start_after = std::nullopt);
    std::vector<EdgeP> walk(const std::string& root);
    EdgeP forced_include(const std::string& path, const std::string& tu, const std::string& cwd);

  private:
    void expand(const EdgeP& e, const std::vector<std::string>& stack, std::optional<int> found_idx, int depth);
    std::vector<EdgeP> walk_impl(const std::string& path, const std::vector<std::string>& stack,
                                 std::optional<int> found_idx, int depth);
    const Context* ctx_;
    bool msvc_, follow_system_, via_pch_;
    int max_depth_;
    VisitState* visited_;
};

}  // namespace ig
