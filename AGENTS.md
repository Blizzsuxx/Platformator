# Experimental branch

On `branch-for-testing-new-approach`, public API and ABI compatibility are optional. You may remove, rename or redesign SDK entry points when that simplifies the task. No separate approval is needed for a breaking change. Update affected in-repo callers, tests, examples and documentation, and mention the break in the handoff. Skip compatibility wrappers, deprecation periods and fallback paths unless requested.

Keep intended runtime behavior covered by tests. When only tests need a low-level operation, use the normal engine path or a fixture in `engine/tests/`. Avoid adding public methods solely for test setup.

## Keep error handling proportional

- Validate external input at the boundary. Inside the engine, rely on established invariants and use debug assertions where they help diagnose programmer errors. Avoid repeated checks in hot loops and silent returns that hide bugs.
- Use RAII and normal container operations. Let allocation failures propagate. Do not wrap individual `push_back`, `emplace_back` or `reserve` calls in OOM checks or catch-and-rethrow blocks. Handle an error where the caller can recover or a specific contract requires it.
- Preserve memory safety, ownership, synchronization and required failure behavior. A narrower API can eliminate invalid states and the checks they would require.

## Optimization workflow

Use this workflow by default for Platformator performance work. The user reported about 6% weekly usage after extensive Gemini Website work. Treat **Neon Website as effectively unlimited** for useful independent work. Antigravity has a separate, tighter budget. Model availability and quotas can change.

- **GPT Astra (Codex)** owns technical direction, experiments, integration decisions and the roadmap. After a reset check the branch, upstream, working tree and [current assignments](docs/physics/implementation.md#current-assignment). Verify conclusions against code, tests and available raw evidence. Decide what to keep, revise or reject. Record durable findings in [docs/physics/](docs/physics/README.md).
- **🟣 Neon — Gemini Website** works in disposable cloud clones. Delegate substantial implementation patches, competing prototypes, lifecycle audits, mutation tests, cleanup, assembly and layout probes, and reproducible local harnesses. Cloud runs establish feasibility and correctness. Do **not** ask Web Neon to run sanitizer builds (ASan/UBSan/TSan) — they are too slow on the 2-vCPU cloud VM; run sanitizers locally on Helium instead. Base performance decisions on controlled local measurements.
- **🔵 Helium — Antigravity** handles local integration, debugging, targeted tests, local sanitizer runs (ASan/UBSan/TSan) and hardware measurements. If the user substitutes another model such as DeepSeek, give it the same local role and verification requirements. Request a diff summary, commands, test results, report paths and uncertainties. To keep local correctness and sanitizer runs fast, always pass `-DPLATFORMATOR_BUILD_EDITOR=OFF` for physics work, build ASan/UBSan/TSan with `-DCMAKE_BUILD_TYPE=RelWithDebInfo` (not `-O0` Debug), reuse persistent build directories (e.g. `build/physics-test`, `build/local-asan`, `build/local-tsan`) or `ccache` when available so vendored SDL3/oneTBB don't rebuild from scratch, and put new large test suites in dedicated test executables rather than growing `grid_pairs_test.cpp`.
- **🟢 Qwen4 — Local (Pi)** handles small bounded tasks. Give exact files, behavior and verification commands. Its context limit is 111,072 tokens. Keep local inference and competing builds idle during timing captures.

Run useful research in parallel with local work. When assigning local work, identify a useful Neon task or track the one underway. Give independent Neon chats distinct task IDs and isolated clones. Limit concurrent Web Neon tasks that build or compile to **at most 2** at a time (read-only design, `review-swarm` and `get-more-perspectives` chats do not count toward this cap). For a blind review, provide evidence and constraints without the other verdict. Keep each local timing experiment focused. Review results as they arrive. If a decision needs another result, say which one and continue independent work.

### Regression investigation and integration gates

- **Verify runner identity before timing.** Before launching any paired A/B benchmark capture for a source-changing experiment, verify that Arm A and Arm B have distinct `source_sha256` manifests, distinct `.text` section hashes, and the expected changed symbols or object hashes (abort immediately if they match). Record host `loadavg` and avoid launching timing captures during heavy background load.
- **Explain every regression before integrating.** If a candidate regresses any workload, ordinary/refresh split or p95 — even alongside a large win on the primary target — inspect raw per-pair timings, host load, differing object files, struct layouts and `objdump` disassembly to establish whether the cause is host noise or a concrete code/codegen issue. Fix avoidable regressions (or explicitly justify an irreducible trade-off) before accepting.
- **Double-check every integration.** Before merging non-trivial lifetime, concurrency or layout changes, run a blind read-only `review-swarm` audit when warranted. After integrating any accepted patch, independently verify byte-for-byte parity with the reviewed/timed sources, clean `git diff --check`, and the relevant Debug, Release and sanitizer checks before signing off.

### Google Drive handoff

**Git is the source of shared instructions and briefs. Drive is the return channel for Gemini.** The user launches each external chat. Provide a separate copy-ready prompt per assignment, labeled with the model and destination. Give concurrent prompts together.

1. **Maintain in Git.** Start at [docs/neon/context/project.md](docs/neon/context/project.md). Keep [current research](docs/neon/context/current-research.md) aligned with decisions in [docs/physics/](docs/physics/README.md). Write reusable or substantial briefs as `docs/neon/tasks/<task-id>.md` using the [template](docs/neon/brief_template.md). Use lowercase IDs and a fresh suffix such as `-rev2` for revisions. Preserve issued briefs.
2. **Launch from published work.** Check that the brief is available on the remote branch. Give Neon the branch, brief path and output folder. Read the brief and relevant context at the published revision before switching to its specified code base. Put all outgoing context, briefs, patches and other prerequisites in Git. If changes are local, label launch messages for use after publication. Never assume Neon sees staged or unpushed work. Do not commit or push solely to synchronize a clone without authorization.
3. **Return through Drive.** Neon works in a disposable clone without commits or pushes. Use `platformator-handoff` for delivery. Each chat writes raw `report.md`, separate implementation and test patches, and requested reproducers to `Platformator-Sync/from_gemini/<task-id>/`. Check patch application in the clone first. Include the tested base, commands, toolchain, results and limitations. Keep credentials, private correspondence, build trees and bulk measurements out of handoffs.
4. **Review locally.** Treat “Neon finished <task-id>” or a pasted handoff as a review request. Check `neon_gdrive/from_gemini/<task-id>/` first. When retrieval is needed, use one `scripts/dpull.sh gemini` for multiple results or `scripts/dpull.sh gemini <task-id>` for a single task. Inspect the diff, verify the base and ordered prerequisites, then use `git apply --check` and test in scratch. Preserve originals. Record decisions in Git. If Drive is unavailable, use `build/physics-handoffs/<task-id>/` for manual downloads.

Keep `neon_gdrive/` Git-ignored. Drive is incoming only. Preserve returned work in `from_gemini/`. Use simple script calls and rely on exit status. Skip remote listings and verification downloads unless diagnosing a specific problem.

Example launch message for a published brief, replacing the placeholders for each chat.

> Read `docs/neon/tasks/<task-id>.md` on `branch-for-testing-new-approach` at `<brief-revision>` before checking out its code base. Follow the brief and use platformator-handoff to return files to `Platformator-Sync/from_gemini/<task-id>/`. No commits or pushes.

### Gemini Website skills

Use the [tracked skill reference](docs/neon/gemini_skills.md). Incorporate Gemini’s reported skill changes there after review. Add only relevant skills.

- `perf-prototype-protocol` for isolated variants, correctness evidence and reproducible harnesses.
- `mutation-test-pass` for regression tests with targeted negative controls.
- `review-swarm` for adversarial review, ranked findings, code references and a single verdict.
- `cleanup-pass` for lifecycle mapping and scoped simplification after a decision. Keep review-only assignments read-only.
- `get-more-perspectives` for strategic trade-offs when different stakeholder perspectives matter.

# Benchmark artifact policy

Benchmark results must stay compact. This applies to all benchmark tools and overrides historical instructions to retain exhaustive campaigns or entire source/build bundles.

- Default to a focused performance comparison, not the full workload matrix. Do not restart unchecked historical acceptance campaigns automatically.
- Monitor each benchmark capture against a 50 MiB output budget and a 600 second time budget. Do not increase the limits without an explicit user request for a larger experiment.
- Retain a small report, workload/build identities, commands and raw timing samples. Do not retain per-frame sprite identity lists, full-frame images, source archives, executables, shared libraries, or build trees by default. Use existing targeted correctness tests. Capture detailed diagnostic data only for a specific failure and with a small explicit bound.
- Keep builds under `build/` or `bin/`, outside report directories. Reuse builds when appropriate. Do not copy generated build trees or the repository into artifacts.
- Stop on budget/failure, report the partial result, and diagnose it. Do not automatically retry, expand the matrix, rebuild repeatedly, or create replacement artifact directories.
- Historical reports whose raw artifacts were deleted remain historical observations; do not claim their checksums or raw samples can still be verified.
