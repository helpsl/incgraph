#include "scope.hpp"

#include <algorithm>

#include "genex.hpp"

namespace ig {

const char* const OWNED = "owned";
const char* const EXTERNAL = "external";
const char* const SYSTEM = "system";

static const std::vector<std::string> DEFAULT_VENDOR_DIRS = {
    "third_party", "thirdparty", "third-party", "3rdparty", "3rd_party", "external", "externals",
    "extern",      "vendor",     "vendored",    "deps",     "_deps",     "contrib",  "submodules"};

// Python fnmatch semantics (case-sensitive on POSIX, '*' also matches '/').
static bool fnmatch_at(const std::string& s, size_t si, const std::string& p, size_t pi) {
    while (pi < p.size()) {
        char c = p[pi];
        if (c == '*') {
            while (pi < p.size() && p[pi] == '*') ++pi;
            if (pi == p.size()) return true;
            for (size_t k = si; k <= s.size(); ++k)
                if (fnmatch_at(s, k, p, pi)) return true;
            return false;
        }
        if (si >= s.size()) return false;
        if (c == '?') { ++si; ++pi; continue; }
        if (c == '[') {
            size_t j = pi + 1;
            if (j < p.size() && p[j] == '!') ++j;
            if (j < p.size() && p[j] == ']') ++j;
            while (j < p.size() && p[j] != ']') ++j;
            if (j >= p.size()) {   // no closing bracket: literal '['
                if (s[si] != '[') return false;
                ++si; ++pi;
                continue;
            }
            size_t k = pi + 1;
            bool neg = false;
            if (p[k] == '!') { neg = true; ++k; }
            bool match = false;
            for (size_t m = k; m < j;) {   // members are p[k, j); a leading ']' is a member
                if (m + 2 < j && p[m + 1] == '-') {
                    if (s[si] >= p[m] && s[si] <= p[m + 2]) match = true;
                    m += 3;
                } else {
                    if (s[si] == p[m]) match = true;
                    ++m;
                }
            }
            if (match == neg) return false;
            ++si;
            pi = j + 1;
            continue;
        }
#ifdef _WIN32
        if (std::tolower((unsigned char)c) != std::tolower((unsigned char)s[si])) return false;
#else
        if (c != s[si]) return false;
#endif
        ++si;
        ++pi;
    }
    return si == s.size();
}

bool fnmatch(const std::string& name, const std::string& pattern) { return fnmatch_at(name, 0, pattern, 0); }

ScopeConfig::ScopeConfig() : vendor_dirs(DEFAULT_VENDOR_DIRS) {}

static std::vector<std::string> str_list(const json::Value& v) {
    std::vector<std::string> out;
    for (auto& x : v.arr()) out.push_back(x.as_string());
    return out;
}

// Defaults <- <source>/.incgraph.json (or --scope-file) <- command-line options.
ScopeConfig ScopeConfig::load(const std::string& source_dir, const std::string& path0, const ScopeArgs& a) {
    std::string path = path0.empty() ? pjoin(source_dir, ".incgraph.json") : path0;
    json::Value data = json::Value::object();
    if (isfile(path)) {
        json::Value doc;
        std::string err;
        if (!json::load(path, doc, &err)) die("cannot read scope file " + err);
        if (doc.has("scope")) data = doc["scope"];
    }
    ScopeConfig cfg;
    cfg.owned = str_list(data["owned"]);
    cfg.owned.insert(cfg.owned.end(), a.owned.begin(), a.owned.end());
    cfg.external = str_list(data["external"]);
    cfg.external.insert(cfg.external.end(), a.external.begin(), a.external.end());
    for (auto& s : str_list(data["owned_projects"])) cfg.owned_projects.insert(s);
    for (auto& s : a.owned_projects) cfg.owned_projects.insert(s);
    for (auto& s : str_list(data["external_projects"])) cfg.external_projects.insert(s);
    for (auto& s : a.external_projects) cfg.external_projects.insert(s);
    if (data.has("vendor_dirs") && !data["vendor_dirs"].is_null()) cfg.vendor_dirs = str_list(data["vendor_dirs"]);
    for (auto& d : cfg.vendor_dirs) d = lower(d);
    if (!a.submodules.empty()) cfg.submodules = a.submodules;
    else if (!data["submodules"].str().empty()) cfg.submodules = data["submodules"].str();
    cfg.system_is_external = a.system_is_external || data["system_is_external"].boolean();
    cfg.file = isfile(path) ? path : "";
    return cfg;
}

Scope::Scope(Model* m, ScopeConfig c) : model(m), cfg(std::move(c)) {
    src_ = model->source_dir;
    src_real_ = real(model->source_dir);
    build();
}

void Scope::add(const std::string& path, const std::string& cls, const std::string& reason, const std::string& label) {
    if (path.empty()) return;
    std::string p = norm(abspath(path));
    roots.push_back({p, cls, reason, label});
    std::string r = real(p);
    if (r != p) roots.push_back({r, cls, reason, label});
}

std::vector<std::string> Scope::submodules() const {
    std::vector<std::string> out;
    std::string text;
    if (!read_file(pjoin(src_, ".gitmodules"), text)) return out;
    for (auto& line0 : split(text, '\n')) {
        std::string line = strip(line0);
        if (!starts_with(line, "path")) continue;
        std::string rest = strip(line.substr(4));
        if (rest.empty() || rest[0] != '=') continue;
        std::string v = strip(rest.substr(1));
        if (!v.empty()) out.push_back(norm(pjoin(src_, v)));
    }
    return out;
}

// The vendored directory name in `path` relative to the source tree, if any.
std::string Scope::vendor_component(const std::string& path) const {
    for (auto& root : {src_, src_real_}) {
        if (!under(path, root)) continue;
        std::string rel = relpath(path, root);
        auto comps = split(rel, '/');
        if (!splitext(rel).second.empty()) comps.pop_back();
        for (auto& c : comps)
            if (std::find(cfg.vendor_dirs.begin(), cfg.vendor_dirs.end(), lower(c)) != cfg.vendor_dirs.end()) return c;
    }
    return "";
}

static bool truthy_prop(const json::Value& v) {
    std::string s = upper(v.as_string());
    return s == "TRUE" || s == "1" || s == "ON";
}

void Scope::build() {
    Model& m = *model;
    std::vector<std::pair<std::string, std::string>> dep_dirs;   // (path, why)
    const json::Value& ext = m.hook["external_roots"];
    if (ext.members().empty()) dep_dirs.emplace_back(norm(pjoin(m.build_dir, "_deps")), "FetchContent download dir");
    for (auto& kv : ext.members())
        if (!kv.second.str().empty()) dep_dirs.emplace_back(norm(kv.second.str()), kv.first);
    auto submods = submodules();

    for (auto& d : dep_dirs) add(d.first, EXTERNAL, d.second);
    if (cfg.submodules == "external")
        for (auto& sm : submods) add(sm, EXTERNAL, "git submodule", basename(sm));

    // CMake projects
    for (size_t i = 0; i < m.projects.size(); ++i) {
        const Project& p = m.projects[i];
        if (!p.parent) {
            project_class[(int)i] = {OWNED, "top-level project"};
            continue;
        }
        auto cw = classify_project(p, dep_dirs, submods);
        project_class[(int)i] = cw;
        for (auto& d : p.dirs) {
            add(d.first, cw.first, cw.second, p.name);
            add(d.second, cw.first, cw.second, p.name);
        }
    }

    // IMPORTED targets (find_package etc.): their include dirs, when outside the source tree
    for (auto& kv : m.hook_targets) {
        const json::Value& t = *kv.second;
        if (!truthy_prop(t["IMPORTED"])) continue;
        GenexContext gx;
        gx.config = m.config;
        gx.lang = "CXX";
        gx.compiler_ids = m.compiler_id_map();
        for (auto d : eval_list(t["INTERFACE_INCLUDE_DIRECTORIES"].as_string(), gx)) {
            d = norm(d);
            if (isabs(d) && !under(d, src_) && !under(d, src_real_))
                add(d, EXTERNAL, "include dir of IMPORTED target " + kv.first, kv.first);
        }
    }

    // opt-in: SYSTEM-ness as an ownership signal
    if (cfg.system_is_external)
        for (auto& tname : m.compile_targets())
            for (Context* ctx : m.target_contexts(tname))
                for (auto& sd : ctx->search)
                    if (sd.kind == "-isystem")
                        add(sd.path, EXTERNAL, "SYSTEM include dir (--system-is-external)", sd.origin ? sd.origin->target : "");

    add(m.source_dir, OWNED, "project source tree");
    add(m.build_dir, OWNED, "generated in the build tree");
    std::stable_sort(roots.begin(), roots.end(),
                     [](const ScopeRoot& a, const ScopeRoot& b) { return a.path.size() > b.path.size(); });
}

std::pair<std::string, std::string> Scope::classify_project(const Project& p,
                                                            const std::vector<std::pair<std::string, std::string>>& dep_dirs,
                                                            const std::vector<std::string>& submods) {
    if (cfg.owned_projects.count(p.name)) return {OWNED, "--owned-project " + p.name};
    if (cfg.external_projects.count(p.name)) return {EXTERNAL, "--external-project " + p.name};
    std::string src = p.dirs.empty() ? "" : p.dirs[0].first;
    for (auto& d : dep_dirs)
        if (under(src, d.first)) return {EXTERNAL, fmt("%s (project %s)", d.second, p.name)};
    if (!src.empty() && !(under(src, src_) || under(src, src_real_)))
        return {EXTERNAL, fmt("project %s lives outside the source tree", p.name)};
    if (cfg.submodules == "external")
        for (auto& sm : submods)
            if (under(src, sm)) return {EXTERNAL, fmt("project %s is in a git submodule", p.name)};
    std::string v = vendor_component(src + "/x.h");
    if (!v.empty()) return {EXTERNAL, fmt("project %s is under vendored dir '%s/'", p.name, v)};
    bool all_system = !p.targets.empty();
    for (auto& t : p.targets) {
        auto* ht = model->hook_targets.find(t);
        if (!ht || !truthy_prop((**ht)["SYSTEM"])) all_system = false;
    }
    if (all_system) {
        if (cfg.system_is_external) return {EXTERNAL, fmt("all targets of project %s are SYSTEM", p.name)};
        return {OWNED, fmt("sub-project %s inside the source tree (its targets are SYSTEM; pass "
                           "--system-is-external to treat that as third-party)", p.name)};
    }
    return {OWNED, fmt("sub-project %s inside the source tree", p.name)};
}

std::string Scope::glob_match(const std::string& path, const std::vector<std::string>& patterns) const {
    std::vector<std::string> rels = {path};
    for (auto& root : {src_, src_real_})
        if (under(path, root)) rels.push_back(relpath(path, root));
    for (auto pat : patterns) {
        pat = rstrip(replace_all(pat, "\\", "/"), "/");
        for (auto& r : rels)
            if (fnmatch(r, pat) || fnmatch(r, pat + "/*") || under(r, pat)) return pat;
    }
    return "";
}

Classified Scope::classify(const std::string& path) {
    if (path.empty()) return {EXTERNAL, "not found", ""};
    auto it = cache_.find(path);
    if (it != cache_.end()) return it->second;
    Classified c = classify_uncached(path);
    cache_.emplace(path, c);
    return c;
}

Classified Scope::classify_uncached(const std::string& path) {
    std::string pat = glob_match(path, cfg.owned);
    if (!pat.empty()) return {OWNED, "--owned " + pat, ""};
    pat = glob_match(path, cfg.external);
    if (!pat.empty()) return {EXTERNAL, "--external " + pat, ""};
    for (auto& kv : model->implicit)
        for (auto& d : kv.second)
            if (under(path, d) || under(path, real(d))) return {SYSTEM, "compiler implicit include dir", ""};
    for (auto& r : roots) {
        if (!under(path, r.path)) continue;
        if (r.cls == OWNED && (r.reason == "project source tree" || starts_with(r.reason, "sub-project"))) {
            std::string v = vendor_component(path);
            if (!v.empty()) return {EXTERNAL, "vendored dir '" + v + "/'", v};
        }
        return {r.cls, r.reason, r.label};
    }
    return {EXTERNAL, "outside the source and build trees", ""};
}

std::string Scope::tag(const std::string& path) {
    Classified c = classify(path);
    if (c.cls == OWNED) return "yours";
    if (c.cls == SYSTEM) return "system";
    return "3rd-party" + (c.label.empty() ? "" : ":" + c.label);
}

std::pair<std::string, std::string> Scope::target_class(const std::string& tname) {
    auto it = model->target_project.find(tname);
    if (it != model->target_project.end()) {
        auto pc = project_class.find(it->second);
        if (pc != project_class.end()) return pc->second;
    }
    const json::Value* t = model->targets.find(tname);
    if (t && (*t)["paths"].has("source")) {
        Classified c = classify(norm(pjoin(model->source_dir, (*t)["paths"]["source"].str())));
        return {c.cls, c.reason};
    }
    return {OWNED, ""};
}

// Every file a finding is about: the including file, every candidate, PCH-side files.
std::vector<std::string> involved_files(const Finding& f) {
    std::vector<std::string> out;
    if (f.site) {
        out.push_back(f.site->includer);
        for (auto& r : f.site->resolutions)
            for (auto& h : r.second.hits)
                for (auto& c : h.second.cands()) out.push_back(c.path);
    }
    if (f.edge) {
        out.push_back(f.edge->includer);
        for (auto& c : f.edge->cands()) out.push_back(c.path);
    }
    if (f.pch) {
        out.push_back(f.pch->includer);
        for (auto& c : f.pch->cands()) out.push_back(c.path);
    }
    if (f.own) out.push_back(f.own->path);
    if (f.other && !f.other->empty()) out.push_back(*f.other);
    std::vector<std::string> res;
    for (auto& p : out)
        if (!p.empty()) res.push_back(norm(p));
    return res;
}

bool in_scope(Scope& scope, const Finding& f) {
    for (auto& p : involved_files(f))
        if (scope.is_owned(p)) return true;
    return false;
}

// One line explaining how the user's code is involved, or "" when everything involved is the user's.
std::string relation(Scope& scope, const Finding& f) {
    std::string includer;
    std::vector<std::string> winners, cands;
    if (f.site) {
        includer = f.site->includer;
        for (auto& r : f.site->resolutions)
            for (auto& h : r.second.hits) {
                if (!h.second.cands().empty()) winners.push_back(h.second.cands()[0].path);
                for (auto& c : h.second.cands()) cands.push_back(c.path);
            }
    } else {
        includer = f.edge->includer;
        if (!f.edge->cands().empty()) winners.push_back(f.edge->cands()[0].path);
        for (auto& c : f.edge->cands()) cands.push_back(c.path);
        if (f.pch) {
            if (!f.pch->cands().empty()) winners.push_back(f.pch->cands()[0].path);
            for (auto& c : f.pch->cands()) cands.push_back(c.path);
        }
    }
    auto owned = [&](const std::string& p) { return scope.classify(p).cls == OWNED; };
    std::set<std::string> others;
    for (auto& c : cands)
        if (!owned(c)) others.insert(scope.tag(c));
    if (!owned(includer)) {
        std::string who = scope.tag(includer);
        for (auto& w : winners)
            if (owned(w)) return fmt("HIJACK: %s code resolves this include to YOUR header", who);
        for (auto& c : cands)
            if (owned(c))
                return fmt("LATENT: your header of the same name is on %s's search path; it loses today, "
                           "a reorder would hijack it", who);
        return "";
    }
    if (!others.empty())
        return "your include clashes with " + join(std::vector<std::string>(others.begin(), others.end()), ", ") +
               " header(s) of the same name";
    return "";
}

}  // namespace ig
