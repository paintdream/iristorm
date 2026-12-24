# AGENTS.md — Iristorm (iris)

Header-only C++ async framework (M:N warp scheduler, C++20 coroutines, Lua 5.5 binding).

## Layout

- `src/iris_*.h` — the library: header-only, pure standard library, zero external dependencies.
- `test/*.cpp` — standalone demos. One executable per subsystem: group related checks as
  `static` sub-functions dispatched from an aggregating `main` (see `iris_dispatcher_demo.cpp`),
  rather than adding a new file/target per case.
- `tutorial/` — tutorial projects.
- `verify/tla/` — TLA+ formal specifications and TLC configs for formally verified subsystems.
- `verify/genmc/` — GenMC C++11 (RC11) / ARMv8 weak-memory harnesses (run via `Debian-WSL1`).

## Rules

1. Library code must not introduce external dependencies; keep it header-only.
2. Cross-module composition/configuration lives in Lua; keep C++ modules small and decoupled; object lifetime, error handling and async orchestration belong to the Lua layer — never re-implement lifecycle bookkeeping in C++.
3. Concurrency is designed top-down with the warp/dispatcher model: declare parallel vs serial boundaries and rely on the scheduler for mutual exclusion; do not use local blocking primitives (blocking waits, hand-rolled mutexes, condition-variable loops) as the primary coordination mechanism; every shared container reachable from multiple threads must declare an ownership + synchronization protocol.
4. Unless necessary, do not add global variables or rely on global initialization/termination logic; the program must always exit cleanly from its entry point without memory or resource leaks.
5. Lua binding: coroutine methods must switch back to the original warp before finishing; failures are returned as `result_error_t`, never `lua.syserror`; `ref_t` must be deref'ed before destruction. Registered (`lua_registar`) type args: by value and `T&&` both move-construct (take the object, require move-constructible, leave the Lua object moved-from), `T&`/`const T&` are plain references (no copy/move).
6. C++ -> Lua calls must not yield across the call boundary; do not expose `callk`/`pcallk` wrappers (even native ones), since only internal `yieldk` has a closed lifecycle owned by the C++ async operation: coroutine pinning, resumption and reference release.
7. Formal verification sync: whenever modifying any module that has corresponding formal verification specs or harnesses under `verify/tla/` or `verify/genmc/`, keep those specs/harnesses in sync and run `verify/tla/run_tlc.ps1 -All` plus `verify/genmc/run_genmc.ps1 -Model rc11` (and `-Model arm8` for memory-order changes) with zero errors before finishing.
8. Wait and discuss (paradigm-shift trigger): if the same class of bug keeps recurring (e.g. concurrency races, UAF, state-machine drift, rollback/exception inconsistencies), or a requested fix looks like a symptom patch that pushes risk deeper or hits the ceiling of the current methodology/abstraction, proactively pause before editing code — tell the user why we may be stuck in a local loop, diagnose the root structural cause, and propose 1–3 fundamental/paradigm-level approaches (e.g. formal verification, stronger boundary isolation, differential testing, handle indirection) alongside the minimal tactical patch so the user can decide.

## Async pattern choice (best practice, not enforced)

First decide whether the current context may block:

- **Blocking is allowed** (async flow on a worker) → yield directly, use a normal coroutine.
- **Blocking is not allowed** (embedded callback, e.g. a handler invoked through `lua.call`) → never yield: dispatch the work to the thread pool and let the event loop poll the result (two-step: send → poll → apply).

The latter is common; `tutorial/lua_event_framework` provides a reference implementation.

## Commit messages

Start every commit message with one of `[ADD]` `[MOD]` `[FIX]` `[DOC]` `[DEL]` followed by a space, then a short English summary. Example: `[DOC] Add AGENTS.md with project rules.`
