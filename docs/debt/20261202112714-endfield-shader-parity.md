---
id: 20261202112714
title: endfield-shader-parity
principal: unknown
interest: unknown
hotspot: tools/utils/author_compositor_endfield_auto_exposure.py
business_capability: Compositor exposure metering
payoff_trigger: Original histogram compute bytecode or reference readback capture available
quadrant: prudent-deliberate
category: expertise
ai_authored: true
created: 2026-12-02
---

The compositor group reproduces the verified CPU metering and adaptation. Original per-pixel compute binning remains unverified, so the Blender port uses BT.709, unit weights, and floor quantization. Its deterministic frame queue does not model asynchronous readiness stalls.
