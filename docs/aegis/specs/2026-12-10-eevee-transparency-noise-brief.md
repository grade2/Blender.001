# EEVEE transparency noise selector

Status: approved and implemented. All three modes are in the first implementation.

## Behavior

Add a scene-level Transparency Dither Noise enum to Render Properties > Sampling, shared by viewport and final render, independent of the DLSS switch. Persist it in the blend file. Zero/default retains the existing PCG + Halton behavior of old files. Switching modes invalidates accumulation so the comparison does not mix old and new coverage masks.

- Original Hash: existing surface-position PCG plus Halton, unchanged.
- Spatial Blue Noise (Experimental): fixed 2D rank mask at internal raster resolution; no deliberate temporal phase cycling. Reuse existing scalar blue-noise data if it meets threshold and coverage tests.
- Spatiotemporal Blue Noise (Experimental): a genuine scalar STBN mask, not a 2D tile shifted per frame. Use reproducible, redistributable data with recorded provenance. Phase advances with rendered viewport samples even if EEVEE sample index stays at one under DLSS; do not tie it to unrelated redraws or render passes. Final-render phase is deterministic from timeline frame and render sample, so a one-sample animation can vary phase while re-rendering the same frame is repeatable.

Only replace the coverage threshold in the camera Dithered depth path. Leave transparent shadows, Blended, Cycles, and the DLSS algorithm unchanged. Both experimental modes must decorrelate overlapping surfaces, including two layers in one mesh with one material. Select and test the layer key in implementation; a screen-pixel-only, object-only, or material-only seed does not meet the contract. Avoid using an independently random offset per pixel that destroys the mask's spatial blue-noise structure.

## Acceptance

- Check all menu choices, save/reopen, old-file default, and accumulation invalidation.
- Use a controlled uniform-opacity probe before reconstruction: around 50% coverage for one 50%-opaque layer and around 75% combined coverage for two such layers in one object/material. Measure a large interior region; report results across fixed views and several depths/phases, not one selected screenshot.
- Provide a comparable Vulkan EEVEE + DLSS single-sample scene or captures for each mode, including first output and camera motion, so the user can pick by appearance. Compare the same view, internal resolution, and DLSS mode. Verify temporal phase actually advances on the one-sample viewport path. No offline animation batch is required.
- Use a separate Windows build and preserve existing release binaries and their runtime assets.
