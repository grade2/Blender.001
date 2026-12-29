# Implementation Plan: Compositor Named Previous-Frame Buffers

1. Add isolated compositor frame-buffer runtime types and transaction API. Keep storage independent from StaticCacheManager and retain no Result/Context/pool ownership.
2. Add Set/Read node declarations and operations using existing compositor input/output conversion conventions, node discovery, and duplicate-writer validation.
3. Thread a borrowed frame-buffer transaction through compositor Context and add viewport Instance ownership with reset/cleanup at existing lifecycle boundaries.
4. Add final animation render-session ownership and atomic multiview commit; leave single-frame render and excluded preview/offscreen paths unchanged.
5. Add optional versioned checkpoint serialization behind an explicit setting, with exact t-1 validation and corruption fallback.
6. Add focused unit/integration tests for transaction semantics, conversion/default behavior, invalidation, duplicate writers, and checkpoint validation.
7. Build affected Blender targets incrementally with the existing Windows configuration, run focused tests, inspect the final diff, and report residual gaps.

## Change boundaries

Primary new code belongs under source/blender/compositor/ and compositor node files. Host changes are limited to the compositor engine and final animation session lifecycle. No changes to generic Result lifetime, viewer cache semantics, or .blend persistence are planned.

## Risk controls

- Keep each owner explicit and free GPU storage before its host GPU context is destroyed.
- Commit only after complete evaluation/output success.
- Use existing conversion APIs rather than changing global conversion tables.
- Treat unsupported paths as defaults with diagnostics, never as implicit shared history.
- Build after each integration slice to catch API drift early.
