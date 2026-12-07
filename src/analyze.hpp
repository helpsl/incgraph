// Whole-codebase analysis: every translation unit, its forced includes and PCH, aggregated per #include site.
#pragma once
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "resolve.hpp"

namespace ig {

struct TU {
    std::string path;
    Context* ctx = nullptr;
    std::string pch_file;              // "" = none
    Context* pch_ctx = nullptr;        // context that built the PCH (donor for REUSE_FROM)
    std::vector<EdgeP> forced, edges, roots;
    std::shared_ptr<VisitState> visited;
    size_t n_files = 0;
    bool pch_reused() const { return pch_ctx && pch_ctx->target != ctx->target; }
};
using TUP = std::shared_ptr<TU>;

// Snapshot of how one #include site resolved in one context.
struct Hit {
    CandP res;
    bool conditional = false, via_pch = false;
    const Context* ctx = nullptr;
    const std::vector<Candidate>& cands() const { return res->cands; }
    const std::string& status() const { return res->status; }
    const std::string& detail() const { return res->detail; }
};

struct Resolution {
    std::string winner;                // real path, "" = not found
    OMap<Hit> hits;                    // ctx id -> Hit
    OMap<int> ctx_tus;                 // ctx id -> number of TUs
    int tu_count = 0;
    std::vector<std::string> examples; // up to 3 TU paths
};

struct Site {
    std::string includer;
    long long line = 0;
    std::string name;
    char kind = '"';
    std::string directive;
    OMap<Resolution> resolutions;      // winner real ("" = not found) -> Resolution
    std::string key() const;
    bool context_dependent() const;
    bool partially_missing() const;
};

struct Finding {
    std::string severity, kind;
    Site* site = nullptr;
    TUP tu;
    const Hit* hit = nullptr;
    const Resolution* res = nullptr;
    EdgeP edge, pch;
    bool has_own = false;
    std::optional<Candidate> own;
    std::optional<std::string> text, other;
    int count = 1;
    std::vector<std::string> examples;
    OMap<int> contexts;
};
using FindingP = std::shared_ptr<Finding>;

struct ChainEnt {
    std::string path;
    long long line = 0;
    bool via_pch = false;
};

struct Tracked {
    Context* ctx = nullptr;
    Context* pch_ctx = nullptr;
    std::string pch_file, example;
    int count = 0;
    std::vector<ChainEnt> chain;
};

std::string site_key(const std::string& includer_real, long long line, const std::string& name, const std::string& directive);

class Analysis {
  public:
    using Filter = std::function<bool(const std::string&, Context*)>;
    Analysis(Model* model, const std::vector<std::string>* targets = nullptr, bool follow_system = false,
             int max_depth = 64, std::optional<bool> msvc = std::nullopt, bool keep_tus = false,
             const std::set<std::string>* only_sources = nullptr, const std::string& track = "", Filter tu_filter = nullptr);
    Analysis& run();
    TUP walk_tu(const std::string& path, Context* ctx);
    void check_pch_shadow(const TUP& tu, const std::vector<EdgeP>& edges, const std::map<std::string, EdgeP>& pch_names,
                          bool record = true);
    static std::vector<ChainEnt> chain(const TU& tu, const std::string& target_real);
    std::vector<FindingP> findings();
    std::vector<std::pair<std::string, long long>> summary() const;

    Model* model;
    std::vector<std::string> targets;
    bool has_targets = false;
    bool follow_system;
    int max_depth;
    std::optional<bool> msvc;
    bool keep_tus;
    std::optional<std::set<std::string>> only_sources;
    std::string track;
    Filter tu_filter;
    int skipped_tus = 0;
    std::vector<TUP> tus;
    OMap<std::unique_ptr<Site>> sites;
    OMap<OMap<std::pair<int, std::string>>> reach;   // real header -> ctx label -> (tu count, example)
    OMap<Tracked> tracked;                            // (ctx id, pch ctx id) -> ...
    OMap<FindingP> pch_findings;
    OMap<Context*> contexts;

  private:
    void check_pch_context(const TUP& tu, const EdgeP& pch_root);
    void pch_finding(const std::string& sev, const std::string& kind, const EdgeP& e, const TUP& tu,
                     std::function<void(Finding&)> fill);
    void aggregate(const TUP& tu);
};

// pch_names key
inline std::string name_key(char kind, const std::string& name) { return std::string(1, kind) + name; }

}  // namespace ig
