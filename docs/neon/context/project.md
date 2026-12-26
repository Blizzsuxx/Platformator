# Platformator shared context

Read the assigned brief in [tasks](../tasks/) and relevant notes at the published revision specified by the user. Save the instructions before checking out the exact code base in the brief, which can predate these files. The experimental branch is `branch-for-testing-new-approach`. A cloud clone lacks unpublished work, local binaries and benchmark captures.

Platformator is a C++ game engine. Current work explores the cost of physics, object ownership and storage. Preserve observable behavior while making performance and design trade-offs explicit. Larger refactors are welcome. The repository's code, [AGENTS.md](../../../AGENTS.md) and [physics documentation](../../physics/README.md) carry the durable decisions. These short notes help new chats find them.

| Read when relevant | Purpose |
|---|---|
| [current-research.md](current-research.md) | Work in progress and dependencies |
| [architecture.md](architecture.md) | Source map and lifecycle boundaries |
| [engineering-principles.md](engineering-principles.md) | Scope, invariants and verification |
| [accepted-decisions.md](accepted-decisions.md) | Baselines and established choices |
| [rejected-approaches.md](rejected-approaches.md) | Negative results and what could change them |
| [benchmark-methodology.md](benchmark-methodology.md) | Controls and evidence for performance claims |

Astra maintains these notes, the [brief template](../brief_template.md), [skill reference](../gemini_skills.md) and task briefs in Git. Use Google Drive for results. Each Gemini chat writes only its own raw files to `Platformator-Sync/from_gemini/<task-id>/`. Use `platformator-handoff` for delivery. Include corrections to the shared notes in `report.md` or a separate patch. Preserve prior submissions. No commits or pushes in cloud clones.

Use published Git revisions for all task inputs. The launch message identifies the brief. Google Drive only receives Gemini submissions.

### Fast cloud builds (Debian 12 / GCC 12 prebuilt vendored deps)

When building on the standard Web Neon cloud VM (`Debian 12`, `x86_64`, `g++ 12.2.0`, `glibc 2.36`) and `git rev-parse HEAD:vendored` matches `BUILD_INFO.txt` inside the tarball, skip compiling vendored SDL3/oneTBB from scratch by unpacking the tracked Release prefix (~0.13 s) and passing `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release`:

```bash
mkdir -p /tmp/deps-release && tar -xzf docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz -C /tmp/deps-release
```

Fall back to `./scripts/build_deps.sh --prefix /tmp/deps-release -- -DSDL_UNIX_CONSOLE_BUILD=ON` if the VM image or `vendored/` tree changes.

**Avoid rebuilding all 161 targets across 3 separate build trees on 2 vCPUs:** Build **only** the specific targets needed for verification via `--target` (e.g., `platformator_grid_pairs_test platformator_grid_unwind_test platformator_benchmark_runner platformator_benchmark_contract_test` instead of plain `cmake --build`), and when verifying `PHASE_TIMINGS=OFF` symbol hygiene, compile only the modified `.cpp.o` target(s) rather than rebuilding the full test suite a third time.
