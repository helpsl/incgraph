# Integration examples

| file | what |
|------|------|
| `github-actions.yml` | Linux / Windows (MSVC) / macOS matrix, SARIF upload to code scanning, baseline gate |
| `gitlab-ci.yml` | same gate for GitLab |
| `CMakeUserPresets.json` | a preset that injects the hook (from the vendored source tree; the `incgraph` executable is found on `PATH` or via `-DINCGRAPH_EXECUTABLE=`) and adds the `incgraph` / `incgraph-check` build targets (VS, VS Code, CLion, Qt Creator all understand presets) |

Create the baseline once, commit it, refresh it when you fix things:

    incgraph analyze -B build --write-baseline .incgraph-baseline.json

The baseline is keyed on (finding kind, including file, include name), not line numbers, so unrelated
edits do not invalidate it. A finding that gains another competing file keeps its fingerprint.
