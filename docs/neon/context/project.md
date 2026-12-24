# Platformator shared context

Read the assigned brief in [tasks](../tasks/) and relevant notes at the published revision specified by the user. Save the instructions before checking out the exact code base in the brief, which can predate these files. The experimental branch is `branch-for-testing-new-approach`. A cloud clone lacks unpublished work, local binaries and benchmark captures.

Platformator is a C++ game engine. Current work explores the cost of physics, object ownership and storage. Preserve observable behavior while making performance and design trade-offs explicit. Larger refactors are welcome. The repository's code, [AGENTS.md](../../../AGENTS.md) and [physics documentation](../../physics/README.md) carry the durable decisions. These short notes help new chats find them.

| Read when relevant | Purpose |
|---|---|
| [current-research.md](current-research.md) | Work in progress and dependencies |
| [architecture.md](architecture.md) | Source map and lifecycle boundaries |
| [engineering-principles.md](engineering-principles.md) | Scope, invariants and verification |
| [accepted-decisions.md](accepted-decisions.md) | Baselines and established choices |
| [rejected-approaches.md](rejected-approaches.md) | Negative results and what could change them |
| [benchmark-methodology.md](benchmark-methodology.md) | Controls and evidence for performance claims |

Astra maintains these notes, the [brief template](../brief_template.md), [skill reference](../gemini_skills.md) and task briefs in Git. Use Google Drive for results. Each Gemini chat writes only its own raw files to `Platformator-Sync/from_gemini/<task-id>/`. Use `platformator-handoff` for delivery. Include corrections to the shared notes in `report.md` or a separate patch. Preserve prior submissions. No commits or pushes in cloud clones.

The already issued P4b-4a and P4b-4b briefs use pinned prerequisite patches on Drive. New tasks should use published Git content whenever possible.
