# Fast Local & Scratch Builds (`PLATFORMATOR_DEPS_PREFIX`, Scoped Sanitizers & Test Filtering)

```yaml
task_id: cmake-fast-test-builds
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff]
deliverables: [report.md, implementation.patch]
```

Pull the latest revision on `branch-for-testing-new-approach` (record the exact tested commit SHA in `report.md`). Use an isolated clone. Do **not** run ASan/UBSan/TSan runtime builds on the cloud VM (only verify CMake configure/build with normal Debug/Release and `platformator_sanitizer_frontend_test`). No commits or pushes.

## Problem & Motivation

Local verification runs create multiple isolated build trees (`debug`, `rel-off`, `rel-on`, `release-A`, `release-B`, `diag-A`, `diag-B`, `asan`, `tsan`). Today:
1. `cmake/PlatformatorDependencies.cmake` unconditionally compiles ~400–500 vendored `SDL3`, `SDL3_image`, `SDL3_mixer`, and `oneTBB` sources from scratch in every build directory (~2–4 min per tree × 8–9 trees = 25–35 min!).
2. `cmake/PlatformatorSanitizers.cmake` applies `add_compile_options(-fsanitize=...)` globally *before* `PlatformatorDependencies.cmake`, instrumenting all of SDL3/SDL3_image/SDL3_mixer on every sanitizer build.
3. `CMakePresets.json` has no `asan`/`tsan` `RelWithDebInfo` presets (`-O0` Debug sanitizers run 5–10× slower than `RelWithDebInfo`).
4. `engine/tests/grid_pairs_test.cpp` (~4,500 lines) has no `--filter` / `--list` CLI argument, forcing every targeted run to execute all ~45 historical broad-phase/tier/solver tests serially.

## Scope & Design Requirements

Keep **100% backward compatibility** when `PLATFORMATOR_DEPS_PREFIX` is unset (default offline vendored build, `platformator_add_subdirectory_test`, `platformator_package_smoke`, and `platformator_sanitizer_frontend_test` must all remain intact!):

### 1. Optional Prebuilt Offline Vendored Dependencies (`PLATFORMATOR_DEPS_PREFIX`)
- In `cmake/PlatformatorDependencies.cmake`:
  - Add `set(PLATFORMATOR_DEPS_PREFIX "" CACHE PATH "Optional prebuilt offline vendored dependency prefix (SDL3, SDL3_image, SDL3_mixer, Eigen3, TBB)")`.
  - When `PLATFORMATOR_DEPS_PREFIX` is **non-empty**:
    - Locate the exact prebuilt vendored packages via `find_package(... CONFIG REQUIRED NO_DEFAULT_PATH PATHS "${PLATFORMATOR_DEPS_PREFIX}")` (using `SDL3`, `SDL3_image`, `SDL3_mixer`, `Eigen3`, `TBB` — verify the exact CMake config package names and target names `SDL3::SDL3`, `SDL3_image::SDL3_image`, `SDL3_mixer::SDL3_mixer`, `Eigen3::Eigen`, `TBB::tbb` exported by the checked-in `vendored/` trees!).
    - Ensure `PLATFORMATOR_RUNTIME_LIBRARY_TARGETS` and runtime RPATHs (`BUILD_RPATH` / `INSTALL_RPATH` including `${PLATFORMATOR_DEPS_PREFIX}/lib` and `lib64` if needed) work cleanly on Linux so test executables and `platformator_benchmark_runner` launch with zero `LD_LIBRARY_PATH` hacks!
    - Keep `Platformator::json` defined identically from `vendored/json`.
    - Validate that `PLATFORMATOR_INSTALL=ON` + `PLATFORMATOR_DEPS_PREFIX` behaves cleanly (or clearly errors if unsupported for standalone SDK install).
  - When `PLATFORMATOR_DEPS_PREFIX` is **empty**: keep the exact existing `add_subdirectory(vendored/...)` path unchanged.
- Add a small, clean helper script `scripts/build_deps.sh` (executable, `set -euo pipefail`) that builds and installs the checked-in `vendored/` dependencies once into:
  - `build/deps-release` (Release, normal)
  - Optional `--tsan` mode installing into `build/deps-tsan` (RelWithDebInfo, with `TBB_SANITIZE=thread` and `TBB_STRICT=OFF`, while SDL3/SDL3_image/SDL3_mixer build without TSan instrumentation).
  - Verify `scripts/build_deps.sh` works cleanly from scratch using a tiny CMake driver (e.g., `cmake/deps/CMakeLists.txt`) that invokes only `vendored/{SDL3,SDL3_mixer,SDL3_image,eigen,oneTBB}` with `SDL_TESTS=OFF`, `TBB_TEST=OFF`, `EIGEN_BUILD_TESTING=OFF`, `SDLIMAGE_VENDORED=OFF`, `SDLMIXER_VENDORED=OFF`, and `CMAKE_INSTALL_LIBDIR=lib`.

### 2. Scope Sanitizers After SDL3 (`cmake/PlatformatorSanitizers.cmake` & `CMakeLists.txt`)
- Keep the existing `PLATFORMATOR_SANITIZER` validation and `clang-cl` rejection inside `cmake/PlatformatorSanitizers.cmake` so `engine/tests/sanitizer_frontend_test.cmake` passes unchanged!
- Add `option(PLATFORMATOR_SANITIZE_VENDORED "Instrument vendored SDL3 libraries with sanitizers" OFF)` (marked advanced).
- Split `PlatformatorSanitizers.cmake` into:
  - Validation + `TBB_SANITIZE` setup (called *before* `PlatformatorDependencies.cmake` so TSan still sets `TBB_SANITIZE=thread` when building vendored TBB), and
  - A helper macro/function `platformator_apply_sanitizer_flags()` called **after** `PlatformatorDependencies.cmake` (or before if `PLATFORMATOR_SANITIZE_VENDORED` is `ON`) so `add_compile_options(${platformator_sanitizer_flags} -fno-omit-frame-pointer)` and `add_link_options(${platformator_sanitizer_flags})` instrument Platformator engine, editor, benchmarks, and tests **without** recompiling 400+ SDL3 files under ASan/UBSan/TSan!
  - Note: in `CMakeLists.txt`, ensure when `PLATFORMATOR_SANITIZER=thread` and `PLATFORMATOR_DEPS_PREFIX` is set, a clear status/check confirms the prefix matches (e.g., check a marker file `.tsan` written by `scripts/build_deps.sh --tsan`, failing fast with a clear message if someone accidentally passes `deps-release` to a TSan build!).

### 3. Fast Sanitizer Presets (`CMakePresets.json`)
- Add `asan` and `tsan` configure/build/test presets to `CMakePresets.json`:
  - `CMAKE_BUILD_TYPE: "RelWithDebInfo"` (5–10× faster than `-O0` Debug under sanitizers),
  - `BUILD_TESTING: "ON"`, `PLATFORMATOR_BUILD_EDITOR: "OFF"`, `PLATFORMATOR_BUILD_BENCHMARKS: "OFF"`, `PLATFORMATOR_INSTALL: "OFF"`,
  - `binaryDir: "${sourceDir}/build/local-asan"` and `"${sourceDir}/build/local-tsan"`,
  - `PLATFORMATOR_SANITIZER: "address-undefined"` and `"thread"`.

### 4. CLI Filter for `engine/tests/grid_pairs_test.cpp`
- Add lightweight `--list` and `--filter <substring>` CLI options to `engine/tests/grid_pairs_test.cpp` `main()`:
  - With **no arguments**: runs the **exact same complete suite** as before (100% backward-compatible with CTest!).
  - With `--list`: prints every registered test case name and exits 0.
  - With `--filter <substring>` (can be passed one or more times, case-insensitive or exact substring match): runs only matching test cases and fails with non-zero exit if 0 tests matched (preventing silent typos!).
  - Zero behavior change to any existing test case!

## Verification (Cloud — No Heavy ASan/TSan Runtime Builds Needed)

1. Run `scripts/build_deps.sh` into a temp prefix (e.g., `/tmp/deps-release`) and measure the configure + build time of Platformator with `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release -DBUILD_TESTING=ON -DPLATFORMATOR_BUILD_EDITOR=OFF` vs. default vendored build!
2. With `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release`:
   - Build & run `ctest -L '^physics$'` (verify all 13 physics tests pass with zero `LD_LIBRARY_PATH`!).
   - Build & run `platformator_sanitizer_frontend_test`.
   - Test `platformator_grid_pairs_test --list`, `platformator_grid_pairs_test --filter SmallCell` (verify fast targeted run), and `platformator_grid_pairs_test --filter DoesNotExist` (verify non-zero exit!).
   - Configure a quick check with `-DPLATFORMATOR_SANITIZER=address-undefined -DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` and verify in `build.ninja` that Platformator `.cpp` files get `-fsanitize=address,undefined` and vendored SDL3 is NOT recompiled (no need to run the full ASan test suite in cloud — just verify configure/link on one small test target like `platformator_collider_pair_cleanup_test`!).
   - Verify `-DPLATFORMATOR_SANITIZER=thread -DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` cleanly fails fast with a clear message telling the user to use a `--tsan` deps prefix.
3. Verify default build (empty `PLATFORMATOR_DEPS_PREFIX`) still configures cleanly and passes `platformator_sanitizer_frontend_test` and `platformator_add_subdirectory_test`.
4. Verify `git diff --check` and clean `git apply --check --whitespace=error implementation.patch` on a fresh checkout of the tested base commit.

## Delivery

Return `report.md` and `implementation.patch` to `Platformator-Sync/from_gemini/cmake-fast-test-builds/`. No commits or pushes.
