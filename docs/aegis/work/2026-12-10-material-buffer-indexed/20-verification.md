# Multi-state indexed material buffer verification

Status: implemented, native build and scoped runtime acceptance PASS, 2026-12-10.

## Delivered executable
- Workspace: E:/Blender GPU顶点着色器分支.
- build_windows_eevee_material_indexed_Release/bin/blender.exe
- SHA256 38FE79FD3784AB1F1DE59ECE2D27FCA14EC49CF28DDE09B438E454F564D262BB.
- Final command: MSBuild.exe B:/build_windows_eevee_rr_Release/source/creator/blender_material_indexed_local.vcxproj /p:Configuration=Release /p:Platform=x64 /m:8 /v:minimal. Executable C:/Program Files/Microsoft Visual Studio/18/Community/MSBuild/Current/Bin/amd64/MSBuild.exe. Log docs/eevee_material_indexed_build_final_gl.log; exit0.
- Preserved vertex runtime B2C008BEC31A135DF65A704BF1DAB457C56C071DAAF6573B0F75D387CDAF51B1; material-buffer runtime 74DC201ABB63F02BBACF70566A6DEF1B39EFE7F3D85B91EE40446487307D980F; Instance Output runtime 8919089FB477BDE9C48BDD285EC98B97D94CB0D5B15E9B5BA3DB675F0D1EFAF9. All freshly compared unchanged.

## Acceptance commands and evidence
For each backend vulkan and opengl, final executable invoked with --background --factory-startup --gpu-backend BACKEND --python-exit-code 1 --python SCRIPT. Backend batches final exit0; no failed assertion.

| Script | Evidence logs in workspace | Result |
|---|---|---|
| blender/tests/python/eevee_material_frame_buffer_indexed.py | docs/eevee_material_indexed_vulkan.log; docs/eevee_material_indexed_opengl.log | PASS both, includes previous scalar suite |
| docs/eevee_material_vertex_hybrid_smoke.py | docs/eevee_material_indexed_hybrid_vulkan.log; docs/eevee_material_indexed_hybrid_opengl.log | PASS both |
| blender/tests/python/eevee_instance_output.py | docs/eevee_material_indexed_instance_vulkan.log; docs/eevee_material_indexed_instance_opengl.log | exit0 both |
| material_indexed_test/verify_project.py | material_indexed_test/verification.log | Fresh load, 4 sequential frames, all3 panels PASS Vulkan; valid PNG inspected |
| material_vertex_test/verify_project.py (old saved blend loaded on CLI) | docs/eevee_material_indexed_old_project.log | Old saved scalar sockets/history compatible, exit0 Vulkan |

New example contains editable nodes, no handlers or precomputed simulation. Left RGB across frames1..4: (.1,.2,.3),(.2,.3,.35),(.3,.4,.4),(.4,.5,.45). Point3 probe red .05,.4,.4,.4. Neighbor feedback point0 probe red .05,.1,.2,.1. EXR acceptance tolerance .008. Preview is display-transformed, not raw numeric reference.

Requirement checks:
- [x] Independent full-name Float/Vector states, all vector components; simultaneous cross coupling, reverse writer creation order yields same N−1 results.
- [x] Duplicate/type conflict invalidates only its state; missing state returns initial/Valid0.
- [x] INDEX first/last/negative/count bounds, vector indexing, integer Info and Neighbor links; unlinked integer defaults use direct GPU_constant(int*) to avoid legacy float precision loss. Huge valid >2^24 mesh not runtime-tested.
- [x] Real-edge unique sorted neighbors, no quad diagonal, invalid neighbor ordinal; propagation (.05,.1,.2,.1).
- [x] Six-corner/four-point scrambled faces with UV seam retain exact point3 (.4) identity.
- [x] Loose point remains invalid while visible material point advances.
- [x] Edge-only endpoints mutation with equal counts resets history (.2,.3,.2,.3).
- [x] Base feedback .125,.375,.625; gap reset .125; vertex-step .11328125/.9091796875; object isolation0/1; offscreen and occluded .375.
- [x] Hybrid surface descriptor safety and Instance Output count/index/position/transparency/culling regression both backends.
- [x] Fresh native build, git -C blender diff --check exit0; independent code/CPU lifecycle and integer path reviews integrated.

## RED evidence and integration fixes
- Preserved vertex runtime rejects typed API: AssertionError: Read Frame Buffer lacks typed-state data_type, docs/eevee_material_indexed_red.log.
- Native C2440 Vector-to-const-Span fixed via explicit data/size constructor.
- Vulkan float4-to-float varying error: BSL metadata dropped interface array dimensions; now individual smooth vec4 fields in codegen_iface. Names stored with create_info through deferred compilation. Local shader cache remains sized per graph.
- Inliner unreachable: disabled Float/Vector writer inputs were discovered as final outputs but never evaluated; existing socket_is_ignored predicate now filters them.
- OpenGL frame2 remained initial: CPU incorrectly gated Target registration on unused matbuf_config optimized away by GL. Gate now queries live matbuf_evaluate. Final full OpenGL suite passes after fix.

## Practical limits
History remains CPU-owned with synchronous GPU readback, two packed SSBO resources. Ordinary EEVEE deferred mesh scope and vertex-available writer operations retained; unsupported fragment-only writer semantics and generated instances/GPU subdivision/edit/transparent/panorama support not added. Neighbor ordering has no compass-direction meaning; IDs belong to evaluated mesh and reset with topology, not persistent author IDs. Loose points without representative material corners cannot advance. Backend varying/storage capacity bounds graph size; no large-scene interactive performance claim. This is not the wave/shallow-water example or a GPU-resident solver.
