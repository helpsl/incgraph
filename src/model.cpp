#include "model.hpp"

#include <algorithm>
#include <functional>

#include "genex.hpp"

namespace ig {

#ifdef _WIN32
static const char PATHSEP = ';';
static const bool WIN = true;
#else
static const char PATHSEP = ':';
static const bool WIN = false;
#endif

// ---------------------------------------------------------------------------------------
// names / flags
// ---------------------------------------------------------------------------------------

static bool pch_named(const std::string& p, std::initializer_list<const char*> exts) {
    std::string b = basename(p);
    if (!starts_with(b, "cmake_pch") || b.find('/') != std::string::npos) return false;
    for (const char* e : exts) {
        std::string suffix = std::string(".") + e;
        if (b.size() >= 9 + suffix.size() && ends_with(b, suffix)) return true;
    }
    return false;
}

bool is_pch_file(const std::string& p) { return pch_named(p, {"hxx", "h", "hpp"}); }
// GCC/Clang build the PCH from cmake_pch.hxx.cxx, MSVC from cmake_pch.cxx (Apple multi-arch: cmake_pch_<arch>...)
bool is_pch_build_source(const std::string& p) { return pch_named(p, {"cxx", "c", "cpp", "cc", "m", "mm", "cu"}); }
bool is_unity_source(const std::string& p) { return p.find("/Unity/unity_") != std::string::npos; }

static std::string unquote(std::string t) {
    if (t.size() >= 2 && t.front() == t.back() && (t.front() == '"' || t.front() == '\'')) t = t.substr(1, t.size() - 2);
    return replace_all(t, "\"", "");
}

std::vector<std::string> tokenize(const std::vector<std::string>& fragments) {
    std::vector<std::string> toks;
    for (auto& frag : fragments) {
        bool ok = true;
        auto parts = shlex_split(frag, !WIN, &ok);
        if (!ok) parts = split_ws(frag);
        for (auto& t : parts) toks.push_back(unquote(t));
    }
    std::vector<std::string> out;
    for (size_t i = 0; i < toks.size(); ++i) {
        if (toks[i] == "-Xclang" && i + 1 < toks.size()) {   // -Xclang X: read Clang's cc1 flags like GCC's
            out.push_back(toks[i + 1]);
            ++i;
            continue;
        }
        out.push_back(toks[i]);
    }
    return out;
}

// Handles GCC (-include), Clang (-Xclang -include / -include-pch / -emit-pch) and
// MSVC / clang-cl (/FI, /Yu, /Yc, /Fp; with or without quotes, '-' or '/' prefix).
void parse_compile_flags(const std::vector<std::string>& fragments, Forced& forced, PchFlags& info) {
    auto toks = tokenize(fragments);
    static const std::map<std::string, std::string> two = {
        {"-include", "include"}, {"--include", "include"}, {"-imacros", "imacros"}, {"/FI", "include"}, {"-FI", "include"}};
    for (size_t i = 0; i < toks.size(); ++i) {
        const std::string& t = toks[i];
        bool has_next = i + 1 < toks.size();
        auto it = two.find(t);
        if (it != two.end() && has_next) {
            forced.emplace_back(it->second, toks[i + 1]);
            ++i;
            continue;
        }
        std::string p3 = t.substr(0, 3);
        if (starts_with(t, "--include=")) forced.emplace_back("include", t.substr(10));
        else if ((p3 == "/FI" || p3 == "-FI") && t.size() > 3) forced.emplace_back("include", t.substr(3));
        else if (p3 == "/Yu" || p3 == "-Yu") info["use"] = t.substr(3);
        else if (p3 == "/Yc" || p3 == "-Yc") info["create"] = t.substr(3);
        else if ((p3 == "/Fp" || p3 == "-Fp") && t.size() > 3) info["binary"] = t.substr(3);
        else if (t == "-include-pch" && has_next) {
            info["use"] = "";
            info["binary"] = toks[i + 1];
            ++i;
        } else if (t == "-emit-pch") info["create"] = "";
        else if (t == "-x" && has_next && ends_with(toks[i + 1], "-header")) info["create"] = "";
    }
}

// ---------------------------------------------------------------------------------------
// Origin / Context
// ---------------------------------------------------------------------------------------

std::string Origin::chain_str() const {
    if (chain.size() <= 1) return "own";
    std::string s = chain[0].first;
    for (size_t i = 1; i < chain.size(); ++i) s += fmt(" -%s-> %s", chain[i].second, chain[i].first);
    return s;
}

std::string Origin::short_str() const { return fmt("%s %s%s", target, visibility, imported ? " IMPORTED" : ""); }

json::Value Origin::to_json() const {
    json::Value o = json::Value::object();
    o.set("target", target);
    o.set("visibility", visibility);
    o.set("imported", imported);
    o.set("via", chain_str());
    o.set("note", note);
    return o;
}

std::string Context::label() const {
    if (is_pch_build) return fmt("%s[pch]", target);
    int groups = 0;
    for (Context* c : model->target_contexts(target))
        if (!c->is_pch_build) ++groups;
    if (groups <= 1) return target;
    std::vector<std::string> names;
    for (auto& s : sources)
        if (!is_pch_build_source(s)) names.push_back(basename(s));
    std::string tag = names.empty() ? std::to_string(cgi)
                                    : names[0] + (names.size() > 1 ? fmt(" +%d", (int)names.size() - 1) : "");
    return fmt("%s[%s]", target, tag);
}

// ---------------------------------------------------------------------------------------
// Model
// ---------------------------------------------------------------------------------------

// CMake reads File API queries *before* configuring, so a query written by the hook during the first
// configure only gets a reply on the next run. Do that run (same cache, same generator) once.
static void regenerate_reply(const std::string& build_dir) {
    std::string query = build_dir + "/.cmake/api/v1/query/client-incgraph/query.json";
    std::string cache = build_dir + "/CMakeCache.txt";
    if (!(isfile(query) && isfile(cache))) return;
    std::string cmake = "cmake", text;
    if (read_file(cache, text)) {
        for (auto& line : split(text, '\n')) {
            if (starts_with(line, "CMAKE_COMMAND:")) {
                size_t eq = line.find('=');
                if (eq != std::string::npos) cmake = strip(line.substr(eq + 1));
                break;
            }
        }
    }
    esay(fmt("incgraph: no File API reply yet; re-running cmake on %s once to produce it", build_dir));
    run_inherit({cmake, build_dir}, true);
}

static json::Value load_reply(const std::string& reply, const std::string& name) {
    json::Value v;
    std::string err;
    if (!json::load(reply + "/" + name, v, &err)) die("cannot read File API reply: " + err);
    return v;
}

Model::Model(const std::string& bdir, const std::string& config_in, const std::vector<std::string>& system_includes) {
    build_dir = norm(abspath(bdir));
    std::string reply = build_dir + "/.cmake/api/v1/reply";
    if (!isdir(reply)) regenerate_reply(build_dir);
    if (!isdir(reply))
        die(fmt("No CMake File API reply in %s.\nRun:  incgraph configure -S <src> -B %s   (or re-run cmake once more)",
                reply, bdir));
    std::vector<std::string> indexes;
    for (auto& f : list_dir(reply))
        if (starts_with(f, "index-") && ends_with(f, ".json")) indexes.push_back(f);
    std::sort(indexes.begin(), indexes.end());
    if (indexes.empty()) die(fmt("No File API index file in %s", reply));
    json::Value index = load_reply(reply, indexes.back());
    const json::Value& gen = index["cmake"]["generator"];
    generator = gen["name"].str();
    multi_config = gen["multiConfig"].boolean();
    std::string codemodel_file, toolchains_file;
    for (auto& o : index["objects"].arr()) {
        if (o["kind"].str() == "codemodel" && codemodel_file.empty()) codemodel_file = o["jsonFile"].str();
        if (o["kind"].str() == "toolchains" && toolchains_file.empty()) toolchains_file = o["jsonFile"].str();
    }
    if (codemodel_file.empty()) die("File API reply has no codemodel object; re-run cmake (the query is now in place).");
    json::Value cm = load_reply(reply, codemodel_file);
    source_dir = norm(cm["paths"]["source"].str());
    const auto& configs = cm["configurations"].arr();
    if (configs.empty()) die("File API codemodel has no configurations");
    std::string want = config_in;
    if (!want.empty() && configs.size() == 1 && configs[0]["name"].str().empty()) want.clear();
    const json::Value* cfg = &configs[0];
    if (!want.empty()) {
        cfg = nullptr;
        for (auto& c : configs)
            if (lower(c["name"].str()) == lower(want)) { cfg = &c; break; }
        if (!cfg) {
            std::vector<std::string> names;
            for (auto& c : configs) names.push_back(c["name"].str().empty() ? "<empty>" : c["name"].str());
            die(fmt("Config %r not found; available: %s", want, join(names, ", ")));
        }
    }
    config = (*cfg)["name"].str();
    std::vector<std::string> tnames;
    for (auto& t : (*cfg)["targets"].arr()) {
        tnames.push_back(t["name"].str());
        targets[t["name"].str()] = load_reply(reply, t["jsonFile"].str());
    }

    // CMake project structure: every project() (incl. FetchContent / add_subdirectory'd ones)
    auto absd = [](const std::string& p, const std::string& base) { return norm(isabs(p) ? p : pjoin(base, p)); };
    std::vector<std::pair<std::string, std::string>> dirs;
    for (auto& d : (*cfg)["directories"].arr())
        dirs.emplace_back(absd(d["source"].str(), source_dir), absd(d["build"].str(), build_dir));
    for (auto& p : (*cfg)["projects"].arr()) {
        Project pr;
        pr.name = p["name"].str();
        if (p.has("parentIndex")) pr.parent = p["parentIndex"].num();
        for (auto& i : p["directoryIndexes"].arr())
            if ((size_t)i.num() < dirs.size()) pr.dirs.push_back(dirs[(size_t)i.num()]);
        for (auto& i : p["targetIndexes"].arr())
            if ((size_t)i.num() < tnames.size()) pr.targets.push_back(tnames[(size_t)i.num()]);
        projects.push_back(pr);
    }
    for (size_t i = 0; i < projects.size(); ++i)
        for (auto& t : projects[i].targets) target_project[t] = (int)i;

    if (!toolchains_file.empty()) {
        json::Value tc = load_reply(reply, toolchains_file);
        for (auto& t : tc["toolchains"].arr()) {
            const json::Value& comp = t["compiler"];
            std::vector<std::string> inc;
            for (auto& p : comp["implicit"]["includeDirectories"].arr()) inc.push_back(norm(p.str()));
            std::string lang = t["language"].str();
            implicit[lang] = inc;
            compiler_ids[lang] = comp["id"].str();
            compiler_paths[lang] = comp["path"].str();
        }
    }

    // MSVC reports no implicit include dirs: they come from the INCLUDE environment variable
    // (set by a VS developer prompt / vcvars) or from --system-include.
    std::vector<std::string> langs;
    for (auto& kv : compiler_ids) langs.push_back(kv.first);
    if (langs.empty()) langs = {"C", "CXX"};
    for (auto& lang : langs) {
        auto* imp = implicit.find(lang);
        bool has_implicit = imp && !imp->empty();
        auto* idp = compiler_ids.find(lang);
        auto* pp = compiler_paths.find(lang);
        bool msvc = (idp && *idp == "MSVC") || (pp && starts_with(lower(basename(*pp)), "clang-cl"));
        if (!system_includes.empty()) {
            std::vector<std::string> v;
            for (auto& p : system_includes) v.push_back(norm(abspath(p)));
            implicit[lang] = v;
        } else if (!has_implicit && msvc) {
            std::vector<std::string> env;
            for (auto& p : split(getenv_str("INCLUDE"), PATHSEP))
                if (!strip(p).empty()) env.push_back(norm(p));
            if (!env.empty()) implicit[lang] = env;
            else
                warn(fmt("%s compiler reports no system include dirs and INCLUDE is not set: system headers will "
                         "show as NOT_FOUND. Run from a VS developer prompt or pass --system-include.", lang));
        }
    }

    std::string hook_file = build_dir + "/incgraph/targets.json";
    if (isfile(hook_file)) {
        std::string err;
        if (!json::load(hook_file, hook, &err)) die("cannot read hook dump: " + err);
        has_hook = true;
        for (auto& m : hook["targets"].members()) hook_targets[m.first] = &m.second;
    }
}

void Model::warn(const std::string& msg) {
    if (std::find(warnings.begin(), warnings.end(), msg) != warnings.end()) return;
    warnings.push_back(msg);
    esay(color("incgraph: warning: " + msg, "33"));
}

std::string Model::abs_src(const std::string& p) const { return norm(isabs(p) ? p : pjoin(source_dir, p)); }

std::vector<std::string> Model::roots(bool src) const {
    const std::string& d = src ? source_dir : build_dir;
    std::string r = real(d);
    if (r == d) return {d};
    return {d, r};   // CMake's spelling and the symlink-resolved one
}

bool Model::in_source(const std::string& p) const {
    for (auto& r : roots(true))
        if (under(p, r)) return true;
    return false;
}

std::string Model::rel(const std::string& p, bool absolute) const {
    if (absolute || p.empty()) return p;
    for (auto& root : roots(true))
        if (under(p, root)) return relpath(p, root);
    for (auto& root : roots(false))
        if (under(p, root)) {
            std::string r = relpath(p, root);
            return r == "." ? "<build>" : "<build>/" + r;
        }
    return p;
}

Backtrace Model::backtrace(const json::Value& tj, const json::Value& idx_v) const {
    Backtrace out;
    if (idx_v.is_null()) return out;
    const json::Value& g = tj["backtraceGraph"];
    const auto& nodes = g["nodes"].arr();
    const auto& files = g["files"].arr();
    const auto& cmds = g["commands"].arr();
    long long idx = idx_v.num(-1);
    int guard = 0;
    while (idx >= 0 && (size_t)idx < nodes.size() && guard++ < 10000) {
        const json::Value& n = nodes[(size_t)idx];
        std::string f = n.has("file") ? files[(size_t)n["file"].num()].str() : "?";
        if (!isabs(f)) f = pjoin(source_dir, f);
        Frame fr;
        fr.file = norm(f);
        if (n.has("line")) fr.line = n["line"].num();
        if (n.has("command")) fr.command = cmds[(size_t)n["command"].num()].str();
        out.push_back(fr);
        idx = n.has("parent") ? n["parent"].num(-1) : -1;
    }
    return out;
}

std::string Model::bt_str(const Backtrace& bt, bool absolute) const {
    for (auto& fr : bt)
        if (fr.command && !fr.command->empty())
            return fmt("%s:%s %s()", rel(fr.file, absolute), fr.line ? std::to_string(*fr.line) : "None", *fr.command);
    return "";
}

Backtrace Model::declared_at(const std::optional<Origin>& origin, const std::string& path) const {
    if (!origin || !targets.contains(origin->target)) return {};
    const json::Value& tj = *targets.find(origin->target);
    for (auto& cg : tj["compileGroups"].arr())
        for (auto& inc : cg["includes"].arr())
            if (norm(inc["path"].str()) == path) return backtrace(tj, inc["backtrace"]);
    return {};
}

std::vector<std::string> Model::compile_targets() const {
    std::vector<std::string> out;
    for (auto& t : targets)
        if (t.second["compileGroups"].size()) out.push_back(t.first);
    return out;
}

std::vector<std::string> Model::target_languages(const std::string& name) const {
    std::set<std::string> s;
    for (auto& cg : (*targets.find(name))["compileGroups"].arr()) s.insert(cg["language"].str());
    return std::vector<std::string>(s.begin(), s.end());
}

Context* Model::context(const std::string& tname, int cgi) {
    std::string k = tname + "#" + std::to_string(cgi);
    auto it = contexts_.find(k);
    if (it != contexts_.end()) return it->second.get();
    auto c = std::make_unique<Context>();
    Context* raw = c.get();
    contexts_.emplace(k, std::move(c));
    init_context(*raw, tname, cgi);
    return raw;
}

void Model::init_context(Context& c, const std::string& tname, int cgi) {
    const json::Value& tj = *targets.find(tname);
    const json::Value& cg = tj["compileGroups"][(size_t)cgi];
    c.model = this;
    c.target = tname;
    c.cgi = cgi;
    c.lang = cg["language"].str();
    c.id = fmt("%s#%d", tname, cgi);
    c.search = build_search(tname, cg);
    for (auto& s : c.search) c.search_key += s.path + '\x1e' + s.kind + '\x1f';
    for (auto& d : cg["defines"].arr()) {
        c.defines.push_back(d["define"].str());
        c.define_names.insert(d["define"].str().substr(0, d["define"].str().find('=')));
    }
    for (auto& f : cg["compileCommandFragments"].arr()) c.fragments.push_back(f["fragment"].str());
    Forced forced;
    parse_compile_flags(c.fragments, forced, c.pch_flags);
    for (auto& kp : forced) {
        std::string p = kp.second;
        if (!isabs(p)) p = pjoin(build_dir, p);
        c.forced.emplace_back(kp.first, norm(p));
    }
    for (auto& kp : c.forced)
        if (is_pch_file(kp.second)) { c.pch_file = kp.second; break; }
    for (auto& h : cg["precompileHeaders"].arr()) c.precompile_headers.push_back(h["header"].str());
    for (auto& i : cg["sourceIndexes"].arr()) c.sources.push_back(abs_src(tj["sources"][(size_t)i.num()]["path"].str()));
    for (auto& s : c.sources)
        if (is_pch_build_source(s)) c.is_pch_build = true;
    if (auto* id = compiler_ids.find(c.lang)) c.compiler_id = *id;
    if (auto* p = compiler_paths.find(c.lang)) c.compiler_path = *p;
    c.clang_cl = starts_with(lower(basename(c.compiler_path)), "clang-cl");
    // MSVC and clang-cl search the directories of every file on the include stack for "..." includes
    c.msvc = c.compiler_id == "MSVC" || c.clang_cl;
    c.msvc_flags = c.msvc;
}

std::vector<Context*> Model::target_contexts(const std::string& tname) {
    std::vector<Context*> out;
    size_t n = (*targets.find(tname))["compileGroups"].size();
    for (size_t i = 0; i < n; ++i) out.push_back(context(tname, (int)i));
    return out;
}

std::string Model::hook_prop(const std::string& tname, const std::string& prop) const {
    auto* t = hook_targets.find(tname);
    return t ? (**t)[prop].as_string() : "";
}

// IDE generators (Visual Studio, Xcode) may express PCH use as project settings instead of flags.
// If a target's compile groups carry no PCH flags at all, infer use from precompileHeaders / REUSE_FROM.
void Model::infer_pch(Context* ctx) {
    if (!ctx->pch_file.empty() || ctx->is_pch_build ||
        !(starts_with(generator, "Visual Studio") || starts_with(generator, "Xcode")))
        return;
    auto groups = target_contexts(ctx->target);
    for (Context* c : groups)
        if (!c->pch_file.empty() || !c->pch_flags.empty()) return;
    std::string donor = hook_prop(ctx->target, "PRECOMPILE_HEADERS_REUSE_FROM");
    if (donor.empty()) donor = ctx->target;
    if (ctx->precompile_headers.empty() && donor == ctx->target) return;
    if (!targets.contains(donor)) return;
    for (Context* c : target_contexts(donor)) {
        if (c->is_pch_build && c->lang == ctx->lang) {
            std::string f = c->pch_file;
            if (f.empty()) {
                for (auto& s : c->sources)
                    for (auto& cand : {pjoin(dirname(s), "cmake_pch.hxx"), pjoin(pjoin(dirname(s), config), "cmake_pch.hxx")})
                        if (isfile(cand)) f = norm(cand);
            }
            if (!f.empty()) {
                ctx->pch_file = f;
                ctx->pch_inferred = true;
                ctx->forced.emplace_back("include", f);
                pch_index_valid_ = false;
                warn(fmt("PCH use of %s inferred from %s (generator %s does not report PCH flags; "
                         "SKIP_PRECOMPILE_HEADERS cannot be detected)", ctx->target, donor, generator));
            }
            return;
        }
    }
}

std::vector<std::pair<std::string, Context*>> Model::translation_units(const std::vector<std::string>* tsel) {
    std::vector<std::pair<std::string, Context*>> out;
    std::vector<std::string> names = tsel ? *tsel : compile_targets();
    static const std::set<std::string> langs = {"C", "CXX", "OBJC", "OBJCXX", "CUDA", "HIP"};
    for (auto& tname : names) {
        const json::Value& tj = *targets.find(tname);
        for (auto& s : tj["sources"].arr()) {
            if (!s.has("compileGroupIndex")) continue;
            int cgi = (int)s["compileGroupIndex"].num();
            std::string p = abs_src(s["path"].str());
            if (is_pch_build_source(p)) continue;
            Context* ctx = context(tname, cgi);
            infer_pch(ctx);
            if (!langs.count(ctx->lang)) continue;
            out.emplace_back(p, ctx);
        }
    }
    return out;
}

// Context that *builds* the given cmake_pch.hxx (the donor for REUSE_FROM).
Context* Model::pch_context(const std::string& pch_file) {
    if (!pch_index_valid_) {
        pch_index_.clear();
        pch_index_valid_ = true;
        for (auto& tname : compile_targets()) {
            for (Context* ctx : target_contexts(tname)) {
                if (!ctx->is_pch_build) continue;
                if (!ctx->pch_file.empty()) pch_index_.emplace(real(ctx->pch_file), ctx);
                for (auto& s : ctx->sources) {
                    if (!is_pch_build_source(s)) continue;
                    std::string d = dirname(s);
                    for (auto& cand : {splitext(s).first, pjoin(d, "cmake_pch.hxx"), pjoin(d, "cmake_pch.h"),
                                       pjoin(pjoin(d, config), "cmake_pch.hxx"), pjoin(pjoin(d, config), "cmake_pch.h")})
                        pch_index_.emplace(real(cand), ctx);
                }
            }
        }
    }
    auto it = pch_index_.find(real(pch_file));
    return it == pch_index_.end() ? nullptr : it->second;
}

std::map<std::string, std::string> Model::compiler_id_map() const {
    std::map<std::string, std::string> m;
    for (auto& kv : compiler_ids) m[kv.first] = kv.second;
    return m;
}

std::vector<std::string> Model::implicit_for(const std::string& lang) const {
    auto* v = implicit.find(lang);
    return v ? *v : std::vector<std::string>();
}

// ---- attribution (hook) --------------------------------------------------------------

std::string Model::resolve_alias(std::string name) const {
    const json::Value& aliases = hook["aliases"];
    for (int i = 0; i < 10; ++i) {
        if (aliases.has(name)) name = aliases[name].str();
        else if (hook_targets.contains(name) && !(**hook_targets.find(name))["ALIASED_TARGET"].str().empty())
            name = (**hook_targets.find(name))["ALIASED_TARGET"].str();
        else break;
    }
    return name;
}

Model::Decl Model::decl(const std::string& tname, const std::string& lang) const {
    const json::Value& ht = **hook_targets.find(tname);
    GenexContext gx;
    gx.config = config;
    gx.lang = lang;
    gx.compiler_ids = compiler_id_map();
    for (auto& kv : hook_targets) gx.known_targets.insert(kv.first);
    std::string base = ht["SOURCE_DIR"].str().empty() ? source_dir : ht["SOURCE_DIR"].str();
    auto dirs = [&](const std::string& v) {
        std::vector<std::string> out;
        for (auto d : eval_list(v, gx)) {
            d = strip(d);
            if (!isabs(d)) d = pjoin(base, d);
            out.push_back(norm(d));
        }
        return out;
    };
    auto links = [&](const std::string& v) {
        std::vector<std::string> out;
        for (auto item : eval_list(v, gx)) {
            item = strip(item);
            if (item.empty() || starts_with(item, "::@")) continue;
            item = resolve_alias(item);
            if (hook_targets.contains(item)) out.push_back(item);
        }
        return out;
    };
    Decl d;
    d.own = dirs(ht["INCLUDE_DIRECTORIES"].as_string());
    d.iface = dirs(ht["INTERFACE_INCLUDE_DIRECTORIES"].as_string());
    d.link = links(ht["LINK_LIBRARIES"].as_string());
    d.ilink = links(ht["INTERFACE_LINK_LIBRARIES"].as_string());
    std::string imp = upper(ht["IMPORTED"].as_string());
    d.imported = imp == "TRUE" || imp == "1" || imp == "ON";
    return d;
}

static bool contains(const std::vector<std::string>& v, const std::string& x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

// normalised dir -> [Origin, ...] (first = the one CMake used first)
const std::map<std::string, std::vector<Origin>>& Model::attribution(const std::string& tname, const std::string& lang) {
    std::string k = tname + '\x1f' + lang;
    auto it = attr_cache_.find(k);
    if (it != attr_cache_.end()) return it->second;
    auto& result = attr_cache_[k];
    if (!has_hook || !hook_targets.contains(tname)) return result;
    auto add = [&](const std::string& d, const Origin& o) {
        result[d].push_back(o);
        std::string r = real(d);
        if (r != d) result[r].push_back(o);
    };
    Decl own = decl(tname, lang);
    for (auto& d : own.own)
        add(d, Origin{tname, contains(own.iface, d) ? "PUBLIC" : "PRIVATE", {{tname, ""}}, own.imported, ""});
    std::set<std::string> visited;
    std::function<void(const std::string&, std::vector<std::pair<std::string, std::string>>)> visit =
        [&](const std::string& dep, std::vector<std::pair<std::string, std::string>> chain) {
            if (visited.count(dep)) return;
            visited.insert(dep);
            Decl dd = decl(dep, lang);
            for (auto& d : dd.iface)
                add(d, Origin{dep, contains(dd.own, d) ? "PUBLIC" : "INTERFACE", chain, dd.imported, ""});
            for (auto& e : dd.ilink) {
                auto c2 = chain;
                c2.emplace_back(e, contains(dd.link, e) ? "PUBLIC" : "INTERFACE");
                visit(e, c2);
            }
        };
    for (auto& dep : own.link) visit(dep, {{tname, ""}, {dep, contains(own.ilink, dep) ? "PUBLIC" : "PRIVATE"}});
    return result;
}

std::vector<SearchDir> Model::build_search(const std::string& tname, const json::Value& cg) {
    const json::Value& tj = *targets.find(tname);
    std::string lang = cg["language"].str();
    const auto& attr = attribution(tname, lang);
    struct Item { std::string path; std::optional<Origin> origin; Backtrace bt; };
    std::vector<Item> normal, system, fw, fw_sys;
    for (auto& inc : cg["includes"].arr()) {
        std::string p = norm(inc["path"].str());
        Backtrace bt = backtrace(tj, inc["backtrace"]);
        std::optional<Origin> origin;
        auto a = attr.find(p);
        if (a == attr.end() || a->second.empty()) a = attr.find(real(p));
        if (a != attr.end() && !a->second.empty()) origin = a->second[0];
        std::string cmd = !bt.empty() && bt[0].command ? *bt[0].command : "";
        if (cmd == "include_directories") {
            if (!origin) origin = Origin{tname, "PRIVATE", {{tname, ""}}, false, ""};
            origin->note = "directory-scoped include_directories()";
        } else if (cmd == "set_source_files_properties" || cmd == "set_property") {
            origin = Origin{tname, "SOURCE", {{tname, ""}}, false, "per-source INCLUDE_DIRECTORIES"};
        }
        (inc["isSystem"].boolean() ? system : normal).push_back({p, origin, bt});
    }
    // Apple frameworks (File API codemodel >= 2.6 / CMake 3.27): <Foo/Bar.h> -> Foo.framework/Headers/Bar.h.
    // Approximation: compilers interleave -I and -F in command-line order; here frameworks follow the
    // include dirs of the same kind.
    for (auto& f : cg["frameworks"].arr())
        (f["isSystem"].boolean() ? fw_sys : fw).push_back({norm(f["path"].str()), std::nullopt, backtrace(tj, f["backtrace"])});
    std::vector<SearchDir> out;
    auto put = [&](std::vector<Item>& items, const char* kind) {
        for (auto& it : items) {
            SearchDir sd;
            sd.index = (int)out.size();
            sd.path = it.path;
            sd.kind = kind;
            sd.origin = it.origin;
            sd.backtrace = it.bt;
            out.push_back(sd);
        }
    };
    put(normal, "-I");
    put(fw, "-F");
    put(system, "-isystem");
    put(fw_sys, "-iframework");
    std::set<std::string> have;
    for (auto& s : out) have.insert(s.path);
    for (auto& p : implicit_for(lang))
        if (!have.count(p)) out.push_back(SearchDir{(int)out.size(), p, "implicit", std::nullopt, {}});
    for (auto& p : implicit_frameworks(lang))
        if (!have.count(p)) out.push_back(SearchDir{(int)out.size(), p, "implicit-framework", std::nullopt, {}});
    return out;
}

// macOS system framework dirs: from the SDK that the implicit include dirs point into.
std::vector<std::string> Model::implicit_frameworks(const std::string& lang) const {
    auto imp = implicit_for(lang);
#ifndef __APPLE__
    bool apple_sdk = false;
    for (auto& d : imp)
        if (d.find("/MacOSX") != std::string::npos || d.find("/iPhone") != std::string::npos) apple_sdk = true;
    if (!apple_sdk) return {};
#endif
    std::vector<std::string> out, res;
    for (auto& d : imp)
        if (ends_with(d, "/usr/include")) out.push_back(d.substr(0, d.size() - 12) + "/System/Library/Frameworks");
    out.push_back("/Library/Frameworks");
    out.push_back("/System/Library/Frameworks");
    std::set<std::string> seen;
    for (auto& d : out)
        if (!seen.count(d) && isdir(d)) {
            seen.insert(d);
            res.push_back(norm(d));
        }
    return res;
}

}  // namespace ig
