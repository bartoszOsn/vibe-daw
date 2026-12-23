---
name: record-decision
description: Record an architectural or implementation decision or assumption in docs/decisions/, and decide whether it needs the PM. Use whenever you choose between real alternatives or assume something not stated in PRD/ARCHITECTURE.
---

# Record a decision

## Does the PM need to decide?
Ask the PM (Polish, via "Questions for PM" in PROGRESS.md) only if the decision:
- changes product scope, behaviour visible to users in a way the PRD does not cover, or priorities;
- contradicts or extends `docs/ARCHITECTURE.md` significantly (new process, new language, new storage, new protocol);
- adds a paid dependency or one whose license is not clearly GPLv3-compatible;
- concerns releasing or merging to `main`.
Everything else: decide yourself, record it, move on.

## Entry format (docs/decisions/T-NNN.md, one file per task)
Refer to it as "ADR T-NNN" (a second decision of the task: "ADR T-NNN-2"). `docs/DECISIONS.md` holds ADR-001 to
ADR-121; do not add entries there, only amend old ones.
```
## ADR T-NNN: <short title>
- Date: YYYY-MM-DD · PM approval: no (autonomous) | pending | yes
- Context: <why a decision was needed, 1-2 lines>
- Decision: <what was chosen>
- Alternatives: <what was rejected and why, 1 line>
- Consequence: <follow-ups, risks> (optional)
```
Small assumptions may be grouped in one ADR per task.
If the decision changes architecture, update `docs/ARCHITECTURE.md` in the same commit.
