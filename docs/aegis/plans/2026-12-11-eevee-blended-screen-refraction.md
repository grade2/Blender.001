# Blended screen refraction prototype

Approved scope: material opt-in, cheap screen-space background offset without ray marching, keep Blended compositing and existing default unchanged. No SSR, depth traversal, transparency capture for ray tracing, rough blur, or recursive refraction.

The forward transparent draws target intermediate float attachments; Combined is stable up to resolve. Bind it using the previous layer radiance slot already assigned to transparent subpasses. Write a signed correction T*(B(offset)-B(base)) without altering T. This is exact for an isolated pane, approximate across multiple refracting panes; no feedback, no background copy. Geometric/shading normal offsets are measured in internal render pixels with off-screen attenuation. Keep draw parameters in the material subpass, not the shader key.

Build an isolated Windows runtime using the existing MSBuild cache; preserve previous binaries and settings. First run missing-RNA test against the existing release, then verify setting persistence, disabled/zero identity, deterministic 1-sample displacement, overlap and Vulkan/OpenGL. Save a comparison project with DLSS settings for live review, no animation batch.
