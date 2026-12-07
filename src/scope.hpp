// Ownership classification: which files are the user's code ("owned"), third-party ("external") or
// compiler/system ("system").
//
// Signals, in precedence order:
//   1. explicit overrides: --owned / --external path globs, --owned-project / --external-project,
//      or the same keys in <source>/.incgraph.json
//   2. compiler implicit include dirs                                  -> system
//   3. the most specific (longest) matching root:
//        - CMake sub-projects (every project() call: FetchContent, CPM, add_subdirectory(...)) are external when
//          their sources are outside the source tree / in a dependency-manager dir, under a vendored
//          directory name (third_party/, external/, vendor/, ...), in a git submodule, or (only with
//          --system-is-external) when all their targets are SYSTEM; otherwise owned
//        - dependency-manager dirs (FetchContent base dir, CPM cache, vcpkg, Conan) -> external
//        - include dirs of IMPORTED targets (find_package) outside the source tree    -> external
//        - the source tree and the build tree (generated headers)                     -> owned
//   4. vendored directory names inside an owned tree                                  -> external
//   5. anything else outside the source/build trees                                   -> external
//
// SYSTEM (-isystem / the SYSTEM target property) is deliberately NOT treated as "external" by default:
// projects often mark their own include dirs SYSTEM to silence warnings, and hiding those would hide
// real clashes between the user's headers and third-party ones.
#pragma once
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "analyze.hpp"

namespace ig {

extern const char* const OWNED;
extern const char* const EXTERNAL;
extern const char* const SYSTEM;

bool fnmatch(const std::string& name, const std::string& pattern);

struct ScopeArgs {
    std::vector<std::string> owned, external, owned_projects, external_projects;
    std::string submodules;          // "" = not given
    bool system_is_external = false;
};

struct ScopeConfig {
    std::vector<std::string> owned, external;
    std::set<std::string> owned_projects, external_projects;
    std::vector<std::string> vendor_dirs;
    std::string submodules = "external";
    bool system_is_external = false;
    std::string file;                // config file used, "" = none

    ScopeConfig();
    static ScopeConfig load(const std::string& source_dir, const std::string& path, const ScopeArgs& args);
};

struct ScopeRoot {
    std::string path, cls, reason, label;
};

struct Classified {
    std::string cls, reason, label;
};

class Scope {
  public:
    Scope(Model* model, ScopeConfig cfg = ScopeConfig());
    Classified classify(const std::string& path);
    bool is_owned(const std::string& path) { return classify(path).cls == OWNED; }
    std::string tag(const std::string& path);
    std::pair<std::string, std::string> target_class(const std::string& tname);

    Model* model;
    ScopeConfig cfg;
    std::vector<ScopeRoot> roots;
    std::map<int, std::pair<std::string, std::string>> project_class;

  private:
    void add(const std::string& path, const std::string& cls, const std::string& reason, const std::string& label = "");
    std::vector<std::string> submodules() const;
    std::string vendor_component(const std::string& path) const;
    std::pair<std::string, std::string> classify_project(const Project& p,
                                                         const std::vector<std::pair<std::string, std::string>>& dep_dirs,
                                                         const std::vector<std::string>& submods);
    std::string glob_match(const std::string& path, const std::vector<std::string>& patterns) const;
    Classified classify_uncached(const std::string& path);
    void build();

    std::string src_, src_real_;
    std::map<std::string, Classified> cache_;
};

std::vector<std::string> involved_files(const Finding& f);
bool in_scope(Scope& scope, const Finding& f);
std::string relation(Scope& scope, const Finding& f);

}  // namespace ig
