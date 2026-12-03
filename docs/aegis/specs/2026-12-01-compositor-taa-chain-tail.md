# Compositor TAA Chain-Tail Group

**Date:** 2026-12-01  
**Status:** Approved interface and placement; implementation and verification are tracked in the [implementation plan](../plans/2026-12-01-compositor-taa-chain-tail.md).

## Placement and interface

Ship an appendable, ordinary compositor node-group asset in a .blend library. Insert the group immediately before the final output: connect the last upstream color result to the group's first input, **Image**, and its first and only output, **Image**, to the final output. The caller wires the auxiliary inputs. This is not a native scene-effect preset or an automatically inserted effect.

| Input (in order) | Contract |
| --- | --- |
| Image | Color. Current compositor image after the upstream chain. The output is also Color. |
| Motion Vectors | Vector. XY is the current-to-previous displacement in pixels (+X right, +Y up); Z is ignored. Align and convert the source externally if necessary. Unwired means unavailable, not valid zero motion. |
| Depth | Float. Positive, absolute scene-unit depth, registered to Image and comparable across frames. Unwired uses -1 (unavailable). |
| History Weight | Float, default 0.9, range 0-1. Contribution of accepted history. |
| Depth Threshold | Float, default 0.01 scene units, minimum 0. Larger depth disagreement rejects history. |
| Color Clamp | Float, default 1, range 0-1. At 0 no clamp is applied; at 1 history RGB is clipped to the current 3x3 neighborhood's per-channel range. |
| Reset History | Boolean, default false. Reject committed history for this evaluation and seed subsequent history from current inputs. Does not clear other instances' history. |
| Jitter Offset | Optional Vector, default (0, 0, 0). XY is the previous-minus-current jitter in pixels and is added to Motion Vectors if that input does not already account for jitter. |

## Resolve and ownership

1. Use motion (and optional jitter correction) to sample prior color and depth at the previous-frame coordinate. Reject invalid or out-of-bounds samples and depth disagreement beyond the threshold.
2. Constrain accepted historical color using the current neighborhood, then blend it with current RGB using History Weight. Preserve current alpha, including when history is accepted. When history, required auxiliary input, or a sample is unavailable or rejected, output the corresponding current image unchanged; do not substitute a black history sample. Reset returns the current image and stages it with current depth when available.
3. Stage resolved color and current depth through the existing Set Frame Buffer nodes; read committed history through the matching Read Frame Buffer nodes. Keep writes on the evaluated image path. Seed only history that is safe to consume on a later frame. The group owns no temporal storage, checkpoints, or commit logic; the existing FrameBufferStore owns them and isolates one group instance from another, including instances of the same asset.

## Compatibility and non-goals

This ordinary group can be nested in the branch's existing compositor graph. Temporal accumulation is supported only when the host supplies FrameBufferStore; otherwise the image passes through unchanged. The [named-buffer baseline](2026-12-01-compositor-frame-buffers.md) defines host lifetime, invalidation, view isolation, and commit semantics. No native stack registration, internal Render Layers, renderer jitter generation, Bypass socket, new history owner, or expansion of supported host contexts.

## Acceptance

- Append the saved asset to a compositor tree, verify the declared socket order and external flow, and connect its Image to final output without registration or new settings.
- On a controlled consecutive-frame sequence, demonstrate first-frame pass-through, accepted accumulation with known nonzero motion, depth rejection, neighborhood clamp, and reset followed by reuse of the new seed.
- With either required auxiliary input missing, invalid history, an out-of-bounds sample, or no history-providing host, obtain the current image unchanged. A valid static zero-motion image remains eligible.
- Instantiate the same asset twice in one tree with different test colors, and verify that neither instance reads the other's history.
