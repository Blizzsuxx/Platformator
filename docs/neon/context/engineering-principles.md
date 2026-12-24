# Engineering principles

- The experimental branch permits public API and ABI changes. For implementation tasks, update affected callers, tests, examples and documentation and identify any break. Honor narrower task scopes. Skip compatibility layers unless requested.
- Validate external data at the boundary. Use RAII and normal container operations, propagate allocation failures and avoid repeated defensive checks inside hot loops. Preserve memory safety, synchronization and required rollback behavior.
- Prefer public runtime paths or test fixtures over new public test hooks. Check behavior with identities, references, callbacks and final state. Avoid hardcoded heap addresses, registry slots and capacities in permanent tests.
- Use isolated disposable clones. Keep prototype changes separate from test patches and unrelated cleanup. Check patch application against the specified base and ordered prerequisites. For test tasks demonstrate that targeted faults fail for the intended reason, then discard the faults and rerun the clean tests.
- Report exact revision, toolchain, commands, results and limitations. Distinguish observations from explanations. Describe failures honestly. Respect read-only tasks. Do not run local timing campaigns from the cloud.
- For independent comparisons, work from the brief and evidence provided. Avoid reading other chats' verdicts before forming your own.
