# Prior negative results

These results constrain specific designs. A new hypothesis should address the failure mode and identify a check that could change the decision.

| Experiment | Finding | Revisit with |
|---|---|---|
| P4b-2f grouped registry assignment | The first delivered trigger changed, which changed which objects remained active. | Separate physical placement from identity and dispatch order. Test passive and mutating callbacks after fresh and replacement loads. |
| P4b-1 Rigidbody-only grouping | The timing gate failed. Redirecting just the body allocation also changed spacing of other types. | Measure all affected types and test actual ownership through attachment, clone and deletion. |
| P5a-1 box corner recomputation | Contact-free gains came with a repeatable contact-heavy regression. | Measure repeated contact use and keep the contact control. |
| P5a-R | Lane and cluster gains left the churn control inconclusive. Production reverted and the regression test stayed. | Isolate the reason for variance before reopening the change. |
| P4L-R1 Rigidbody field layout | Broader controls weakened the case for the reorder. | Check sleep, wake and contact workloads alongside translation. |

A class-specific deallocator can receive a globally allocated instance through raw attachment and virtual destruction. Establish allocation provenance or constrain creation routes before attempting a pool. See the conditional Rigidbody pool design in docs/physics/README.md.
