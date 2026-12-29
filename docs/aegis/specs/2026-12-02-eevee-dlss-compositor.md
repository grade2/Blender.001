# EEVEE DLSS Super Resolution in the compositor

Status: superseded. This is the historical compositor-node proposal, not the implementation contract. EEVEE now owns DLSS Super Resolution and exposes separate viewport and final-render controls in Render Properties > Sampling. The compositor receives the reconstructed Combined pass without a new node.

## User contract

An EEVEE user enables DLSS by adding and connecting a compositor node or its optional reusable node group / compositor effect. No separate switch, panel, Python script, or hand-built camera data setup is required. The same implementation must work in the rendered viewport with compositing enabled, in a final still, and in a continuous final animation. The requested viewport or final image dimensions remain unchanged. Disable or remove the effect to return to ordinary EEVEE rendering.

The normal placement is before effects that distort geometry, composite independently moving elements, or accumulate temporal history. Later placement is supported only if color, depth, motion, and jitter still describe the same sampled image. Do not chain it with the existing compositor TAA effect. The optional group only packages built-in compositor operations such as vector conversion, exposure inputs, and alpha handling; it is not a second DLSS implementation.

## Ownership and data flow

- EEVEE owns render extent, samples, and the source data. It supplies scene-linear HDR color, matching depth, pixel motion including camera and object motion, the actual subpixel offset, and the requested output extent. It must not hand the node a color image already accumulated across different jitter offsets. Audit which built-in accumulation steps must be bypassed versus which lighting samples can be combined at a common offset.
- The compositor owns the public node, node warnings, and evaluation in both hosts. A valid, reachable EEVEE-connected path may request a smaller internal extent before rasterization. Read only declarative, render-time-known settings at preflight; do not evaluate arbitrary pixel sockets before rendering. A node consuming external data cannot change EEVEE rasterization. For the first version request at most one upstream scale per EEVEE render scope; ambiguous requests must not silently change that scope's rasterization.
- The Vulkan GPU integration owns NGX capability detection, supported input extent selection, feature lifetime, resource formats, and dispatch synchronization. Use the compositor device and native textures without routine CPU round-trips. The current Cycles CUDA Ray Reconstruction denoiser is not the runtime for this feature.
- The node owns DLSS temporal history. Separate viewport instances from each other and from final render jobs; isolate views and render scopes. Reset on first use, camera cuts or switches, nonconsecutive frame changes, extent or mode changes, and device recreation. Ordinary camera navigation must not reset every draw. In final animation, advance on successive frames rather than compositor evaluations of the same frame; a final still starts clean.

## Support and fallback

First implementation target: Windows, Vulkan GPU compositor, compatible NVIDIA RTX hardware and the official NVIDIA NGX Super Resolution runtime. OpenGL, CPU evaluation, Ray Reconstruction, and frame generation are not required. Check support before lowering the render extent. If capability or configuration checks fail, retain normal rendering and report why. If NGX fails only after rendering a low-resolution input, preserve output size with a spatial fallback and warn that DLSS did not run; restart subsequent draws or frames on the normal path. A custom build is required; a node group alone cannot supply NGX.

## Acceptance

1. Viewport: the active node invokes the actual NGX feature, EEVEE rasterizes fewer pixels, and output matches the viewport extent. Check camera and object motion, independent viewports, resize, and bypass. Measure EEVEE time and total frame time separately on the same scene and hardware; report both without assuming a universal speedup.
2. Final: render a still and a short animation into files at the configured output extent. Verify reduced internal raster extent, real NGX execution, no history leakage between jobs, correct history reuse on consecutive frames, and reset on a cut or jump. Check image content and alpha as well as file dimensions.
3. Fallback: disable the node and repeat with unavailable NGX or the CPU compositor. Confirm ordinary EEVEE output with no reduction in raster extent, plus an actionable warning when an enabled node cannot run. Check the late-failure fallback separately.
4. Verify extent, successful NGX dispatch, and reset behavior independently of visually inspecting the image; a fallback image of the right size is not evidence of DLSS.

## Existing entry points and first implementation gate

- EEVEE Film already separates render and display extents; its current scaling path is tied to preview pixel sizing. Both final and viewport handoffs must be checked for accidental pre-upscaling or pass resampling.
- The compositor already has viewport and final-render contexts. Preserve their existing pass behavior when DLSS is inactive. Reuse existing node and effect hosting instead of adding another user-facing subsystem.
- Before locking the internal bridge, prove SDK/runtime access and Vulkan texture dispatch on the local RTX target. Then exercise the same native feature in both host paths before adding optional packaging or modes.
