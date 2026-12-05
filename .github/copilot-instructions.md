# micros Copilot Instructions

Read `AGENTS.md` first, then follow its required context order (especially
`docs/roadmap.md`, `docs/architecture/development-dag.md`,
`docs/adr/0147-pragmatic-delivery-and-v0-1-unblocking.md`, and relevant
subsystem ADRs).

Determine the current role before acting:

- In an authoring task, deliver one coherent outcome per PR by default with
  small green commits, contract-first native/QEMU tests, and clear verification
  evidence. Reserve new ADRs for durable architectural/ABI decisions.
- In an independent review task, remain read-only, inspect the complete current
  change, report only substantive evidence-backed findings, and never edit,
  commit, push, merge, or implement fixes.

Do not duplicate canonical architecture text in this file. Update the source
document and reference it instead.
