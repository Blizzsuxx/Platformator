# <Task title>

```yaml
task_id: <lowercase-id>
branch: branch-for-testing-new-approach
base_commit: <published code revision>
skills: [platformator-handoff]
deliverables: [report.md]
```

Read the project notes in `docs/neon/context/project.md` and `docs/neon/context/current-research.md` at the brief revision before switching to the code base. Use an isolated clone. Pin a Git commit that includes the prerequisites. Reference any additional inputs by Git path and revision.

## Goal and evidence

State the question, known evidence and decision this task should inform. Link relevant code and Git documents. Identify unavailable local work or measurements.

## Scope and constraints

Specify read-only or prototype scope, intended behavior, permitted API changes, invariants and exclusions. Select any additional Gemini skills from `docs/neon/gemini_skills.md`. Keep independent reviews separate.

## Verification

List the relevant Debug/Release tests, controls or disposable mutations. On Web Neon Debian 12 VMs, unpack `docs/neon/prebuilt/debian12-x86_64-gcc12-deps-release.tar.gz` into `/tmp/deps-release` and pass `-DPLATFORMATOR_DEPS_PREFIX=/tmp/deps-release` to avoid recompiling vendored SDL3/oneTBB (fall back to `scripts/build_deps.sh` if incompatible). Do not request ASan/UBSan/TSan builds on Web Neon (run sanitizers locally instead). Specify which failures should stop the experiment. Distinguish cloud correctness evidence from performance measurements on the local machine.

## Delivery

Return raw files to `Platformator-Sync/from_gemini/<task-id>/` via Google Drive. Include the actual revision, toolchain, commands, results, limitations and recommendation in `report.md`. When requested, separate implementation and test patches, state their application order and verify them against the specified base. No commits or pushes.
