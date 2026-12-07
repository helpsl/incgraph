// incgraph: CMake-aware include-directory and include-graph analyser.
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <set>

#include "args.hpp"
#include "ci.hpp"
#include "hook.hpp"
#include "report.hpp"
#include "verify.hpp"
#include "version.hpp"

using namespace ig;

namespace {

const std::set<std::string> HEADER_EXTS = {".h", ".hh", ".hpp", ".hxx", ".h++", ".inl", ".ipp", ".tcc", ".tpp", ".inc", ".cuh"};

// ---------------------------------------------------------------------------------------
// shared setup
// ---------------------------------------------------------------------------------------

std::unique_ptr<Model> g_model;
std::unique_ptr<Scope> g_scope;

Model& load_model(const Args& a) {
    g_model = std::make_unique<Model>(a.get("build"), a.get("config"), a.list("system_include"));
    ScopeArgs sa;
    sa.owned = a.list("owned");
    sa.external = a.list("external");
    sa.owned_projects = a.list("owned_project");
    sa.external_projects = a.list("external_project");
    sa.submodules = a.get("submodules");
    sa.system_is_external = a.flag("system_is_external");
    ScopeConfig cfg = ScopeConfig::load(g_model->source_dir, a.get("scope_file"), sa);
    g_scope = std::make_unique<Scope>(g_model.get(), cfg);
    g_model->scope = g_scope.get();
    report::SCOPE = g_scope.get();
    report::SCOPE_MODE = a.get("scope", "owned");
    return *g_model;
}

const std::vector<std::string>* sel_targets(Model& model, const Args& a, std::vector<std::string>& store) {
    store = a.list("target");
    if (store.empty()) return nullptr;
    for (auto& t : store)
        if (!model.targets.contains(t))
            die(fmt("Unknown target %r. Compile targets: %s", t, join(model.compile_targets(), ", ")));
    return &store;
}

struct AnalysisOpts {
    bool keep_tus = false;
    const std::set<std::string>* only_sources = nullptr;
    std::string track;
    bool filter_given = false;
};

std::unique_ptr<Analysis> make_analysis(Model& model, const Args& a, const AnalysisOpts& o) {
    static std::vector<std::string> tstore;
    Analysis::Filter filter;
    if (a.flag("skip_external_tus"))
        filter = [&model](const std::string&, Context* ctx) { return model.scope->target_class(ctx->target).first == OWNED; };
    std::optional<bool> msvc;
    if (a.flag("msvc")) msvc = true;
    return std::make_unique<Analysis>(&model, sel_targets(model, a, tstore), a.flag("follow_system"),
                                      a.get_int("max_depth", 64), msvc, o.keep_tus, o.only_sources, o.track, filter);
}

void print_json(const json::Value& v) { say(json::dump(v, 2)); }

[[noreturn]] void finish(int code) {
    std::cout.flush();
    std::exit(code);
}

void exit_on_errors(const Args& a, const std::vector<FindingP>& findings) {
    if (!a.flag("werror")) return;
    for (auto& f : findings)
        if (f->severity == "error" && report::finding_visible(*f)) finish(1);
}

std::string hook_text(const std::string& self) { return replace_all(INCGRAPH_HOOK_TEXT, "@INCGRAPH_SELF@", self); }

bool write_if_changed(const std::string& path, const std::string& text) {
    std::string cur;
    if (read_file(path, cur) && cur == text) return true;
    make_dirs(dirname(path));
    return write_file(path, text);
}

// ---------------------------------------------------------------------------------------
// configure / hook-path
// ---------------------------------------------------------------------------------------

int cmd_configure(const Args& a) {
    std::string build = abspath(a.get("build"));
    std::string qdir = build + "/.cmake/api/v1/query/client-incgraph";
    make_dirs(qdir);
    write_file(qdir + "/query.json",
               "{\"requests\": [{\"kind\": \"codemodel\", \"version\": 2}, {\"kind\": \"toolchains\", \"version\": 1}]}");
    // The hook travels inside this executable; give CMake its own copy in the build tree.
    std::string hook = build + "/incgraph/IncGraphHook.cmake";
    if (!write_if_changed(hook, hook_text(self_exe()))) die("cannot write " + hook);
    std::vector<std::string> extra = a.list("cmake_args");
    std::string via = a.get("hook_via", "auto");
    if (via == "auto") {   // don't clobber a CMAKE_PROJECT_INCLUDE the project already relies on
        via = "project-include";
        for (auto& x : extra)
            if (starts_with(x, "-DCMAKE_PROJECT_INCLUDE") && !starts_with(x, "-DCMAKE_PROJECT_INCLUDE_BEFORE"))
                via = "top-level-includes";
    }
    if (via == "top-level-includes") {
        bool merged = false;
        for (auto& x : extra)
            if (starts_with(x, "-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES")) {
                x += ";" + hook;
                merged = true;
                break;
            }
        if (!merged) extra.push_back("-DCMAKE_PROJECT_TOP_LEVEL_INCLUDES=" + hook);
    } else {
        extra.push_back("-DCMAKE_PROJECT_INCLUDE=" + hook);
    }
    if (a.flag("targets")) extra.push_back("-DINCGRAPH_TARGETS=ON");
    std::vector<std::string> cmd = {a.get("cmake", "cmake"), "-S", a.get("source"), "-B", build};
    cmd.insert(cmd.end(), extra.begin(), extra.end());
    std::vector<std::string> q;
    for (auto& c : cmd) q.push_back(shell_quote(c));
    say("+ " + join(q, " "));
    return run_inherit(cmd);
}

std::string user_cache_dir() {
#ifdef _WIN32
    std::string base = getenv_str("LOCALAPPDATA");
    if (base.empty()) base = getenv_str("TEMP");
#elif defined(__APPLE__)
    std::string base = getenv_str("HOME") + "/Library/Caches";
#else
    std::string base = getenv_str("XDG_CACHE_HOME");
    if (base.empty()) base = getenv_str("HOME") + "/.cache";
#endif
    return norm(base) + "/incgraph/" + INCGRAPH_VERSION;
}

int cmd_hook_path(const Args&) {
    std::string self = self_exe(), dir = dirname(self);
    // An installed copy next to the executable (bin/../share/incgraph) wins ...
    for (auto& cand : {dir + "/IncGraphHook.cmake", dir + "/../share/incgraph/IncGraphHook.cmake"})
        if (isfile(cand)) {
            say(norm(cand));
            return 0;
        }
    // ... otherwise extract the embedded one to a per-user cache directory.
    std::string p = user_cache_dir() + "/IncGraphHook.cmake";
    if (!write_if_changed(p, hook_text(self))) die("cannot write " + p);
    say(p);
    return 0;
}

// ---------------------------------------------------------------------------------------
// targets / scope / dirs
// ---------------------------------------------------------------------------------------

int cmd_targets(const Args& a) {
    Model& model = load_model(a);
    std::vector<std::string> langs;
    for (auto& kv : model.compiler_ids) langs.push_back(kv.first);
    std::sort(langs.begin(), langs.end());
    std::vector<std::string> comps;
    for (auto& l : langs) {
        auto* p = model.compiler_paths.find(l);
        bool clang_cl = p && starts_with(lower(basename(*p)), "clang-cl");
        comps.push_back(fmt("%s=%s%s", l, *model.compiler_ids.find(l), clang_cl ? " (clang-cl)" : ""));
    }
    say(fmt("generator: %s%s; compilers: %s\n", model.generator.empty() ? "?" : model.generator,
            model.multi_config ? fmt(" (multi-config: %s)", model.config) : std::string(), join(comps, ", ")));
    for (auto& t : model.compile_targets()) {
        std::vector<Context*> ctxs;
        for (Context* c : model.target_contexts(t))
            if (!c->is_pch_build) ctxs.push_back(c);
        std::vector<std::string> one = {t};
        size_t tus = model.translation_units(&one).size();
        std::string pch;
        std::set<std::string> pfiles;
        for (Context* c : ctxs)
            if (!c->pch_file.empty()) pfiles.insert(c->pch_file);
        if (!pfiles.empty()) {
            std::set<std::string> donors;
            for (auto& p : pfiles) {
                Context* pc = model.pch_context(p);
                donors.insert(pc ? pc->target : "?");
            }
            pch = "PCH" + (donors == std::set<std::string>{t}
                               ? std::string()
                               : " reused from " + join(std::vector<std::string>(donors.begin(), donors.end()), ","));
        }
        say(fmt("%-28s %-16s %-8s %3d TUs  %2d include context%s  %s", t, (*model.targets.find(t))["type"].str(),
                join(model.target_languages(t), ","), (int)tus, (int)ctxs.size(), ctxs.size() == 1 ? " " : "s", pch));
    }
    if (!model.has_hook)
        say("\n(note: no hook dump found; PRIVATE/PUBLIC/INTERFACE attribution unavailable. Use `configure`.)");
    return 0;
}

int cmd_scope(const Args& a) {
    Model& model = load_model(a);
    Scope& sc = *model.scope;
    bool ab = a.flag("abs");
    say(color("Ownership classification", "1") + (sc.cfg.file.empty() ? "" : fmt("  (config: %s)", sc.cfg.file)));
    say("\nCMake projects:");
    for (size_t i = 0; i < model.projects.size(); ++i) {
        auto& p = model.projects[i];
        auto it = sc.project_class.find((int)i);
        std::pair<std::string, std::string> cw = it == sc.project_class.end() ? std::make_pair(std::string(OWNED), std::string())
                                                                               : it->second;
        std::string src = p.dirs.empty() ? "" : p.dirs[0].first;
        say(fmt("  %-10s %-20s %-40s %s", cw.first, p.name, model.rel(src, ab), color(cw.second, "2")));
    }
    say("\nTargets:");
    auto ct = model.compile_targets();
    std::vector<std::string> all = ct;
    for (auto& kv : model.targets)
        if (std::find(ct.begin(), ct.end(), kv.first) == ct.end()) all.push_back(kv.first);
    for (auto& t : all) {
        auto cw = sc.target_class(t);
        say(fmt("  %-10s %-28s %s", cw.first, t, color(cw.second, "2")));
    }
    say("\nRoots (most specific wins):");
    std::set<std::string> seen;
    for (auto& r : sc.roots) {
        if (seen.count(r.path)) continue;
        seen.insert(r.path);
        say(fmt("  %-10s %-50s %s", r.cls, model.rel(r.path, ab), color(r.reason, "2")));
    }
    say("\nInclude directories in use:");
    OMap<std::set<std::string>> dirs;
    for (auto& t : ct)
        for (Context* ctx : model.target_contexts(t))
            for (auto& sd : ctx->search)
                if (sd.kind != "implicit" && sd.kind != "implicit-framework") dirs[sd.path].insert(sd.kind);
    for (auto& kv : dirs) {
        Classified c = sc.classify(kv.first);
        say(fmt("  %-10s %-50s %s%s", c.cls, model.rel(kv.first, ab), color(c.reason, "2"),
                kv.second.count("-isystem") ? color("  [SYSTEM]", "2") : std::string()));
    }
    say("\nOverride with --owned/--external GLOB, --owned-project/--external-project NAME, or a "
        "<source>/.incgraph.json file: {\"scope\": {\"external\": [\"tools/legacy/*\"], ...}}");
    return 0;
}

int cmd_dirs(const Args& a) {
    Model& model = load_model(a);
    bool ab = a.flag("abs"), as_json = a.get("format") == "json";
    json::Value out = json::Value::object();
    std::vector<std::string> store;
    auto* ts = sel_targets(model, a, store);
    for (auto& t : ts ? *ts : model.compile_targets()) {
        for (Context* ctx : model.target_contexts(t)) {
            if (ctx->is_pch_build && !a.flag("pch")) continue;
            if (a.has("lang") && ctx->lang != a.get("lang")) continue;
            if (as_json) out.set(ctx->id, report::context_json(model, ctx, ab));
            else report::print_context(model, ctx, ab, a.flag("implicit"));
        }
    }
    if (as_json) print_json(out);
    return 0;
}

// ---------------------------------------------------------------------------------------
// analyze
// ---------------------------------------------------------------------------------------

std::vector<FindingP> ci_filter(Model& model, const Args& a, std::vector<FindingP> findings) {
    std::string wb = a.get("write_baseline"), bl = a.get("baseline");
    if (!wb.empty() || !bl.empty() || a.get("format") == "sarif") {
        int floor = sev_order(a.get("min_severity", "warning"));
        std::vector<FindingP> keep;
        for (auto& f : findings)
            if (report::finding_visible(*f) && sev_order(f->severity) <= floor) keep.push_back(f);
        findings = keep;
    }
    if (!wb.empty()) {
        size_t n = ci::write_baseline(model, findings, wb);
        esay(fmt("incgraph: wrote %d finding fingerprint(s) to %s", (int)n, wb));
        finish(0);
    }
    if (!bl.empty()) {
        if (!exists(bl)) die(fmt("baseline %s does not exist (create it with --write-baseline)", bl));
        size_t n_old = 0;
        std::vector<std::string> stale;
        findings = ci::apply_baseline(model, findings, bl, n_old, stale);
        esay(fmt("incgraph: baseline %s: %d known finding(s) suppressed, %d new%s", bl, (int)n_old, (int)findings.size(),
                 stale.empty() ? std::string()
                               : fmt("; %d baseline entr%s fixed - refresh with --write-baseline", (int)stale.size(),
                                     stale.size() == 1 ? "y is" : "ies are")));
    }
    return findings;
}

int cmd_analyze(const Args& a) {
    Model& model = load_model(a);
    bool ab = a.flag("abs");
    AnalysisOpts o;
    o.keep_tus = a.flag("verify");
    auto an = make_analysis(model, a, o);
    an->run();
    if (an->tus.empty()) die("No translation units found");
    std::vector<FindingP> findings = ci_filter(model, a, an->findings());
    std::string format = a.get("format", "text");
    if (format == "sarif") {
        say(json::dump(ci::sarif(model, findings), 1));
        exit_on_errors(a, findings);
        return 0;
    }
    if (a.flag("verify")) {
        int bad = 0;
        for (auto& tu : an->tus) {
            std::string buf;
            int n;
            {
                Capture cap;
                n = verify_tu(model, *tu, ab);
                buf = cap.str();
            }
            if (n) {
                ++bad;
                say(color(fmt("verify mismatch in %s [%s]:", model.rel(tu->path, ab), tu->ctx->label()), "33"));
                say(buf);
            }
        }
        esay(color(fmt("verify: %d/%d translation units match the compiler", (int)an->tus.size() - bad, (int)an->tus.size()),
                   bad ? "1;31" : "32"));
        if (bad && a.flag("werror")) finish(1);
    }
    if (format == "json") {
        json::Value doc = json::Value::object();
        json::Value sum = json::Value::object();
        for (auto& kv : an->summary()) sum.set(kv.first, kv.second);
        doc.set("summary", sum);
        json::Value ctxs = json::Value::object();
        for (auto& kv : an->contexts) ctxs.set(kv.first, report::context_json(model, kv.second, ab));
        doc.set("contexts", ctxs);
        json::Value tus = json::Value::array();
        for (auto& tu : an->tus) {
            json::Value t = json::Value::object();
            t.set("source", model.rel(tu->path, ab));
            t.set("context", tu->ctx->id);
            if (!tu->pch_file.empty()) {
                json::Value p = json::Value::object();
                p.set("file", model.rel(tu->pch_file, ab));
                p.set("built_by", tu->pch_ctx ? json::Value(tu->pch_ctx->id) : json::Value());
                t.set("pch", p);
            } else {
                t.set("pch", json::Value());
            }
            t.set("files_included", (long long)tu->n_files);
            tus.push(t);
        }
        doc.set("translation_units", tus);
        json::Value sites = json::Value::array();
        for (auto& kv : an->sites) {
            const Site& s = *kv.second;
            bool interesting = a.flag("all_sites") || s.context_dependent() || s.resolutions.size() > 1;
            if (!interesting)
                for (auto& r : s.resolutions)
                    for (auto& h : r.second.hits)
                        if (h.second.status() != "OK") interesting = true;
            if (interesting) sites.push(report::site_json(model, s, ab));
        }
        doc.set("sites", sites);
        json::Value headers = json::Value::object();
        for (auto& kv : an->reach) {
            if (!model.in_source(kv.first)) continue;
            json::Value per = json::Value::object();
            for (auto& lk : kv.second) {
                json::Value x = json::Value::object();
                x.set("tu_count", lk.second.first);
                x.set("example", model.rel(lk.second.second, ab));
                per.set(lk.first, x);
            }
            headers.set(model.rel(kv.first, ab), per);
        }
        doc.set("headers", headers);
        json::Value fs = json::Value::array();
        for (auto& f : findings)
            if (report::finding_visible(*f)) fs.push(report::finding_json(model, *f, ab));
        doc.set("findings", fs);
        print_json(doc);
        exit_on_errors(a, findings);
        return 0;
    }
    if (format == "dot") {
        std::vector<const Site*> sites;
        for (auto& kv : an->sites) sites.push_back(kv.second.get());
        std::vector<std::string> tus;
        for (auto& tu : an->tus) tus.push_back(tu->path);
        say(report::dot_from_sites(model, sites, ab, a.flag("follow_system"), a.get("focus"), tus));
        exit_on_errors(a, findings);
        return 0;
    }

    std::map<std::string, long long> s;
    for (auto& kv : an->summary()) s[kv.first] = kv.second;
    say(color(fmt("Analysed %d translation units in %d targets (%d distinct include contexts).", s["translation_units"],
                  s["targets"], s["contexts"]), "1"));
    say(fmt("  %d use a precompiled header (%d reuse another target's PCH), %d unity-build sources.", s["with_pch"],
            s["pch_reused"], s["unity"]));
    say(fmt("  %d files reached (%d inside the source tree), %d distinct #include sites.", s["files_reached"],
            s["project_files_reached"], s["include_sites"]));
    Scope& sc = *model.scope;
    std::map<std::string, int> by_cls;
    for (auto& kv : an->reach) by_cls[sc.classify(kv.first).cls] += 1;
    int ext_tus = 0;
    for (auto& tu : an->tus)
        if (sc.target_class(tu->ctx->target).first != OWNED) ++ext_tus;
    say(fmt("  files reached: %d yours, %d third-party, %d system. %d of the TUs belong to third-party targets%s.",
            by_cls[OWNED], by_cls[EXTERNAL], by_cls[SYSTEM], ext_tus,
            an->skipped_tus ? fmt(" (%d skipped)", an->skipped_tus) : std::string()));
    int multi = 0;
    for (auto& kv : an->reach)
        if (sc.is_owned(kv.first) && kv.second.size() > 1) ++multi;
    say(fmt("  %d of your headers are compiled in more than one include context.\n", multi));
    report::print_findings(model, findings, ab, a.get("min_severity", "warning"), a.get_int("limit", 50));
    exit_on_errors(a, findings);
    return 0;
}

// ---------------------------------------------------------------------------------------
// graph
// ---------------------------------------------------------------------------------------

struct PchState {
    std::set<std::string> visited;
    std::map<std::string, EdgeP> names;
};

PchState pch_state(Analysis& an, Context* ctx, Context* pch_ctx, const std::string& pch_file, const std::string& tu_path) {
    PchState st;
    if (pch_file.empty()) return st;
    VisitState visited;
    Resolver r(pch_ctx ? pch_ctx : ctx, &visited, an.follow_system, an.max_depth, true, an.msvc);
    EdgeP e = r.forced_include(pch_file, tu_path, an.model->build_dir);
    for (auto& pe : walk_edges({e}))
        if (pe->winner() && pe->directive != "-include") st.names.emplace(name_key(pe->kind, pe->name), pe);
    for (auto& kv : visited.seen) st.visited.insert(kv.first);
    return st;
}

int graph_standalone(Model& model, Analysis& an, const Args& a, const std::string& header) {
    bool ab = a.flag("abs");
    say(color(fmt("note: %s is not included by any translation unit%s; analysing it standalone in the context "
                  "of targets that could include it.", model.rel(header, ab),
                  a.has("target") ? " of the selected targets" : ""), "33"));
    std::string hreal = real(header);
    std::vector<Context*> ctxs;
    std::vector<std::string> store;
    auto* ts = sel_targets(model, a, store);
    for (auto& t : ts ? *ts : model.compile_targets())
        for (Context* ctx : model.target_contexts(t)) {
            if (ctx->is_pch_build) continue;
            bool ok = a.flag("all_targets");
            for (auto& s : ctx->search)
                if (!ok && s.kind != "implicit" && s.kind != "implicit-framework" && under(hreal, real(s.path))) ok = true;
            if (ok) ctxs.push_back(ctx);
        }
    if (ctxs.empty()) die(fmt("no target has %s under its include path; use --all-targets", a.get("header")));
    int errors = 0;
    for (Context* ctx : ctxs) {
        VisitState vs;
        vs.track_once = false;
        Resolver r(ctx, &vs, an.follow_system, an.max_depth, false, an.msvc);
        auto edges = r.walk(header);
        say(color(fmt("Context %s [%s]", ctx->label(), ctx->lang), "1"));
        report::print_tree(model, header, edges, ab);
        for (auto& e : walk_edges(edges)) {
            if (e->severity().empty()) continue;
            say(fmt("  %s %s %s  %s:%d", sev_color(e->severity(), upper(e->severity())), e->status(),
                    report::inc_str(e->kind, e->name, e->directive), model.rel(e->includer, ab), e->line));
            say(fmt("      %s", e->detail()));
            report::print_cands(model, e->cands(), ab);
            if (e->severity() == "error") ++errors;
        }
        say("");
    }
    if (a.flag("werror") && errors) finish(1);
    return 0;
}

int cmd_graph(const Args& a) {
    Model& model = load_model(a);
    bool ab = a.flag("abs");
    std::string header = norm(abspath(a.get("header")));
    if (!isfile(header)) die(fmt("Header not found: %s", a.get("header")));
    AnalysisOpts o;
    o.track = header;
    auto an = make_analysis(model, a, o);
    an->run();
    if (an->tracked.empty()) return graph_standalone(model, *an, a, header);

    // Group every (context, PCH) combination by the include graph the header produces there.
    struct Variant {
        std::vector<EdgeP> edges;
        std::vector<const Tracked*> users;
        std::set<std::string> pch_set;
        std::vector<report::SigEnt> sig;
    };
    OMap<Variant> variants;
    for (auto& kv : an->tracked) {
        const Tracked& ent = kv.second;
        PchState ps = pch_state(*an, ent.ctx, ent.pch_ctx, ent.pch_file, ent.example);
        VisitState visited;
        Resolver r(ent.ctx, &visited, an->follow_system, an->max_depth, false, an->msvc);
        auto edges = r.walk(header);
        if (!ps.names.empty()) {
            auto tu = std::make_shared<TU>();
            tu->path = ent.example;
            tu->ctx = ent.ctx;
            tu->pch_ctx = ent.pch_ctx;
            tu->pch_file = ent.pch_file;
            an->check_pch_shadow(tu, edges, ps.names, false);
        }
        auto sig = report::tree_signature(edges);
        auto res = variants.emplace(report::sig_key(sig), Variant{edges, {}, ps.visited, sig});
        res.first->users.push_back(&ent);
    }

    std::set<std::string> site_keys;
    for (auto& kv : variants)
        for (auto& e : walk_edges(kv.second.edges)) site_keys.insert(site_key(real(e->includer), e->line, e->name, e->directive));
    std::vector<FindingP> findings;
    for (auto& f : an->findings()) {
        if (f->site && site_keys.count(f->site->key())) findings.push_back(f);
        else if (f->tu && site_keys.count(site_key(real(f->edge->includer), f->edge->line, f->edge->name, f->edge->directive)))
            findings.push_back(f);
    }

    std::string format = a.get("format", "text");
    if (format == "json") {
        json::Value doc = json::Value::object();
        doc.set("header", model.rel(header, ab));
        json::Value vs = json::Value::array();
        for (auto& kv : variants) {
            json::Value v = json::Value::object();
            json::Value users = json::Value::array();
            for (auto* u : kv.second.users) {
                json::Value x = json::Value::object();
                x.set("context", u->ctx->id);
                x.set("tu_count", u->count);
                x.set("pch_built_by", u->pch_ctx ? json::Value(u->pch_ctx->id) : json::Value());
                x.set("example_tu", model.rel(u->example, ab));
                json::Value ch = json::Value::array();
                for (auto& c : u->chain) ch.push(model.rel(c.path, ab));
                x.set("include_chain", ch);
                users.push(x);
            }
            v.set("used_by", users);
            v.set("includes", report::edges_json(model, kv.second.edges, ab));
            vs.push(v);
        }
        doc.set("variants", vs);
        json::Value fs = json::Value::array();
        for (auto& f : findings) fs.push(report::finding_json(model, *f, ab));
        doc.set("findings", fs);
        print_json(doc);
        exit_on_errors(a, findings);
        return 0;
    }
    if (format == "dot") {
        std::vector<const Site*> ordered;   // in analysis order
        for (auto& kv : an->sites)
            if (site_keys.count(kv.first)) ordered.push_back(kv.second.get());
        say(report::dot_from_sites(model, ordered, ab, a.flag("follow_system"), "", {}));
        exit_on_errors(a, findings);
        return 0;
    }

    int total = 0, nctx = 0;
    for (auto& kv : variants)
        for (auto* u : kv.second.users) {
            total += u->count;
            ++nctx;
        }
    say(color(fmt("%s is reached from %d translation unit%s in %d context%s -> %d distinct include graph%s.",
                  model.rel(header, ab), total, total == 1 ? "" : "s", nctx, nctx == 1 ? "" : "s", (int)variants.size(),
                  variants.size() == 1 ? "" : "s"), "1"));
    say("");
    int i = 0;
    for (auto& kv : variants) {
        ++i;
        say(color(fmt("Variant %d", i), "1;4") + "  used by:");
        for (auto* u : kv.second.users) {
            std::string pch = report::pch_desc(model, u->ctx, u->pch_ctx, u->pch_file, ab);
            say(fmt("  - %s: %d TU%s%s", u->ctx->label(), u->count, u->count == 1 ? "" : "s", pch.empty() ? "" : "; " + pch));
            std::vector<std::string> parts;
            for (auto& c : u->chain) parts.push_back((c.via_pch ? "[PCH] " : "") + model.rel(c.path, ab));
            say(fmt("      e.g. %s", join(parts, " -> ")));
        }
        if (a.flag("show_dirs"))
            for (auto* u : kv.second.users) report::print_context(model, u->ctx, ab);
        report::print_tree(model, header, kv.second.edges, ab, &kv.second.pch_set);
    }

    if (variants.size() > 1) {
        say(color("Differences between variants:", "1"));
        // per variant: (includer, line, name) -> (winner, masked by the PCH)
        std::vector<std::map<std::string, std::pair<std::string, bool>>> sigs;
        OMap<std::tuple<std::string, long long, std::string>> keys;
        for (auto& kv : variants) {
            std::map<std::string, std::pair<std::string, bool>> m;
            for (auto& s : kv.second.sig) {
                std::string k = key({s.includer_real, std::to_string(s.line), s.name});
                bool masked = false;
                for (auto& t : s.annotations)
                    if (t.find("PCH_MASKS_HEADER") != std::string::npos) masked = true;
                m[k] = {s.winner_real, masked};
                keys.emplace(k, std::make_tuple(s.includer_real, s.line, s.name));
            }
            sigs.push_back(m);
        }
        bool any_diff = false;
        for (auto& kk : keys) {
            std::vector<std::pair<std::string, bool>> vals;
            std::set<std::pair<std::string, bool>> distinct;
            for (auto& m : sigs) {
                auto it = m.find(kk.first);
                auto v = it == m.end() ? std::make_pair(std::string("\x01-"), false) : it->second;
                vals.push_back(v);
                distinct.insert(v);
            }
            if (distinct.size() <= 1) continue;
            any_diff = true;
            say(fmt("  %s:%d %s", model.rel(std::get<0>(kk.second), ab), std::get<1>(kk.second), std::get<2>(kk.second)));
            for (size_t n = 0; n < vals.size(); ++n) {
                const std::string& val = vals[n].first;
                say(fmt("      variant %d -> %s%s", (int)n + 1,
                        val == "\x01-" ? std::string("(not reached)") : (val.empty() ? std::string("NOT FOUND") : model.rel(val, ab)),
                        vals[n].second ? sev_color("error", "  but MASKED by the PCH's copy") : std::string()));
            }
        }
        if (!any_diff) say("  only PCH interaction annotations differ");
        say("");
    }
    report::print_findings(model, findings, ab, a.get("min_severity", "warning"), a.get_int("limit", 50),
                           "Findings in this header's graph (all TUs)");
    exit_on_errors(a, findings);
    return 0;
}

// ---------------------------------------------------------------------------------------
// tu
// ---------------------------------------------------------------------------------------

std::vector<FindingP> tu_findings(Analysis& an, const TU& tu) {
    std::set<std::string> keys;
    for (auto& e : walk_edges(tu.roots)) keys.insert(site_key(real(e->includer), e->line, e->name, e->directive));
    std::vector<FindingP> out;
    for (auto& f : an.findings()) {
        if (f->site && keys.count(f->site->key()) && f->kind != "CONTEXT_DEPENDENT" && f->kind != "MISSING_IN_SOME_CONTEXTS")
            out.push_back(f);
        else if (f->tu && real(f->tu->path) == real(tu.path) && f->tu->ctx->id == tu.ctx->id)
            out.push_back(f);
    }
    return out;
}

int cmd_tu(const Args& a) {
    Model& model = load_model(a);
    bool ab = a.flag("abs");
    std::string src = norm(abspath(a.get("source")));
    if (!isfile(src)) die(fmt("Source not found: %s", a.get("source")));
    std::set<std::string> only = {real(src)};
    AnalysisOpts o;
    o.keep_tus = true;
    o.only_sources = &only;
    auto an = make_analysis(model, a, o);
    an->run();
    std::set<std::string> units;
    if (an->tus.empty()) {
        // Maybe it is compiled as part of a unity source, or it's a header.
        AnalysisOpts fo;
        fo.track = src;
        auto finder = make_analysis(model, a, fo);
        finder->run();
        for (auto& kv : finder->tracked) units.insert(real(kv.second.example));
        if (units.empty()) die(fmt("%s is not compiled by any target (and not included by any TU)", a.get("source")));
        say(color(fmt("note: %s is not compiled directly; showing the translation unit(s) that include it "
                      "(unity build or #include).", model.rel(src, ab)), "33"));
        AnalysisOpts uo;
        uo.keep_tus = true;
        uo.only_sources = &units;
        an = make_analysis(model, a, uo);
        an->run();
    }
    if (a.get("format") == "json") {
        json::Value arr = json::Value::array();
        for (auto& tu : an->tus) {
            json::Value t = json::Value::object();
            t.set("source", model.rel(tu->path, ab));
            t.set("context", report::context_json(model, tu->ctx, ab));
            if (!tu->pch_file.empty()) {
                json::Value p = json::Value::object();
                p.set("file", model.rel(tu->pch_file, ab));
                p.set("built_by", tu->pch_ctx ? json::Value(tu->pch_ctx->id) : json::Value());
                t.set("pch", p);
            } else {
                t.set("pch", json::Value());
            }
            t.set("includes", report::edges_json(model, tu->roots, ab));
            arr.push(t);
        }
        print_json(arr);
        return 0;
    }
    int errors = 0;
    for (auto& tu : an->tus) {
        say(color(fmt("Translation unit %s  [context %s, %s]", model.rel(tu->path, ab), tu->ctx->label(), tu->ctx->lang), "1"));
        std::string pch = report::pch_desc(model, tu->ctx, tu->pch_ctx, tu->pch_file, ab);
        if (!pch.empty()) say("  " + pch);
        else if (!tu->ctx->precompile_headers.empty())
            say("  " + color("skips the target's precompiled header (SKIP_PRECOMPILE_HEADERS)", "33"));
        if (a.flag("show_dirs")) report::print_context(model, tu->ctx, ab);
        report::print_tree(model, tu->path, tu->roots, ab);
        errors += report::print_findings(model, tu_findings(*an, *tu), ab, a.get("min_severity", "warning"),
                                         a.get_int("limit", 50), "Findings for this TU");
        if (a.flag("verify")) errors += verify_tu(model, *tu, ab);
    }
    if (a.flag("werror") && errors) finish(1);
    return 0;
}

// ---------------------------------------------------------------------------------------
// conflicts
// ---------------------------------------------------------------------------------------

// os.walk(top) order: a directory's files, then each sub-directory (sorted, hidden ones skipped) recursively.
// Symlinked directories are not descended into.
void walk_dir(const std::string& top, bool sort_files, const std::function<void(const std::string&, const std::string&)>& fn) {
    std::vector<std::string> names = list_dir(top), dirs, files;
    for (auto& n : names) {
        std::string p = top + "/" + n;
        if (isdir(p)) {
            if (n[0] != '.') dirs.push_back(n);
        } else {
            files.push_back(n);
        }
    }
    std::sort(dirs.begin(), dirs.end());
    if (sort_files) std::sort(files.begin(), files.end());
    for (auto& f : files) fn(top, f);
    for (auto& d : dirs) {
        std::string p = top + "/" + d;
        std::error_code ec;
        if (std::filesystem::is_symlink(std::filesystem::u8path(p), ec)) continue;
        walk_dir(p, sort_files, fn);
    }
}

int latent_clashes(Model& model, const Args& a, json::Value& out, bool as_json) {
    Scope& sc = *model.scope;
    bool ab = a.flag("abs");
    OMap<std::set<std::string>> dir_ctxs;
    std::vector<std::string> store;
    auto* ts = sel_targets(model, a, store);
    for (auto& t : ts ? *ts : model.compile_targets())
        for (Context* ctx : model.target_contexts(t)) {
            if (ctx->is_pch_build) continue;
            for (auto& sd : ctx->search) {
                if (sd.implicit() && !a.flag("implicit")) continue;
                dir_ctxs[sd.path].insert(ctx->label());
            }
        }
    OMap<OMap<std::pair<std::string, std::string>>> provides;   // name -> real -> (dir, path)
    for (auto& dk : dir_ctxs) {
        const std::string& d = dk.first;
        if (!isdir(d)) continue;
        walk_dir(d, false, [&](const std::string& dp, const std::string& fn) {
            std::string ext = lower(splitext(fn).second);
            if (HEADER_EXTS.count(ext) || (a.flag("extensionless") && fn.find('.') == std::string::npos)) {
                std::string p = norm(dp + "/" + fn);
                provides[relpath(p, d)].emplace(real(p), {d, p});
            }
        });
    }
    struct Clash {
        std::string name;
        std::vector<std::pair<std::string, std::string>> mine, theirs;
        std::vector<std::string> together;
    };
    std::vector<Clash> clashes;
    for (auto& nk : provides) {
        Clash c;
        c.name = nk.first;
        for (auto& fk : nk.second) (sc.is_owned(fk.second.second) ? c.mine : c.theirs).push_back(fk.second);
        if (c.mine.empty() || c.theirs.empty()) continue;
        if (!a.flag("identical")) {
            std::set<std::optional<std::string>> hs;
            for (auto& x : c.mine) hs.insert(file_hash(x.second));
            for (auto& x : c.theirs) hs.insert(file_hash(x.second));
            if (hs.size() == 1) continue;
        }
        auto labels = [&](const std::vector<std::pair<std::string, std::string>>& grp) {
            std::set<std::string> s;
            for (auto& x : grp) {
                auto* l = dir_ctxs.find(x.first);
                if (l) s.insert(l->begin(), l->end());
            }
            return s;
        };
        auto lm = labels(c.mine), lt = labels(c.theirs);
        std::set_intersection(lm.begin(), lm.end(), lt.begin(), lt.end(), std::back_inserter(c.together));
        clashes.push_back(c);
    }
    if (as_json) {
        json::Value arr = json::Value::array();
        for (auto& c : clashes) {
            json::Value x = json::Value::object();
            x.set("name", c.name);
            json::Value y = json::Value::array(), t = json::Value::array(), tog = json::Value::array();
            for (auto& m : c.mine) y.push(model.rel(m.second, ab));
            for (auto& m : c.theirs) t.push(model.rel(m.second, ab));
            for (auto& l : c.together) tog.push(l);
            x.set("yours", y);
            x.set("third_party", t);
            x.set("together_in", tog);
            arr.push(x);
        }
        out.set("across_contexts", arr);
        return clashes.empty() ? 0 : 1;
    }
    say(color(fmt("Across the whole build: %d header name(s) that exist in your code AND in third-party/system "
                  "include dirs", (int)clashes.size()), "1"));
    for (auto& c : clashes) {
        std::string sev = c.together.empty() ? "warning" : "error";
        say(fmt("  %s %s", sev_color(sev, upper(sev)), c.name));
        for (auto& m : c.mine) say(fmt("      yours:       %s", model.rel(m.second, ab)));
        for (auto& m : c.theirs) say(fmt("      %-12s %s", sc.tag(m.second) + ":", model.rel(m.second, ab)));
        say(fmt("      %s", c.together.empty()
                                 ? color("never on the same search path today; linking these together would make the "
                                         "result depend on include order", "2")
                                 : "on the same search path in: " + join(c.together, ", ")));
    }
    say("");
    return clashes.empty() ? 0 : 1;
}

int cmd_conflicts(const Args& a) {
    Model& model = load_model(a);
    bool ab = a.flag("abs"), as_json = a.get("format") == "json";
    json::Value out = json::Value::object();
    int exit_code = 0;
    std::set<std::string> seen_keys;
    std::vector<std::string> store;
    auto* ts = sel_targets(model, a, store);
    for (auto& t : ts ? *ts : model.compile_targets()) {
        for (Context* ctx : model.target_contexts(t)) {
            if (ctx->is_pch_build || (seen_keys.count(ctx->search_key) && !ts)) continue;
            seen_keys.insert(ctx->search_key);
            OMap<std::vector<std::pair<const SearchDir*, std::string>>> provides;
            for (auto& sd : ctx->search) {
                if ((sd.kind == "-isystem" && !a.flag("system")) || (sd.implicit() && !a.flag("implicit"))) continue;
                if (!isdir(sd.path)) continue;
                walk_dir(sd.path, true, [&](const std::string& dp, const std::string& fn) {
                    std::string ext = lower(splitext(fn).second);
                    if (!HEADER_EXTS.count(ext) && !(a.flag("extensionless") && ext.empty())) return;
                    std::string p = norm(dp + "/" + fn);
                    std::string relname = relpath(p, sd.path);
                    if (FRAMEWORK_KINDS.count(sd.kind)) {
                        size_t fw = relname.find(".framework/");
                        if (fw == std::string::npos || relname.find('/') < fw) return;
                        std::string rest = relname.substr(fw + 11);
                        std::string sub;
                        if (starts_with(rest, "Headers/")) sub = rest.substr(8);
                        else if (starts_with(rest, "PrivateHeaders/")) sub = rest.substr(15);
                        else return;
                        if (sub.empty()) return;
                        relname = relname.substr(0, fw) + "/" + sub;
                    }
                    provides[relname].emplace_back(&sd, p);
                });
            }
            struct Conflict {
                std::string name;
                std::vector<std::pair<const SearchDir*, std::string>> vals;
                bool identical;
            };
            std::vector<Conflict> conflicts;
            for (auto& nk : provides) {
                OMap<std::pair<const SearchDir*, std::string>> distinct;
                for (auto& sp : nk.second) distinct.emplace(real(sp.second), sp);
                if (distinct.size() <= 1) continue;
                std::vector<std::pair<const SearchDir*, std::string>> vals;
                std::set<std::optional<std::string>> hs;
                for (auto& kv : distinct) {
                    vals.push_back(kv.second);
                    hs.insert(file_hash(kv.second.second));
                }
                bool identical = hs.size() == 1;
                if (identical && !a.flag("identical")) continue;
                if (a.get("scope", "owned") == "owned") {
                    bool any = false;
                    for (auto& v : vals)
                        if (model.scope->is_owned(v.second)) any = true;
                    if (!any) continue;
                }
                conflicts.push_back({nk.first, vals, identical});
            }
            if (as_json) {
                json::Value arr = json::Value::array();
                for (auto& c : conflicts) {
                    json::Value x = json::Value::object();
                    x.set("name", c.name);
                    x.set("identical", c.identical);
                    json::Value prov = json::Value::array();
                    for (auto& v : c.vals) {
                        json::Value p = json::Value::object();
                        p.set("search_index", v.first->index);
                        p.set("kind", v.first->kind);
                        p.set("path", model.rel(v.second, ab));
                        p.set("origin", v.first->origin ? v.first->origin->to_json() : json::Value());
                        prov.push(p);
                    }
                    x.set("providers", prov);
                    arr.push(x);
                }
                out.set(ctx->id, arr);
                continue;
            }
            say(color(fmt("Context %s [%s]: %d header name(s) provided by more than one include dir", ctx->label(),
                          ctx->lang, (int)conflicts.size()), "1"));
            for (auto& c : conflicts) {
                std::string sev = c.identical ? "note" : "error";
                say(fmt("  %s %s%s", sev_color(sev, upper(sev)), c.name, c.identical ? " (identical content)" : ""));
                for (size_t k = 0; k < c.vals.size(); ++k) {
                    say(fmt("      %s %-16s %s%s", k == 0 ? "wins   " : "shadows", report::sdir_tag(c.vals[k].first),
                            model.rel(c.vals[k].second, ab), report::tag(c.vals[k].second)));
                    say(fmt("              %s", color(report::origin_str(model, c.vals[k].first, ab), "2")));
                }
                if (!c.identical) exit_code = 1;
            }
            say("");
        }
    }
    if (a.flag("across_contexts")) exit_code |= latent_clashes(model, a, out, as_json);
    if (as_json) print_json(out);
    if (a.flag("werror")) finish(exit_code);
    return 0;
}

// ---------------------------------------------------------------------------------------
// argument definitions
// ---------------------------------------------------------------------------------------

void scope_opts(Parser& p) {
    p.group("scope (what counts as your code)");
    p.add({"--scope"}, Parser::Value,
          "owned (default): only report problems that involve at least one of your files (as includer, winner or "
          "shadowed candidate); all: everything",
          {"owned", "all"}, "owned");
    p.add({"--owned"}, Parser::Append, "path/glob that is your code (repeatable)", {}, "", "GLOB");
    p.add({"--external"}, Parser::Append, "path/glob that is third-party (repeatable)", {}, "", "GLOB");
    p.add({"--owned-project"}, Parser::Append, "CMake project() that is yours", {}, "", "NAME");
    p.add({"--external-project"}, Parser::Append, "CMake project() that is third-party", {}, "", "NAME");
    p.add({"--submodules"}, Parser::Value, "git submodules (default: external)", {"external", "owned"});
    p.add({"--system-is-external"}, Parser::Flag,
          "treat SYSTEM include dirs / SYSTEM targets as third-party (off by default: projects often mark their own "
          "dirs SYSTEM to silence warnings)");
    p.add({"--scope-file"}, Parser::Value, "JSON config (default: <source>/.incgraph.json)");
    p.group("");
}

void common(Parser& p, std::vector<std::string> formats = {"text", "json"}) {
    p.add({"-B", "--build"}, Parser::Value, "CMake build directory", {}, "", "", true);
    p.add({"-t", "--target"}, Parser::Append, "restrict to target(s) (repeatable)");
    p.add({"--config"}, Parser::Value, "configuration for multi-config generators (default: first)");
    scope_opts(p);
    p.add({"--system-include"}, Parser::Append,
          "compiler system include dir (repeatable); overrides what CMake reports. For MSVC the INCLUDE environment "
          "variable is used when CMake reports none");
    p.add({"--abs"}, Parser::Flag, "print absolute paths");
    p.add({"--format"}, Parser::Value, "", formats, "text");
}

void walking(Parser& p) {
    p.add({"--skip-external-tus"}, Parser::Flag,
          "don't analyse TUs of third-party targets (faster; misses YOUR include dirs leaking into their compiles, "
          "e.g. via directory-scoped include_directories())");
    p.add({"--follow-system"}, Parser::Flag, "recurse into compiler implicit (system) headers");
    p.add({"--msvc"}, Parser::Flag, "force MSVC \"...\" lookup (auto for MSVC compilers)");
    p.add({"--max-depth"}, Parser::Value, "", {}, "64");
    p.add({"--min-severity"}, Parser::Value, "", {"error", "warning", "note"}, "warning");
    p.add({"--limit"}, Parser::Value, "max findings shown per kind (0 = all)", {}, "50");
    p.add({"--werror"}, Parser::Flag, "exit 1 if any error-level finding");
}

struct Command {
    std::string name, help;
    std::function<void(Parser&)> define;
    std::function<int(const Args&)> run;
};

std::vector<Command> commands() {
    return {
        {"configure", "configure a project with the hook and File API query",
         [](Parser& p) {
             p.add({"-S", "--source"}, Parser::Value, "", {}, "", "", true);
             p.add({"-B", "--build"}, Parser::Value, "", {}, "", "", true);
             p.add({"--cmake"}, Parser::Value, "", {}, "cmake");
             p.add({"--hook-via"}, Parser::Value,
                   "how to inject the hook (auto: CMAKE_PROJECT_TOP_LEVEL_INCLUDES if the project already passes "
                   "CMAKE_PROJECT_INCLUDE, else CMAKE_PROJECT_INCLUDE)",
                   {"auto", "project-include", "top-level-includes"}, "auto");
             p.add({"--targets"}, Parser::Flag, "also add the incgraph / incgraph-check build targets");
             p.remainder("cmake_args", "extra args after --, passed to cmake");
         },
         cmd_configure},
        {"hook-path", "print the path of the CMake hook (for CMAKE_PROJECT_INCLUDE / presets)", [](Parser&) {},
         cmd_hook_path},
        {"targets", "list compile targets, TU counts, include contexts and PCH usage",
         [](Parser& p) {
             p.add({"-B", "--build"}, Parser::Value, "", {}, "", "", true);
             p.add({"--config"}, Parser::Value);
             scope_opts(p);
             p.add({"--system-include"}, Parser::Append);
         },
         cmd_targets},
        {"scope", "show what is classified as your code / third-party / system, and why",
         [](Parser& p) {
             p.add({"-B", "--build"}, Parser::Value, "", {}, "", "", true);
             p.add({"--config"}, Parser::Value);
             p.add({"--abs"}, Parser::Flag);
             scope_opts(p);
         },
         cmd_scope},
        {"dirs", "ordered, attributed include search path of every compile context",
         [](Parser& p) {
             common(p);
             p.add({"--lang"}, Parser::Value);
             p.add({"--implicit"}, Parser::Flag, "also list compiler implicit include dirs");
             p.add({"--pch"}, Parser::Flag, "also show the compile groups that build PCHs");
         },
         cmd_dirs},
        {"analyze", "whole-codebase analysis over every translation unit",
         [](Parser& p) {
             common(p, {"text", "json", "dot", "sarif"});
             walking(p);
             p.add({"--baseline"}, Parser::Value,
                   "suppress findings recorded in FILE; only new ones are shown and fail --werror", {}, "", "FILE");
             p.add({"--write-baseline"}, Parser::Value, "record the current findings in FILE and exit 0", {}, "", "FILE");
             p.add({"--all-sites"}, Parser::Flag, "JSON: include every #include site, not only interesting ones");
             p.add({"--focus"}, Parser::Value, "DOT: only the part of the graph connected to this file");
             p.add({"--verify"}, Parser::Flag, "cross-check every TU with the real compiler");
         },
         cmd_analyze},
        {"graph", "include graph(s) of one header across every TU that reaches it",
         [](Parser& p) {
             p.positional("header");
             common(p, {"text", "json", "dot"});
             walking(p);
             p.add({"--show-dirs"}, Parser::Flag, "print the search path of each context");
             p.add({"--all-targets"}, Parser::Flag, "standalone mode: analyse in every context");
         },
         cmd_graph},
        {"tu", "full include graph of one source file (every target/context compiling it)",
         [](Parser& p) {
             p.positional("source");
             common(p);
             walking(p);
             p.add({"--show-dirs"}, Parser::Flag);
             p.add({"--verify"}, Parser::Flag, "cross-check with the real compiler");
         },
         cmd_tu},
        {"conflicts", "every header name provided by >1 include dir, per context",
         [](Parser& p) {
             common(p);
             p.add({"--system"}, Parser::Flag, "also scan -isystem dirs");
             p.add({"--implicit"}, Parser::Flag, "also scan compiler implicit dirs (slow)");
             p.add({"--identical"}, Parser::Flag, "also report copies with identical content");
             p.add({"--extensionless"}, Parser::Flag, "also consider files without an extension");
             p.add({"--across-contexts"}, Parser::Flag,
                   "also report names that exist in your dirs and third-party dirs anywhere in the build, even if no "
                   "target sees both yet");
             p.add({"--werror"}, Parser::Flag);
         },
         cmd_conflicts},
    };
}

void top_help(const std::vector<Command>& cmds) {
    std::cout << "usage: incgraph [-h] [--version] {";
    for (size_t i = 0; i < cmds.size(); ++i) std::cout << (i ? "," : "") << cmds[i].name;
    std::cout << "} ...\n\nCMake-aware include-directory and include-graph analyser. Works per translation unit, "
                 "taking\nPRIVATE/PUBLIC/INTERFACE propagation, per-source flags, forced includes, precompiled headers\n"
                 "(incl. REUSE_FROM) and unity builds into account.\n\ncommands:\n";
    for (auto& c : cmds) {
        std::string n = "  " + c.name;
        std::cout << n << std::string(n.size() < 14 ? 14 - n.size() : 1, ' ') << c.help << "\n";
    }
    std::cout << "\nRun `incgraph <command> -h` for a command's options.\n";
}

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    setup_console();
    std::vector<std::string> args(argv, argv + argc);
    auto cmds = commands();
    if (args.size() < 2 || args[1] == "-h" || args[1] == "--help") {
        top_help(cmds);
        return args.size() < 2 ? 2 : 0;
    }
    if (args[1] == "--version") {
        std::cout << "incgraph " << INCGRAPH_VERSION << "\n";
        return 0;
    }
    for (auto& c : cmds) {
        if (c.name != args[1]) continue;
        Parser p("incgraph " + c.name, c.help);
        c.define(p);
        Args a = p.parse(args, 2);
        int rc = c.run(a);
        std::cout.flush();
        return rc;
    }
    std::vector<std::string> names;
    for (auto& c : cmds) names.push_back("'" + c.name + "'");
    std::cerr << "usage: incgraph [-h] [--version] {...} ...\nincgraph: error: argument cmd: invalid choice: '" << args[1]
              << "' (choose from " << join(names, ", ") << ")\n";
    return 2;
}
