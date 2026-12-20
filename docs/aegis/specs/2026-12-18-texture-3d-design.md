# 统一只读 3D 图像纹理节点规格
日期：2026-12-18
状态：已实施，Windows Release 已通过 Vulkan 和 OpenGL 数值测试。

## 范围
- 新增一个 EEVEE 着色器节点，输入归一化 XYZ，输出 Color 与 Alpha。
- 只读采样；支持最近邻/三线性、重复/延伸/裁剪。
- 来源：原生 DDS/KTX2 三维纹理、PNG/EXR 序列或图集、VDB 网格。
- 顶点与片元阶段均可采样；Vulkan/OpenGL 双后端。

## 非范围
- 不做动态写入、跨帧历史、三维场模拟。
- 不改变现有二维 Image Texture 节点的行为。
- 不承诺任意 DDS 压缩格式或任意 VDB 网格类型，unsupported 输入需明确报错。

## 验收
- 同一 XYZ 编码体素从各支持来源读取后，三轴方向一致。
- 最近邻与三线性采样有可重复数值断言。
- 重复、延伸、裁剪边界行为有断言。
- 保存/重开工程后来源和采样参数保持。
- Vulkan/OpenGL 渲染回归退出码为 0。
- Release 独立构建成功，旧版运行时不覆盖。

## 架构边界
- 复用 GPU_texture_create_3d、现有 Volume dense grid 和图像解码基础设施。
- 三维数据资源由材质资源所有者管理；节点只声明采样参数。
- 旧入口保持不变，新增节点不复用不完整的 KTX2 2D Image API。

## 使用与限制
- EEVEE 着色器编辑器 → 添加 → 纹理 → 3D Image Texture。将归一化 XYZ 连接到 Vector，体素中心为 (i + 0.5) / N。
- FILE：DDS 或 KTX2 非数组三维纹理，读取基础层。支持常用 UNORM、半精度、单精度及 BC1–5 UNORM；不支持 BC6/7、Basis、ASTC。
- SEQUENCE：选中有编号的第一张 PNG/EXR，设置连续切片数。ATLAS：指定列和行，从左上角按行读取全部格子。底行 Y=0，首层 Z=0。
- VDB：指定活动网格名称，按活动体素包围盒归一化；标量复制到 RGB。
- 按数据原值读取，不做 sRGB 线性化。GPU 存储为 RGBA16F。每轴最多 2048，最多 16,777,216 个体素，单个源文件最大 512 MiB。错误输入显示粉色并向控制台输出原因。

## 验证记录
- 2026-12-18，独立版本 build_windows_eevee_texture3d_Release/bin/blender.exe，SHA-256 B4791C1FDA53E2DB18534959F04DA3002CAE4F7C124BF2261D5F3864F0A39C8C。
- tests/python/eevee_texture_3d.py：两种后端各 17 次像素断言通过，包含 DDS、原始和 zlib KTX2、PNG 图集、PNG/EXR 序列、两个 VDB 网格、插值和边界、截断 DDS、Alpha 和多帧顶点采样；另验证保存重开。
- tests/python/eevee_material_vertex_field_current.py：两种后端各 20 次像素断言通过。原 d34ae786 程序哈希保持不变。
