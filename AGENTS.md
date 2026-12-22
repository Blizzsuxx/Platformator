# Experimental branch

On `branch-for-testing-new-approach`, public API and ABI compatibility are optional. You may remove, rename or redesign SDK entry points when that simplifies the task. No separate approval is needed for a breaking change. Update affected in-repo callers, tests, examples and documentation, and mention the break in the handoff. Skip compatibility wrappers, deprecation periods and fallback paths unless requested.

Keep intended runtime behavior covered by tests. When only tests need a low-level operation, use the normal engine path or a fixture in `engine/tests/`. Avoid adding public methods solely for test setup.

## Keep error handling proportional

- Validate external input at the boundary. Inside the engine, rely on established invariants and use debug assertions where they help diagnose programmer errors. Avoid repeated checks in hot loops and silent returns that hide bugs.
- Use RAII and normal container operations. Let allocation failures propagate. Do not wrap individual `push_back`, `emplace_back` or `reserve` calls in OOM checks or catch-and-rethrow blocks. Handle an error where the caller can recover or a specific contract requires it.
- Preserve memory safety, ownership, synchronization and required failure behavior. A narrower API can eliminate invalid states and the checks they would require.

## Optimization workflow

Use this workflow by default for Platformator performance experiments unless the user requests a different approach. Gemini Website and Antigravity have separate usage budgets. Reserve Antigravity for work that benefits from the local checkout.

1. **GPT Astra (Codex)** maintains the roadmap, identifies the next question and designs the experiment. After a context reset, check the current branch, commit, working tree and `docs/physics/` before choosing the next step.
2. **🟣 Neon — Gemini Website** handles independent research, architectural alternatives and design reviews through a repository clone. Skip this step for straightforward changes. For an independent second opinion, give Neon the evidence and constraints without revealing the first recommendation.
3. **GPT Astra (Codex)** checks the research against the code, resolves competing recommendations and chooses one focused experiment.
4. **🔵 Helium — Antigravity** implements locally, debugs, runs targeted tests and captures measurements under the benchmark policy below. Return the diff summary, verification results, report paths and remaining uncertainties for review.
5. **GPT Astra (Codex)** independently reviews the diff, tests and available raw measurements, then recommends keeping, revising or rejecting the change and identifies the next step.

When the user pastes a Gemini handoff, treat it as a request for review. Give the user a copy-ready next prompt labeled with the destination above. The user relays prompts and results between tools.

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
