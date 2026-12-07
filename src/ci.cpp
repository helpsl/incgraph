#include "ci.hpp"

#include <map>
#include <set>

#include "version.hpp"

namespace ig {
namespace ci {

static const std::map<std::string, std::string> RULES = {
    {"ORDER_DEPENDENT", "A header name resolves to one of several same-named files purely because of include-directory order."},
    {"CONTEXT_DEPENDENT", "The same #include line resolves to different files in different translation units / targets."},
    {"SHADOWS_SYSTEM", "A project header hides a compiler/system header of the same name."},
    {"PCH_MASKS_HEADER", "A precompiled header already pulled in a different file of this name, so the TU's own resolution is never seen."},
    {"PCH_CONTEXT_MISMATCH", "The precompiled header was built with another target's include path (REUSE_FROM) and resolves names differently."},
    {"PCH_DUPLICATE_NAME", "The precompiled header and the TU include different files with the same name."},
    {"GCC_ONCE_ALIAS", "GCC treats two distinct '#pragma once' files as one because their content and timestamp match."},
    {"LOCAL_SHADOW", "A file next to the includer shadows a same-named header on the include path."},
    {"MISSING_IN_SOME_CONTEXTS", "A header is found in some include contexts but not others."},
    {"NOT_FOUND", "A header could not be found on the include path."},
};

static void site_of(const Finding& f, std::string& includer, long long& line, std::string& name) {
    if (f.site) {
        includer = f.site->includer;
        line = f.site->line;
        name = f.site->name;
    } else if (f.edge) {
        includer = f.edge->includer;
        line = f.edge->line;
        name = f.edge->name;
    }
}

// Stable across line moves and machines: kind | includer (relative) | include name.
std::string fingerprint(const Model& model, const Finding& f) {
    std::string includer, name;
    long long line = 0;
    site_of(f, includer, line, name);
    return f.kind + "|" + (includer.empty() ? "" : model.rel(includer)) + "|" + name;
}

static std::string strip_ansi(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\033' && i + 1 < s.size() && s[i + 1] == '[') {
            size_t j = i + 2;
            while (j < s.size() && (std::isdigit((unsigned char)s[j]) || s[j] == ';')) ++j;
            if (j < s.size() && s[j] == 'm') {
                i = j;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

std::string message(const Model& model, const Finding& f) {
    std::string text;
    {
        Capture cap;
        report::render(model, f, false);
        if (report::SCOPE) {
            std::string r = relation(*report::SCOPE, f);
            if (!r.empty()) say(">> " + r);
        }
        text = cap.str();
    }
    std::vector<std::string> lines;
    for (auto& l : split(strip_ansi(text), '\n')) {
        if (strip(l).empty()) continue;
        std::string x = rstrip(l);
        lines.push_back(starts_with(x, "  ") ? x.substr(2) : x);
    }
    return join(lines, "\n");
}

static json::Value uri(const Model& model, const std::string& p) {
    std::string r = model.rel(p);
    json::Value o = json::Value::object();
    if (!r.empty() && !isabs(r) && !starts_with(r, "<build>")) {
        o.set("uri", r);
        o.set("uriBaseId", "SRCROOT");
    } else {
        std::string a = abspath(p);
        size_t k = 0;
        while (k < a.size() && a[k] == '/') ++k;
        o.set("uri", "file:///" + a.substr(k));
    }
    return o;
}

json::Value sarif(const Model& model, const std::vector<FindingP>& findings) {
    std::set<std::string> rules;
    json::Value results = json::Value::array();
    for (auto& fp : findings) {
        const Finding& f = *fp;
        rules.insert(f.kind);
        std::string includer, name;
        long long line = 0;
        site_of(f, includer, line, name);
        std::string msg = message(model, f);
        json::Value res = json::Value::object();
        res.set("ruleId", f.kind);
        res.set("level", f.severity == "error" || f.severity == "warning" || f.severity == "note" ? f.severity : "note");
        json::Value m = json::Value::object();
        m.set("text", msg.empty() ? f.kind : msg);
        res.set("message", m);
        json::Value pf = json::Value::object();
        pf.set("incgraph/v1", fingerprint(model, f));
        res.set("partialFingerprints", pf);
        json::Value props = json::Value::object();
        props.set("details", msg);
        res.set("properties", props);
        if (!includer.empty()) {
            json::Value loc = json::Value::object();
            loc.set("artifactLocation", uri(model, includer));
            if (line) {
                json::Value region = json::Value::object();
                region.set("startLine", line);
                loc.set("region", region);
            }
            json::Value locs = json::Value::array();
            json::Value pl = json::Value::object();
            pl.set("physicalLocation", loc);
            locs.push(pl);
            res.set("locations", locs);
            // The competing files (winner, shadowed candidates, PCH side) as related locations.
            json::Value rel = json::Value::array();
            std::set<std::string> seen;
            int id = 0;
            for (auto& p : involved_files(f)) {
                if (p.empty() || p == includer || seen.count(p)) continue;
                seen.insert(p);
                json::Value r = json::Value::object();
                r.set("id", ++id);
                json::Value phys = json::Value::object();
                phys.set("artifactLocation", uri(model, p));
                r.set("physicalLocation", phys);
                json::Value rm = json::Value::object();
                rm.set("text", report::SCOPE ? report::SCOPE->tag(p) : "candidate");
                r.set("message", rm);
                rel.push(r);
            }
            if (rel.size()) res.set("relatedLocations", rel);
        }
        results.push(res);
    }
    json::Value rule_arr = json::Value::array();
    for (auto& k : rules) {
        json::Value r = json::Value::object();
        r.set("id", k);
        json::Value sd = json::Value::object();
        auto it = RULES.find(k);
        sd.set("text", it == RULES.end() ? k : it->second);
        r.set("shortDescription", sd);
        json::Value dc = json::Value::object();
        dc.set("level", "warning");
        r.set("defaultConfiguration", dc);
        rule_arr.push(r);
    }
    json::Value driver = json::Value::object();
    driver.set("name", "incgraph");
    driver.set("version", INCGRAPH_VERSION);
    driver.set("informationUri", "https://cmake.org/cmake/help/latest/manual/cmake-file-api.7.html");
    driver.set("rules", rule_arr);
    json::Value tool = json::Value::object();
    tool.set("driver", driver);
    std::string root = model.source_dir;
    size_t k = 0;
    while (k < root.size() && root[k] == '/') ++k;
    json::Value srcroot = json::Value::object();
    srcroot.set("uri", "file:///" + root.substr(k) + "/");
    json::Value bases = json::Value::object();
    bases.set("SRCROOT", srcroot);
    json::Value run = json::Value::object();
    run.set("tool", tool);
    run.set("originalUriBaseIds", bases);
    run.set("results", results);
    json::Value runs = json::Value::array();
    runs.push(run);
    json::Value doc = json::Value::object();
    doc.set("$schema", "https://json.schemastore.org/sarif-2.1.0.json");
    doc.set("version", "2.1.0");
    doc.set("runs", runs);
    return doc;
}

size_t write_baseline(const Model& model, const std::vector<FindingP>& findings, const std::string& path) {
    std::set<std::string> fps;
    for (auto& f : findings) fps.insert(fingerprint(model, *f));
    json::Value arr = json::Value::array();
    for (auto& s : fps) arr.push(s);
    json::Value doc = json::Value::object();
    doc.set("incgraph_baseline", 1);
    doc.set("fingerprints", arr);
    if (!write_file(path, json::dump(doc, 1) + "\n")) die("cannot write " + path);
    return fps.size();
}

std::vector<FindingP> apply_baseline(const Model& model, const std::vector<FindingP>& findings, const std::string& path,
                                     size_t& n_old, std::vector<std::string>& stale) {
    json::Value doc;
    std::string err;
    if (!json::load(path, doc, &err)) die("cannot read baseline: " + err);
    std::set<std::string> known, seen;
    for (auto& v : doc["fingerprints"].arr()) known.insert(v.str());
    std::vector<FindingP> out;
    for (auto& f : findings) {
        std::string fp = fingerprint(model, *f);
        seen.insert(fp);
        if (!known.count(fp)) out.push_back(f);
    }
    n_old = findings.size() - out.size();
    stale.clear();
    for (auto& k : known)
        if (!seen.count(k)) stale.push_back(k);
    return out;
}

}  // namespace ci
}  // namespace ig
