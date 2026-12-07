# incgraph — CMake include-graph & header-conflict analyser

`incgraph` reconstructs the include graph of a whole CMake codebase, the way the compiler actually builds it,
and reports every `#include` that only works because of include-directory order.

The unit of analysis is the **translation unit (TU)**: every `.c`/`.cpp` (or unity source) of every
compile group of every target. A header has no include graph of its own. It gets one per TU that includes it,
and those can differ. `incgraph` models everything that affects them:

| Factor | How it's modelled |
|---|---|
| `PRIVATE` / `PUBLIC` / `INTERFACE` propagation | Exact final order from the CMake File API. Each dir is attributed to its declaring target, visibility, link chain (`app -PRIVATE-> core -PUBLIC-> util`, aliases resolved) and `CMakeLists.txt:line` |
| Directory-scoped `include_directories()` | Recognised from backtraces |
| Per-source `INCLUDE_DIRECTORIES` / `COMPILE_OPTIONS` | Each distinct compile group is its own *context*, labelled e.g. `core[legacy.cpp]` |
| Forced includes (`-include`, `/FI`, `-imacros`) | Processed before the TU, in command-line order (cwd first, then the `"..."` chain) |
| **Precompiled headers** | `cmake_pch.hxx` is walked first, **in the include path of the compile group that builds it**. Everything it pulls in counts as already included for the rest of the TU |
| `REUSE_FROM` | The PCH resolves in the *donor* target's include path, not the consumer's |
| `SKIP_PRECOMPILE_HEADERS` | Those sources get no PCH (detected from the real flags) |
| Unity builds | `unity_N.cxx` is the TU; earlier sources' includes are visible to later ones |
| Include guards / `#pragma once` | A file is processed once per TU; guard macros are extracted |
| GCC `#pragma once` content identity | GCC skips a `#pragma once` file that is byte-identical (same size + mtime) to one already included, even at another path |
| `#include_next`, MSVC include-stack lookup | Supported (MSVC mode is automatic for MSVC compilers) |
| `#if` | `__cplusplus`, `#if 0/1` and command-line `-D` macros are evaluated. Anything else is marked `conditional` |
| C vs C++ | Per-language contexts and implicit compiler include dirs |

No changes to the analysed project are needed. Requires CMake ≥ 3.19 (the bundled example needs 3.25 for
`FetchContent_Declare(... SYSTEM)`).

`incgraph` is a single self-contained C++17 executable: no interpreter, no shared runtime, no third-party
libraries. The CMake hook is embedded in the binary.

## Building

```sh
cmake -S . -B out -DCMAKE_BUILD_TYPE=Release
cmake --build out --config Release
ctest --test-dir out -C Release            # unit tests
cmake --install out --prefix /opt/incgraph # bin/incgraph + share/incgraph/IncGraphHook.cmake (optional)
```

It needs a C++17 compiler with `std::filesystem` in the standard library (GCC ≥ 9, Clang ≥ 9, MSVC 2019+, Xcode 11+ for macOS ≥ 10.15). Only GCC 13 and Clang 18 have actually been used. With `INCGRAPH_STATIC_RUNTIME=ON`
(the default) the runtime is linked statically, so the binary can be copied to any machine of the same
OS/architecture:

| Platform | Linking | Depends on at run time |
|---|---|---|
| Linux | fully static (`-static`; falls back to `-static-libstdc++ -static-libgcc` if the toolchain has no static libc) | nothing (fallback: glibc only) |
| Windows (MSVC) | `/MT` static CRT | nothing beyond Windows itself, no VC++ redistributable |
| Windows (MinGW) | `-static` | nothing |
| macOS | libc++ and libSystem are part of the OS (Apple doesn't support static libSystem) | nothing that isn't on every Mac |

## Usage

```bash
# configure once (hook + File API query); any generator, extra cmake args after --
incgraph configure -S path/to/src -B build -- -G Ninja -DCMAKE_BUILD_TYPE=Debug

incgraph targets  -B build                    # TUs, include contexts and PCH usage per target
incgraph analyze  -B build                    # WHOLE CODEBASE: every TU, aggregated findings
incgraph graph    include/core/api.h -B build # every distinct graph of one header, + which TUs produce it
incgraph tu       src/foo.cpp -B build        # one TU's full graph (incl. forced/PCH), per context
incgraph dirs     -B build -t app             # ordered, attributed search path of each context
incgraph conflicts -B build                   # every header name provided by >1 dir (used or not)
incgraph conflicts -B build --across-contexts # + your names that exist in any dependency anywhere
incgraph scope    -B build                    # what counts as your code / third-party / system, and why

# outputs / CI
incgraph analyze -B build --format sarif > incgraph.sarif   # GitHub code scanning, VS, VS Code
incgraph analyze -B build --write-baseline .incgraph-baseline.json
incgraph analyze -B build --baseline .incgraph-baseline.json --werror   # fail only on NEW findings
incgraph analyze -B build --format json > graph.json
incgraph analyze -B build --format dot --focus include/config.h | dot -Tsvg > g.svg
incgraph analyze -B build --verify --werror   # also cross-check every TU with the real compiler
```

Common options: `-t TARGET` (repeatable), `--config` (multi-config
generators), `--abs`, `--min-severity error|warning|note`, `--limit N`, `--follow-system`.

## Integration

There are four ways to hook it in, from least to most invasive. None of them changes the project's sources.

1. **CLI configure** (above). `incgraph configure` injects the hook and runs cmake. If the project already passes
   `-DCMAKE_PROJECT_INCLUDE=...`, the hook goes in through `CMAKE_PROJECT_TOP_LEVEL_INCLUDES` (CMake ≥ 3.24)
   so the two don't collide (`--hook-via` to choose).
2. **Your own configure line or a preset.** Add `-DCMAKE_PROJECT_INCLUDE=$(incgraph hook-path)` (or
   `CMAKE_PROJECT_TOP_LEVEL_INCLUDES`) to the cmake call your build already uses. CMake reads File API
   queries before configuring, so the first configure only registers the query; incgraph re-runs cmake once
   by itself when the reply is missing.
3. **Build targets.** Add `-DINCGRAPH_TARGETS=ON` (or `incgraph configure --targets`) to get `incgraph` (report)
   and `incgraph-check` (fails on error-level findings). They're ordinary custom targets, so
   `cmake --build build --target incgraph-check` works with Ninja, Makefiles, MSBuild/Visual Studio (they show
   up under an `incgraph` folder in the IDE) and Xcode. `INCGRAPH_ARGS` passes extra options, e.g.
   `-DINCGRAPH_ARGS="--baseline;${CMAKE_SOURCE_DIR}/.incgraph-baseline.json"`. They need no build first: only
   sources and the File API reply are read. The targets run `INCGRAPH_EXECUTABLE` if set, else the
   `incgraph` binary that wrote the hook (`configure` / `hook-path`), else `incgraph` next to an installed hook
   (`<prefix>/share/incgraph/../../bin`) or on `PATH`.
4. **CI.** See `integration/` for GitHub Actions (Linux/Windows/macOS, SARIF upload), GitLab CI and a
   `CMakeUserPresets.json`. In a large codebase, commit a baseline and gate on new findings only. Baseline
   entries are keyed on (kind, including file, include name), not line numbers.

Distribution: copy the one binary (or vendor the source and build it in CI, a few seconds). The hook is compiled
in: `incgraph configure` writes it to `<build>/incgraph/IncGraphHook.cmake`, and `incgraph hook-path` prints
an installed copy (`share/incgraph/`) or extracts it to a per-user cache (`~/.cache/incgraph/<version>`,
`~/Library/Caches/...`, `%LOCALAPPDATA%\incgraph\...`). `cmake/IncGraphHook.cmake` in the source tree can be used
directly too, e.g. from a preset in a vendored checkout.

### Cross-platform status

The code is written for Linux, Windows and macOS (Win32 `CreateProcessW` and wide-char paths on Windows,
`posix_spawn` elsewhere). Paths are compared
case-insensitively on Windows. The console falls back to ASCII on code pages that can't print the tree glyphs,
ANSI colours are enabled on Windows 10+, and `NO_COLOR`/`FORCE_COLOR` are honoured.
**What has actually been built and run: Linux only** (built with GCC 13 and Clang 18, analysing GCC and Clang
projects under Ninja, Unix Makefiles and Ninja Multi-Config). The Windows and macOS code paths have not been
compiled yet. MSVC lookup rules, `/showIncludes` parsing and frameworks are covered by unit tests that run on Linux.
The GitHub workflow in `integration/` is the cheapest way to confirm them on real machines.

## Scope: your code vs third-party vs system

By default, findings are reported only when they **involve at least one of your files**: as the including
file, as the file the include resolves to, or as a candidate it shadows. Anything entirely inside
third-party or system code is hidden. The summary says how many were hidden, and `--scope all` shows everything.
So a header name that exists in your code *and* in a dependency is always reported:

| Situation | Reported as |
|---|---|
| Your code includes `bobapi.h`; both copies on the path | clash with `3rd-party:<lib>` (whichever wins) |
| Third-party code includes `bobapi.h` and gets **yours** | `HIJACK` |
| Third-party code gets its own `bobapi.h`, but yours is on its path too | `LATENT` (a reorder would hijack it) |
| The two never meet in one target today | `conflicts --across-contexts` (warning) |
| Two copies, both inside the dependency | hidden (`--scope all`) |

Every file is classified **yours / 3rd-party / system**, shown with a reason by `incgraph scope -B build`:

1. Overrides: `--owned GLOB`, `--external GLOB`, `--owned-project NAME`, `--external-project NAME`, or
   `<source>/.incgraph.json`: `{"scope": {"external": ["tools/legacy"], "owned_projects": ["mylib"],
   "vendor_dirs": [...], "submodules": "owned", "system_is_external": false}}`
2. Compiler implicit include dirs → system
3. CMake sub-projects (each `project()`, which is how FetchContent/CPM/`add_subdirectory` deps show up in the
   File API) are third-party if their sources are in a dependency-manager dir (FetchContent `_deps`,
   CPM cache, vcpkg, Conan), outside the source tree, in a git submodule, or under a vendored dir name
   (`third_party/`, `external/`, `vendor/`, `deps/`, `contrib/`, ...). Include dirs of IMPORTED targets
   (`find_package`) outside the source tree are third-party.
4. Everything else in the source tree, and generated files in the build tree, is yours.

**Why SYSTEM isn't used to decide ownership by default.** SYSTEM is only set when someone asks for it
(`FetchContent_Declare(... SYSTEM)`, `add_subdirectory(... SYSTEM)`, IMPORTED targets, `include_directories(SYSTEM)`).
It applies only to *consumers* (a dependency's own sources see its dirs as `-I`). Projects also often mark
their *own* dirs SYSTEM just to silence warnings, and treating those as third-party would hide real
clashes in your code. It also **changes lookup order** (`-isystem` dirs are searched after every `-I`), which
is exactly how a SYSTEM dependency's headers get hijacked by yours. `incgraph scope` shows SYSTEM as a
signal; `--system-is-external` opts into using it for ownership.

Third-party TUs are still analysed by default, because your include dirs can leak into their compiles (e.g.
through directory-scoped `include_directories()` before `FetchContent_MakeAvailable`). `--skip-external-tus`
skips them for speed. In tree views, third-party subtrees that contain nothing involving your files are
collapsed.

## Findings

| Kind | Sev. | Meaning |
|---|---|---|
| `CONTEXT_DEPENDENT` | error | The same `#include` line resolves to **different files in different TUs/targets** |
| `ORDER_DEPENDENT` | error | ≥2 different files with that name on the path; the first dir wins |
| `SHADOWS_SYSTEM` | error | A project header hides a compiler/system header (e.g. `time.h`) |
| `PCH_MASKS_HEADER` | error | The TU resolves a name to file A, but the PCH already included file B under that name with the **same include guard**, so A is silently skipped |
| `PCH_CONTEXT_MISMATCH` | warning | Code inside the PCH was resolved with the builder's include path; this TU's own path would pick a different file (typical with `REUSE_FROM`) |
| `PCH_DUPLICATE_NAME` | warning | Like `PCH_MASKS_HEADER`, but with different guards, so both versions are compiled in |
| `GCC_ONCE_ALIAS` | warning | GCC skips this header because a byte-identical `#pragma once` copy was already included |
| `LOCAL_SHADOW` | warning | `"x.h"` found next to the includer; other `x.h` exist on the path |
| `MISSING_IN_SOME_CONTEXTS` | warning | Found in some TUs, not in others |
| `NOT_FOUND` | warning/note | Not on the path (note if conditional) |
| `*_IDENTICAL` | note | Same as above, but all candidates are byte-identical |

## Generators and compilers

The analysis reads CMake's File API, which describes the build the same way for every generator.
Compiler differences (lookup rules, PCH flags, `#pragma once` semantics) are handled per compile context.

| | Status |
|---|---|
| Ninja, Unix Makefiles, Ninja Multi-Config × GCC, Clang | **Tested end to end**: analysis + `--verify` (built and unbuilt PCHs, `REUSE_FROM`) |
| MSVC (`cl`), any generator | Static analysis implemented: `/FI` `/Yu` `/Yc` `/Fp` (quoted or not), `cmake_pch.cxx` builder, MSVC include-stack lookup for `"..."`. Checked with simulated MSVC File API replies and unit tests, **not yet on a real Windows build** |
| clang-cl | Treated as MSVC (flags and include-stack lookup), detected from the compiler path |
| Visual Studio / Xcode generators | Same File API model. If a target's compile groups carry no PCH flags, PCH use is **inferred** from `precompileHeaders` / `PRECOMPILE_HEADERS_REUSE_FROM` (warning printed; `SKIP_PRECOMPILE_HEADERS` can't be detected then) |
| `--verify` | GCC/Clang via `-M -MG [-fpch-deps]`; MSVC/clang-cl via `/showIncludes /Zs` (localised output handled; **untested on real MSVC**) |
| Multi-config | `--config <name>` selects the configuration (ignored for single-config builds) |

Compiler-specific behaviour that changes results:
* **MSVC / clang-cl**: `"x.h"` is also searched in the directories of every file on the include stack, not only the includer's.
* **MSVC**: CMake reports no system include dirs. They're taken from `INCLUDE` (run from a VS developer prompt), or pass
  `--system-include DIR` (repeatable). Otherwise system headers show as `NOT_FOUND` and `SHADOWS_SYSTEM` can't be detected.
* **GCC only**: `#pragma once` files that are byte-identical (same size + mtime) are treated as one file (`GCC_ONCE_ALIAS`).
* **Clang** passes PCH flags as `-Xclang -include …` / `-Xclang -include-pch …`; both are understood.

Unit tests for the parts that can't run everywhere: `ctest --test-dir out` (`tests/unit_tests.cpp`).

## Verification (`--verify`)

`--verify` runs the target's real GCC/Clang with the TU's exact flags (`-M -MG`) and compares the set of
files it opens with the static graph. When a `.gch` exists, it checks in two phases: the PCH against its
**builder's** flags, then the TU against its own. That's needed because GCC's `-fpch-deps` re-resolves the PCH's
`#include` names with the *consuming* TU's include path. With `REUSE_FROM`, GCC's (and therefore Ninja's)
dependency output for the TU can list a header that the compiled code never used.

## Example

`example/` exercises all of the above: link-order conflicts, aliases, genexes, `include_directories()`,
per-source dirs, a C source, a unity build, a PCH, `SKIP_PRECOMPILE_HEADERS`, `REUSE_FROM`, a FetchContent
dependency declared `SYSTEM` whose public header gets hijacked by your `config.h`/`bobapi.h`, and a
vendored `third_party/` library:

```
$ incgraph analyze -B build
Analysed 8 translation units in 5 targets (8 distinct include contexts).
  2 use a precompiled header (1 reuse another target's PCH), 1 unity-build sources.
Findings (2 CONTEXT_DEPENDENT, 2 ORDER_DEPENDENT, 1 PCH_MASKS_HEADER, ...):
  ERROR CONTEXT_DEPENDENT  "config.h"  libs/core/include/core/api.h:3
      -> libs/net/include/config.h   in app[main.cpp], app[nopch.cpp], core[legacy.cpp]
      -> libs/util/include/config.h  in core[core.cpp], tool
  ERROR PCH_MASKS_HEADER  "config.h"  libs/core/include/core/api.h:3
      in tool (1 TU), e.g. tool/tool.cpp
      this TU's include path resolves it to [1 -I] libs/util/include/config.h
      but the PCH .../app.dir/cmake_pch.hxx reused from app (REUSE_FROM) ...
      already included libs/net/include/config.h (from app/pch.h:2)
      both files use include guard PROJECT_CONFIG_H, so this TU's header is silently SKIPPED ...
```

(`tool` really does print `net` at run time.)

## Layout

```
CMakeLists.txt           builds incgraph (static runtime), embeds the hook, installs, tests
cmake/IncGraphHook.cmake injected hook: raw target properties, alias map, optional build targets
src/main.cpp             commands
src/args.hpp             command-line parsing
src/model.*              File API, contexts, TUs, PCH donors, attribution
src/resolve.*            header parsing, compiler lookup rules, edges
src/analyze.*            per-TU walks (forced includes, PCH), aggregation, findings
src/report.*             text / JSON / DOT
src/scope.*              your code / third-party / system classification
src/verify.*             compiler cross-check (-M / /showIncludes)
src/ci.*                 SARIF output and baselines
src/genex.*, json.*, util.*  generator expressions, JSON, paths / processes / console
tests/unit_tests.cpp     unit tests (flag parsing, MSVC lookup, /showIncludes, scope and ownership rules, ...)
integration/             CI and preset examples
legacy/                  the earlier Python implementation (0.3.0), kept for reference
```

## Limitations

* General `#if` expressions and macros defined by headers are not evaluated (they're marked `conditional`).
  Use `--verify` to compare against the real preprocessor.
* Non-global `IMPORTED` targets created in subdirectories can't be attributed by the hook. Order and
  backtraces are still correct.
* `-I` passed as raw compile options isn't modelled as an include dir by CMake, so it isn't seen.
* Apple framework lookup (`<Foo/Bar.h>` → `Foo.framework/Headers/Bar.h`, `-F`, `-iframework`, SDK frameworks)
  is modelled but approximate (no header maps, no `Modules/`). MSVC PCH (`/Yu`) is modelled through its `/FI`.
* MSVC, the Visual Studio generator and macOS haven't been run on real machines yet (see above).
* Windows paths are compared case-insensitively. Header *names* in `#include` are matched against the file system
  as-is, so on case-insensitive file systems `Config.h` and `config.h` are the same file.
