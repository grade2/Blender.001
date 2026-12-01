/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_image.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BLI_set.hh"
#include "BLI_string.hh"
#include "DNA_customdata_types.h"
#include "DNA_image_types.h"
#include "DNA_node_types.h"
#include "MEM_guardedalloc.h"
#include "NOD_common.hh"
#include "NOD_shader.h"
#include "NOD_shader_nodes_inline.hh"
#include "NOD_vertex.hh"
#include "RNA_access.hh"
#include "UI_interface_layout.hh"
#include "UI_resources.hh"
#include "node_common.h"
#include "node_shader_util.hh"
#include "node_util.hh"

namespace blender {

bool vertex_node_type_supported(const bke::bNodeType &type)
{
  static constexpr const char *supported[] = {"VertexNodeInput",
                                              "VertexNodeOutput",
                                              "VertexNodeGroup",
                                              "VertexNodeAttribute",
                                              "VertexNodeUVMap",
                                              "VertexNodeTextureSampleLOD",
                                              "VertexNodeGridSample",
                                              "ShaderNodeVectorTransform",
                                              "ShaderNodeMath",
                                              "ShaderNodeVectorMath",
                                              "ShaderNodeValue",
                                              "ShaderNodeRGB",
                                              "FunctionNodeInputVector",
                                              "ShaderNodeCombineXYZ",
                                              "ShaderNodeSeparateXYZ",
                                              "NodeGroupInput",
                                              "NodeGroupOutput",
                                              "NodeReroute",
                                              "NodeFrame"};
  for (const char *idname : supported) {
    if (STREQ(type.idname.c_str(), idname)) {
      return true;
    }
  }
  return false;
}

namespace nodes::vertex {

static bool poll(const bke::bNodeType *, const bNodeTree *tree, const char **hint)
{
  if (tree->type != NTREE_VERTEX) {
    *hint = "Requires a vertex node tree";
    return false;
  }
  return true;
}

static void input_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("Position"_ustr);
  b.add_output<decl::Vector>("Normal"_ustr);
  b.add_output<decl::Vector>("Tangent"_ustr);
  b.add_output<decl::Float>("Handedness"_ustr);
}

static void output_declare(NodeDeclarationBuilder &b)
{
  /* Unlinked channels inherit the mesh. Hiding their unused defaults also makes the inliner
   * preserve folded constants as links, keeping GPUNodeStack::hasinput authoritative. */
  b.add_input<decl::Vector>("Position"_ustr).hide_value();
  b.add_input<decl::Vector>("Normal"_ustr).hide_value();
  b.add_input<decl::Vector>("Tangent"_ustr).hide_value();
  b.add_input<decl::Float>("Handedness"_ustr).default_value(1.0f).hide_value();
}

static int input_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  return GPU_stack_link(mat, node, "node_vertex_input", in, out, GPU_shading_data());
}

static void output_init(bNodeTree *, bNode *node)
{
  node->storage = MEM_new<NodeShaderUVMap>(__func__);
}

static void output_buttons(ui::Layout &layout, bContext *, PointerRNA *ptr)
{
  layout.prop(ptr, "uv_map", ui::ITEM_R_SPLIT_EMPTY_NAME, "UV Map", ICON_GROUP_UVS);
}

static int output_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  const auto *storage = static_cast<NodeShaderUVMap *>(node->storage);
  GPU_material_vertex_tangent_uv_map_set(mat, storage->uv_map);
  float connected[4];
  for (int i = 0; i < 4; i++) {
    connected[i] = in[i].hasinput ? 1.0f : 0.0f;
  }
  GPUNodeLink *result = nullptr;
  if (!GPU_stack_link(mat,
                      node,
                      "node_vertex_output",
                      in,
                      out,
                      GPU_constant(connected),
                      GPU_attribute(mat, CD_TANGENT, storage->uv_map),
                      GPU_shading_data(),
                      &result))
  {
    return 0;
  }
  GPU_material_output_vertex(mat, result);
  return 1;
}

static void attribute_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Color>("Color"_ustr);
  b.add_output<decl::Vector>("Vector"_ustr);
  b.add_output<decl::Float>("Factor"_ustr);
  b.add_output<decl::Float>("Alpha"_ustr);
}

static void attribute_init(bNodeTree *, bNode *node)
{
  node->storage = MEM_new<NodeShaderAttribute>(__func__);
}

static void attribute_buttons(ui::Layout &layout, bContext *, PointerRNA *ptr)
{
  layout.prop(ptr, "attribute_name", ui::ITEM_R_SPLIT_EMPTY_NAME, "Name", ICON_NONE);
}

static int attribute_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  const auto &storage = *static_cast<NodeShaderAttribute *>(node->storage);
  return GPU_stack_link(mat,
                        node,
                        "node_vertex_attribute",
                        in,
                        out,
                        GPU_attribute(mat, CD_AUTO_FROM_NAME, storage.name));
}

static void uv_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::Vector>("UV"_ustr);
}

static int uv_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  const auto &storage = *static_cast<NodeShaderUVMap *>(node->storage);
  return GPU_stack_link(
      mat, node, "node_vertex_uv", in, out, GPU_attribute(mat, CD_AUTO_FROM_NAME, storage.uv_map));
}

static void texture_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Vector>("UV"_ustr);
  b.add_input<decl::Float>("LOD"_ustr).default_value(0.0f).min(0.0f);
  b.add_output<decl::Color>("Color"_ustr);
  b.add_output<decl::Float>("Alpha"_ustr);
}

static void texture_init(bNodeTree *, bNode *node)
{
  auto *storage = MEM_new<NodeTexImage>(__func__);
  BKE_imageuser_default(&storage->iuser);
  storage->interpolation = SHD_INTERP_LINEAR;
  storage->extension = SHD_IMAGE_EXTENSION_REPEAT;
  storage->projection = SHD_PROJ_FLAT;
  node->storage = storage;
}

static void texture_blend_read(bNodeTree &, bNode &node, BlendDataReader &)
{
  auto &storage = *static_cast<NodeTexImage *>(node.storage);
  storage.iuser.scene = nullptr;
}

static void texture_buttons(ui::Layout &layout, bContext *, PointerRNA *ptr)
{
  layout.prop(ptr, "image", ui::ITEM_R_SPLIT_EMPTY_NAME, "Image", ICON_NONE);
}

static int texture_gpu(
    GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  Image *image = reinterpret_cast<Image *>(node->id);
  if (!image || !ELEM(image->source, IMA_SRC_FILE, IMA_SRC_GENERATED)) {
    return false;
  }
  bNode *original = node->runtime->original ? node->runtime->original : node;
  auto *storage = static_cast<NodeTexImage *>(original->storage);
  GPUSamplerState sampler = GPUSamplerState::default_sampler();
  sampler.extend_x = GPU_SAMPLER_EXTEND_MODE_REPEAT;
  sampler.extend_yz = GPU_SAMPLER_EXTEND_MODE_REPEAT;
  sampler.filtering = GPU_SAMPLER_FILTERING_LINEAR | GPU_SAMPLER_FILTERING_MIPMAP;
  return GPU_stack_link(mat,
                        node,
                        "node_vertex_texture_lod",
                        in,
                        out,
                        GPU_image(mat, image, &storage->iuser, sampler));
}

using Error = GPUMaterialFromNodeTreeResult::Error;
using WarningType = GPUMaterialFromNodeTreeResult::WarningType;

/* Reject recursive/missing groups before the inliner walks them. */
static bool validate_structure(const bNodeTree &tree,
                               Set<const bNodeTree *> &path,
                               Set<const bNodeTree *> &checked,
                               Vector<Error> &errors)
{
  if (!path.add(&tree)) {
    errors.append({nullptr, "Recursive vertex node group", WarningType::Error});
    return false;
  }
  tree.ensure_topology_cache();
  if (path.size() > 1 && !tree.nodes_by_type("VertexNodeOutput"_ustr).is_empty()) {
    errors.append({tree.nodes_by_type("VertexNodeOutput"_ustr).first(),
                   "Vertex Output is only allowed in the root tree; groups use Group Output",
                   WarningType::Error});
    return false;
  }
  if (tree.type != NTREE_VERTEX || tree.has_available_link_cycle()) {
    errors.append(
        {nullptr, "Vertex tree has an invalid type or a link cycle", WarningType::Error});
    return false;
  }
  for (const bNode *group : tree.group_nodes()) {
    const bNodeTree *child = reinterpret_cast<const bNodeTree *>(group->id);
    if (!child || (child->id.tag & ID_TAG_MISSING)) {
      errors.append({group, "Vertex node group has no available node tree", WarningType::Error});
      return false;
    }
    child->ensure_topology_cache();
    if (!child->group_output_node()) {
      errors.append({group, "Vertex node group has no active Group Output", WarningType::Error});
      return false;
    }
    if (!checked.contains(child) && !validate_structure(*child, path, checked, errors)) {
      return false;
    }
  }
  path.remove(&tree);
  checked.add(&tree);
  return true;
}

}  // namespace nodes::vertex

Vector<GPUMaterialFromNodeTreeResult::Error> ntreeGPUVertexNodes(const bNodeTree &tree,
                                                                 bNodeTree &localtree,
                                                                 GPUMaterial *mat)
{
  using namespace nodes::vertex;
  Vector<Error> errors;
  Set<const bNodeTree *> path, checked;
  if (!validate_structure(tree, path, checked, errors)) {
    return errors;
  }
  if (tree.nodes_by_type("VertexNodeOutput"_ustr).size() != 1) {
    errors.append({nullptr, "Vertex tree requires exactly one Vertex Output", WarningType::Error});
    return errors;
  }
  nodes::InlineShaderNodeTreeParams params;
  if (!nodes::inline_shader_node_tree(tree, localtree, params)) {
    errors.append({nullptr, "Could not inline vertex node tree", WarningType::Error});
    return errors;
  }
  for (const auto &error : params.r_error_messages) {
    errors.append({error.node, error.message, WarningType(error.type)});
  }
  localtree.ensure_topology_cache();
  bNode *output = nullptr;
  for (bNode *node : localtree.all_nodes()) {
    if (!vertex_node_type_supported(*node->typeinfo) || !node->typeinfo->gpu_fn) {
      errors.append({node->runtime->original,
                     "Node '" + std::string(node->name) + "' is not supported in the vertex stage",
                     WarningType::Error});
    }
    if (STREQ(node->idname, "ShaderNodeVectorTransform")) {
      const auto &storage = *static_cast<NodeShaderVectTransform *>(node->storage);
      if (ELEM(SHD_VECT_TRANSFORM_SPACE_LIGHT, storage.convert_from, storage.convert_to)) {
        errors.append({node->runtime->original,
                       "Light space transforms are not available in the vertex stage",
                       WarningType::Error});
      }
    }
    if (STREQ(node->idname, "VertexNodeTextureSampleLOD")) {
      const Image *image = reinterpret_cast<const Image *>(node->id);
      if (!image || !ELEM(image->source, IMA_SRC_FILE, IMA_SRC_GENERATED)) {
        errors.append({node->runtime->original,
                       "Vertex LOD texture requires a static file or generated image; animated "
                       "and UDIM sources are unsupported",
                       WarningType::Error});
      }
    }
    if (STREQ(node->idname, "VertexNodeOutput")) {
      output = node;
    }
  }
  if (!errors.is_empty() || !output) {
    if (!output) {
      errors.append({nullptr, "Vertex Output was lost while inlining", WarningType::Error});
    }
    return errors;
  }
  bNodeTreeExec *exec = ntreeShaderBeginExecTree(&localtree);
  bool execution_failed = false;
  ntreeExecGPUNodes(exec, mat, output, nullptr, &execution_failed);
  ntreeShaderEndExecTree(exec);
  if (execution_failed || !GPU_material_has_vertex_output(mat)) {
    errors.append({nullptr, "GPU lowering failed for vertex node tree", WarningType::Error});
  }
  return errors;
}

static void grid_sample_declare(nodes::NodeDeclarationBuilder &b)
{
  b.add_input<nodes::decl::Vector>("UV"_ustr);
  b.add_output<nodes::decl::Color>("Value"_ustr);
  b.add_output<nodes::decl::Vector>("Gradient"_ustr);
  b.add_output<nodes::decl::Float>("Valid"_ustr);
}

static int grid_sample_gpu(GPUMaterial *mat, bNode *node, bNodeExecData *, GPUNodeStack *in, GPUNodeStack *out)
{
  GPU_material_flag_set(mat, GPU_MATFLAG_COMPUTE_GRID);
  return GPU_stack_link(mat, node, "node_vertex_grid_sample", in, out, GPU_kernel_globals(), GPU_shading_data());
}

static void bind_rna(bke::bNodeType &type, const char *name)
{
  type.rna_ext.srna = RNA_struct_find(name);
  BLI_assert(type.rna_ext.srna != nullptr);
  RNA_struct_blender_type_set(type.rna_ext.srna, &type);
}

void register_vertex_nodes()
{
  using namespace nodes::vertex;
  static bke::bNodeType input, output, group;
  bke::node_type_base_custom(input, "VertexNodeInput", "Vertex Input", "INPUT", NODE_CLASS_INPUT);
  input.poll = poll;
  input.declare = input_declare;
  input.gpu_fn = input_gpu;
  bind_rna(input, "VertexNodeInput");
  bke::node_register_type(input);

  bke::node_type_base_custom(
      output, "VertexNodeOutput", "Vertex Output", "OUTPUT", NODE_CLASS_OUTPUT);
  output.poll = poll;
  output.declare = output_declare;
  output.gpu_fn = output_gpu;
  output.initfunc = output_init;
  output.draw_buttons = output_buttons;
  bke::node_type_storage(
      output, "NodeShaderUVMap", node_free_standard_storage, node_copy_standard_storage);
  bind_rna(output, "VertexNodeOutput");
  bke::node_register_type(output);

  bke::node_type_base_custom(group, "VertexNodeGroup", "Group", "GROUP", NODE_CLASS_GROUP);
  group.type_legacy = NODE_GROUP;
  group.poll = poll;
  group.poll_instance = node_group_poll_instance;
  group.insert_link = node_insert_link_default;
  group.ui_class = node_group_ui_class;
  group.ui_description_fn = node_group_ui_description;
  group.labelfunc = node_group_label;
  group.declare = nodes::node_group_declare;
  bind_rna(group, "VertexNodeGroup");
  bke::node_register_type(group);

  static bke::bNodeType grid_sample;
  bke::node_type_base_custom(grid_sample, "VertexNodeGridSample", "Sample Compute Grid", "GRID_SAMPLE", NODE_CLASS_INPUT);
  grid_sample.poll = poll;
  grid_sample.declare = grid_sample_declare;
  grid_sample.gpu_fn = grid_sample_gpu;
  bind_rna(grid_sample, "VertexNodeGridSample");
  bke::node_register_type(grid_sample);

  static bke::bNodeType attribute, uv, texture;
  bke::node_type_base_custom(
      attribute, "VertexNodeAttribute", "Named Attribute", "ATTRIBUTE", NODE_CLASS_INPUT);
  attribute.poll = poll;
  attribute.declare = attribute_declare;
  attribute.initfunc = attribute_init;
  attribute.draw_buttons = attribute_buttons;
  attribute.gpu_fn = attribute_gpu;
  bke::node_type_storage(
      attribute, "NodeShaderAttribute", node_free_standard_storage, node_copy_standard_storage);
  bind_rna(attribute, "VertexNodeAttribute");
  bke::node_register_type(attribute);

  bke::node_type_base_custom(uv, "VertexNodeUVMap", "UV Map", "UV_MAP", NODE_CLASS_INPUT);
  uv.poll = poll;
  uv.declare = uv_declare;
  uv.initfunc = output_init;
  uv.draw_buttons = output_buttons;
  uv.gpu_fn = uv_gpu;
  bke::node_type_storage(
      uv, "NodeShaderUVMap", node_free_standard_storage, node_copy_standard_storage);
  bind_rna(uv, "VertexNodeUVMap");
  bke::node_register_type(uv);

  bke::node_type_base_custom(texture,
                             "VertexNodeTextureSampleLOD",
                             "Image Texture LOD",
                             "TEXTURE_SAMPLE_LOD",
                             NODE_CLASS_TEXTURE);
  texture.poll = poll;
  texture.declare = texture_declare;
  texture.initfunc = texture_init;
  texture.blend_data_read_storage_content = texture_blend_read;
  texture.draw_buttons = texture_buttons;
  texture.gpu_fn = texture_gpu;
  bke::node_type_storage(
      texture, "NodeTexImage", node_free_standard_storage, node_copy_standard_storage);
  bind_rna(texture, "VertexNodeTextureSampleLOD");
  bke::node_register_type(texture);
}

}  // namespace blender
