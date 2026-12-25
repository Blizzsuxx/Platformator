# Establish component visibility during destruction

```yaml
task_id: p4b-4-teardown
branch: branch-for-testing-new-approach
base_commit: 9f2d677e96fa93e3b5112756e0a8b8baccb163b0
skills: [platformator-handoff, mutation-test-pass, review-swarm]
deliverables: [report.md, verification.patch, prototype.patch]
```

Read [project context](../context/project.md) and [the review](../../physics/README.md#p4b-4c-results) at the brief revision. Work independently in a disposable clone on the stock engine. No pool or batch code is needed.

## Question

What can user destructors safely observe through an owner during whole-object destruction, standalone removal, replacement, scene retirement and failed staging? Distinguish the supported Behavior::onDestroy callback from the C++ destructor. Identify any API promise in code or docs and validate the actual lifetimes. Include unregistered and staged owners where relevant.

## Evidence and experiment

An independent probe stored a behavior in a ScriptComponent, stepped the runtime and destroyed its owner. In stock, both onDestroy and the behavior destructor could still find the script. The pool experiment cleared each slot before destruction. Only the destructor then found null. Stock GameObject destruction deletes earlier slots without clearing them.

1. Map callers, invalidation order, behavior ownership and slot readers. Identify a valid observable regression or explain why no such access is supported. Avoid accessing a freed sibling in a permanent test. Use external observations that survive destruction.
2. Propose and test the smallest stock-only fix if warranted. Keep onDestroy timing, pending retirement, generations and callback mutation intact. Test whole-object teardown and separate component removal or replacement. Consider whether clearing a slot before or after destroying that component gives the clearest contract. Avoid extra public methods, hot-loop checks or a new lifetime system.
3. Extend an existing focused test where possible. Demonstrate the intended failure on stock, success with the change, and detection of one incorrect ordering mutation. Check scene and callback contracts and use sanitizers if feasible. Explain any intentionally changed behavior and how a future storage owner should implement it.

## Delivery

Return separate raw files to `Platformator-Sync/from_gemini/p4b-4-teardown/`. Check both patches with `git apply --check` on a clean pinned tree and state application order. If no engine change is justified, return the reproducer and rationale instead. Include revision, commands, toolchain, findings and limitations. No commits, pushes, timing or build artifacts.
