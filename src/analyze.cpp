#include "analyze.hpp"

#include <algorithm>

namespace ig {

std::string site_key(const std::string& includer_real, long long line, const std::string& name, const std::string& directive) {
    return key({includer_real, std::to_string(line), name, directive});
}

std::string Site::key() const { return site_key(real(includer), line, name, directive); }

bool Site::context_dependent() const {
    int n = 0;
    for (auto& r : resolutions)
        if (!r.first.empty()) ++n;
    return n > 1;
}

bool Site::partially_missing() const { return resolutions.contains("") && resolutions.size() > 1; }

Analysis::Analysis(Model* m, const std::vector<std::string>* tsel, bool fs, int md, std::optional<bool> ms, bool keep,
                   const std::set<std::string>* only, const std::string& trk, Filter filter)
    : model(m), follow_system(fs), max_depth(md), msvc(ms), keep_tus(keep), tu_filter(std::move(filter)) {
    if (tsel) {
        targets = *tsel;
        has_targets = true;
    }
    if (only) only_sources = *only;
    if (!trk.empty()) track = real(trk);
}

Analysis& Analysis::run() {
    for (auto& pc : model->translation_units(has_targets ? &targets : nullptr)) {
        const std::string& path = pc.first;
        Context* ctx = pc.second;
        if (only_sources && !only_sources->count(real(path))) continue;
        if (tu_filter && !tu_filter(path, ctx)) {
            ++skipped_tus;
            continue;
        }
        TUP tu = walk_tu(path, ctx);
        aggregate(tu);
        if (!keep_tus) {
            tu->forced.clear();
            tu->edges.clear();
            tu->roots.clear();
            tu->visited.reset();
        }
        tus.push_back(tu);
    }
    return *this;
}

TUP Analysis::walk_tu(const std::string& path, Context* ctx) {
    auto tu = std::make_shared<TU>();
    tu->path = path;
    tu->ctx = ctx;
    contexts[ctx->id] = ctx;
    auto visited = std::make_shared<VisitState>();
    visited->seen[real(path)] = nullptr;
    std::map<std::string, EdgeP> pch_names;
    for (auto& kf : ctx->forced) {
        const std::string& f = kf.second;
        if (is_pch_file(f)) {
            Context* pctx = model->pch_context(f);
            if (!pctx) pctx = ctx;
            tu->pch_file = f;
            tu->pch_ctx = pctx;
            contexts[pctx->id] = pctx;
            Resolver r(pctx, visited.get(), follow_system, max_depth, true, msvc);
            EdgeP e = r.forced_include(f, path, model->build_dir);
            tu->forced.push_back(e);
            for (auto& pe : walk_edges({e}))
                if (pe->winner() && pe->directive != "-include") pch_names.emplace(name_key(pe->kind, pe->name), pe);
            if (pctx->search_key != ctx->search_key) check_pch_context(tu, e);
        } else {
            Resolver r(ctx, visited.get(), follow_system, max_depth, false, msvc);
            tu->forced.push_back(r.forced_include(f, path, model->build_dir));
        }
    }
    Resolver r(ctx, visited.get(), follow_system, max_depth, false, msvc);
    tu->edges = r.walk(path);
    if (!pch_names.empty()) check_pch_shadow(tu, tu->edges, pch_names);
    tu->roots = tu->forced;
    tu->roots.insert(tu->roots.end(), tu->edges.begin(), tu->edges.end());
    tu->visited = visited;
    tu->n_files = visited->size();
    return tu;
}

// Headers compiled into this TU via the PCH were resolved with the donor's include path.
// Report those that this TU's own include path would resolve to a different file.
void Analysis::check_pch_context(const TUP& tu, const EdgeP& pch_root) {
    VisitState plain;
    plain.track_once = false;
    Resolver r(tu->ctx, &plain, false, 64, false, msvc);
    for (auto& pe : walk_edges(pch_root->children)) {
        if (!pe->winner()) continue;
        CandP c = r.candidates(pe->name, pe->kind, {pe->includer});
        std::string own = c->cands.empty() ? "" : real(c->cands[0].path);
        if (own != pe->winner_real()) {
            pch_finding("warning", "PCH_CONTEXT_MISMATCH", pe, tu, [&](Finding& f) {
                f.pch = pe;
                f.has_own = true;
                if (!c->cands.empty()) f.own = c->cands[0];
            });
        }
    }
}

// The TU itself includes a header whose *name* the PCH already resolved to a different file.
void Analysis::check_pch_shadow(const TUP& tu, const std::vector<EdgeP>& edges,
                                const std::map<std::string, EdgeP>& pch_names, bool record) {
    for (auto& e : walk_edges(edges)) {
        auto it = pch_names.find(name_key(e->kind, e->name));
        if (it == pch_names.end() || !e->winner()) continue;
        const EdgeP& pe = it->second;
        if (e->winner_real() == pe->winner_real()) continue;
        const FileInfo& gi_tu = parse_file(e->winner()->path);
        const FileInfo& gi_pch = parse_file(pe->winner()->path);
        std::string sev, kind, text;
        if (!gi_tu.guard.empty() && gi_tu.guard == gi_pch.guard) {
            sev = "error";
            kind = "PCH_MASKS_HEADER";
            text = fmt("both files use include guard %s, so this TU's header is silently SKIPPED and the "
                       "PCH's version is used instead", gi_tu.guard);
        } else if (e->winner()->via_includer && pe->winner()->via_includer) {
            continue;   // two genuinely different local headers that happen to share a name
        } else {
            sev = "warning";
            kind = "PCH_DUPLICATE_NAME";
            text = fmt("both files are compiled into this TU (%s vs %s)", gi_pch.guard_desc(), gi_tu.guard_desc());
        }
        e->annotations.emplace_back(sev, fmt("%s: PCH already included %s; %s", kind, model->rel(pe->winner()->path), text));
        if (record)
            pch_finding(sev, kind, e, tu, [&](Finding& f) {
                f.pch = pe;
                f.text = text;
            });
    }
}

void Analysis::pch_finding(const std::string& sev, const std::string& kind, const EdgeP& e, const TUP& tu,
                           std::function<void(Finding&)> fill) {
    std::string k = key({kind, real(e->includer), std::to_string(e->line), e->name, tu->ctx->id,
                         tu->pch_ctx ? tu->pch_ctx->id : std::string("\x01None")});
    FindingP* existing = pch_findings.find(k);
    if (!existing) {
        auto f = std::make_shared<Finding>();
        f->severity = sev;
        f->kind = kind;
        f->tu = tu;
        f->edge = e;
        f->examples.push_back(tu->path);
        f->contexts[tu->ctx->label()] = 1;
        fill(*f);
        pch_findings.emplace(k, f);
    } else {
        Finding& f = **existing;
        f.count += 1;
        f.contexts[tu->ctx->label()] += 1;
        if (f.examples.size() < 3) f.examples.push_back(tu->path);
    }
}

void Analysis::aggregate(const TUP& tu) {
    for (auto& e : walk_edges(tu->roots)) {
        for (auto& ann : e->annotations) {
            const std::string& text = ann.second;
            if (starts_with(text, "GCC_ONCE_ALIAS")) {
                std::optional<std::string> other;
                size_t a = text.find("included ");
                if (a != std::string::npos) {
                    size_t b = text.find(" (same size", a + 9);
                    if (b != std::string::npos && b > a + 9) other = text.substr(a + 9, b - a - 9);
                }
                size_t colon = text.find(": ");
                std::string body = colon == std::string::npos ? text : text.substr(colon + 2);
                pch_finding("warning", "GCC_ONCE_ALIAS", e, tu, [&](Finding& f) {
                    f.text = body;
                    f.other = other;
                });
            }
        }
        if (e->directive == "-include") continue;
        std::string k = site_key(real(e->includer), e->line, e->name, e->directive);
        std::unique_ptr<Site>* sp = sites.find(k);
        if (!sp) {
            auto s = std::make_unique<Site>();
            s->includer = e->includer;
            s->line = e->line;
            s->name = e->name;
            s->kind = e->kind;
            s->directive = e->directive;
            sp = sites.emplace(k, std::move(s)).first;
        }
        Site& site = **sp;
        std::string w = e->winner_real();
        Resolution& res = site.resolutions[w];
        res.winner = w;
        if (!res.hits.contains(e->ctx->id)) res.hits.emplace(e->ctx->id, Hit{e->res, e->conditional, e->via_pch, e->ctx});
        res.tu_count += 1;
        res.ctx_tus[e->ctx->id] += 1;
        if (res.examples.size() < 3 && std::find(res.examples.begin(), res.examples.end(), tu->path) == res.examples.end())
            res.examples.push_back(tu->path);
    }
    std::string label = tu->ctx->label();
    for (auto& kv : tu->visited->seen) {
        auto& per = reach[kv.first];
        auto* ent = per.find(label);
        if (!ent) per.emplace(label, {1, tu->path});
        else ent->first += 1;
    }
    if (!track.empty() && tu->visited->contains(track)) {
        std::string k = key({tu->ctx->id, tu->pch_ctx ? tu->pch_ctx->id : std::string("\x01None")});
        Tracked* ent = tracked.find(k);
        if (!ent) {
            Tracked t;
            t.ctx = tu->ctx;
            t.pch_ctx = tu->pch_ctx;
            t.pch_file = tu->pch_file;
            t.count = 1;
            t.example = tu->path;
            t.chain = chain(*tu, track);
            tracked.emplace(k, t);
        } else {
            ent->count += 1;
        }
    }
}

// [(path, line, via_pch)] from the TU root down to target_real.
std::vector<ChainEnt> Analysis::chain(const TU& tu, const std::string& target_real) {
    std::vector<ChainEnt> out;
    std::string cur = target_real;
    int guard = 0;
    bool have = true;
    while (have && guard < 256) {
        const EdgeP* e = tu.visited->seen.find(cur);
        if (!e || !*e) {
            out.push_back({cur, 0, false});
            break;
        }
        out.push_back({(*e)->winner()->path, (*e)->line, (*e)->via_pch});
        cur = real((*e)->includer);
        ++guard;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

std::vector<FindingP> Analysis::findings() {
    std::vector<FindingP> out;
    for (auto& kv : sites) {
        Site* site = kv.second.get();
        if (site->context_dependent()) {
            auto f = std::make_shared<Finding>();
            f->severity = "error";
            f->kind = "CONTEXT_DEPENDENT";
            f->site = site;
            out.push_back(f);
        } else if (site->partially_missing()) {
            auto f = std::make_shared<Finding>();
            f->severity = "warning";
            f->kind = "MISSING_IN_SOME_CONTEXTS";
            f->site = site;
            out.push_back(f);
        }
        std::set<std::string> seen;
        for (auto& rk : site->resolutions) {
            const Resolution& res = rk.second;
            for (auto& hk : res.hits) {
                const Hit& hit = hk.second;
                std::string sev = severity_of(hit.status());
                if (!sev.empty() && !seen.count(hit.status())) {
                    seen.insert(hit.status());
                    auto f = std::make_shared<Finding>();
                    f->severity = sev;
                    f->kind = hit.status();
                    f->site = site;
                    f->hit = &hit;
                    f->res = &res;
                    if (hit.conditional && sev == "warning" && hit.status() == "NOT_FOUND") f->severity = "note";
                    out.push_back(f);
                }
            }
        }
    }
    for (auto& kv : pch_findings) out.push_back(kv.second);
    return out;
}

std::vector<std::pair<std::string, long long>> Analysis::summary() const {
    std::set<std::string> ctx_ids, tnames;
    long long pch = 0, reused = 0, unity = 0, project_files = 0;
    for (auto& tu : tus) {
        ctx_ids.insert(tu->ctx->id);
        tnames.insert(tu->ctx->target);
        if (!tu->pch_file.empty()) {
            ++pch;
            if (tu->pch_reused()) ++reused;
        }
        if (is_unity_source(tu->path)) ++unity;
    }
    for (auto& kv : reach)
        if (model->in_source(kv.first)) ++project_files;
    return {{"translation_units", (long long)tus.size()}, {"targets", (long long)tnames.size()},
            {"contexts", (long long)ctx_ids.size()},      {"with_pch", pch},
            {"pch_reused", reused},                        {"unity", unity},
            {"files_reached", (long long)reach.size()},    {"project_files_reached", project_files},
            {"include_sites", (long long)sites.size()}};
}

}  // namespace ig
