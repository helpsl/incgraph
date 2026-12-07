#include "report.hpp"

#include <algorithm>
#include <map>

namespace ig {
namespace report {

Scope* SCOPE = nullptr;
std::string SCOPE_MODE = "owned";

std::string tag(const std::string& path) {
    if (!SCOPE || path.empty()) return "";
    std::string t = SCOPE->tag(path);
    return " " + color("[" + t + "]", t == "yours" ? "32" : "2");
}

bool finding_visible(const Finding& f) { return !SCOPE || SCOPE_MODE == "all" || in_scope(*SCOPE, f); }

bool edge_in_scope(const Edge& e) {
    if (e.severity().empty() && e.annotations.empty()) return false;
    if (!SCOPE || SCOPE_MODE == "all") return true;
    if (SCOPE->is_owned(e.includer)) return true;
    for (auto& c : e.cands())
        if (SCOPE->is_owned(c.path)) return true;
    return false;
}

// ---------------------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------------------

std::string inc_str(char kind, const std::string& name, const std::string& directive) {
    std::string s = kind == '"' ? "\"" + name + "\"" : "<" + name + ">";
    if (directive != "include") s = fmt("%s %s", directive != "-include" ? "#" + directive : "-include", s);
    return s;
}

std::string sdir_tag(const SearchDir* sd) {
    if (!sd) return "[includer dir]";
    return fmt("[%d %s]", sd->index, sd->kind);
}

std::string origin_str(const Model& model, const SearchDir* sd, bool absolute) {
    if (!sd) return "directory of the including file";
    if (sd->implicit()) return "compiler implicit include dir";
    std::vector<std::string> parts;
    bool chained = sd->origin && sd->origin->chain.size() > 1;
    if (sd->origin) {
        parts.push_back(sd->origin->short_str());
        if (chained) parts.push_back("via " + sd->origin->chain_str());
        if (!sd->origin->note.empty()) parts.push_back(sd->origin->note);
    } else if (!model.has_hook) {
        parts.push_back("origin unknown (configure with the hook for attribution)");
    } else {
        parts.push_back("origin unknown");
    }
    std::string bt = model.bt_str(sd->backtrace, absolute);
    std::string decl;
    if (chained) decl = model.bt_str(model.declared_at(sd->origin, sd->path), absolute);
    if (!decl.empty()) parts.push_back("declared at " + decl);
    if (!bt.empty() && bt != decl) parts.push_back((chained ? "propagated at " : "added at ") + bt);
    return join(parts, ", ");
}

std::string ctx_list(const OMap<int>& lc) {
    std::vector<std::string> parts;
    for (auto& kv : lc) parts.push_back(fmt("%s (%d TU%s)", kv.first, kv.second, kv.second == 1 ? "" : "s"));
    return join(parts, ", ");
}

std::string pch_desc(const Model& model, const Context* tu_ctx, const Context* pch_ctx, const std::string& pch_file,
                     bool absolute) {
    if (pch_file.empty()) return "";
    if (!pch_ctx) return "PCH " + model.rel(pch_file, absolute);
    if (pch_ctx->target != tu_ctx->target)
        return fmt("PCH %s reused from %s (REUSE_FROM) - resolved with %s's include path", model.rel(pch_file, absolute),
                   pch_ctx->target, pch_ctx->target);
    if (pch_ctx->search_key != tu_ctx->search_key)
        return fmt("PCH %s built by %s with a DIFFERENT include path than this source", model.rel(pch_file, absolute),
                   pch_ctx->label());
    return "PCH " + model.rel(pch_file, absolute);
}

// ---------------------------------------------------------------------------------------
// search paths
// ---------------------------------------------------------------------------------------

void print_context(Model& model, Context* ctx, bool absolute, bool implicit) {
    say(color(fmt("Context %s  [%s, config %s]", ctx->label(), ctx->lang, model.config.empty() ? "<default>" : model.config), "1"));
    if (model.target_contexts(ctx->target).size() > 1 || ctx->is_pch_build) {
        std::vector<std::string> shown;
        for (size_t i = 0; i < ctx->sources.size() && i < 4; ++i) shown.push_back(model.rel(ctx->sources[i], absolute));
        say(fmt("  sources: %s", join(shown, ", ") + (ctx->sources.size() > 4 ? " ..." : "")));
    }
    if (ctx->is_pch_build) say("  (builds the precompiled header)");
    if (!ctx->precompile_headers.empty()) {
        std::vector<std::string> hs;
        for (auto& h : ctx->precompile_headers) hs.push_back(model.rel(h, absolute));
        say(fmt("  precompile headers: %s", join(hs, ", ")));
    }
    for (auto& kf : ctx->forced) {
        if (ctx->is_pch_build) continue;
        Context* pc = model.pch_context(kf.second);
        std::string extra;
        if (pc && pc->target != ctx->target) extra = fmt("  (REUSE_FROM %s)", pc->target);
        else if (pc && pc->search_key != ctx->search_key)
            extra = fmt("  (PCH built by %s with a different include path)", pc->label());
        say(fmt("  forced %s: %s%s", kf.first, model.rel(kf.second, absolute), extra));
    }
    if (!ctx->precompile_headers.empty() && ctx->pch_file.empty() && !ctx->is_pch_build)
        say("  " + color("these sources SKIP the precompiled header (SKIP_PRECOMPILE_HEADERS)", "33"));
    say("  Include search order:");
    std::vector<const SearchDir*> rows;
    for (auto& s : ctx->search)
        if (implicit || (s.kind != "implicit" && s.kind != "implicit-framework")) rows.push_back(&s);
    size_t w = 10;
    for (auto* s : rows) w = std::max(w, u8len(model.rel(s->path, absolute)));
    for (auto* sd : rows) {
        std::string missing = isdir(sd->path) ? "" : color("  (missing)", "33");
        bool imp = sd->kind == "implicit" || sd->kind == "implicit-framework";
        say(fmt("    %3d %-9s %-*s %-22s %s%s", sd->index, sd->kind, (int)w, model.rel(sd->path, absolute),
                SCOPE ? strip(tag(sd->path)) : std::string(), imp ? std::string() : origin_str(model, sd, absolute),
                missing));
    }
    say("");
}

static json::Value origin_json(const std::optional<Origin>& o) { return o ? o->to_json() : json::Value(); }

json::Value search_json(const Model& model, const Context* ctx, bool absolute) {
    json::Value arr = json::Value::array();
    for (auto& s : ctx->search) {
        json::Value o = json::Value::object();
        o.set("index", s.index);
        o.set("path", model.rel(s.path, absolute));
        o.set("kind", s.kind);
        o.set("origin", origin_json(s.origin));
        o.set("added_at", model.bt_str(s.backtrace, absolute));
        o.set("declared_at", model.bt_str(model.declared_at(s.origin, s.path), absolute));
        arr.push(o);
    }
    return arr;
}

json::Value context_json(Model& model, Context* ctx, bool absolute) {
    Context* pc = ctx->pch_file.empty() ? nullptr : model.pch_context(ctx->pch_file);
    json::Value o = json::Value::object();
    o.set("id", ctx->id);
    o.set("label", ctx->label());
    o.set("target", ctx->target);
    o.set("language", ctx->lang);
    json::Value srcs = json::Value::array();
    for (auto& s : ctx->sources) srcs.push(model.rel(s, absolute));
    o.set("sources", srcs);
    o.set("builds_pch", ctx->is_pch_build);
    json::Value ph = json::Value::array();
    for (auto& h : ctx->precompile_headers) ph.push(h);
    o.set("precompile_headers", ph);
    json::Value fi = json::Value::array();
    for (auto& kf : ctx->forced) {
        json::Value x = json::Value::object();
        x.set("kind", kf.first);
        x.set("path", model.rel(kf.second, absolute));
        fi.push(x);
    }
    o.set("forced_includes", fi);
    if (!ctx->pch_file.empty()) {
        json::Value p = json::Value::object();
        p.set("file", model.rel(ctx->pch_file, absolute));
        p.set("built_by", pc ? json::Value(pc->id) : json::Value());
        o.set("pch", p);
    } else {
        o.set("pch", json::Value());
    }
    o.set("search_path", search_json(model, ctx, absolute));
    return o;
}

// ---------------------------------------------------------------------------------------
// trees
// ---------------------------------------------------------------------------------------

static void tree_rec(const Model& model, const std::vector<EdgeP>& edges, const std::string& prefix, bool absolute,
                     const std::set<std::string>* in_pch, bool collapse) {
    bool have_pch = in_pch && !in_pch->empty();
    for (size_t i = 0; i < edges.size(); ++i) {
        const Edge& e = *edges[i];
        bool last = i == edges.size() - 1;
        const std::string& br = last ? GLYPHS.last : GLYPHS.branch;
        std::string inc = inc_str(e.kind, e.directive == "-include" ? model.rel(e.name, absolute) : e.name, e.directive);
        std::string tgt = e.winner() ? fmt("%s %s", sdir_tag(e.winner()->sdir), model.rel(e.winner()->path, absolute)) : "???";
        std::vector<std::string> flags;
        if (e.directive == "-include" && e.via_pch)
            flags.push_back("precompiled header, resolved in context " + e.ctx->label());
        if (e.conditional) flags.push_back("conditional");
        bool winner_in_pch = have_pch && e.winner() && in_pch->count(e.winner_real());
        if (e.repeat) flags.push_back(std::string("already included") + (have_pch && in_pch->count(e.winner_real()) ? " via PCH" : ""));
        else if (winner_in_pch) flags.push_back("also in PCH");
        std::string sev = edge_in_scope(e) ? e.severity() : "";
        std::string stag = sev.empty() ? "" : sev_color(sev, " !! " + e.status());
        say(fmt("%s%s%s -> %s%s%s%s", prefix, br, inc, tgt, e.winner() ? tag(e.winner()->path) : std::string(),
                flags.empty() ? std::string() : color(" (" + join(flags, "; ") + ")", "2"), stag));
        std::string sub = prefix + (last ? GLYPHS.space : GLYPHS.pipe);
        for (auto& a : e.annotations) say(sub + sev_color(a.first, "!! " + a.second));
        if (collapse && !e.children.empty() && e.winner() && !SCOPE->is_owned(e.winner()->path)) {
            auto all = walk_edges(e.children);
            bool any = false;
            for (auto& x : all)
                if (edge_in_scope(*x)) { any = true; break; }
            if (!any) {
                size_t n = all.size();
                say(sub + color(GLYPHS.ellipsis + fmt(" %d include%s inside third-party code, nothing that involves "
                                                      "your files (--scope all to expand)", (int)n, n == 1 ? "" : "s"), "2"));
                continue;
            }
        }
        tree_rec(model, e.children, sub, absolute, in_pch, collapse);
    }
}

void print_tree(const Model& model, const std::string& root, const std::vector<EdgeP>& edges, bool absolute,
                const std::set<std::string>* in_pch) {
    say(model.rel(root, absolute) + tag(root));
    tree_rec(model, edges, "", absolute, in_pch, SCOPE && SCOPE_MODE == "owned");
    say("");
}

// ---------------------------------------------------------------------------------------
// findings
// ---------------------------------------------------------------------------------------

static OMap<int> labels_for(const Site& site, const std::string* status) {
    OMap<int> out;
    for (auto& rk : site.resolutions)
        for (auto& hk : rk.second.hits) {
            const Hit& hit = hk.second;
            if (!status || hit.status() == *status) {
                std::string lbl = hit.ctx->label() + (hit.via_pch ? " (inside PCH)" : "");
                const int* n = rk.second.ctx_tus.find(hk.first);
                out[lbl] += n ? *n : 0;
            }
        }
    return out;
}

static std::string site_loc(const Model& model, const Site& s, bool absolute) {
    return fmt("%s:%d", model.rel(s.includer, absolute), s.line);
}

void print_cands(const Model& model, const std::vector<Candidate>& cands, bool absolute, const std::string& indent) {
    for (size_t k = 0; k < cands.size(); ++k) {
        const Candidate& c = cands[k];
        say(fmt("%s%s %-16s %s%s", indent, k == 0 ? "uses   " : "shadows", sdir_tag(c.sdir), model.rel(c.path, absolute), tag(c.path)));
        say(fmt("%s        %s", indent, color(origin_str(model, c.sdir, absolute), "2")));
    }
}

static std::string order_hint(const std::vector<Candidate>& cands) {
    if (cands.size() < 2) return "";
    const SearchDir *a = cands[0].sdir, *b = cands[1].sdir;
    if (!(a && b && a->origin && b->origin)) return "";
    if (a->origin->target != b->origin->target)
        return fmt("winner comes from '%s', loser from '%s': changing the link/declaration order would silently "
                   "swap them. Give headers a unique prefix directory (e.g. <%s/...>).",
                   a->origin->target, b->origin->target, b->origin->target);
    return fmt("both dirs are declared by '%s'; their relative order decides the winner.", a->origin->target);
}

static void head(const Finding& f, const std::string& text, const std::string& where) {
    std::string inc = f.site ? f.site->includer : (f.edge ? f.edge->includer : "");
    say(fmt("  %s %s  %s  %s%s", sev_color(f.severity, upper(f.severity)), f.kind, text, where, tag(inc)));
}

static void render_context_dependent(const Model& model, const Finding& f, bool absolute) {
    const Site& s = *f.site;
    head(f, inc_str(s.kind, s.name, s.directive), site_loc(model, s, absolute));
    say("      resolves to different files depending on which translation unit includes it:");
    for (auto& rk : s.resolutions) {
        const Resolution& res = rk.second;
        OMap<int> labels;
        for (auto& hk : res.hits) {
            std::string lbl = hk.second.ctx->label() + (hk.second.via_pch ? " (inside PCH)" : "");
            const int* n = res.ctx_tus.find(hk.first);
            labels[lbl] += n ? *n : 0;
        }
        say(fmt("      -> %s%s", res.winner.empty() ? color("NOT FOUND", "33") : model.rel(res.winner, absolute), tag(res.winner)));
        say(fmt("           in %s; e.g. %s", ctx_list(labels), model.rel(res.examples[0], absolute)));
        const Hit& hit = res.hits.items.front().second;
        if (!hit.cands().empty())
            say(fmt("           %s %s", sdir_tag(hit.cands()[0].sdir), color(origin_str(model, hit.cands()[0].sdir, absolute), "2")));
    }
}

static void render_site_status(const Model& model, const Finding& f, bool absolute) {
    const Site& s = *f.site;
    const Hit* hit = f.hit;
    OMap<int> labels = labels_for(s, &f.kind);
    head(f, inc_str(s.kind, s.name, s.directive), site_loc(model, s, absolute) + (hit && hit->conditional ? "  [conditional]" : ""));
    say(fmt("      in %s", ctx_list(labels)));
    if (hit) {
        say(fmt("      %s", hit->detail()));
        print_cands(model, hit->cands(), absolute);
        std::string h = starts_with(f.kind, "ORDER_DEPENDENT") ? order_hint(hit->cands()) : "";
        if (!h.empty()) say(fmt("      hint: %s", h));
    }
}

static void render_missing(const Model& model, const Finding& f, bool absolute) {
    const Site& s = *f.site;
    head(f, inc_str(s.kind, s.name, s.directive), site_loc(model, s, absolute));
    for (auto& rk : s.resolutions) {
        std::vector<std::string> labels;
        for (auto& hk : rk.second.hits) labels.push_back(hk.second.ctx->label());
        say(fmt("      %s  in %s", rk.second.winner.empty() ? std::string("NOT FOUND") : model.rel(rk.second.winner, absolute),
                join(labels, ", ")));
    }
}

static void render_not_found(const Model& model, const Finding& f, bool absolute) {
    const Site& s = *f.site;
    std::string nf = "NOT_FOUND";
    OMap<int> labels = labels_for(s, &nf);
    std::vector<std::string> names;
    for (auto& kv : labels) names.push_back(kv.first);
    head(f, inc_str(s.kind, s.name, s.directive),
         fmt("%s%s  in %s", site_loc(model, s, absolute), f.hit && f.hit->conditional ? "  [conditional]" : "", join(names, ", ")));
}

static std::string pch_line(const Model& model, const Finding& f, bool absolute) {
    return pch_desc(model, f.tu->ctx, f.tu->pch_ctx, f.tu->pch_file, absolute);
}

static void render_pch_masks(const Model& model, const Finding& f, bool absolute) {
    const Edge &e = *f.edge, &pe = *f.pch;
    head(f, inc_str(e.kind, e.name, e.directive), fmt("%s:%d", model.rel(e.includer, absolute), e.line));
    say(fmt("      in %s, e.g. %s", ctx_list(f.contexts), model.rel(f.examples[0], absolute)));
    say(fmt("      this TU's include path resolves it to %s %s", sdir_tag(e.winner()->sdir), model.rel(e.winner()->path, absolute)));
    say(fmt("      but the %s", pch_line(model, f, absolute)));
    say(fmt("      already included %s (from %s:%d)", model.rel(pe.winner()->path, absolute), model.rel(pe.includer, absolute), pe.line));
    say(fmt("      %s", f.text ? *f.text : "None"));
}

static void render_pch_context(const Model& model, const Finding& f, bool absolute) {
    const Edge& pe = *f.pch;
    head(f, inc_str(pe.kind, pe.name, pe.directive), fmt("%s:%d", model.rel(pe.includer, absolute), pe.line));
    say(fmt("      in %s, e.g. %s", ctx_list(f.contexts), model.rel(f.examples[0], absolute)));
    say(fmt("      %s", pch_line(model, f, absolute)));
    say(fmt("      inside the PCH it resolves to   %s %s", sdir_tag(pe.winner()->sdir), model.rel(pe.winner()->path, absolute)));
    say(fmt("      this TU's own path would pick   %s",
            f.own ? fmt("%s %s", sdir_tag(f.own->sdir), model.rel(f.own->path, absolute)) : color("nothing (not found)", "33")));
    say("      -> the TU silently compiles against the PCH's version; without the PCH (or with "
        "SKIP_PRECOMPILE_HEADERS / a non-PCH build) it would differ.");
}

static void render_once_alias(const Model& model, const Finding& f, bool absolute) {
    const Edge& e = *f.edge;
    head(f, inc_str(e.kind, e.name, e.directive), fmt("%s:%d", model.rel(e.includer, absolute), e.line));
    say(fmt("      in %s, e.g. %s", ctx_list(f.contexts), model.rel(f.examples[0], absolute)));
    say(fmt("      resolves to %s, but %s", model.rel(e.winner()->path, absolute), f.text ? *f.text : "None"));
    say("      -> with GCC this header's contents are never seen; Clang/MSVC would include it. Avoid duplicated"
        " header copies, or use include guards.");
}

void render(const Model& model, const Finding& f, bool absolute) {
    const std::string& k = f.kind;
    if (k == "GCC_ONCE_ALIAS") render_once_alias(model, f, absolute);
    else if (k == "CONTEXT_DEPENDENT") render_context_dependent(model, f, absolute);
    else if (k == "MISSING_IN_SOME_CONTEXTS") render_missing(model, f, absolute);
    else if (k == "NOT_FOUND") render_not_found(model, f, absolute);
    else if (k == "PCH_MASKS_HEADER" || k == "PCH_DUPLICATE_NAME") render_pch_masks(model, f, absolute);
    else if (k == "PCH_CONTEXT_MISMATCH") render_pch_context(model, f, absolute);
    else render_site_status(model, f, absolute);
}

int print_findings(const Model& model, std::vector<FindingP> findings, bool absolute, const std::string& min_sev,
                   int limit, const std::string& title) {
    int floor = sev_order(min_sev);
    std::vector<FindingP> visible;
    size_t hidden = 0;
    for (auto& f : findings) {
        if (sev_order(f->severity) > floor) continue;
        if (finding_visible(*f)) visible.push_back(f);
        else ++hidden;
    }
    std::stable_sort(visible.begin(), visible.end(), [](const FindingP& a, const FindingP& b) {
        int sa = sev_order(a->severity), sb = sev_order(b->severity);
        if (sa != sb) return sa < sb;
        return a->kind < b->kind;
    });
    std::string hidden_note;
    if (hidden)
        hidden_note = color(fmt("  (%d finding%s only involving third-party/system code hidden; --scope all shows them)",
                                (int)hidden, hidden == 1 ? "" : "s"), "2");
    if (visible.empty()) {
        say(color(fmt("%s: none at severity >= %s.", title, min_sev), "32"));
        if (!hidden_note.empty()) say(hidden_note);
        say("");
        return 0;
    }
    OMap<int> counts;   // severity|kind -> n
    for (auto& f : visible) counts[f->severity + "|" + f->kind] += 1;
    std::vector<std::string> parts;
    for (auto& kv : counts) parts.push_back(fmt("%d %s", kv.second, kv.first.substr(kv.first.find('|') + 1)));
    say(color(fmt("%s (%s):", title, join(parts, ", ")), "1"));
    if (!hidden_note.empty()) say(hidden_note);
    std::map<std::string, int> shown;
    for (auto& f : visible) {
        int n = ++shown[f->kind];
        if (limit && n > limit) {
            if (n == limit + 1)
                say(fmt("  ... %d more %s (use --limit 0 to show all)", *counts.find(f->severity + "|" + f->kind) - limit, f->kind));
            continue;
        }
        render(model, *f, absolute);
        if (SCOPE) {
            std::string rel_line = relation(*SCOPE, *f);
            if (!rel_line.empty())
                say(fmt("      %s", sev_color(starts_with(rel_line, "HIJACK") ? "error" : "warning", ">> " + rel_line)));
        }
    }
    say("");
    int errors = 0;
    for (auto& f : visible)
        if (f->severity == "error") ++errors;
    return errors;
}

// ---------------------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------------------

static json::Value cand_json(const Model& model, const Candidate& c, bool absolute) {
    json::Value o = json::Value::object();
    o.set("path", model.rel(c.path, absolute));
    o.set("search_index", c.sdir ? json::Value(c.sdir->index) : json::Value());
    o.set("search_kind", c.sdir ? c.sdir->kind : "includer-dir");
    o.set("dir", c.sdir ? json::Value(model.rel(c.sdir->path, absolute)) : json::Value());
    o.set("origin", c.sdir ? origin_json(c.sdir->origin) : json::Value());
    o.set("added_at", c.sdir ? json::Value(model.bt_str(c.sdir->backtrace, absolute)) : json::Value());
    return o;
}

static json::Value cands_json(const Model& model, const std::vector<Candidate>& cands, bool absolute) {
    json::Value a = json::Value::array();
    for (auto& c : cands) a.push(cand_json(model, c, absolute));
    return a;
}

static json::Value edge_json(const Model& model, const Edge& e, bool absolute) {
    json::Value o = json::Value::object();
    o.set("include", e.name);
    o.set("kind", e.kind == '"' ? "quote" : "angle");
    o.set("directive", e.directive);
    o.set("from", model.rel(e.includer, absolute));
    o.set("line", e.line);
    o.set("conditional", e.conditional);
    o.set("context", e.ctx->id);
    o.set("via_pch", e.via_pch);
    o.set("status", e.status());
    o.set("severity", e.severity());
    o.set("detail", e.detail());
    o.set("repeat", e.repeat);
    json::Value ann = json::Value::array();
    for (auto& a : e.annotations) {
        json::Value x = json::Value::object();
        x.set("severity", a.first);
        x.set("text", a.second);
        ann.push(x);
    }
    o.set("annotations", ann);
    o.set("candidates", cands_json(model, e.cands(), absolute));
    json::Value ch = json::Value::array();
    for (auto& c : e.children) ch.push(edge_json(model, *c, absolute));
    o.set("children", ch);
    return o;
}

json::Value edges_json(const Model& model, const std::vector<EdgeP>& edges, bool absolute) {
    json::Value a = json::Value::array();
    for (auto& e : edges) a.push(edge_json(model, *e, absolute));
    return a;
}

json::Value site_json(const Model& model, const Site& s, bool absolute) {
    json::Value o = json::Value::object();
    o.set("from", model.rel(s.includer, absolute));
    o.set("line", s.line);
    o.set("include", s.name);
    o.set("kind", s.kind == '"' ? "quote" : "angle");
    o.set("directive", s.directive);
    o.set("context_dependent", s.context_dependent());
    json::Value rs = json::Value::array();
    for (auto& rk : s.resolutions) {
        const Resolution& r = rk.second;
        json::Value ro = json::Value::object();
        ro.set("file", r.winner.empty() ? json::Value() : json::Value(model.rel(r.winner, absolute)));
        ro.set("tu_count", r.tu_count);
        json::Value ex = json::Value::array();
        for (auto& x : r.examples) ex.push(model.rel(x, absolute));
        ro.set("examples", ex);
        json::Value cs = json::Value::array();
        for (auto& hk : r.hits) {
            json::Value h = json::Value::object();
            h.set("context", hk.first);
            h.set("status", hk.second.status());
            h.set("via_pch", hk.second.via_pch);
            h.set("conditional", hk.second.conditional);
            h.set("candidates", cands_json(model, hk.second.cands(), absolute));
            cs.push(h);
        }
        ro.set("contexts", cs);
        rs.push(ro);
    }
    o.set("resolutions", rs);
    return o;
}

json::Value finding_json(const Model& model, const Finding& f, bool absolute) {
    json::Value d = json::Value::object();
    d.set("severity", f.severity);
    d.set("kind", f.kind);
    if (SCOPE) {
        d.set("involves_your_code", in_scope(*SCOPE, f));
        d.set("relation", relation(*SCOPE, f));
        json::Value files = json::Value::object();
        for (auto& p : involved_files(f)) files.set(model.rel(p, absolute), SCOPE->tag(p));
        d.set("files", files);
    }
    if (f.site) {
        json::Value s = json::Value::object();
        s.set("from", model.rel(f.site->includer, absolute));
        s.set("line", f.site->line);
        s.set("include", f.site->name);
        d.set("site", s);
        bool all = f.kind == "CONTEXT_DEPENDENT" || f.kind == "MISSING_IN_SOME_CONTEXTS";
        OMap<int> labels = labels_for(*f.site, all ? nullptr : &f.kind);
        json::Value cs = json::Value::array();
        for (auto& kv : labels) cs.push(kv.first);
        d.set("contexts", cs);
    }
    if (f.tu) {
        const Edge& e = *f.edge;
        json::Value s = json::Value::object();
        s.set("from", model.rel(e.includer, absolute));
        s.set("line", e.line);
        s.set("include", e.name);
        d.set("site", s);
        json::Value cs = json::Value::array();
        for (auto& kv : f.contexts) cs.push(kv.first);
        d.set("contexts", cs);
        d.set("tu_count", f.count);
        json::Value ex = json::Value::array();
        for (auto& x : f.examples) ex.push(model.rel(x, absolute));
        d.set("examples", ex);
        auto opt = [](const std::optional<std::string>& s) { return s ? json::Value(*s) : json::Value(); };
        if (f.kind == "GCC_ONCE_ALIAS") {
            d.set("resolution", model.rel(e.winner()->path, absolute));
            d.set("text", opt(f.text));
            return d;
        }
        json::Value p = json::Value::object();
        p.set("file", f.tu->pch_file.empty() ? json::Value() : json::Value(model.rel(f.tu->pch_file, absolute)));
        p.set("built_by", f.tu->pch_ctx ? json::Value(f.tu->pch_ctx->id) : json::Value());
        p.set("pch_resolution", model.rel(f.pch->winner()->path, absolute));
        d.set("pch", p);
        if (f.kind == "PCH_CONTEXT_MISMATCH") {
            d.set("own_resolution", f.own ? json::Value(model.rel(f.own->path, absolute)) : json::Value());
        } else {
            d.set("own_resolution", model.rel(e.winner()->path, absolute));
            d.set("text", opt(f.text));
        }
    }
    return d;
}

// ---------------------------------------------------------------------------------------
// DOT
// ---------------------------------------------------------------------------------------

std::string dot_from_sites(const Model& model, const std::vector<const Site*>& sites, bool absolute, bool include_system,
                           const std::string& focus, const std::vector<std::string>& tu_paths) {
    struct DEdge { std::string a, b; std::vector<std::string> attrs; };
    std::vector<DEdge> edges;
    std::map<std::string, std::set<std::string>> adj, radj;
    for (const Site* s : sites) {
        std::string a = real(s->includer);
        bool cd = s->context_dependent();
        for (auto& rk : s->resolutions) {
            const Resolution& res = rk.second;
            if (res.winner.empty()) continue;
            bool all_implicit = true, all_pch = true;
            int sev = 9;
            std::set<std::string> labels;
            for (auto& hk : res.hits) {
                const Hit& h = hk.second;
                if (!(!h.cands().empty() && h.cands()[0].sdir && h.cands()[0].sdir->implicit())) all_implicit = false;
                if (!h.via_pch) all_pch = false;
                sev = std::min(sev, sev_order(severity_of(h.status())));
                labels.insert(h.ctx->label());
            }
            if (!include_system && all_implicit) continue;
            std::vector<std::string> attrs;
            if (cd) {
                attrs = {"color=red", "penwidth=2",
                         fmt("label=\"%s\\n[%s]\"", s->name, join(std::vector<std::string>(labels.begin(), labels.end()), ", "))};
            } else if (sev == 0) attrs.push_back("color=red");
            else if (sev == 1) attrs.push_back("color=orange");
            if (all_pch) attrs.push_back("style=dashed");
            edges.push_back({a, res.winner, attrs});
            adj[a].insert(res.winner);
            radj[res.winner].insert(a);
        }
    }
    std::set<std::string> keep;
    bool have_keep = !focus.empty();
    std::string f = have_keep ? real(focus) : "";
    if (have_keep) {
        keep.insert(f);
        for (auto* graph : {&adj, &radj}) {
            std::vector<std::string> stack = {f};
            while (!stack.empty()) {
                std::string n = stack.back();
                stack.pop_back();
                auto it = graph->find(n);
                if (it == graph->end()) continue;
                for (auto& m : it->second)
                    if (!keep.count(m)) {
                        keep.insert(m);
                        stack.push_back(m);
                    }
            }
        }
    }
    std::set<std::string> tus;
    for (auto& p : tu_paths) tus.insert(real(p));
    std::vector<std::string> lines = {"digraph includes {",
                                      "  rankdir=LR; node [shape=box, fontname=\"monospace\", fontsize=10];"};
    std::map<std::string, std::string> ids;
    auto nid = [&](const std::string& p) {
        auto it = ids.find(p);
        if (it != ids.end()) return it->second;
        std::string id = "n" + std::to_string(ids.size());
        ids[p] = id;
        std::string shape = tus.count(p) ? ", shape=ellipse, style=filled, fillcolor=lightgrey" : "";
        if (have_keep && p == f) shape = ", style=filled, fillcolor=gold";
        lines.push_back(fmt("  %s [label=\"%s\"%s];", id, model.rel(p, absolute), shape));
        return id;
    };
    for (auto& e : edges) {
        if (have_keep && (!keep.count(e.a) || !keep.count(e.b))) continue;
        std::string ia = nid(e.a);
        std::string ib = nid(e.b);
        lines.push_back(fmt("  %s -> %s%s;", ia, ib, e.attrs.empty() ? std::string() : " [" + join(e.attrs, ", ") + "]"));
    }
    lines.push_back("}");
    return join(lines, "\n");
}

std::vector<SigEnt> tree_signature(const std::vector<EdgeP>& edges) {
    std::vector<SigEnt> out;
    for (auto& e : walk_edges(edges)) {
        SigEnt s{real(e->includer), e->line, e->name, e->winner_real(), {}};
        for (auto& a : e->annotations) s.annotations.push_back(a.second);
        out.push_back(s);
    }
    return out;
}

std::string sig_key(const std::vector<SigEnt>& sig) {
    std::string k;
    for (auto& s : sig) {
        k += key({s.includer_real, std::to_string(s.line), s.name, s.winner_real});
        for (auto& a : s.annotations) k += a + '\x1d';
        k += '\x1c';
    }
    return k;
}

}  // namespace report
}  // namespace ig
