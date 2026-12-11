# Material vertex field

Approved scope: Utilities / Vertex Field menu, Float-only statistics and current-point true-edge neighborhood, both on immutable previous snapshots. No displacement or instance support. No offline animation renders.

- Baseline: preserve dirty branch and separate delivered TAA runtime. Run viewport regression against that runtime to demonstrate absent nodes before implementing.
- Register two nodes using named Float states. Global statistics available to surface and vertex writer; neighborhood is vertex-domain. Unsupported/missing/empty neighborhoods return zero and invalid. Difference Sum requires valid center, otherwise zero.
- Extend packed history ABI via header2.z, one float4 per state (min, max, mean, bitcast count). Compute enriched CPU snapshot once during existing readback, no extra transfers. GPU neighborhood uses CSR and valid historical samples only.
- Compile separate runtime, verify OpenGL/Vulkan viewport and TAA, update separate editable wave project (first valid history follows seeding), and document results.
