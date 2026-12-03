# Compositor Named Previous-Frame Buffers

## Status
Approved design baseline. This specification defines the first implementation slice.

## Goal
Add named compositor state that lets an evaluation read the previous successfully committed frame while staging writes for the current frame. The feature is independent of StaticCacheManager, viewer caches, Scene runtime state, and per-frame render::Compositor ownership.

## Nodes

### Set Frame Buffer
- Property: string Buffer Name.
- Input: a numeric compositor value or image Result using existing supported ResultType conversions.
- Output: passthrough of the input so normal graph scheduling executes the write.
- The node writes only to the current evaluation staging transaction.

### Read Frame Buffer
- Property: string Buffer Name.
- Output: selected numeric/image type.
- Reads the committed snapshot fixed at begin_frame.
- Missing, invalidated, incompatible, or unavailable history returns the existing default value for the output type.
- Existing implicit conversion rules are reused; no global Color conversion changes.

Duplicate writers for the same logical key are ambiguous and produce validation diagnostics. Execution order must not select a winner.

## State and lifecycle

FrameBufferStore owns slots containing independent non-pooled GPU storage when possible, CPU single-value storage where appropriate, complete domain metadata, ResultType/precision metadata, frame identity, and optional checkpoint metadata. It must never retain a Result, Context pointer, pooled texture, or borrowed GPU handle.

- Viewport: store owned by the persistent compositor engine Instance; each draw borrows a transaction through the compositor Context.
- Final animation render: store owned by the animation render/session scope, not the per-frame render::Compositor. Each render view is isolated by normalized view identity. Commit occurs only after all expected views and required output succeed.
- Node editor preview and Sequencer are outside this MVP unless an explicit cache-bypass/integration is added.
- Offscreen Viewport Render Animation named history is disabled in this MVP because its view name is not propagated into the compositor draw context.

Logical key: scene/tree/effect namespace, render view identity, and user buffer name. Invalidate on scene/view-layer/camera/domain/resolution/config/type/precision/device changes. Subframes, reverse playback, skipped frames, and missing frames do not become guessed history; they fall back to defaults unless an exact t-1 checkpoint is valid.

## Transaction semantics

1. begin_frame(frame, view-set) fixes the committed t-1 snapshot.
2. Reads observe only that snapshot.
3. Writes stage current-frame values.
4. Successful evaluation of all expected views commits atomically.
5. Cancel, exception, GPU failure, partial view completion, or output failure discards staging.

Viewport evaluations commit on every successful evaluation, including when not playing.

## Checkpoint recovery

Optional and explicitly enabled. Checkpoints are stored in Blender's temporary cache, never in .blend, and contain a versioned header, strict identity/type/domain/frame metadata, and checksum. Only committed complete frames are serialized. Recovery accepts exactly current frame minus one and all expected views. Corrupt, truncated, incompatible, or stale data falls back to defaults. Checkpoint write failure does not invalidate in-memory state. Normal operation remains GPU-to-GPU without default readback.

## Acceptance criteria

- Node discovery, UI, save/load, and diagnostics work.
- Float, Int, Bool, Vector, Color, Matrix, and supported image Result values round-trip.
- Existing implicit numeric conversions work.
- First frame reads default; second successful frame reads first frame.
- Read-before-write is independent of graph scheduling order.
- Failed frames do not overwrite committed history.
- Viewport non-playing redraws update history.
- Final render isolates render views and commits atomically.
- Identity/domain/device changes invalidate history.
- History storage is not pooled and does not retain Result/Context.
- Optional checkpoint restores exact t-1 and safely rejects corruption/stale data.
- Existing compositor tests remain green and the configured Windows build compiles incrementally.

## Explicit MVP exclusions

No .blend persistence, history ring/index UI, manual clear UI, playback-only toggle, offscreen viewport render named history, or node-editor preview history.