---
applyTo: "servers/**,lib/runtime/**,user/**"
---

Treat every peer as isolated and potentially faulty, and preserve all
[system invariants](../../docs/architecture/system-invariants.md). Parse
untrusted inputs once at the boundary (endpoint generation, message type,
payload shape, request state, grant direction, and bounds) before changing
service state.

Use the documented privilege profiles, one-shot reply tokens, and
non-transitive direct-grant paths. Do not add direct application access to VM,
RAMFS, TTY, devices, or IRQs. Keep freestanding service code free of implicit
`memcpy`/`memset`/`memmove`/`memcmp` libcalls (`tools/check_no_libcalls.py`),
guard self-aliasing copy helpers, and avoid new internal `micros_`/`MICROS_`
prefixes outside the public cross-boundary ABI.

When a downstream peer is not dependency-ready, require a failing native
protocol/transition model before implementation. Require a QEMU integration
test once every participating service exists.
