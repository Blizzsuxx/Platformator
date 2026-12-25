# Pack Prebuilt Debian 12 Vendored Dependencies for Web Neon (`neon-prebuilt-deps`)

```yaml
task_id: neon-prebuilt-deps
branch: branch-for-testing-new-approach
base_commit: latest_published
skills: [platformator-handoff]
deliverables: [report.md, debian12-x86_64-gcc12-deps-release.tar.gz]
```

Pull the latest revision on `branch-for-testing-new-approach` (must include `scripts/build_deps.sh` from `cmake-fast-test-builds`; record the exact tested commit SHA in `report.md`). Use an isolated clone. No commits or pushes.

## Objective

Produce a compact, **100% relocatable** Release tarball of the checked-in `vendored/` dependencies built on the standard Web Neon cloud VM (`Debian 12`, `x86_64`, `g++ 12.2.0`), so future fresh Web Neon chats can unpack it in ~1 second and pass `-DPLATFORMATOR_DEPS_PREFIX=...` instead of compiling 350+ vendored SDL3/oneTBB files on every new VM.

## Steps

1. **Build into a staging prefix:**
   ```bash
   ./scripts/build_deps.sh --prefix /tmp/deps-stage -- -DSDL_UNIX_CONSOLE_BUILD=ON
   ```
   (Verify there is no `.tsan` marker in `/tmp/deps-stage`.)

2. **Check relocatability before packing:**
   - Search `/tmp/deps-stage` for any accidental hardcoded references to `/tmp/deps-stage` or the source clone path (`grep -rn "/tmp/deps-stage" /tmp/deps-stage` and check `.cmake` / `.pc` files and `readelf -d` `RUNPATH`/`RPATH` on `lib/*.so*`).
   - If any `.cmake` or `.pc` file embeds an absolute prefix path, report it clearly (and note whether CMake `find_package(... CONFIG)` is affected).
   - Write `/tmp/deps-stage/BUILD_INFO.txt` containing:
     - Repo commit SHA and `git rev-parse HEAD:vendored` tree hash
     - `uname -m`, `/etc/os-release` `PRETTY_NAME`, `g++ --version | head -n1`, `ldd --version | head -n1`
     - Exact `scripts/build_deps.sh` invocation (`-DSDL_UNIX_CONSOLE_BUILD=ON`)

3. **Pack cleanly (compact gzip tarball):**
   - Check directory size breakdown (`du -sh /tmp/deps-stage/*`).
   - Strip unnecessary debug/unreferenced bloat only if present (Release should already be compact; do **not** strip symbols needed for dynamic linking — use `strip --strip-unneeded` at most if `.so`s contain debug info, and report before/after sizes).
   - Pack `/tmp/deps-stage` contents (relative paths, no leading `/tmp/deps-stage`) into `/tmp/debian12-x86_64-gcc12-deps-release.tar.gz` (`gzip -9`).
   - Report exact uncompressed size, compressed `.tar.gz` size, and SHA-256 of the tarball.

4. **End-to-end relocatability & test proof (critical):**
   - **Delete `/tmp/deps-stage` completely** (`rm -rf /tmp/deps-stage`) so nothing can accidentally resolve the original install path!
   - Unpack `/tmp/debian12-x86_64-gcc12-deps-release.tar.gz` into a **brand-new path** `/tmp/deps-reloc-test`.
   - Configure, build, and run physics tests against `/tmp/deps-reloc-test` with `env -u LD_LIBRARY_PATH`:
     ```bash
     cmake -G Ninja -S . -B /tmp/build-reloc-test \
       -DCMAKE_BUILD_TYPE=Release \
       -DBUILD_TESTING=ON \
       -DPLATFORMATOR_BUILD_EDITOR=OFF \
       -DPLATFORMATOR_INSTALL=OFF \
       -DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-reloc-test
     cmake --build /tmp/build-reloc-test --parallel
     env -u LD_LIBRARY_PATH ctest --test-dir /tmp/build-reloc-test -L '^physics$' --output-on-failure
     ```
   - Verify `0` vendored build rules in `/tmp/build-reloc-test/build.ninja`, `13/13` physics tests pass, and record unpack + configure + build + test wall times!

## Delivery

Use `platformator-handoff` to return `report.md` and `debian12-x86_64-gcc12-deps-release.tar.gz` to `Platformator-Sync/from_gemini/neon-prebuilt-deps/`. No commits or pushes.
