// Unit tests for the parts that can't be run end-to-end on every platform (compiler flag dialects,
// MSVC lookup rules, /showIncludes parsing, Apple frameworks) and for the ownership rules.
//
// Run:  ctest --test-dir build   (or build/incgraph_tests directly)
#include <cstdio>
#include <functional>
#include <iostream>
#include <string>
#include <vector>

#include "genex.hpp"
#include "json.hpp"
#include "model.hpp"
#include "resolve.hpp"
#include "scope.hpp"
#include "verify.hpp"

using namespace ig;

static int g_failed = 0, g_run = 0;
static std::string g_test;

#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        if (!(cond)) {                                                                                \
            ++g_failed;                                                                               \
            std::cerr << "FAIL " << g_test << " (" << __FILE__ << ":" << __LINE__ << "): " #cond "\n"; \
        }                                                                                             \
    } while (0)
#define CHECK_EQ(a, b)                                                                                    \
    do {                                                                                                  \
        auto _a = (a);                                                                                    \
        auto _b = (b);                                                                                    \
        if (!(_a == _b)) {                                                                                \
            ++g_failed;                                                                                   \
            std::cerr << "FAIL " << g_test << " (" << __FILE__ << ":" << __LINE__ << "): " #a " == " #b \
                      << "\n   got: " << _a << "\n  want: " << _b << "\n";                                \
        }                                                                                                 \
    } while (0)

static std::vector<std::pair<std::string, std::function<void()>>>& registry() {
    static std::vector<std::pair<std::string, std::function<void()>>> r;
    return r;
}
struct Reg {
    Reg(const char* n, std::function<void()> f) { registry().emplace_back(n, std::move(f)); }
};
#define TEST(name)                          \
    static void name();                     \
    static Reg reg_##name(#name, name);     \
    static void name()

static void touch(const std::string& path, const std::string& text) {
    make_dirs(dirname(path));
    write_file(path, text);
}

// ---------------------------------------------------------------------------------------
// flag parsing
// ---------------------------------------------------------------------------------------

static Forced forced_of(std::vector<std::string> frags, PchFlags* info_out = nullptr) {
    Forced f;
    PchFlags info;
    parse_compile_flags(frags, f, info);
    if (info_out) *info_out = info;
    return f;
}

TEST(flags_gcc) {
    auto f = forced_of({"-Winvalid-pch -include /b/app.dir/cmake_pch.hxx"});
    CHECK_EQ(f.size(), 1u);
    CHECK_EQ(f[0].second, std::string("/b/app.dir/cmake_pch.hxx"));
}

TEST(flags_clang_xclang) {
    PchFlags info;
    auto f = forced_of({"-Winvalid-pch -Xclang -include-pch -Xclang /b/x.hxx.pch -Xclang -include -Xclang /b/x.hxx"}, &info);
    CHECK_EQ(f.size(), 1u);
    CHECK_EQ(f[0].second, std::string("/b/x.hxx"));
    CHECK_EQ(info["binary"], std::string("/b/x.hxx.pch"));
}

TEST(flags_clang_builder) {
    PchFlags info;
    forced_of({"-Xclang -emit-pch -Xclang -include -Xclang /b/x.hxx -x c++-header"}, &info);
    CHECK(info.count("create"));
}

TEST(flags_msvc_quoted) {
    PchFlags info;
    auto f = forced_of({"/EHsc /W3", "/Yu\"C:/b/Debug/cmake_pch.hxx\" /Fp\"C:/b/Debug/a.pch\" /FI\"C:/b/Debug/cmake_pch.hxx\""},
                       &info);
    CHECK_EQ(f.size(), 1u);
    CHECK_EQ(f[0].second, std::string("C:/b/Debug/cmake_pch.hxx"));
    CHECK_EQ(info["binary"], std::string("C:/b/Debug/a.pch"));
}

TEST(flags_msvc_spaces_and_dash) {
    auto f = forced_of({"/FI\"C:/My Project/cmake_pch.hxx\" -FIforce.h /FI other.h"});
    CHECK_EQ(f.size(), 3u);
    if (f.size() == 3) {
        CHECK_EQ(f[0].second, std::string("C:/My Project/cmake_pch.hxx"));
        CHECK_EQ(f[1].second, std::string("force.h"));
        CHECK_EQ(f[2].second, std::string("other.h"));
    }
}

TEST(pch_names) {
    CHECK(is_pch_build_source("x/cmake_pch.hxx.cxx"));      // GCC / Clang
    CHECK(is_pch_build_source("x/cmake_pch.cxx"));          // MSVC
    CHECK(is_pch_build_source("x/cmake_pch_arm64.hxx.cxx"));
    CHECK(is_pch_file("x/Debug/cmake_pch.hxx"));
    CHECK(!is_pch_file("x/cmake_pch.hxx.cxx"));
    CHECK(!is_pch_file("x/pch.h"));
}

// ---------------------------------------------------------------------------------------
// lookup rules
// ---------------------------------------------------------------------------------------

static Context make_ctx(std::vector<SearchDir> search, bool msvc, const std::string& cid, const std::string& id) {
    Context c;
    c.id = id;
    c.lang = "CXX";
    c.search = std::move(search);
    c.msvc = c.msvc_flags = msvc;
    c.compiler_id = cid;
    return c;
}

static SearchDir sdir(int i, const std::string& path, const std::string& kind) {
    SearchDir s;
    s.index = i;
    s.path = path;
    s.kind = kind;
    return s;
}

// MSVC (and clang-cl) search the directories of *every* file on the include stack for "..." includes.
TEST(msvc_include_stack) {
    std::string d = make_temp_dir();
    touch(d + "/src/main.cpp", "#include <lib/a.h>\n");
    touch(d + "/src/local.h", "#pragma once\n");
    touch(d + "/inc/lib/a.h", "#pragma once\n#include \"local.h\"\n");
    for (bool msvc : {false, true}) {
        Context c = make_ctx({sdir(0, d + "/inc", "-I")}, msvc, msvc ? "MSVC" : "GNU", msvc ? "msvc#0" : "gcc#0");
        VisitState vs;
        auto edges = Resolver(&c, &vs).walk(d + "/src/main.cpp");
        CHECK_EQ(edges.size(), 1u);
        const Edge& local = *edges[0]->children.at(0);
        if (msvc) {
            CHECK_EQ(local.status(), std::string("OK"));
            CHECK(ends_with(local.winner()->path, "src/local.h"));
        } else {
            CHECK_EQ(local.status(), std::string("NOT_FOUND"));
        }
    }
    remove_tree(d);
}

// <Foo/Bar.h> resolves to Foo.framework/Headers/Bar.h in framework search dirs.
TEST(apple_frameworks) {
    std::string d = make_temp_dir();
    touch(d + "/fw/Foo.framework/Headers/Bar.h", "#pragma once\n");
    touch(d + "/inc/Foo/Bar.h", "#pragma once // a different Bar.h\n");
    touch(d + "/main.cpp", "#include <Foo/Bar.h>\n");
    Context c = make_ctx({sdir(0, d + "/inc", "-I"), sdir(1, d + "/fw", "-F")}, false, "AppleClang", "fw#0");
    VisitState vs;
    auto edges = Resolver(&c, &vs).walk(d + "/main.cpp");
    CHECK_EQ(edges[0]->status(), std::string("ORDER_DEPENDENT"));   // the -I copy shadows the framework header
    CHECK(ends_with(edges[0]->cands().at(1).path, "Foo.framework/Headers/Bar.h"));
    remove_tree(d);
}

TEST(include_next_and_guards) {
    std::string d = make_temp_dir();
    touch(d + "/a/x.h", "#ifndef X_A\n#define X_A\n#include_next <x.h>\n#endif\n");
    touch(d + "/b/x.h", "#ifndef X_B\n#define X_B\n#endif\n");
    touch(d + "/m.cpp", "#include <x.h>\n#if 0\n#include <never.h>\n#endif\n#ifdef __cplusplus\n#include <x.h>\n#endif\n");
    Context c = make_ctx({sdir(0, d + "/a", "-I"), sdir(1, d + "/b", "-I")}, false, "GNU", "nx#0");
    VisitState vs;
    auto edges = Resolver(&c, &vs).walk(d + "/m.cpp");
    CHECK_EQ(edges.size(), 2u);                                   // #if 0 dropped
    CHECK_EQ(edges[0]->status(), std::string("ORDER_DEPENDENT"));
    CHECK(ends_with(edges[0]->children.at(0)->winner()->path, "b/x.h"));   // include_next skips a/
    CHECK(edges[1]->repeat);
    CHECK(!edges[1]->conditional);                                // __cplusplus is known for C++
    CHECK_EQ(parse_file(d + "/a/x.h").guard, std::string("X_A"));
    remove_tree(d);
}

// ---------------------------------------------------------------------------------------
// /showIncludes
// ---------------------------------------------------------------------------------------

TEST(show_includes) {
    CHECK_EQ(parse_show_includes_line("Note: including file:   C:\\inc\\lib\\a.h"), std::string("C:\\inc\\lib\\a.h"));
    CHECK_EQ(parse_show_includes_line("Remarque : inclusion du fichier :  D:/x/y.h"), std::string("D:/x/y.h"));
    CHECK_EQ(parse_show_includes_line("C:\\src\\main.cpp(3): error C1083: Cannot open include file"), std::string(""));
}

// ---------------------------------------------------------------------------------------
// small building blocks
// ---------------------------------------------------------------------------------------

TEST(paths) {
    CHECK_EQ(norm("/a/./b//c/../d/"), std::string("/a/b/d"));
    CHECK_EQ(norm("a/../../b"), std::string("../b"));
    CHECK_EQ(relpath("/a/b/c.h", "/a"), std::string("b/c.h"));
    CHECK_EQ(relpath("/a", "/a"), std::string("."));
    CHECK(under("/a/b", "/a"));
    CHECK(!under("/ab", "/a"));
    CHECK_EQ(splitext("x/.hidden").second, std::string(""));
    CHECK_EQ(splitext("x/cmake_pch.hxx.cxx").second, std::string(".cxx"));
}

TEST(shlex) {
    auto v = shlex_split("-DA=\"x y\" 'q r' a\\ b", true);
    CHECK_EQ(v.size(), 3u);
    if (v.size() == 3) {
        CHECK_EQ(v[0], std::string("-DA=x y"));
        CHECK_EQ(v[1], std::string("q r"));
        CHECK_EQ(v[2], std::string("a b"));
    }
}

TEST(genex) {
    GenexContext g;
    g.config = "Debug";
    g.compiler_ids = {{"CXX", "GNU"}};
    g.known_targets = {"foo"};
    CHECK_EQ(eval_genex("$<BUILD_INTERFACE:/inc>$<INSTALL_INTERFACE:include>", g), std::string("/inc"));
    CHECK_EQ(eval_genex("$<$<CONFIG:debug,Release>:D>", g), std::string("D"));
    CHECK_EQ(eval_genex("$<$<CXX_COMPILER_ID:MSVC>:/W4>", g), std::string(""));
    CHECK_EQ(eval_genex("$<IF:$<COMPILE_LANGUAGE:CXX>,a,b>", g), std::string("a"));
    CHECK_EQ(eval_genex("$<TARGET_NAME_IF_EXISTS:foo>;$<TARGET_NAME_IF_EXISTS:bar>", g), std::string("foo;"));
    CHECK_EQ(eval_list("a;;$<LINK_ONLY:x>;b", g).size(), 2u);
}

TEST(json_python_layout) {
    json::Value v = json::parse("{\"a\": [1, {\"b\": null}], \"c\": {}, \"d\": \"\\u00e9\\n\"}");
    CHECK_EQ(json::dump(v, 2), std::string("{\n  \"a\": [\n    1,\n    {\n      \"b\": null\n    }\n  ],\n"
                                           "  \"c\": {},\n  \"d\": \"\\u00e9\\n\"\n}"));
    CHECK_EQ(v["d"].str(), std::string("\xc3\xa9\n"));
}

TEST(fnmatch_rules) {
    CHECK(fnmatch("libs/legacy/x.h", "libs/legacy/*"));
    CHECK(fnmatch("a/b", "*"));
    CHECK(fnmatch("x1.h", "x[0-9].h"));
    CHECK(!fnmatch("xa.h", "x[!a].h"));
    CHECK(!fnmatch("libs/legacy", "libs/legacy/*"));
}

// ---------------------------------------------------------------------------------------
// ownership
// ---------------------------------------------------------------------------------------

struct FakeModel {
    Model m;
    std::string root;
    explicit FakeModel(const std::string& r) : root(r) {
        m.source_dir = r + "/src";
        m.build_dir = r + "/build";
        m.compiler_ids["CXX"] = "GNU";
        m.implicit["CXX"] = {"/usr/include"};
        m.hook = json::parse("{\"targets\": {}}");
        m.hook.set("external_roots", json::Value::object()).set("FetchContent download dir", m.build_dir + "/_deps");
        m.has_hook = true;
        auto proj = [&](const char* name, std::optional<long long> parent, std::string src, std::string bld) {
            Project p;
            p.name = name;
            p.parent = parent;
            p.dirs.emplace_back(src, bld);
            m.projects.push_back(p);
        };
        proj("me", std::nullopt, m.source_dir, m.build_dir);
        proj("fetched", 0, m.build_dir + "/_deps/f-src", m.build_dir + "/_deps/f-build");
        proj("vendored", 0, m.source_dir + "/third_party/v", m.build_dir + "/third_party/v");
        proj("mysub", 0, m.source_dir + "/libs/sub", m.build_dir + "/libs/sub");
    }
};

static std::string cls(FakeModel& fm, const std::string& rel, ScopeConfig cfg = ScopeConfig()) {
    Scope s(&fm.m, cfg);
    return s.classify(fm.root + "/" + rel).cls;
}

TEST(scope_basic) {
    std::string d = make_temp_dir();
    FakeModel fm(d);
    CHECK_EQ(cls(fm, "src/libs/core/include/bobapi.h"), std::string(OWNED));
    CHECK_EQ(cls(fm, "build/_deps/f-src/include/bobapi.h"), std::string(EXTERNAL));
    CHECK_EQ(cls(fm, "src/third_party/v/include/x.h"), std::string(EXTERNAL));
    CHECK_EQ(cls(fm, "src/libs/sub/include/x.h"), std::string(OWNED));        // in-tree sub-project
    CHECK_EQ(cls(fm, "build/generated/config.h"), std::string(OWNED));        // generated by your build
    CHECK_EQ(cls(fm, "src/libs/core/external/json.hpp"), std::string(EXTERNAL));   // vendored dir name
    Scope s(&fm.m);
    CHECK_EQ(s.classify("/usr/include/stdio.h").cls, std::string(SYSTEM));
    CHECK_EQ(s.classify("/opt/elsewhere/x.h").cls, std::string(EXTERNAL));
    remove_tree(d);
}

TEST(scope_overrides) {
    std::string d = make_temp_dir();
    FakeModel fm(d);
    ScopeConfig a;
    a.owned = {"third_party/v"};
    CHECK_EQ(cls(fm, "src/third_party/v/x.h", a), std::string(OWNED));
    ScopeConfig b;
    b.external = {"libs/legacy/*"};
    CHECK_EQ(cls(fm, "src/libs/legacy/x.h", b), std::string(EXTERNAL));
    ScopeConfig c;
    c.owned_projects = {"vendored"};
    CHECK_EQ(cls(fm, "src/third_party/v/x.h", c), std::string(OWNED));
    ScopeConfig e;
    e.external_projects = {"mysub"};
    CHECK_EQ(cls(fm, "src/libs/sub/x.h", e), std::string(EXTERNAL));
    remove_tree(d);
}

TEST(scope_submodules) {
    std::string d = make_temp_dir();
    FakeModel fm(d);
    touch(d + "/src/.gitmodules", "[submodule \"x\"]\n\tpath = libs/sub\n\turl = x\n");
    CHECK_EQ(cls(fm, "src/libs/sub/x.h"), std::string(EXTERNAL));
    ScopeConfig o;
    o.submodules = "owned";
    CHECK_EQ(cls(fm, "src/libs/sub/x.h", o), std::string(OWNED));
    remove_tree(d);
}

// A bobapi.h in third-party code and one in ours: always the user's problem.
struct BobApi {
    std::string d = make_temp_dir();
    FakeModel fm{d};
    Scope scope{&fm.m};
    std::string ours = d + "/src/libs/core/include/bobapi.h";
    std::string theirs = d + "/build/_deps/f-src/include/bobapi.h";
    std::string ours_includer = d + "/src/app/main.cpp";
    std::string their_includer = d + "/build/_deps/f-src/include/f/api.h";
    std::string their_other = d + "/build/_deps/f-src/include/detail/bobapi.h";
    std::vector<std::unique_ptr<Site>> sites;
    ~BobApi() { remove_tree(d); }

    Finding f(const std::string& includer, std::vector<std::string> cands) {
        auto res = std::make_shared<CandResult>();
        for (auto& c : cands) res->cands.push_back({c, nullptr, false});
        auto site = std::make_unique<Site>();
        site->includer = includer;
        Resolution& r = site->resolutions[cands[0]];
        r.winner = cands[0];
        r.hits.emplace("ctx", Hit{res, false, false, nullptr});
        Finding fd;
        fd.severity = "error";
        fd.kind = "ORDER_DEPENDENT";
        fd.site = site.get();
        sites.push_back(std::move(site));
        return fd;
    }
};

TEST(bobapi_cases) {
    BobApi t;
    Finding a = t.f(t.ours_includer, {t.ours, t.theirs});
    CHECK(in_scope(t.scope, a));
    CHECK(relation(t.scope, a).find("clashes") != std::string::npos);
    Finding b = t.f(t.ours_includer, {t.theirs, t.ours});
    CHECK(in_scope(t.scope, b));
    Finding c = t.f(t.their_includer, {t.ours, t.theirs});
    CHECK(in_scope(t.scope, c));
    CHECK(starts_with(relation(t.scope, c), "HIJACK"));
    Finding d = t.f(t.their_includer, {t.theirs, t.ours});
    CHECK(in_scope(t.scope, d));
    CHECK(starts_with(relation(t.scope, d), "LATENT"));
    Finding e = t.f(t.their_includer, {t.theirs, t.their_other});
    CHECK(!in_scope(t.scope, e));
}

int main() {
    for (auto& t : registry()) {
        g_test = t.first;
        int before = g_failed;
        t.second();
        ++g_run;
        std::cout << (g_failed == before ? "ok   " : "FAIL ") << t.first << "\n";
    }
    std::cout << "\n" << g_run << " tests, " << g_failed << " failed check(s)\n";
    return g_failed ? 1 : 0;
}
