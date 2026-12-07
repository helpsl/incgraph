// Text / JSON / DOT rendering.
#pragma once
#include <set>
#include <string>
#include <vector>

#include "scope.hpp"

namespace ig {
namespace report {

extern Scope* SCOPE;              // set by the CLI
extern std::string SCOPE_MODE;    // "owned": only findings that involve the user's files; "all": everything

std::string tag(const std::string& path);
bool finding_visible(const Finding& f);
bool edge_in_scope(const Edge& e);
std::string inc_str(char kind, const std::string& name, const std::string& directive = "include");
std::string sdir_tag(const SearchDir* sd);
std::string origin_str(const Model& model, const SearchDir* sd, bool absolute);
std::string ctx_list(const OMap<int>& labels_counts);
std::string pch_desc(const Model& model, const Context* tu_ctx, const Context* pch_ctx, const std::string& pch_file,
                     bool absolute);

void print_context(Model& model, Context* ctx, bool absolute = false, bool implicit = false);
json::Value search_json(const Model& model, const Context* ctx, bool absolute);
json::Value context_json(Model& model, Context* ctx, bool absolute);
void print_tree(const Model& model, const std::string& root, const std::vector<EdgeP>& edges, bool absolute,
                const std::set<std::string>* in_pch = nullptr);
void print_cands(const Model& model, const std::vector<Candidate>& cands, bool absolute, const std::string& indent = "      ");
int print_findings(const Model& model, std::vector<FindingP> findings, bool absolute = false,
                   const std::string& min_sev = "warning", int limit = 50, const std::string& title = "Findings");
void render(const Model& model, const Finding& f, bool absolute);

json::Value edges_json(const Model& model, const std::vector<EdgeP>& edges, bool absolute);
json::Value site_json(const Model& model, const Site& s, bool absolute);
json::Value finding_json(const Model& model, const Finding& f, bool absolute);

std::string dot_from_sites(const Model& model, const std::vector<const Site*>& sites, bool absolute, bool include_system,
                           const std::string& focus, const std::vector<std::string>& tu_paths);

struct SigEnt {
    std::string includer_real;
    long long line;
    std::string name, winner_real;
    std::vector<std::string> annotations;
};
std::vector<SigEnt> tree_signature(const std::vector<EdgeP>& edges);
std::string sig_key(const std::vector<SigEnt>& sig);

}  // namespace report
}  // namespace ig
