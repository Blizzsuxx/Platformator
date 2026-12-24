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
- **🟣 Neon — Gemini Website** works in disposable cloud clones. Delegate substantial implementation patches, competing prototypes, lifecycle audits, mutation tests, cleanup, assembly and layout probes, and reproducible local harnesses. Cloud runs establish feasibility and correctness. Base performance decisions on controlled local measurements.
- **🔵 Helium — Antigravity** handles local integration, debugging, targeted tests and hardware measurements. If the user substitutes another model such as DeepSeek, give it the same local role and verification requirements. Request a diff summary, commands, test results, report paths and uncertainties.
- **🟢 Qwen4 — Local (Pi)** handles small bounded tasks. Give exact files, behavior and verification commands. Its context limit is 111,072 tokens. Keep local inference and competing builds idle during timing captures.

Run useful research in parallel with local work. When assigning local work, identify a useful Neon task or track the one underway. Give independent Neon chats distinct task IDs and isolated clones. For a blind review, provide evidence and constraints without the other verdict. Keep each local timing experiment focused. Review results as they arrive. If a decision needs another result, say which one and continue independent work.

### Google Drive handoff

The user starts each external chat. Astra prepares the files and supplies one copy-ready launch message per assignment, labeled with the model and destination. Give concurrent assignments together. Respect the user's scope and applicable permissions for transfers. A file upload alone does not start a Gemini task.

The Git-ignored `neon_gdrive/` mirrors `localgdrive:Platformator-Sync`. Use one writer per folder. Use lowercase task IDs such as `p4b-4a` and a fresh suffix such as `-rev2` for each revision. Preserve originals. Never put credentials, private correspondence, build trees or bulk measurements in Drive.

| Path relative to the mirror | Writer | Contents |
|---|---|---|
| `context/` | Astra | Start at `project.md`. Keep `current-research.md` current after decisions. Other chats propose corrections in reports. |
| `from_astra/<task-id>/` | Astra | `brief.md`, ordered prerequisite patches and minimal evidence needed outside Git |
| `from_gemini/<task-id>/` | Assigned Neon chat | Raw `report.md`, separate production and test patches, requested sources or reproducers |

1. **Prepare.** Use `from_astra/brief_template.md` when available. Give the accessible branch and exact base commit, goal, scope, invariants, verification, deliverables and relevant skills. List prerequisite paths relative to the Drive root in application order. Explain missing local changes and evidence. Never commit or push Git changes solely to synchronize a clone without authorization.
2. **Send.** Use a simple `scripts/dpush.sh astra <task-id>` per new assignment and `scripts/dpush.sh context` only when the shared notes change. Use the script's exit status to confirm success. Conserve Drive API calls on both push and pull. Skip extra remote listings, dry runs, checks and verification downloads unless diagnosing a specific issue. Give the user a short prompt such as “Execute task p4b-4a from Platformator-Sync/from_astra/p4b-4a/brief.md using platformator-handoff and the listed skills. Return results to from_gemini/p4b-4a/.” Respect read-only scope. No cloud commits or pushes.
3. **Receive.** Treat “Neon finished <task-id>” or a pasted handoff as a review request. Use `scripts/dpull.sh gemini <task-id>` when retrieval is needed. Read the report, check the exact revision and expected deliverables, inspect the diff and use `git apply --check` against the intended base with prerequisites applied. Verify in scratch before integration. Keep builds and reports separate. Report mismatches or missing files explicitly.
4. **Recover.** On a fresh checkout use `scripts/dpull.sh context` for notes and `scripts/dpull.sh gemini` for the skills catalog and past results as needed. Both scripts accept a whole folder and a trailing `--dry-run`. They use `rclone copy --update`, which preserves destination-only files and skips newer destination files. Check task IDs, contents and hashes if stale. If Drive is unavailable, supply a self-contained prompt and use `build/physics-handoffs/<task-id>/` for manual downloads. Both local mirrors and build artifacts are disposable.

### Gemini Website skills

Consult `neon_gdrive/from_gemini/gemini_skills.md` for the current catalog. Use `platformator-handoff` for Drive tasks. Add only relevant skills.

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
