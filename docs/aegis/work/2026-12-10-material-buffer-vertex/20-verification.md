# Vertex buffer implementation and verification

Implementation replaces depth-tested fragment capture and CPU weighted resolve with a separately serialized GPU writer graph, evaluated once per timeline frame on uncullable corner point draws with rasterizer discard. History remains CPU-owned; prior point values reach the surface through vertex smooth interpolation. Deterministic first corner per point/material slot handles split attributes.

RED: existing material-buffer runtime Vulkan regression exited 1 with six intended failures: step 0.2705078125/0.7197265625; fully offscreen and occluded feedback stayed 0.125. Existing feedback/gap/object checks passed. Log: E:/Blender GPU顶点着色器分支/docs/eevee_material_frame_buffer_vertex_red.log.

GREEN: isolated MSBuild Release succeeded. Vulkan and OpenGL material regressions both exited 0: feedback .125/.375/.625; gap .125; direct vertex step .11328125/.9091796875; shared object isolation 0/1; offscreen and occluded .375/.375. Prior Instance Output regressions both exited 0. Logs under E:/Blender GPU顶点着色器分支/docs/eevee_material_buffer_vertex_{vulkan,opengl}.log and eevee_material_vertex_instance_{vulkan,opengl}.log.

Review corrections: SSBO6/7 would collide with sampling/cryptomatte, moved to12/13; enforce corners_num to exclude loose VBO vertices; guard empty history vertex reads; use draw::Batch wrapper; bind deferred image descriptors even with rasterization discarded (Vulkan otherwise EXCEPTION_ACCESS_VIOLATION vk_descriptor_set.cc:273). Evaluation occurs before G-buffer release. Conditional hybrid/IBL/raycast descriptor bindings added. Final build and both backend numerical suites passed again, including Shader-to-RGB surface with independent vertex arithmetic writer smoke (no crash). Final Instance Output compatibility reruns both exited 0. Final git diff --check exited 0.

Preserved executable SHA256: original material-buffer 74DC201ABB63F02BBACF70566A6DEF1B39EFE7F3D85B91EE40446487307D980F; instance-batch 8919089FB477BDE9C48BDD285EC98B97D94CB0D5B15E9B5BA3DB675F0D1EFAF9. Latest runtime E:/Blender GPU顶点着色器分支/build_windows_eevee_material_vertex_Release/bin/blender.exe SHA256 B2C008BEC31A135DF65A704BF1DAB457C56C071DAAF6573B0F75D387CDAF51B1. No commit or cleanup of preexisting dirty work.

Limits: ordinary deferred mesh only; viewport performance unmeasured; vertex-compatible writer nodes only (fragment derivatives, AO/lighting, screen ray queries do not gain vertex semantics). No neighbor sampling or GPU-resident history. The PDE demo remains a separate pending project.
