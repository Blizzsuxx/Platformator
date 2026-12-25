# Measurement and verification

Follow AGENTS.md and the relevant section of docs/physics/testing.md. The brief selects the workload, variant, build, schedule and verification boundaries for each experiment.

1. Use the cloud clone for correctness, reproductions, layout probes, assembly and harness development. The local hardware comparison determines performance. Keep inference and competing builds idle during local capture.
2. Isolate the intended change. Compare serialized scenes to serialized scenes when testing a loader. Verify matching inputs, flags, allocator, workers and timing boundaries. Record actual source, executable and archive identities when scratch builds inherit old metadata.
3. Verify counters, identity, registration and state before interpreting timing. Compare like histories. Keep validation, hashing and placement probes outside timers. Between consecutive load calls even temporary strings in successful checks can perturb the allocator.
4. For balanced four-process blocks, compute the percentage change from the two candidate process means divided by the two baseline process means. Subtract one and multiply by 100. Negative means faster. Compute nearest-rank p95 per process. Report medians across blocks, absolute changes, order and sensitivity. Preserve outliers. Keep separate sessions distinct.
5. One focused capture has a shared limit of 600 seconds and 50 MiB unless the user explicitly changes it. Stop on the first failure or breach, preserve partial evidence and diagnose. No automatic retries or replacement campaigns.
6. Investigate and explain every observed regression (any workload, ordinary/refresh split or p95) using raw per-pair data, host load, differing `.o` files and `objdump` before accepting or integrating; fix avoidable regressions first rather than waving them away. Double-check every integration for exact source parity and passing Debug/Release/sanitizer checks.

Keep compact local reports in build/physics-reports/ and scratch builds separately under build/. Retain commands, hashes, raw samples and a short report. Exchange only requested compact evidence through Drive. Do not upload builds, binaries or bulk captures.
