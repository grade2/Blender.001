# Implementation Plan: Compositor TAA Chain-Tail Group

**Date:** 2026-12-01  
**Goal:** Deliver an appendable TAA group with the [approved external interface](../specs/2026-12-01-compositor-taa-chain-tail.md) and prove it works immediately upstream of final output.  
**Architecture:** An ordinary nested node group resolves color; FrameBufferStore remains the sole temporal state owner.  
**Tech stack:** Blender branch build, bpy compositor graph authoring, .blend asset, and headless float EXR frame comparison.  
**Baseline / authority:** The [TAA design](../specs/2026-12-01-compositor-taa-chain-tail.md) sets the product contract. The [named-buffer spec](../specs/2026-12-01-compositor-frame-buffers.md), [Set/Read operations and instance scope](../../../source/blender/nodes/composite/nodes/node_composite_frame_buffer.cc#L82-L174), [final compositor host](../../../source/blender/render/intern/compositor.cc#L804-L819), [Displace coordinate math](../../../source/blender/nodes/composite/nodes/node_composite_displace.cc#L261-L270), and [existing render fixture](../../../tests/python/compositor_frame_buffer.py#L15-L93) are the read baselines.  
**Compatibility boundary:** Use existing buffer-enabled compositor hosts. Don't add effect registration, C++ runtime changes, checkpoint/state owners, render-pass wiring inside the asset, or automatic jitter.  
**TDD route:** Mode off; decision skipped; strict authority not applicable. Use focused post-change regressions because the functionality is authored as a graph asset.  
**Verification:** Generate and reopen the asset, exercise it through the real final compositor over consecutive animation frames, and run the existing frame-buffer regression.

## Decision and boundaries

A graph asset is necessary to package the approved interface and resolve; documentation or wire instructions alone cannot provide it. Reuse the existing Set/Read nodes and instance scope instead of creating a new native operation, history store, or scene-effect preset. A native resolve could expose stronger validity checks or fuse sampling, but it would change the approved delivery surface and expand runtime ownership; don't use it to compensate for an unproven graph design. Keep the generator reviewable by separating interface construction, sample/validity masking, neighborhood clamp, and history staging. No runtime or legacy path is retired. Rollback removes the new asset and its generator/tests without changing the named-buffer substrate.

## Tasks

1. **Author the library.** Create `tools/utils/author_compositor_taa.py` with `create_taa_group()` and generate `assets/nodes/compositing_taa.blend`. Mark the group **Temporal Anti-Aliasing** as an asset; declare the ordered sockets, defaults, ranges, and conversion guidance in the spec. Save an appendable library with fake-user/asset persistence, no scene auto-installation, no required external data, and no internal Render Layers. Reopen the saved library and append the asset to an unrelated compositor tree before exercising the resolve.
2. **Build and gate the resolve.** In the generator, use an explicit validity mask independent of beauty and alpha. Distinguish default/missing Motion Vectors and Depth from valid zero motion. For each current pixel `p`, sample stored color/depth at `p + motion.xy + jitter.xy`; account for the sign of Displace's sampling convention. Reject unavailable or off-image history before blending, reject depth disagreement above Depth Threshold, and constrain accepted history to the current per-channel 3x3 RGB bounds according to Color Clamp. Blend by History Weight only on accepted pixels; otherwise select the current pixel. Validate direction with a moving impulse, not only a static image.
3. **Wire transactional history.** In the generator, pair matching local Set/Read names for resolved color and current depth; carry validity explicitly or encode it in private history representation without confusing valid black with unavailable history. Staging is reachable through the group Image output, including Reset History and first-frame passthrough. Reset suppresses the old sample; stage current image and usable depth, not that old sample. Never stage a valid marker for unusable input. Do not introduce per-instance names or Python state: group compute-context scope separates duplicate instances at runtime.
4. **Verify asset and output.** Add a focused `tests/python/compositor_taa_effect.py` regression using the existing animation fixture pattern. Load the generated asset as a nested ordinary group in a buffer-enabled compositor wrapper, wire controlled sources externally, and route the group's Image straight to wrapper output. Render consecutive frames in one session on CPU and GPU and compare selected float EXR pixels (absolute tolerance 0.002); require a nonzero signed motion case, zero motion, out-of-bounds rejection, depth acceptance/rejection, HDR neighborhood clamping, each missing required input independently, and reset followed by the newly seeded history. Use different color signals for two instances in the same wrapper; assert they remain distinct after warm-up. Verify no-store passthrough separately using an existing unsupported evaluation path. Wrong motion sign, black fallback, clipped HDR bounds, pruning of Set nodes, and cross-instance reads should each fail a distinct assertion. Review only the authoring script, new library, and focused tests against the compatibility boundary.

## Reproduce on Windows

From the repository root, use the existing branch build (a stock Blender binary lacks the custom buffer nodes):

```powershell
$blender = '..\build_windows_Full_x64_vc18_Release\bin\Release\blender.exe'
& $blender -b --factory-startup --python-exit-code 1 --python tools/utils/author_compositor_taa.py -- assets/nodes/compositing_taa.blend
& $blender -b --factory-startup --python-exit-code 1 --python tests/python/compositor_taa_effect.py
& $blender -b --factory-startup --python-exit-code 1 --python tests/python/compositor_frame_buffer.py
```

Require zero exit status and recorded pixel assertions for the focused asset and frame-buffer cases; mark unavailable backends unverified rather than treating them as passes. If the graph cannot distinguish missing auxiliary data from valid zero motion or cannot reliably stage history, stop at that failed gate and revisit the design; do not expand the native runtime silently.
