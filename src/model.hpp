// CMake File API + hook dump -> targets, compile contexts, translation units.
#pragma once
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "json.hpp"
#include "util.hpp"

namespace ig {

class Model;
class Scope;

bool is_pch_file(const std::string& p);
bool is_pch_build_source(const std::string& p);
bool is_unity_source(const std::string& p);

using Forced = std::vector<std::pair<std::string, std::string>>;   // (kind, path)
using PchFlags = std::map<std::string, std::string>;                // use/create/binary -> value ("" = flag only)
std::vector<std::string> tokenize(const std::vector<std::string>& fragments);
void parse_compile_flags(const std::vector<std::string>& fragments, Forced& forced, PchFlags& info);

struct Frame {
    std::string file;
    std::optional<long long> line;
    std::optional<std::string> command;
};
using Backtrace = std::vector<Frame>;

struct Origin {
    std::string target, visibility;                          // PRIVATE / PUBLIC / INTERFACE / SOURCE
    std::vector<std::pair<std::string, std::string>> chain;  // [(target, edge visibility)], first = consumer
    bool imported = false;
    std::string note;
    std::string chain_str() const;
    std::string short_str() const;
    json::Value to_json() const;
};

struct SearchDir {
    int index = 0;
    std::string path;            // normalised absolute path
    std::string kind;            // -I, -F, -isystem, -iframework, implicit, implicit-framework
    std::optional<Origin> origin;
    Backtrace backtrace;
    bool implicit() const { return starts_with(kind, "implicit"); }
};

// One compile group of one target: a unique include-resolution environment.
struct Context {
    Model* model = nullptr;
    std::string target;
    int cgi = 0;
    std::string lang, id;
    std::vector<SearchDir> search;
    std::string search_key;
    std::vector<std::string> defines;
    std::set<std::string> define_names;
    std::vector<std::string> fragments;
    Forced forced;
    PchFlags pch_flags;
    std::string pch_file;        // "" = none
    std::vector<std::string> precompile_headers;
    std::vector<std::string> sources;
    bool is_pch_build = false;
    std::string compiler_id, compiler_path;
    bool clang_cl = false, msvc = false, msvc_flags = false, pch_inferred = false;

    std::string label() const;
};

struct Project {
    std::string name;
    std::optional<long long> parent;
    std::vector<std::pair<std::string, std::string>> dirs;   // (source, build)
    std::vector<std::string> targets;
};

class Model {
  public:
    Model(const std::string& build_dir, const std::string& config, const std::vector<std::string>& system_includes);
    Model() = default;   // empty model (unit tests)

    std::string build_dir, source_dir, generator, config;
    bool multi_config = false;
    std::vector<std::string> warnings;
    OMap<json::Value> targets;
    std::vector<Project> projects;
    std::map<std::string, int> target_project;
    OMap<std::vector<std::string>> implicit;
    OMap<std::string> compiler_ids, compiler_paths;
    bool has_hook = false;
    json::Value hook;
    OMap<const json::Value*> hook_targets;
    Scope* scope = nullptr;

    void warn(const std::string& msg);
    std::string abs_src(const std::string& p) const;
    bool in_source(const std::string& p) const;
    std::string rel(const std::string& p, bool absolute = false) const;
    Backtrace backtrace(const json::Value& tj, const json::Value& idx) const;
    std::string bt_str(const Backtrace& bt, bool absolute = false) const;
    Backtrace declared_at(const std::optional<Origin>& origin, const std::string& path) const;

    std::vector<std::string> compile_targets() const;
    std::vector<std::string> target_languages(const std::string& name) const;
    Context* context(const std::string& tname, int cgi);
    std::vector<Context*> target_contexts(const std::string& tname);
    std::string hook_prop(const std::string& tname, const std::string& prop) const;
    std::vector<std::pair<std::string, Context*>> translation_units(const std::vector<std::string>* targets = nullptr);
    Context* pch_context(const std::string& pch_file);
    std::map<std::string, std::string> compiler_id_map() const;
    std::vector<std::string> implicit_for(const std::string& lang) const;
    std::vector<std::string> implicit_frameworks(const std::string& lang) const;

  private:
    std::vector<std::string> roots(bool src) const;
    void infer_pch(Context* ctx);
    std::string resolve_alias(std::string name) const;
    struct Decl {
        std::vector<std::string> own, iface, link, ilink;
        bool imported = false;
    };
    Decl decl(const std::string& tname, const std::string& lang) const;
    const std::map<std::string, std::vector<Origin>>& attribution(const std::string& tname, const std::string& lang);
    std::vector<SearchDir> build_search(const std::string& tname, const json::Value& cg);
    void init_context(Context& c, const std::string& tname, int cgi);

    std::map<std::string, std::map<std::string, std::vector<Origin>>> attr_cache_;
    std::map<std::string, std::unique_ptr<Context>> contexts_;
    bool pch_index_valid_ = false;
    std::map<std::string, Context*> pch_index_;
};

}  // namespace ig
