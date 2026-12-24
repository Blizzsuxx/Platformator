# Experimental branch

On `branch-for-testing-new-approach`, public API and ABI compatibility are optional. You may remove, rename or redesign SDK entry points when that simplifies the task. No separate approval is needed for a breaking change. Update affected in-repo callers, tests, examples and documentation, and mention the break in the handoff. Skip compatibility wrappers, deprecation periods and fallback paths unless requested.

Keep intended runtime behavior covered by tests. When only tests need a low-level operation, use the normal engine path or a fixture in `engine/tests/`. Avoid adding public methods solely for test setup.

## Keep error handling proportional

- Validate external input at the boundary. Inside the engine, rely on established invariants and use debug assertions where they help diagnose programmer errors. Avoid repeated checks in hot loops and silent returns that hide bugs.
- Use RAII and normal container operations. Let allocation failures propagate. Do not wrap individual `push_back`, `emplace_back` or `reserve` calls in OOM checks or catch-and-rethrow blocks. Handle an error where the caller can recover or a specific contract requires it.
- Preserve memory safety, ownership, synchronization and required failure behavior. A narrower API can eliminate invalid states and the checks they would require.

## Optimization workflow

Use this workflow by default for Platformator performance experiments unless the user requests a different approach. Gemini Website and Antigravity have separate budgets. The user reported that the entire investigation so far used only 4% of Neon's weekly Website allowance. Treat **Neon Website as effectively unlimited** for useful research, prototyping and verification. Conserve Antigravity usage for work that benefits from the local checkout or hardware.

- **GPT Astra (Codex)** maintains the roadmap, sets technical direction and designs one focused experiment at a time. Check research against the code, resolve competing recommendations and independently review the diff, tests and available raw measurements. Decide whether to keep, revise or reject the change. After a context reset, check the branch, commit, working tree and `docs/physics/` for current assignments and decisions.
- **🟣 Neon — Gemini Website** uses a cloud clone for architectural alternatives, lifecycle audits, adversarial reviews and cleanup proposals. Routinely ask Neon to challenge Astra's assumptions, revisit accepted changes or investigate upcoming roadmap questions. For an independent second opinion, give Neon the evidence and constraints without revealing the first recommendation.
- Give Neon executable work when it can settle a question. Examples include isolated prototypes in its disposable clone, regression reproducers, mutation tests, correctness experiments, layout probes and assembly comparisons. Respect read-only assignments. For prototypes, request the exact revision, patch or reproducer, commands, toolchain, results and limitations. Keep changes in the clone without committing or pushing. Codex independently verifies the conclusions. Use controlled measurements on the user's hardware for performance decisions.
- **🔵 Helium — Antigravity** implements locally, debugs, runs targeted tests and captures measurements under the benchmark policy below. Return the diff summary, verification results, report paths and remaining uncertainties for review.
- **🟢 Qwen4 — Local (Pi)** handles small, clearly bounded implementation or test tasks. Give it a short standalone prompt with exact files, expected behavior and verification commands. Its context limit is 111,072 tokens. Keep local inference and competing builds idle during timing captures.

**Run research and implementation in parallel by default.** When assigning Helium a task, also identify useful independent work for Neon. Even during a straightforward implementation, Neon can investigate the next roadmap question or review an earlier published change. Continue local work while research is pending unless the decision depends on it. If Neon already has a relevant task underway, track it and avoid duplicating it.

The user sends prompts and relays results between tools. Treat a pasted agent handoff as a request for review. Provide a separate copy-ready prompt for each new assignment, labeled with the model and destination above. When several agents can proceed, give their prompts in the same response.

Review each result as soon as it arrives. By default the user can report each agent's completion separately. If a decision needs multiple results, say which ones are needed and which work can continue independently.

Use `build/physics-handoffs/<task-id>/` for downloaded patches, harnesses and other review inputs. Preserve the originals and put revisions in a separate file or subdirectory. Check patches against the intended revision with `git apply --check` before use. Keep scratch builds and benchmark reports separate. This directory is Git-ignored and can disappear during a build cleanup, so record accepted findings in `docs/physics/`.

Make website prompts self-contained. Identify the branch and commit Neon can access, summarize relevant local findings and flag any missing changes or reports. A remote clone cannot see uncommitted work, unpushed commits or local build artifacts. Do not commit or push solely to synchronize a clone without user authorization.

For Gemini Website tasks, name the relevant Neon skill in the prompt when useful. Both are optional.

- Use `review-swarm` for independent review of a risky plan, subsystem or published diff. Ask for a single verdict, ranked findings with code references and the smallest checks that could change the decision. Separate measured results from hypotheses about their cause.
- Use `cleanup-pass` after an experiment has been accepted or rejected. Ask Neon to map the lifecycle and invariants, then propose small refactors with a verification step for each. Keep the website review read-only and hand selected changes to Helium separately from performance experiments.

# Benchmark artifact policy

Benchmark results must stay compact. This applies to all benchmark tools and overrides historical instructions to retain exhaustive campaigns or entire source/build bundles.

- Default to a focused performance comparison, not the full workload matrix. Do not restart unchecked historical acceptance campaigns automatically.
- Monitor each benchmark capture against a 50 MiB output budget and a 600 second time budget. Do not increase the limits without an explicit user request for a larger experiment.
- Retain a small report, workload/build identities, commands and raw timing samples. Do not retain per-frame sprite identity lists, full-frame images, source archives, executables, shared libraries, or build trees by default. Use existing targeted correctness tests. Capture detailed diagnostic data only for a specific failure and with a small explicit bound.
- Keep builds under `build/` or `bin/`, outside report directories. Reuse builds when appropriate. Do not copy generated build trees or the repository into artifacts.
- Stop on budget/failure, report the partial result, and diagnose it. Do not automatically retry, expand the matrix, rebuild repeatedly, or create replacement artifact directories.
- Historical reports whose raw artifacts were deleted remain historical observations; do not claim their checksums or raw samples can still be verified.
