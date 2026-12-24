# Gemini Website skills for Platformator

This is the Git reference for preparing [task briefs](brief_template.md). The skill definitions live in Gemini Website. If a skill changes, Gemini can return an updated description with its report for Astra to incorporate here.

## Engineering and performance

- **`review-swarm`** examines invariants and state, hot paths, unnecessary complexity and alternatives. Request a single Go, Revise or Pivot verdict, ranked findings with code references, and the smallest checks that could change the decision.
- **`cleanup-pass`** maps the lifecycle and establishes invariants before proposing small refactors. Verify each change in isolation and keep behavior changes separate. Respect read-only assignments.
- **`perf-prototype-protocol`** defines a hypothesis, controls confounders with separate variants and checks equivalence through identities, state checkpoints, callbacks and suitable debug or sanitizer tests. Request a reproducible local harness and verified patches. Reserve performance conclusions for controlled local measurements.
- **`mutation-test-pass`** extends existing contract tests and checks observable outcomes. Start from valid fixtures and corrupt one field at a time. Check state and callback multiplicity without hardcoding allocator details. Run on the baseline and candidate, inject targeted faults, confirm the intended assertions fail, discard the mutations and rerun.

## Delivery and decisions

- **`platformator-handoff`** handles delivery of results. Read the task and shared notes from Git or the launch message. Use Drive inputs only if the brief explicitly lists them. Verify patches in order with `git apply --check`. Send raw `report.md`, separate implementation and test patches and requested source files to `Platformator-Sync/from_gemini/<task-id>/`. Preserve raw file formats and prior revisions. Never commit or push in a cloud clone.
- **`get-more-perspectives`** explores strategic decisions from operator, skeptic, visionary, customer and financial perspectives. Ask for key disagreements, conditions that would change the recommendation and the most relevant perspective. Treat the outcome as advice for planning.
