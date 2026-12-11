# Material Frame Buffer execution

Basis: ../specs/2026-12-10-eevee-material-frame-buffer-design.md. TDD route: focused red/green via dev-tdd, no separate strict process. Existing branch has intentional unrelated modifications; reuse configured incremental projects, isolate output and verify prior binary hash.

1. Add Blender Python regression for node IDs, initial and previous value, and frame gap. Run against existing runtime (must fail because feature is absent).
2. Register material nodes and GPU graph hooks; reuse AOV write dependency scheduling and material shader variant infrastructure. Keep node availability EEVEE object-only and names instance-safe.
3. Connect evaluated mesh data and pass submission in EEVEE material sync and primary view. Capture eligible fragment values with stable topology and resolve to point-domain values; use deterministic normalized weights. Integrate read interpolation and test first-frame behavior.
4. Own viewport history in persistent EEVEE instance, and final sequence history in render session. Separate read and write frame identities; publish at most one snapshot per timeline frame. Verify frame continuity, same-frame stability, isolation, resets.
5. Configure independent executable target using prior incremental cache without rewriting previously distributed executables. Run feature and Instance Output regressions for Vulkan and OpenGL, inspect diff, confirm prior binary hash.
