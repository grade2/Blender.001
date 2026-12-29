# Blender.001 新增功能指南

这份指南介绍 `main` 相对上游 Blender **5.4.0 Alpha**（`5087d6fa`）的改动。对应的[源码快照](https://github.com/grade2/Blender.001/tree/943bfb15f03aaf569b1a478b3a58134e003549b0)包含这些功能。请使用本分支构建的 Blender；单独导入节点组不会给官方版添加这些节点或渲染通道。

下文保留英文界面名，方便用 `Shift+A` 搜索。着色器部分先选 **EEVEE**，再在 Shader Editor 左上角切换 **Object**（物体材质）或 **World**（世界环境）。

| 想做什么 | 去哪里找 |
| --- | --- |
| [画出额外的网格副本，让眼睛透过刘海显示](#实例输出与遮罩) | Object → Add → Utilities → Instance Output Zone |
| [让顶点或实例记住上一帧的值，读取相邻顶点](#顶点场与材质帧缓冲) | Object → Add → Utilities → Vertex Field |
| [读取骨骼、形态键、曲率、环境光和体纹理](#材质输入与体纹理) | Object → Add → Input / Texture |
| [用太阳灯驱动天空和环境照明](#太阳与实时天空) | World → Add → Input / Texture |
| [给角色开启 GPU 蒙皮](#骨架变形与网格复用) | 网格物体 → Armature 修改器 |
| [调整透明噪声、反射和 DLSS](#渲染与采样) | Render Properties → Sampling / Raytracing |
| [在合成器中保存图像历史，跟随当前视口相机](#合成器与视口相机) | 场景合成效果中的 Input / Output 节点 |
| [让声音波形驱动几何](#声音波形采样) | Geometry Nodes → Add → Utilities → Sound |
| [导入角色边光、毛发、抗锯齿和曝光节点组](#随附节点组) | File → Append → 对应资源 → NodeTree |
| [核对构建条件、回归测试与旧工程兼容性](#开发与验证) | 构建选项、脚本索引及已撤销实验 |

## 实例输出与遮罩

**Instance Output Zone** 在绘制网格时增加副本，不会在大纲视图里创建新物体。添加一次会得到配对的 `Instance Output Input` 和 `Instance Output`。在材质根节点树的顶层使用，保留原来的 `Material Output` 来绘制本体。

### 例子：沿世界 X 轴排列三个副本

1. 在输入端把 `Count` 填为 `3`。它默认为 `1`，填 `0` 关闭该区域，不接受连线。输出 `Index` 从 `0` 开始，`Count` 给出总数。
2. 将 BSDF 或 Emission 接到输出端的 `Surface`。可以用 `Index` 控制各副本的颜色。
3. 用 Math 和 Vector Math 算出 `Geometry.Position + (Index + 1) × (2, 0, 0)`，接到 `Position`。三个副本分别比本体向世界 X 正方向移动 2、4、6 个单位。

`Position` 需要**每个顶点的世界坐标**。只接偏移向量会让整张网格缩到一点。普通模式下留空是零向量；启用下述模板模式时，留空可以直接使用原网格。

选中输出节点，按 `N` 打开 **Node → Properties**。`Cull Mode` 可保留双面或剔除正面、背面。`Smooth Normals` 在变形后重建平滑法线，关闭可省去这次几何处理。`Stencil` 为 `Off` 时，`Transparency Order` 可选 `Auto`、`Before Original`、`After Original`，只影响混合透明副本与本体的先后，不透明副本仍写入深度。

### 例子：只在刘海覆盖处叠画眼睛

1. 在头发材质的实例输出选 `Write Visible Mask`，将 `Reference` 设为 `1`。只标记与不透明场景深度吻合的可见像素，这一步不写颜色或深度。
2. 在眼睛材质的实例输出选 `Test Equal`，也设 `Reference = 1`，接好眼睛的 `Surface`。该层只在匹配像素处混合，忽略通常的场景深度测试。整个过程在不透明物体之后、普通透明物体之前执行。
3. 多个角色共用材质时，在遮罩和叠加两边都启用 `Isolate by Root`，让同一角色的部件共享顶层父物体。否则同一个 `Reference`（1–255）可能使不同角色互相匹配。

`Max Penetration` 限制沿相机视轴允许穿透的距离，`0` 不限制。`Overlay Queue` 在 0–255 之间按小到大绘制。需要只显示最前层时，在测试端开启 `Nearest Layer Only`；同一遮罩下的 `Occlude Only` 几何可挡住更远的叠加层，自身不画颜色。

## 顶点场与材质帧缓冲

这里的 **Frame Buffer 存的是数值，不是屏幕图像**。例如，每个顶点都能记住自己的温度，每个副本也能有独立的年龄。要保存整张画面，请用[合成器帧缓冲](#合成器与视口相机)。

| 节点 | 用法 |
| --- | --- |
| `Set Frame Buffer` | 填非空 `Buffer Name`，选 `Vertex` 或 `Instance` 域，按 `Float` 或 `Vector` 写入当前元素。一个作用域中同名缓冲只设一个写入端。 |
| `Read Frame Buffer` | 名称、域和类型与写入端保持一致。`Previous Frame`（默认）读前一帧，`Current Frame` 读取本帧已计算的值。`Current` 读自身，`Index` 指定元素编号。 |
| `Vertex Info` | 输出求值后网格的 `Vertex Index` 与 `Vertex Count`。拓扑改变后不可把原编号当作稳定标识。 |
| `Vertex Neighbor` | 输入点号和从 0 开始的 `Neighbor Ordinal`，返回邻点编号、邻点数和 `Valid`。只算真实边，按点号排序去重，不包括三角化临时对角线。 |
| `Vertex Field Statistics` | 统计所选帧中指定浮点顶点场的全部有效值，输出 `Min`、`Max`、`Mean`、`Count`、`Valid`。 |
| `Vertex Field Neighborhood` | 在当前点的一环邻域做同类统计，另给出 `Difference Sum`，即所有有效邻点与本点之差的和。 |

### 例子：每帧增加 0.25

1. 创建一对读写节点，名称都填 `heat`，域选 `Vertex`，类型选 `Float`。读取端选 `Previous Frame`，把 `Initial Value` 设为 `0.125`。
2. 将读取端的 `Value` 分两路：一路接 Emission 的 `Color`，另一路经过 `Math → Add` 加 `0.25`，再接到写入端的 `Value`。将 Emission 接到 `Material Output`。
3. 从空历史连续渲染第 1、2、3 帧，发光输入的线性值依次为 **0.125、0.375、0.625**。同一帧重绘不会再次累加。从第 1 帧直接跳到第 3 帧，会重新读到 `0.125`。

若要在表面显示本帧的顶点编号，可先在顶点阶段把 `Vertex Info` 写入，再用 `Current Frame` 读取。避免让本帧的写入依赖同一个缓冲的本帧结果。缺失历史、越界、重复写入、类型冲突或循环依赖时，读取端可通过 `Valid = 0` 识别无效结果，并使用初值。

历史按物体和材质槽区分，顶点拓扑改变时不能沿用原来的状态。`Instance` 域还区分实例区域：写入值应依赖该区的 `Index` 或 `Count`；若写的是常量，把其中一个接到 `Set Frame Buffer` 的 `Zone`，这只标明归属，不指定写入索引。改变 `Count` 会重置该区的实例历史。要让多个区域读取同一顶点场，在区外写入 `Vertex` 域。

## 材质输入与体纹理

| 节点或新增选项 | 可以读到什么 |
| --- | --- |
| `Input → Bone Info` | 填骨骼名。`Armature` 留空时先查物体的骨架修改器，再查骨架父物体。可选 `World`、`Object`、`Armature` 空间。输出头尾位置、单位轴、XYZ 旋转（弧度）、缩放、姿态与静置姿态的基向量和 `Rest Head`。先看 `Exists`，找不到骨骼时输出为零。 |
| `Input → Attribute → Shape Key` | 填相对形态键名。`Vector` 给出局部空间里权重为 1 时的位移，尚未乘滑块或顶点组遮罩；`Fac` 给出当前滑块值。适合让材质随表情改变。 |
| `Input → Geometry` | `Geometric Curvature` 表示物体空间的网格曲率，凸为正、凹为负、平面为零。`Fragment Curvature` 从当前着色法线的局部变化估计曲率，两者不一定相等。 |
| `Input → Diffuse IBL` / `Reflection IBL` | 分别输出光探针的漫射与反射间接光颜色。`Normal` 使用世界空间，未接时沿用着色法线。反射另有 `Roughness`（0–1，默认 0.5）。可接 Emission 单独查看，或与底色相乘。输出不含材质底色和直接灯光，也不依赖屏幕空间追踪。 |

**Texture → 3D Image Texture** 用归一化 XYZ 坐标查三维纹理，输出 `Color` 和 `Alpha`，也能在顶点场计算中采样。根据数据来源选择：

- `File`：支持的 DDS 或 KTX2 体纹理，普通二维图片不能直接当作体纹理。
- `Image Sequence`：选带编号的第一张 PNG 或 EXR，设置 `Slices`，按 Z 轴堆叠。序号表示空间切片，不是动画时间。
- `Image Atlas`：用 `Columns`、`Rows` 划分等大小图块，从左上角开始逐行读取。
- `OpenVDB`：按 `Grid Name` 指定标量或向量网格，需构建时启用 OpenVDB。

插值可选 `Closest` 或 `Linear`。边界可重复（`Repeat`）、延伸边缘（`Extend`），或在范围外返回透明黑（`Clip`）。每轴最多 2048，总量不超过 256³ 个体素。出现洋红色时先检查路径、格式、网格名和尺寸。

## 太阳与实时天空

1. 在场景里添加一盏 Sun 灯。在 **World** 节点树中添加 `Input → World Sun Direction`，选中该灯。它输出指向太阳的世界空间单位向量，即灯的本地 **+Z** 轴，不含能量。找不到有效灯时返回零向量。
2. 把方向接到 `Texture → Realtime Sky Texture` 的 `Sun Direction`。将 `Color` 接到 `Background`，再接到 `World Output`。旋转灯即可同时驱动天空和环境探针照明。
3. `Vector` 留空时使用视线方向。要手动设置太阳高度和旋转，请断开 `Sun Direction`。有连线时角度控件变灰，零方向也会回退到角度设置。

`Realtime Sky Texture` 是独立的世界节点。可调 `Standard` / `High` 质量、日盘大小与强度、海拔、大气各成分密度和地面反照率。太阳方向变化时会更新天空视图和相关探针；相同大气条件可以复用透射率和多重散射查找表。

## 骨架变形与网格复用

**GPU Skinning (Experimental)** 默认关闭。在网格物体的 Armature 修改器中开启后，符合条件的形变交给 EEVEE 绘制阶段计算。它与 `Bone Info` 相互独立：读取骨骼不需要开启 GPU 蒙皮。

- 在物体模式使用线性顶点组权重，骨架应是当前视口或渲染路径中最后一个启用的修改器。骨骼包络、保体积双四元数、多重修改器混合、额外顶点组遮罩和分段变形骨骼等条件会阻止这条路径。
- **需要读取变形后的网格时请先关闭此项。** GPU 路径生效时，依赖图求值的网格、Workbench 和叠加层可能只显示此修改器之前的形状。Cycles 始终由 CPU 求值。
- 符合条件的相对形态键可以和蒙皮一起在 GPU 上计算。绘制路径复用权重、姿态和切线数据，区分活动 UV 与位置缓冲，避免贴图错位。

另外，几何节点只改变属性、网格只改变位置或动画重复计算切线时，绘制系统会检查可复用的数据。顶点场会核对点数、边、面偏移、面角和材质分配；三角网格切线缓存还会核对实际角点输入。以上优化无需另开选项。

## 渲染与采样

### 透明噪声和反射

**Render Properties → Sampling → Transparency Dither Noise** 控制相机所见 `Dithered` 材质的覆盖采样。它不会给 `Blended` 材质或所有阴影降噪。

| 选项 | 行为 |
| --- | --- |
| `Original Hash`（默认） | 保留原有哈希采样。 |
| `Spatial Blue Noise (Experimental)` | 使用固定空间蓝噪声图案。 |
| `Spatiotemporal Blue Noise (Experimental)` | 使用 32 个时空相位。视口按采样推进，离线结合帧号与采样推进。 |

离线非烘焙渲染还会根据输出帧号对采样序列做确定性偏移，让连续帧使用不同的采样位置，同一帧可复现。该调整不需要设置。

**混合透明表面的反射**：在 Material Properties → Settings → Surface 将 `Render Method` 设为 `Blended`，使用有光泽反射的着色器。若需要屏幕空间反射（SSR），在 Render Properties → Raytracing 将 `Method` 设为 `Screen-Trace`，再调 `Precision` 和 `Thickness`。

有效的平面探针优先，不要求开启 SSR。平面探针未命中时才尝试已开启的屏幕追踪。SSR 读取前面的延迟着色层，不能靠它递归反射其他透明层。越界、背面或未命中时回到常规探针照明。离线渲染会预热延迟着色的 SSR 反馈，改善首个样本。

### DLSS 与光线重建

在 **Sampling → Viewport / Render** 分别开启 DLSS、选择画质。两处默认关闭，画质可以不同。`DLAA` 在原生分辨率抗锯齿；其余档位为 `Quality`（默认）、`Balanced`、`Performance`、`Ultra Performance`，输入尺寸由 NGX 确定。

两处的 `Ray Reconstruction`（RR）是同一个开关，默认关闭。启用时改走光线重建路径，不会替你打开光追。仅重建 Combined 的 RGB，沿用 Film 的 Alpha，后处理景深在输出分辨率执行。相机切换、跳帧等情况需要重建历史。

- **运行条件**：带 NGX 支持的 Windows x64 构建、Vulkan 后端、兼容的 NVIDIA 显卡和驱动。仅看到开关不代表运行库已加载。
- **适用范围**：普通实时渲染视口与最终渲染。烘焙、Viewport Render Image、全景、Overscan、局部或偏移区域、开启运动模糊时不使用该路径。
- **排查**：设备、尺寸或初始化不满足要求会走常规 EEVEE。RR 不可用时不会自动换成普通超分，请先关 RR 再试。求值失败时该次保留空间重建结果。启动时加 `--log eevee --log-level debug`，查找 DLSS 对应视口或渲染的 `evaluated` 日志。

## 合成器与视口相机

在场景合成效果中使用 **Output → Set Frame Buffer** 与 **Input → Read Frame Buffer**。与材质版不同，合成器版只读上一帧，可以保存整张图或单值，不按网格点索引。

1. 将 `Set Frame Buffer` 串在实际使用的输出链上。输入 `Value` 会原样传到输出，同时为下一帧保存。
2. 在同一效果、同一节点组实例中创建读取端。两端填相同的非空 `Buffer Name`，选择匹配的 `Data Type`：Color、Float、Integer、Boolean、Vector 或 Matrix。矩阵只支持单值。
3. 连续播放实时视口或执行 **Render Animation**。第 `t` 帧读的是第 `t−1` 帧；首帧、跳帧、类型不兼容或缺失时使用无效结果的默认值。同一帧多次重绘不会提前读到本帧。一个作用域重复写同名缓冲会触发警告，该帧的写入不生效。

支持 CPU 与 GPU 合成，左右眼等多视图分别保存。离线动画要等各视图及输出成功后才提交历史。单帧 F12、VSE、Viewport Render Image 和子帧不提供这种连续动画历史。

**中断恢复**：对已保存的工程，启动前可将环境变量 `BLENDER_COMPOSITOR_FRAME_BUFFER_CHECKPOINT` 设为本次任务的唯一标识。保持工程不变，复用相同临时目录和标识，从下一连续帧恢复。正常完成后会清理检查点，不能拿它任意跳帧。

**相机与预览**：将 `Active Camera` 接到 `Camera Info` 或 `Object Info`。相机视图使用当前相机，自由透视或正交视图使用当前视口的虚拟相机、矩阵和尺寸，对焦距离 `Focus Distance` 为 0，不会修改场景相机。动画渲染时，下一帧合成未完成前，Render Result 继续显示上一次合成完成的图像，不会把它写作下一帧输出。

## 声音波形采样

在 **Geometry Nodes → Add → Utilities → Sound → Sample Sound Waveform** 选择声音数据块。它读取时域振幅，与旁边按频率采样的节点用途不同。

- `Window`：从 `Start Time` 开始，将 `Window Duration` 等分为 `Count` 段，用 `Index` 选段。默认 0.05 秒、1024 段，未连接 `Index` 时使用元素索引。
- `Step`：按 `Start Time + Index × Time Step` 前进，默认步长为 1/48000 秒。
- `Time`：直接给 `Time` 和 `Duration`，持续时间为零时采单点。

`Wave Height` 是区间起点的带符号振幅，`Maximum`、`Minimum`、`RMS` 是区间内的最大值、最小值和均方根。支持最近、线性和三次插值。默认先平均全部声道；关闭 `All Channels` 后从 `Channel = 0` 开始选择。

例如，用 128 个点画一秒波形，设 `Count = 128`、`Window Duration = 1`，把 `Wave Height` 接到 `Combine XYZ` 的 Z，再接 `Set Position` 的 `Offset`。要让几何只跟随响度起伏，改用 `RMS`。

## 随附节点组

以下是[随源码提供的节点资源](assets/nodes)，不是新增的独立节点类型。通过 **File → Append → 对应 `.blend` → NodeTree** 追加主节点组，在匹配的材质或合成节点树中使用。不要把辅助组当作主入口。

| 用途与资源 | 接线要点 |
| --- | --- |
| [角色边光](assets/nodes/shader_endfield_rim.blend) · `Endfield Character Rim Light` | 使用 EEVEE 场景灯。用 `Add Shader` 把 `Rim Shader` 加到原表面，按需调整 `Width`、`Strength` 和 `Tint`。 |
| [毛发逐灯高光](assets/nodes/shader_deon_2024_trt.blend) · `d'EON(2024) 's TRT` | 输入世界空间法线和横向切线，逐灯计算 TRT 标量，再结合灯光颜色、发色和 Light Accumulation。 |
| [毛发论文拟合](assets/nodes/shader_deon_trt_paper.blend) · `d'Eon 2024 TRT` | 给出同空间的发丝切线、向灯和向观察者的方向，以及粗糙度与偏移。输出 `TRT`、`Azimuthal`、`Longitudinal`，只表示透射、反射、再透射这一项，并非完整毛发 BSDF。 |
| [时间抗锯齿](assets/nodes/compositing_taa.blend) · `Temporal Anti-Aliasing` | 放在合成链尾端，接线性图像、正深度、当前指向上一帧的像素位移（向右、向上为正，静止时显式接零）。抖动偏移为上一帧减当前帧。默认历史权重 0.9，结合深度阈值与局部颜色范围抑制拖影。缺运动或深度时使用当前图像，保留当前 Alpha。 |
| [延迟自动曝光](assets/nodes/compositing_endfield_auto_exposure.blend) · `Endfield Delayed Auto Exposure` | 用线性 HDR 图像的 16 档直方图做百分位测光。`Delay Frames` 为 1–4 帧，默认 4；`Delta Time` 默认 1/24 秒，按有效帧率调整。可分别调整明暗适应速度、补偿、百分位与 EV 范围。历史不足或重置时倍率为 1。输出图像、实际倍率与目标倍率。 |

后两个组依赖合成器历史。镜头切换或需要重新积累时使用 `Reset History`。

## 开发与验证

### 构建和兼容性

- 按[上游构建说明](https://developer.blender.org/docs/handbook/building_blender/)准备工具链和平台依赖，使用 Git LFS 取齐资源。库子模块仍是独立引用。
- DLSS 默认不编入。Windows x64 需在 [CMake 配置](CMakeLists.txt)中开启 `WITH_VULKAN_BACKEND` 和 `WITH_NVIDIA_NGX`，将 `NVIDIA_NGX_ROOT_DIR` 指向包含链接库和 `nvngx_dlss.dll` 的 SDK。额外提供 `nvsdk_ngx_helpers_dlssd_vk.h` 和 `nvngx_dlssd.dll` 才会编入 RR。参见[运行库安装规则](source/creator/CMakeLists.txt)和 [NGX 调用](source/blender/gpu/intern/gpu_dlss.cc)。
- 同步补充了[简体中文界面翻译](locale/po/zh_HANS.po)，修复了着色器 Repeat 区域在复制、重新配对时动态插槽、连线和默认值可能丢失的问题。另有 Cycles CUDA 纹理打包检查，并非新增一套 Cycles 节点。
- [开发历史](https://github.com/grade2/Blender.001/commits/development-history/)中出现过独立 GPU 顶点与计算节点树、DDGI、Vertex Sample、Vertex Interpolate 以及 Vertex Calculation 区域等实验。它们不属于当前主线。旧工程请按用途核对并改用现有顶点场、实例输出或光探针节点，不能假定旧节点会自动转换。

### 脚本索引

下面是按用途分组的回归、性能和打包脚本。链接指向具体检查方法，不代表所有设备都已通过。用本分支构建的 Blender 可执行程序替换命令中的 `blender`，在仓库根目录执行，例如：

```sh
blender -b --factory-startup --python-exit-code 1 -P tests/python/eevee_dlss_settings.py
blender -b --factory-startup --python-exit-code 1 -P tests/python/geometry_nodes_sound_waveform.py
```

设置测试只验证属性，不会证明 NGX 已执行。视口及交互预览脚本需要图形界面；涉及 GPU、OpenVDB 或 CUDA 的脚本需相应构建与设备。运行其他脚本前请查看各文件开头的参数要求。

| 范围 | 检查脚本 |
| --- | --- |
| 实例绘制与状态 | [instance output](tests/python/eevee_instance_output.py) · [instance shading](tests/python/eevee_instance_shading.py) · [instance state](tests/python/eevee_instance_state.py) · [instance vertex fields](tests/python/eevee_instance_vertex_fields.py) |
| 模板遮罩与遮挡 | [instance stencil](tests/python/eevee_instance_stencil.py) · [stencil depth](tests/python/eevee_stencil_depth.py) · [stencil groups](tests/python/eevee_stencil_groups.py) · [stencil nearest](tests/python/eevee_stencil_nearest.py) |
| 材质历史与顶点场 | [material frame buffer](tests/python/eevee_material_frame_buffer.py) · [material frame buffer indexed](tests/python/eevee_material_frame_buffer_indexed.py) · [material frame buffer viewport](tests/python/eevee_material_frame_buffer_viewport.py) · [material vertex field current](tests/python/eevee_material_vertex_field_current.py) · [material vertex field viewport](tests/python/eevee_material_vertex_field_viewport.py) · [vertex field cache](tests/python/eevee_vertex_field_cache.py) · [vertex field benchmark](tests/python/eevee_vertex_field_benchmark.py) |
| 骨骼、形态键与网格 | [bone info](tests/python/eevee_bone_info.py) · [shape key](tests/python/eevee_shape_key.py) · [geometry curvature](tests/python/eevee_geometry_curvature.py) · [gpu skinning](tests/python/eevee_gpu_skinning.py) · [gn mesh reuse](tests/python/eevee_gn_mesh_reuse.py) · [mesh tangent reuse](tests/python/mesh_tangent_reuse.py) |
| 光照、纹理与循环 | [ibl nodes](tests/python/eevee_ibl_nodes.py) · [texture 3d](tests/python/eevee_texture_3d.py) · [world sun direction](tests/python/eevee_world_sun_direction.py) · [world sun direction viewport](tests/python/eevee_world_sun_direction_viewport.py) · [realtime sky](tests/python/eevee_realtime_sky.py) · [realtime sky viewport](tests/python/eevee_realtime_sky_viewport.py) · [repeat zone sockets](tests/python/eevee_repeat_zone_sockets.py) · [endfield rim](tests/python/eevee_endfield_rim.py) |
| 采样与反射 | [frame sampling](tests/python/eevee_frame_sampling.py) · [transparency noise](tests/python/eevee_transparency_noise.py) · [transparency noise coverage](tests/python/eevee_transparency_noise_coverage.py) · [blended planar](tests/python/eevee_blended_planar.py) · [blended ssr](tests/python/eevee_blended_ssr.py) · [deferred ssr first sample](tests/python/eevee_deferred_ssr_first_sample.py) |
| DLSS 设置与硬件路径 | [dlss settings](tests/python/eevee_dlss_settings.py) · [dlss viewport](tests/python/eevee_dlss_viewport.py) · [dlss final render](tests/python/eevee_dlss_final_render.py) · [dlss rr](tests/python/eevee_dlss_rr.py) · [dlss dof](tests/python/eevee_dlss_dof.py) |
| 合成与预览 | [compositor frame buffer](tests/python/compositor_frame_buffer.py) · [compositor taa effect](tests/python/compositor_taa_effect.py) · [compositor endfield auto exposure](tests/python/compositor_endfield_auto_exposure.py) · [compositor viewport camera](tests/python/compositor_viewport_camera.py) · [render compositor preview](tests/python/render_compositor_preview.py) |
| 声音与打包检查 | [geometry nodes sound waveform](tests/python/geometry_nodes_sound_waveform.py) · [cycles cuda textures](tests/python/cycles_cuda_textures.py) |

资源生成工具：[角色边光](tools/utils/author_endfield_rim_material.py) · [毛发论文拟合](tools/utils/author_deon_trt_paper.py) · [时间抗锯齿](tools/utils/author_compositor_taa.py) · [延迟自动曝光](tools/utils/author_compositor_endfield_auto_exposure.py) · [时空蓝噪声表](tools/utils/generate_eevee_transparency_stbn.mjs)
