# Protocol8 (p8)

C/C++ instrumentation and telemetry library: metrics, logs and traces of one process (not distributed tracing).
The library is built for **maximum performance** (its footprint for users must be minimal) and **stability**: these
are its two absolute priorities.


## Build & Test

```bash
# Configure + build (auto-detects platform)
python scripts/cmake_build.py --build

# Clean build
python scripts/cmake_build.py --clean --build

# Run tests (macOS example; substitute _Build_wnd or _Build_lnx on other platforms)
cd _Build_mac && ctest

# Run performance tests (disabled by default, must be requested explicitly)
cd _Build_mac && ./tests/regression/P8_RegressionTests --gtest_filter="c_log_perf_test.*" --gtest_also_run_disabled_tests
```

| Platform | Build directory | Preset    |
|----------|-----------------|-----------|
| Windows  | `_Build_wnd/`   | `windows` |
| macOS    | `_Build_mac/`   | `macos`   |
| Linux    | `_Build_lnx/`   | `linux`   |

**Always check `CMakeUserPresets.json` first.** If it exists, use its preset via `--preset` (e.g. `python scripts/cmake_build.py --preset macos-local-kit --build`). It is git-ignored and may point kit to a local checkout via `FETCHCONTENT_SOURCE_DIR_KIT`, which is required when the local kit has unpushed changes.

Custom presets: create `CMakeUserPresets.json` (git-ignored) inheriting from a base preset.

## Code Formatting

- Config: `.clang-format` at project root.
- Pre-commit hook runs `python scripts/code_format.py --check --staged` automatically.
- Always format before committing. Details in `.claude/rules/p8-format-before-commit.md`.

## Project Structure

```
api/              Public C headers (p8_client_api.h, p8_config.h), C language by default, C++ only if supported by compiler
engine/           Implementation (.cpp)
dep/              Dependencies via CMake FetchContent (kit, nlohmann_json, GoogleTest)
tests/regression/ GoogleTest-based tests
examples/         Sample config.json
scripts/          Build helpers (cmake_build.py, code_format.py, git hooks)
doc/              Design docs, code style reference
```

## Dependencies

- **kit** (`dep/kit`) — in-tree toolset library. Prefer kit over std/libc/POSIX when both can do the job. Details in `.claude/rules/p8-prefer-kit.md`.
- **nlohmann_json** v3.12.0 — JSON config parsing.
- **GoogleTest** v1.17.0 — test framework.
- **Tracy** v0.13.1 — optional profiler. **OFF by default** (`P8_ENABLE_TRACY`): not fetched/compiled/linked and zero-cost unless enabled. Enable with a `*-tracy` preset (e.g. `--preset macos-tracy`) or `-DP8_ENABLE_TRACY=ON`. Instrument with the `P8_PROF_*` macros in `engine/p8_profiler.hpp` (link `p8::profiler`).

All fetched automatically via CMake FetchContent.

## Git Commits & PRs

How to write commits and pull requests, and when to add AI attribution: `/p8-commits-and-prs` skill
(`.claude/skills/p8-commits-and-prs/SKILL.md`).

## Code Style

Lowercase snake_case everywhere, mandatory type/visibility prefixes on all variables and types.
Full rules loaded automatically from `.claude/rules/p8-code-style.md` when working with C/C++ files.
Canonical reference: `doc/code_style.md`.
Error handling: single-exit goto cleanup — `.claude/rules/p8-error-handling.md`, full spec in the `/p8-error-cleanup`
skill.
