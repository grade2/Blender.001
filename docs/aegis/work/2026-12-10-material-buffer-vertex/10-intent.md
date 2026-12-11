# Material buffer vertex evaluation

User requests replacing fragment resampling with direct vertex-domain material buffer calculation. Existing named scalar nodes, exact N-1 timeline transactions, topology invalidation, object/material/slot isolation stay intact. Keep delivered executables unchanged.

Baseline read: BLENDER_BRANCH_HANDOFF.md; docs/aegis/specs/2026-12-10-eevee-material-frame-buffer-design.md; existing node, GPU graph, draw capture and regression implementation. No AGENTS.md or CLAUDE.md discovered. Archcore connector unavailable; local documents used.

Retirement: internal code-retirement, delete-first. Replace depth-tested image capture and barycentric CPU weighted resolve with independent GPU vertex evaluation. No persistent data deletion or node serialization changes. CPU history lifetime may remain while computation moves to vertex domain; do not claim GPU residency without implementing it.

Verification: direct vertex step gradient, offscreen/occluded feedback, consecutive frames and frame gaps, object isolation; Vulkan/OpenGL; Instance Output; git diff --check; preserved binary hashes. Test agent owns only tests/python/eevee_material_frame_buffer.py. Architecture agent read-only. Lead owns production integration/build and review.
