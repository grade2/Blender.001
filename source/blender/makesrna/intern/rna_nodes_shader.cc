/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup RNA
 */

#include "BLT_translation.hh"

#include "BKE_node.hh"

#include "NOD_instance_stencil.hh"

#include "RNA_enum_types.hh"

#include "UI_interface_c.hh"

#include "rna_internal.hh"
#include "rna_nodetree_common.hh"

namespace blender {

static const EnumPropertyItem rna_enum_mapping_type_items_data[] = {
    {NODE_MAPPING_TYPE_POINT, "POINT", 0, "Point", "Transform a point"},
    {NODE_MAPPING_TYPE_TEXTURE,
     "TEXTURE",
     0,
     "Texture",
     "Transform a texture by inverse mapping the texture coordinate"},
    {NODE_MAPPING_TYPE_VECTOR,
     "VECTOR",
     0,
     "Vector",
     "Transform a direction vector (Location is ignored)"},
    {NODE_MAPPING_TYPE_NORMAL,
     "NORMAL",
     0,
     "Normal",
     "Transform a unit normal vector (Location is ignored)"},
};

const Span<EnumPropertyItem> rna_enum_mapping_type_items = rna_enum_mapping_type_items_data;

static const EnumPropertyItem rna_enum_vector_rotate_type_items[] = {
    {NODE_VECTOR_ROTATE_TYPE_AXIS,
     "AXIS_ANGLE",
     0,
     "Axis Angle",
     "Rotate a point using axis angle"},
    {NODE_VECTOR_ROTATE_TYPE_AXIS_X, "X_AXIS", 0, "X Axis", "Rotate a point using X axis"},
    {NODE_VECTOR_ROTATE_TYPE_AXIS_Y, "Y_AXIS", 0, "Y Axis", "Rotate a point using Y axis"},
    {NODE_VECTOR_ROTATE_TYPE_AXIS_Z, "Z_AXIS", 0, "Z Axis", "Rotate a point using Z axis"},
    {NODE_VECTOR_ROTATE_TYPE_EULER_XYZ, "EULER_XYZ", 0, "Euler", "Rotate a point using XYZ order"},
};

static const EnumPropertyItem rna_enum_node_vec_math_items_data[] = {
    {NODE_VECTOR_MATH_ADD, "ADD", 0, "Add", "A + B"},
    {NODE_VECTOR_MATH_SUBTRACT, "SUBTRACT", 0, "Subtract", "A - B"},
    {NODE_VECTOR_MATH_MULTIPLY, "MULTIPLY", 0, "Multiply", "Entry-wise multiply"},
    {NODE_VECTOR_MATH_DIVIDE, "DIVIDE", 0, "Divide", "Entry-wise divide"},
    {NODE_VECTOR_MATH_MULTIPLY_ADD, "MULTIPLY_ADD", 0, "Multiply Add", "A * B + C"},
    RNA_ENUM_ITEM_SEPR,
    {NODE_VECTOR_MATH_CROSS_PRODUCT, "CROSS_PRODUCT", 0, "Cross Product", "A cross B"},
    {NODE_VECTOR_MATH_PROJECT, "PROJECT", 0, "Project", "Project A onto B"},
    {NODE_VECTOR_MATH_REFLECT,
     "REFLECT",
     0,
     "Reflect",
     "Reflect A around the normal B. B does not need to be normalized."},
    {NODE_VECTOR_MATH_REFRACT,
     "REFRACT",
     0,
     "Refract",
     "For a given incident vector A, surface normal B and ratio of indices of refraction, Ior, "
     "refract returns the refraction vector, R"},
    {NODE_VECTOR_MATH_FACEFORWARD,
     "FACEFORWARD",
     0,
     "Faceforward",
     "Orients a vector A to point away from a surface B as defined by its normal C. "
     "Returns (dot(B, C) < 0) ? A : -A"},
    {NODE_VECTOR_MATH_DOT_PRODUCT, "DOT_PRODUCT", 0, "Dot Product", "A dot B"},
    RNA_ENUM_ITEM_SEPR,
    {NODE_VECTOR_MATH_DISTANCE, "DISTANCE", 0, "Distance", "Distance between A and B"},
    {NODE_VECTOR_MATH_LENGTH, "LENGTH", 0, "Length", "Length of A"},
    {NODE_VECTOR_MATH_SCALE, "SCALE", 0, "Scale", "A multiplied by Scale"},
    {NODE_VECTOR_MATH_NORMALIZE, "NORMALIZE", 0, "Normalize", "Normalize A"},
    RNA_ENUM_ITEM_SEPR,
    {NODE_VECTOR_MATH_ABSOLUTE, "ABSOLUTE", 0, "Absolute", "Entry-wise absolute"},
    {NODE_VECTOR_MATH_POWER, "POWER", 0, "Power", "Entry-wise power"},
    {NODE_VECTOR_MATH_SIGN, "SIGN", 0, "Sign", "Entry-wise sign"},
    {NODE_VECTOR_MATH_MINIMUM, "MINIMUM", 0, "Minimum", "Entry-wise minimum"},
    {NODE_VECTOR_MATH_MAXIMUM, "MAXIMUM", 0, "Maximum", "Entry-wise maximum"},
    {NODE_VECTOR_MATH_ROUND,
     "ROUND",
     0,
     "Round",
     "Entry-wise round to the nearest integer. Round upward if the fraction part is 0.5"},
    {NODE_VECTOR_MATH_FLOOR, "FLOOR", 0, "Floor", "Entry-wise floor"},
    {NODE_VECTOR_MATH_CEIL, "CEIL", 0, "Ceil", "Entry-wise ceil"},
    {NODE_VECTOR_MATH_FRACTION, "FRACTION", 0, "Fraction", "The fraction part of A entry-wise"},
    {NODE_VECTOR_MATH_MODULO, "MODULO", 0, "Modulo", "Entry-wise modulo using fmod(A,B)"},
    {NODE_VECTOR_MATH_WRAP, "WRAP", 0, "Wrap", "Entry-wise wrap(A,B)"},
    {NODE_VECTOR_MATH_SNAP,
     "SNAP",
     0,
     "Snap",
     "Round A to the largest integer multiple of B less than or equal A"},
    RNA_ENUM_ITEM_SEPR,
    {NODE_VECTOR_MATH_SINE, "SINE", 0, "Sine", "Entry-wise sin(A)"},
    {NODE_VECTOR_MATH_COSINE, "COSINE", 0, "Cosine", "Entry-wise cos(A)"},
    {NODE_VECTOR_MATH_TANGENT, "TANGENT", 0, "Tangent", "Entry-wise tan(A)"},
};

const Span<EnumPropertyItem> rna_enum_node_vec_math_items = rna_enum_node_vec_math_items_data;

static const EnumPropertyItem rna_enum_node_map_range_items_data[] = {
    {NODE_MAP_RANGE_LINEAR,
     "LINEAR",
     0,
     "Linear",
     "Linear interpolation between From Min and From Max values"},
    {NODE_MAP_RANGE_STEPPED,
     "STEPPED",
     0,
     "Stepped Linear",
     "Stepped linear interpolation between From Min and From Max values"},
    {NODE_MAP_RANGE_SMOOTHSTEP,
     "SMOOTHSTEP",
     0,
     "Smooth Step",
     "Smooth Hermite edge interpolation between From Min and From Max values"},
    {NODE_MAP_RANGE_SMOOTHERSTEP,
     "SMOOTHERSTEP",
     0,
     "Smoother Step",
     "Smoother Hermite edge interpolation between From Min and From Max values"},
};

const Span<EnumPropertyItem> rna_enum_node_map_range_items = rna_enum_node_map_range_items_data;

static const EnumPropertyItem rna_enum_node_clamp_items_data[] = {
    {NODE_CLAMP_MINMAX, "MINMAX", 0, "Min Max", "Constrain value between min and max"},
    {NODE_CLAMP_RANGE,
     "RANGE",
     0,
     "Range",
     "Constrain value between min and max, swapping arguments when min > max"},
};

const Span<EnumPropertyItem> rna_enum_node_clamp_items = rna_enum_node_clamp_items_data;

static const EnumPropertyItem rna_enum_node_tex_dimensions_items[] = {
    {1, "1D", 0, "1D", "Use the scalar value W as input"},
    {2, "2D", 0, "2D", "Use the 2D vector (X, Y) as input. The Z component is ignored."},
    {3, "3D", 0, "3D", "Use the 3D vector (X, Y, Z) as input"},
    {4, "4D", 0, "4D", "Use the 4D vector (X, Y, Z, W) as input"},
};

static const EnumPropertyItem rna_enum_mix_data_type_items[] = {
    {SOCK_FLOAT, "FLOAT", ICON_NODE_SOCKET_FLOAT, "Float", ""},
    {SOCK_VECTOR, "VECTOR", ICON_NODE_SOCKET_VECTOR, "Vector", ""},
    {SOCK_RGBA, "RGBA", ICON_NODE_SOCKET_RGBA, "Color", ""},
    {SOCK_ROTATION, "ROTATION", ICON_NODE_SOCKET_ROTATION, "Rotation", ""},
};

static const EnumPropertyItem rna_enum_shader_attribute_type_items[] = {
    {SHD_ATTRIBUTE_GEOMETRY,
     "GEOMETRY",
     0,
     "Geometry",
     "The attribute is associated with the object geometry, and its value "
     "varies from vertex to vertex, or within the object volume"},
    {SHD_ATTRIBUTE_OBJECT,
     "OBJECT",
     0,
     "Object",
     "The attribute is associated with the object or mesh data-block itself, "
     "and its value is uniform"},
    {SHD_ATTRIBUTE_INSTANCER,
     "INSTANCER",
     0,
     "Instancer",
     "The attribute is associated with the instancer particle system or object, "
     "falling back to the Object mode if the attribute isn't found, or the object "
     "is not instanced"},
    {SHD_ATTRIBUTE_VIEW_LAYER,
     "VIEW_LAYER",
     0,
     "View Layer",
     "The attribute is associated with the View Layer, Scene or World that is being rendered"},
    {SHD_ATTRIBUTE_LIGHT,
     "LIGHT",
     0,
     "Light",
     "The attribute is associated with the Light that is being rendered"},
    {SHD_ATTRIBUTE_SHAPE_KEY,
     "SHAPE_KEY",
     0,
     "Shape Key",
     "Read the unmasked, unit-weight local displacement (Vector) and slider value (Factor) "
     "of a relative mesh shape key in EEVEE"},
};

static const EnumPropertyItem rna_enum_shader_vect_transform_space_items[] = {
    {SHD_VECT_TRANSFORM_SPACE_WORLD, "WORLD", 0, "World", ""},
    {SHD_VECT_TRANSFORM_SPACE_OBJECT, "OBJECT", 0, "Object", ""},
    {SHD_VECT_TRANSFORM_SPACE_CAMERA, "CAMERA", 0, "Camera", ""},
    {SHD_VECT_TRANSFORM_SPACE_LIGHT, "LIGHT", 0, "Light", ""},
};

}  // namespace blender

#ifdef RNA_RUNTIME

#  include "DNA_light_types.h"
#  include "DNA_object_types.h"
#  include "DNA_space_types.h"
#  include "DNA_text_types.h"

#  include "BKE_image.hh"
#  include "BKE_lib_id.hh"

#  include "DEG_depsgraph_query.hh"

#  include "NOD_shader_raycast.hh"

#  include "RE_engine.h"

namespace blender {

using nodes::RaycastSampleAttributeItemsAccessor;

static void rna_ShaderNodeBoneInfo_armature_set(PointerRNA *ptr,
                                                PointerRNA value,
                                                ReportList * /*reports*/)
{
  bNode &node = *ptr->data_as<bNode>();
  ID *armature = static_cast<ID *>(value.data);
  if (armature == node.id) {
    return;
  }
  /* Python assignments bypass the UI poll. */
  if (armature && (!rna_Armature_object_poll(ptr, value) ||
                   (ptr->has_owner_id() && !BKE_id_can_use_id(*ptr->owner_id, *armature))))
  {
    return;
  }

  id_us_min(node.id);
  node.id = armature;
  id_us_plus(node.id);
}

static bool rna_ShaderNodeWorldSunDirection_object_poll(PointerRNA * /*ptr*/, PointerRNA value)
{
  const Object *object = value.data_as<Object>();
  return object && object->type == OB_LAMP && object->data &&
         id_cast<const Light *>(object->data)->type == LA_SUN;
}

static void rna_InstanceOutput_back_faces_only_set(PointerRNA *ptr, bool value)
{
  bNode &node = *ptr->data_as<bNode>();
  if (value) {
    node.custom1 &= ~nodes::instance_stencil::cull_back;
    node.custom1 |= SHD_INSTANCE_OUTPUT_BACK_FACES_ONLY;
  }
  else {
    node.custom1 &= ~SHD_INSTANCE_OUTPUT_BACK_FACES_ONLY;
  }
}

static int rna_InstanceOutput_queue_get(PointerRNA *ptr)
{
  return int(ptr->data_as<bNode>()->custom4);
}

static void rna_InstanceOutput_queue_set(PointerRNA *ptr, int value)
{
  ptr->data_as<bNode>()->custom4 = float(std::clamp(value, 0, 255));
}

static int rna_InstanceOutput_stencil_reference_get(PointerRNA *ptr)
{
  return nodes::instance_stencil::reference(ptr->data_as<bNode>()->custom1);
}

static void rna_InstanceOutput_stencil_reference_set(PointerRNA *ptr, int value)
{
  using namespace nodes::instance_stencil;
  bNode &node = *ptr->data_as<bNode>();
  node.custom1 = (node.custom1 & ~reference_mask) | (std::clamp(value, 1, 255) << reference_shift);
}

static void rna_Node_tex_image_update(Main *bmain, Scene * /*scene*/, PointerRNA *ptr)
{
  bNodeTree *ntree = reinterpret_cast<bNodeTree *>(ptr->owner_id);
  bNode *node = ptr->data_as<bNode>();

  /* Image and environment texture nodes store the image user at the same offset. */
  NodeTexImage *storage = static_cast<NodeTexImage *>(node->storage);
  BKE_image_signal(bmain, id_cast<Image *>(node->id), &storage->iuser, IMA_SIGNAL_USER_NEW_IMAGE);

  BKE_ntree_update_tag_node_property(ntree, node);
  BKE_main_ensure_invariants(*bmain, ntree->id);
  DEG_relations_tag_update(bmain);
  WM_main_add_notifier(NC_IMAGE, nullptr);
}

static Span<EnumPropertyItem> rna_ShaderNodeMix_data_type_itemf(bContext * /*C*/,
                                                                PointerRNA *ptr,
                                                                PropertyRNA * /*prop*/,
                                                                Vector<EnumPropertyItem> &r_items)
{
  const auto rotation_supported_mix = [&](const EnumPropertyItem *item) -> bool {
    const eNodeSocketDatatype data_type = eNodeSocketDatatype(item->value);
    if (data_type == SOCK_ROTATION) {
      const bNodeTree *tree = reinterpret_cast<const bNodeTree *>(ptr->owner_id);
      if (ELEM(tree->type, NTREE_GEOMETRY, NTREE_COMPOSIT)) {
        return true;
      }
    }
    return ELEM(data_type, SOCK_FLOAT, SOCK_VECTOR, SOCK_RGBA);
  };

  return itemf_function_check(rna_enum_mix_data_type_items, rotation_supported_mix, r_items);
}

static void rna_ShaderNodeTexIES_mode_set(PointerRNA *ptr, int value)
{
  bNode *node = ptr->data_as<bNode>();
  NodeShaderTexIES *nss = static_cast<NodeShaderTexIES *>(node->storage);

  if (nss->mode != value) {
    nss->mode = value;
    nss->filepath[0] = '\0';

    /* replace text datablock by filepath */
    if (node->id) {
      Text *text = reinterpret_cast<Text *>(node->id);

      if (value == NODE_IES_EXTERNAL && text->filepath) {
        STRNCPY(nss->filepath, text->filepath);
        BLI_path_abs(nss->filepath, ID_BLEND_PATH_FROM_GLOBAL(&text->id));
        BLI_path_rel(nss->filepath, ID_BLEND_PATH_FROM_GLOBAL(ptr->owner_id));
      }

      id_us_min(node->id);
      node->id = nullptr;
    }
  }
}

static void rna_ShaderNodeScript_mode_set(PointerRNA *ptr, int value)
{
  bNode *node = ptr->data_as<bNode>();
  NodeShaderScript *nss = static_cast<NodeShaderScript *>(node->storage);

  if (nss->mode != value) {
    nss->mode = value;
    nss->filepath[0] = '\0';
    nss->flag &= ~NODE_SCRIPT_AUTO_UPDATE;

    /* replace text data-block by filepath */
    if (node->id) {
      Text *text = reinterpret_cast<Text *>(node->id);

      if (value == NODE_SCRIPT_EXTERNAL && text->filepath) {
        STRNCPY(nss->filepath, text->filepath);
        BLI_path_abs(nss->filepath, ID_BLEND_PATH_FROM_GLOBAL(&text->id));
        BLI_path_rel(nss->filepath, ID_BLEND_PATH_FROM_GLOBAL(ptr->owner_id));
      }

      id_us_min(node->id);
      node->id = nullptr;
    }

    /* remove any bytecode */
    if (nss->bytecode) {
      MEM_delete(nss->bytecode);
      nss->bytecode = nullptr;
    }

    nss->bytecode_hash[0] = '\0';
  }
}

static void rna_ShaderNodeScript_bytecode_get(PointerRNA *ptr, char *value)
{
  bNode *node = ptr->data_as<bNode>();
  NodeShaderScript *nss = static_cast<NodeShaderScript *>(node->storage);

  strcpy(value, (nss->bytecode) ? nss->bytecode : "");
}

static int rna_ShaderNodeScript_bytecode_length(PointerRNA *ptr)
{
  bNode *node = ptr->data_as<bNode>();
  NodeShaderScript *nss = static_cast<NodeShaderScript *>(node->storage);

  return (nss->bytecode) ? strlen(nss->bytecode) : 0;
}

static void rna_ShaderNodeScript_bytecode_set(PointerRNA *ptr, const char *value)
{
  bNode *node = ptr->data_as<bNode>();
  NodeShaderScript *nss = static_cast<NodeShaderScript *>(node->storage);

  if (nss->bytecode) {
    MEM_delete(nss->bytecode);
  }

  if (value && value[0]) {
    nss->bytecode = BLI_strdup(value);
  }
  else {
    nss->bytecode = nullptr;
  }
}

static void rna_ShaderNodeScript_update(Main *bmain, Scene *scene, PointerRNA *ptr)
{
  bNodeTree *ntree = reinterpret_cast<bNodeTree *>(ptr->owner_id);
  bNode *node = ptr->data_as<bNode>();
  RenderEngineType *engine_type = (scene != nullptr) ? RE_engines_find(scene->r.engine) : nullptr;

  if (engine_type && engine_type->update_script_node) {
    /* auto update node */
    RenderEngine *engine = RE_engine_create(engine_type);
    engine_type->update_script_node(engine, ntree, node);
    RE_engine_free(engine);
  }

  BKE_ntree_update_tag_node_property(ntree, node);
  BKE_main_ensure_invariants(*bmain, ntree->id);
}

static void rna_ShaderNode_is_active_output_set(PointerRNA *ptr, bool value)
{
  bNodeTree *ntree = reinterpret_cast<bNodeTree *>(ptr->owner_id);
  bNode *node = ptr->data_as<bNode>();
  if (value) {
    /* If this node becomes the active output, the others of the same type can't be the active
     * output anymore. */
    for (bNode *other_node : ntree->all_nodes()) {
      if (other_node->type_legacy == node->type_legacy) {
        other_node->flag &= ~NODE_DO_OUTPUT;
      }
    }
    node->flag |= NODE_DO_OUTPUT;
  }
  else {
    node->flag &= ~NODE_DO_OUTPUT;
  }
}

static Span<EnumPropertyItem> rna_NodeRaycastSampleAttributeItem_data_type_itemf(
    bContext * /*C*/,
    PointerRNA * /*ptr*/,
    PropertyRNA * /*prop*/,
    Vector<EnumPropertyItem> &r_items)
{
  /* See #attribute_type_type_with_socket_fn. */
  return itemf_function_check(
      rna_enum_attribute_type_items,
      [](const EnumPropertyItem *item) {
        return ELEM(item->value, CD_PROP_FLOAT, CD_PROP_FLOAT3, CD_PROP_COLOR);
      },
      r_items);
}

static Span<EnumPropertyItem> rna_NodeShaderAttribute_type_itemf(bContext *C,
                                                                 PointerRNA * /*ptr*/,
                                                                 PropertyRNA * /*prop*/,
                                                                 Vector<EnumPropertyItem> &r_items)
{
  if (C == nullptr) {
    return rna_enum_shader_attribute_type_items;
  }

  Scene *scene = CTX_data_scene(C);
  SpaceNode *space_node = CTX_wm_space_node(C);

  if (scene == nullptr || space_node == nullptr) {
    return rna_enum_shader_attribute_type_items;
  }

  bool supports_light_attributes = !STREQ(CTX_data_scene(C)->r.engine, RE_engine_id_CYCLES) &&
                                   CTX_wm_space_node(C)->shaderfrom == SNODE_SHADER_OBJECT;
  return itemf_function_check(
      rna_enum_shader_attribute_type_items,
      [&](const EnumPropertyItem *item) {
        return supports_light_attributes ||
               !ELEM(item->value, SHD_ATTRIBUTE_LIGHT, SHD_ATTRIBUTE_SHAPE_KEY);
      },
      r_items);
}

static Span<EnumPropertyItem> rna_NodeShaderVectTransform_space_itemf(
    bContext *C, PointerRNA * /*ptr*/, PropertyRNA * /*prop*/, Vector<EnumPropertyItem> &r_items)
{
  if (C == nullptr) {
    return rna_enum_shader_vect_transform_space_items;
  }

  Scene *scene = CTX_data_scene(C);
  SpaceNode *space_node = CTX_wm_space_node(C);

  if (scene == nullptr || space_node == nullptr) {
    return rna_enum_shader_vect_transform_space_items;
  }

  bool supports_light_transform = !STREQ(CTX_data_scene(C)->r.engine, RE_engine_id_CYCLES) &&
                                  CTX_wm_space_node(C)->shaderfrom == SNODE_SHADER_OBJECT;
  return itemf_function_check(
      rna_enum_shader_vect_transform_space_items,
      [&](const EnumPropertyItem *item) {
        return supports_light_transform || item->value != SHD_VECT_TRANSFORM_SPACE_LIGHT;
      },
      r_items);
}

}  // namespace blender

#else

namespace blender {

static const EnumPropertyItem node_metallic_distribution_items[] = {
    {SHD_GLOSSY_BECKMANN, "BECKMANN", 0, "Beckmann", ""},
    {SHD_GLOSSY_GGX, "GGX", 0, "GGX", ""},
    {SHD_GLOSSY_MULTI_GGX,
     "MULTI_GGX",
     0,
     "Multiscatter GGX",
     "GGX with additional correction to account for multiple scattering, preserve energy and "
     "prevent unexpected darkening at high roughness"},
};

static const EnumPropertyItem node_metallic_fresnel_type_items[] = {
    {SHD_PHYSICAL_CONDUCTOR,
     "PHYSICAL_CONDUCTOR",
     0,
     "Physical Conductor",
     "Fresnel conductor based on the complex refractive index per color channel"},
    {SHD_CONDUCTOR_F82,
     "F82",
     0,
     "F82 Tint",
     "An approximation of the Fresnel conductor curve based on the colors at perpendicular and "
     "near-grazing (roughly 82°) angles"},
};

static const EnumPropertyItem node_glossy_items[] = {
    {SHD_GLOSSY_BECKMANN, "BECKMANN", 0, "Beckmann", ""},
    {SHD_GLOSSY_GGX, "GGX", 0, "GGX", ""},
    {SHD_GLOSSY_ASHIKHMIN_SHIRLEY, "ASHIKHMIN_SHIRLEY", 0, "Ashikhmin-Shirley", ""},
    {SHD_GLOSSY_MULTI_GGX,
     "MULTI_GGX",
     0,
     "Multiscatter GGX",
     "GGX with additional correction to account for multiple scattering, preserve energy and "
     "prevent unexpected darkening at high roughness"},
};

static const EnumPropertyItem node_glass_items[] = {
    {SHD_GLOSSY_BECKMANN, "BECKMANN", 0, "Beckmann", ""},
    {SHD_GLOSSY_GGX, "GGX", 0, "GGX", ""},
    {SHD_GLOSSY_MULTI_GGX,
     "MULTI_GGX",
     0,
     "Multiscatter GGX",
     "GGX with additional correction to account for multiple scattering, preserve energy and "
     "prevent unexpected darkening at high roughness"},
};

static const EnumPropertyItem node_refraction_items[] = {
    {SHD_GLOSSY_BECKMANN, "BECKMANN", 0, "Beckmann", ""},
    {SHD_GLOSSY_GGX, "GGX", 0, "GGX", ""},
};

static const EnumPropertyItem node_sheen_items[] = {
    {SHD_SHEEN_ASHIKHMIN, "ASHIKHMIN", 0, "Ashikhmin", "Classic Ashikhmin velvet (legacy model)"},
    {SHD_SHEEN_MICROFIBER,
     "MICROFIBER",
     0,
     "Microfiber",
     "Microflake-based model of multiple scattering between normal-oriented fibers"},
};

static const EnumPropertyItem node_toon_items[] = {
    {SHD_TOON_DIFFUSE, "DIFFUSE", 0, "Diffuse", "Use diffuse BSDF"},
    {SHD_TOON_GLOSSY, "GLOSSY", 0, "Glossy", "Use glossy BSDF"},
};

static const EnumPropertyItem node_hair_items[] = {
    {SHD_HAIR_REFLECTION,
     "Reflection",
     0,
     "Reflection",
     "The light that bounces off the surface of the hair"},
    {SHD_HAIR_TRANSMISSION,
     "Transmission",
     0,
     "Transmission",
     "The light that passes through the hair and exits on the other side"},
};

static const EnumPropertyItem node_principled_hair_model_items[] = {
    {SHD_PRINCIPLED_HAIR_CHIANG,
     "CHIANG",
     0,
     "Chiang",
     "Near-field hair scattering model by Chiang et al. 2016, suitable for close-up looks, but is "
     "more noisy when viewing from a distance."},
    {SHD_PRINCIPLED_HAIR_HUANG,
     "HUANG",
     0,
     "Huang",
     "Multi-scale hair scattering model by Huang et al. 2022, suitable for viewing both up close "
     "and from a distance, supports elliptical cross-sections and has more precise highlight in "
     "forward scattering directions."},
};

static const EnumPropertyItem node_principled_hair_parametrization_items[] = {
    {SHD_PRINCIPLED_HAIR_DIRECT_ABSORPTION,
     "ABSORPTION",
     0,
     "Absorption Coefficient",
     "Directly set the absorption coefficient \"sigma_a\" (this is not the most intuitive way to "
     "color hair)"},
    {SHD_PRINCIPLED_HAIR_PIGMENT_CONCENTRATION,
     "MELANIN",
     0,
     "Melanin Concentration",
     "Define the melanin concentrations below to get the most realistic-looking hair (you can get "
     "the concentrations for different types of hair online)"},
    {SHD_PRINCIPLED_HAIR_REFLECTANCE,
     "COLOR",
     0,
     "Direct Coloring",
     "Choose the color of your preference, and the shader will approximate the absorption "
     "coefficient to render lookalike hair"},
};

static const EnumPropertyItem node_script_mode_items[] = {
    {NODE_SCRIPT_INTERNAL, "INTERNAL", 0, "Internal", "Use internal text data-block"},
    {NODE_SCRIPT_EXTERNAL, "EXTERNAL", 0, "External", "Use external .osl or .oso file"},
};

static const EnumPropertyItem node_ies_mode_items[] = {
    {NODE_IES_INTERNAL, "INTERNAL", 0, "Internal", "Use internal text data-block"},
    {NODE_IES_EXTERNAL, "EXTERNAL", 0, "External", "Use external .ies file"},
};

static const EnumPropertyItem node_principled_distribution_items[] = {
    {SHD_GLOSSY_GGX, "GGX", 0, "GGX", ""},
    {SHD_GLOSSY_MULTI_GGX,
     "MULTI_GGX",
     0,
     "Multiscatter GGX",
     "GGX with additional correction to account for multiple scattering, preserve energy and "
     "prevent unexpected darkening at high roughness"},
};

static const EnumPropertyItem node_light_evaluation_mode_items[] = {
    {SHD_LIGHT_EVAL_DIFFUSE, "DIFFUSE", 0, "Diffuse", ""},
    {SHD_LIGHT_EVAL_GLOSSY, "GLOSSY", 0, "Glossy", ""},
};

static const EnumPropertyItem node_subsurface_method_items[] = {
    {SHD_SUBSURFACE_BURLEY,
     "BURLEY",
     0,
     "Christensen-Burley",
     "Approximation to physically based volume scattering"},
    {SHD_SUBSURFACE_RANDOM_WALK,
     "RANDOM_WALK",
     0,
     "Random Walk",
     "Volumetric approximation to physically based volume scattering, using the scattering radius "
     "as specified"},
    {SHD_SUBSURFACE_RANDOM_WALK_SKIN,
     "RANDOM_WALK_SKIN",
     0,
     "Random Walk (Skin)",
     "Volumetric approximation to physically based volume scattering, with scattering radius "
     "automatically adjusted to match color textures. Designed for skin shading."},
    {SHD_SUBSURFACE_RANDOM_WALK_LEGACY,
     "RANDOM_WALK_LEGACY",
     0,
     "Random Walk (Legacy)",
     "Volumetric approximation to physically based volume scattering, using the scattering radius "
     "as specified"}};

static const EnumPropertyItem node_scatter_phase_items[] = {
    {SHD_PHASE_HENYEY_GREENSTEIN,
     "HENYEY_GREENSTEIN",
     0,
     "Henyey-Greenstein",
     "Henyey-Greenstein, default phase function for the scattering of light"},
    {SHD_PHASE_FOURNIER_FORAND,
     "FOURNIER_FORAND",
     0,
     "Fournier-Forand",
     "Fournier-Forand phase function, used for the scattering of light in underwater "
     "environments"},
    {SHD_PHASE_DRAINE,
     "DRAINE",
     0,
     "Draine",
     "Draine phase functions, mostly used for the scattering of light in interstellar dust"},
    {SHD_PHASE_RAYLEIGH,
     "RAYLEIGH",
     0,
     "Rayleigh",
     "Rayleigh phase function, mostly used for particles smaller than the wavelength of light, "
     "such as scattering of sunlight in earth's atmosphere"},
    {SHD_PHASE_MIE,
     "MIE",
     0,
     "Mie",
     "Approximation of Mie scattering in water droplets, used for scattering in clouds and fog"},
};

static void def_clamp(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("clamp_type")
      .sdna("custom1")
      .items(rna_enum_node_clamp_items)
      .label("Clamp Type")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_map_range(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem rna_enum_data_type_items[] = {
      {CD_PROP_FLOAT, "FLOAT", ICON_NODE_SOCKET_FLOAT, "Float", "Floating-point value"},
      {CD_PROP_FLOAT3,
       "FLOAT_VECTOR",
       ICON_NODE_SOCKET_VECTOR,
       "Vector",
       "3D vector with floating-point values"},
  };

  srna.sdna_from("NodeMapRange", "storage");

  srna.add_bool("clamp")
      .sdna("clamp", 1)
      .label("Clamp")
      .description("Clamp the result to the target range [To Min, To Max]")
      .default_value(true)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("interpolation_type")
      .sdna("interpolation_type")
      .items(rna_enum_node_map_range_items)
      .label("Interpolation Type")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");

  srna.add_enum("data_type")
      .sdna_bitflag("data_type")
      .items(rna_enum_data_type_items)
      .label("Data Type")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_sh_mix(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem rna_enum_mix_mode_items[] = {
      {NODE_MIX_MODE_UNIFORM, "UNIFORM", 0, "Uniform", "Use a single factor for all components"},
      {NODE_MIX_MODE_NON_UNIFORM, "NON_UNIFORM", 0, "Non-Uniform", "Per component factor"},
  };

  srna.sdna_from("NodeShaderMix", "storage");

  srna.add_enum("data_type")
      .funcs(nullptr, nullptr, "rna_ShaderNodeMix_data_type_itemf")
      .items(rna_enum_mix_data_type_items)
      .default_value(SOCK_FLOAT)
      .label("Data Type")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");

  srna.add_enum("factor_mode")
      .items(rna_enum_mix_mode_items)
      .default_value(NODE_MIX_MODE_UNIFORM)
      .label("Factor Mode")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");

  srna.add_enum("blend_type")
      .sdna("blend_type")
      .items(rna_enum_ramp_blend_items)
      .label("Blending Mode")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("clamp_factor")
      .sdna("clamp_factor", 1)
      .default_value(true)
      .label("Clamp Factor")
      .description("Clamp the factor to [0,1] range")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("clamp_result")
      .sdna("clamp_result", 1)
      .label("Clamp Result")
      .description("Clamp the result to [0,1] range")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_vector_math(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("operation")
      .sdna("custom1")
      .items(rna_enum_node_vec_math_items)
      .label("Operation")
      .translation_context(BLT_I18NCONTEXT_ID_NODETREE)
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update")
      .animatable(false);
}

static void def_vector_curve(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("mapping")
      .sdna("storage")
      .struct_type("CurveMapping")
      .label("Mapping")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_float_curve(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("mapping")
      .sdna("storage")
      .struct_type("CurveMapping")
      .label("Mapping")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_output(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_bool("is_active_output")
      .sdna("flag", NODE_DO_OUTPUT)
      .label("Active Output")
      .description("True if this node is used as the active output")
      .funcs(nullptr, "rna_ShaderNode_is_active_output_set")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("target")
      .sdna("custom1")
      .items(prop_shader_output_target_items)
      .label("Target")
      .description("Which renderer and viewport shading types to use the shaders for")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_output_linestyle(BlenderRNA *brna, rna::StructBuilder srna)
{
  def_sh_output(brna, srna);
  def_mix_rgb(brna, srna);
}

static void def_sh_mapping(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("vector_type")
      .sdna("custom1")
      .items(rna_enum_mapping_type_items)
      .label("Type")
      .description("Type of vector that the mapping transforms")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_sh_vector_rotate(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("rotation_type")
      .sdna("custom1")
      .items(rna_enum_vector_rotate_type_items)
      .label("Type")
      .description("Type of angle input")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");

  srna.add_bool("invert")
      .sdna("custom2")
      .label("Invert")
      .description("Invert the rotation angle")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_attribute(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderAttribute", "storage");

  srna.add_enum("attribute_type")
      .sdna("type")
      .funcs(nullptr, nullptr, "rna_NodeShaderAttribute_type_itemf")
      .items(rna_enum_shader_attribute_type_items)
      .label("Attribute Type")
      .description("General type of the attribute")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");

  srna.add_string("attribute_name")
      .sdna("name")
      .label("Attribute Name")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");
}

static void def_sh_bone_info(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem space_items[] = {
      {0, "WORLD", 0, "World", "Use world space"},
      {1, "OBJECT", 0, "Object", "Use the local space of the shaded object"},
      {2, "ARMATURE", 0, "Armature", "Use the local space of the armature object"},
  };

  srna.add_pointer("armature")
      .sdna("id")
      .struct_type("Object")
      .editable()
      .id_refcount()
      .overridable_library()
      .funcs(nullptr, "rna_ShaderNodeBoneInfo_armature_set", nullptr, "rna_Armature_object_poll")
      .label("Armature")
      .description("Armature object to read from. Leave empty to use the shaded object's Armature "
                   "modifier or armature parent")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");

  srna.add_enum("space")
      .sdna("custom1")
      .items(space_items)
      .label("Space")
      .description("Coordinate space for the bone transform")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("NodeShaderAttribute", "storage");
  srna.add_string("bone_name")
      .sdna("name")
      .label("Bone")
      .description("Name of the bone to read from the armature")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");
}

static void def_sh_world_sun_direction(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("object")
      .sdna("id")
      .struct_type("Object")
      .editable()
      .id_refcount()
      .overridable_library()
      .funcs(nullptr, nullptr, nullptr, "rna_ShaderNodeWorldSunDirection_object_poll")
      .label("Sun")
      .description("Sun light object whose local positive Z axis is output in world space")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");
}

static void def_sh_tex(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("texture_mapping")
      .sdna("base.tex_mapping")
      .never_null()
      .label("Texture Mapping")
      .description("Texture coordinate mapping settings");

  srna.add_pointer("color_mapping")
      .sdna("base.color_mapping")
      .never_null()
      .label("Color Mapping")
      .description("Color mapping settings");
}

static void def_sh_tex_sky_parameters(rna::StructBuilder srna, const bool include_legacy)
{
  srna.add_float("sun_size", PROP_ANGLE)
      .label("Sun Size")
      .description("Size of sun disc")
      .range(0.0f, M_PI_2)
      .default_value(DEG2RADF(0.545))
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("sun_intensity")
      .label("Sun Intensity")
      .description("Strength of Sun")
      .range(0.0f, 1000.0f)
      .default_value(1.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("sun_elevation", PROP_ANGLE)
      .label("Sun Elevation")
      .description("Sun angle from horizon")
      .default_value(DEG2RADF(15.0f))
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("sun_rotation", PROP_ANGLE)
      .label("Sun Rotation")
      .description("Rotation of sun around zenith")
      .default_value(0.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("altitude", PROP_DISTANCE)
      .label("Altitude")
      .description("Height from sea level")
      .range(0.0f, 100000.0f)
      .precision(1)
      .default_value(100.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("air_density")
      .label("Air")
      .description(
          "Density of air molecules.\n"
          "0 means no air, 1 means urban city air")
      .range(0.0f, 1000.0f)
      .default_value(1.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("aerosol_density")
      .label("Aerosols")
      .description(
          "Density of dust, pollution and water droplets.\n"
          "0 means no aerosols, 1 means urban city aerosols")
      .range(0.0f, 1000.0f)
      .default_value(1.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("ozone_density")
      .label("Ozone")
      .description(
          "Density of ozone layer.\n"
          "0 means no ozone, 1 means urban city ozone")
      .range(0.0f, 1000.0f)
      .default_value(1.0f)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  if (include_legacy) {
    srna.add_float_array("sun_direction", 3, PROP_DIRECTION)
        .label("Sun Direction")
        .description("Direction from where the sun is shining")
        .update(NC_NODE | NA_EDITED, "rna_Node_update");

    srna.add_float("turbidity")
        .range(1.0f, 10.0f)
        .default_value(2.2f)
        .label("Turbidity")
        .description("Atmospheric turbidity")
        .update(NC_NODE | NA_EDITED, "rna_Node_update");
  }

  srna.add_float("ground_albedo", PROP_FACTOR)
      .range(0.0f, 1.0f)
      .default_value(0.3f)
      .label("Ground Albedo")
      .description("Ground color that is subtly reflected in the sky")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_tex_sky(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_sky_type[] = {
      {SHD_SKY_SINGLE_SCATTERING,
       "SINGLE_SCATTERING",
       0,
       "Single Scattering",
       "Single scattering sky model"},
      {SHD_SKY_MULTIPLE_SCATTERING,
       "MULTIPLE_SCATTERING",
       0,
       "Multiple Scattering",
       "Multiple scattering sky model (more accurate)"},
      {SHD_SKY_PREETHAM, "PREETHAM", 0, "Preetham", "Preetham 1999 (Legacy)"},
      {SHD_SKY_HOSEK, "HOSEK_WILKIE", 0, "Hosek / Wilkie", "Hosek / Wilkie 2012 (Legacy)"},
  };

  srna.sdna_from("NodeTexSky", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("sky_type")
      .sdna("sky_model")
      .items(prop_sky_type)
      .default_value(SHD_SKY_MULTIPLE_SCATTERING)
      .label("Sky Type")
      .description("Which sky model should be used")
      .update("rna_ShaderNode_socket_update");

  /* Nishita parameters. */
  srna.add_bool("sun_disc")
      .label("Sun Disc")
      .description("Include the sun itself in the output")
      .sdna("sun_disc", 1)
      .default_value(true)
      .update("rna_ShaderNode_socket_update");

  def_sh_tex_sky_parameters(srna, true);
}

static void def_sh_tex_realtime_sky(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem quality_items[] = {
      {0, "STANDARD", 0, "Standard", "Use a lower resolution sky and fewer integration steps"},
      {1, "HIGH", 0, "High", "Use a higher resolution sky and more integration steps"},
  };

  srna.sdna_from("NodeTexSky", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("quality")
      .sdna("sky_model")
      .items(quality_items)
      .default_value(1)
      .label("Quality")
      .description("Resolution and sampling quality of the sky")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("sun_disc")
      .label("Sun Disc")
      .description("Include the sun itself in the output")
      .sdna("sun_disc", 1)
      .default_value(true)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  def_sh_tex_sky_parameters(srna, false);
}

static const EnumPropertyItem sh_tex_prop_interpolation_items[] = {
    {SHD_INTERP_LINEAR, "Linear", 0, "Linear", "Linear interpolation"},
    {SHD_INTERP_CLOSEST, "Closest", 0, "Closest", "No interpolation (sample closest texel)"},
    {SHD_INTERP_CUBIC, "Cubic", 0, "Cubic", "Cubic interpolation"},
    {SHD_INTERP_SMART, "Smart", 0, "Smart", "Bicubic when magnifying, else bilinear (OSL only)"},
};

static void def_sh_tex_environment(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_projection_items[] = {
      {SHD_PROJ_EQUIRECTANGULAR,
       "EQUIRECTANGULAR",
       0,
       "Equirectangular",
       "Equirectangular or latitude-longitude projection"},
      {SHD_PROJ_MIRROR_BALL,
       "MIRROR_BALL",
       0,
       "Mirror Ball",
       "Projection from an orthographic photo of a mirror ball"},
  };

  srna.add_pointer("image")
      .sdna("id")
      .struct_type("Image")
      .editable()
      .overridable_library()
      .label("Image")
      .update(NC_NODE | NA_EDITED, "rna_Node_tex_image_update")
      .funcs(nullptr, nullptr, nullptr, "rna_Image_no_renderresult_or_viewer_poll");

  srna.sdna_from("NodeTexEnvironment", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("projection")
      .items(prop_projection_items)
      .label("Projection")
      .description("Projection of the input image")
      .update("rna_Node_update");

  srna.add_enum("interpolation")
      .items(sh_tex_prop_interpolation_items)
      .label("Interpolation")
      .description("Texture interpolation")
      .update("rna_Node_update");

  srna.add_pointer("image_user")
      .never_null()
      .sdna("iuser")
      .label("Image User")
      .description("Parameters defining which layer, pass and frame of the image is displayed")
      .update("rna_Node_update");
}

static void def_sh_tex_gabor(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_gabor_types[] = {
      {SHD_GABOR_TYPE_2D,
       "2D",
       0,
       "2D",
       "Use the 2D vector (X, Y) as input. The Z component is ignored."},
      {SHD_GABOR_TYPE_3D, "3D", 0, "3D", "Use the 3D vector (X, Y, Z) as input"},
  };

  srna.sdna_from("NodeTexGabor", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("gabor_type")
      .sdna("type")
      .items(prop_gabor_types)
      .label("Type")
      .description("The type of Gabor noise to evaluate")
      .update("rna_ShaderNode_socket_update");
}

static void def_sh_tex_image(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_projection_items[] = {
      {SHD_PROJ_FLAT,
       "FLAT",
       0,
       "Flat",
       "Image is projected flat using the X and Y coordinates of the texture vector"},
      {SHD_PROJ_BOX,
       "BOX",
       0,
       "Box",
       "Image is projected using different components for each side of the object space bounding "
       "box"},
      {SHD_PROJ_SPHERE,
       "SPHERE",
       0,
       "Sphere",
       "Image is projected spherically using the Z axis as central"},
      {SHD_PROJ_TUBE,
       "TUBE",
       0,
       "Tube",
       "Image is projected from the tube using the Z axis as central"},
  };

  srna.add_pointer("image")
      .sdna("id")
      .struct_type("Image")
      .editable()
      .overridable_library()
      .label("Image")
      .update(NC_NODE | NA_EDITED, "rna_Node_tex_image_update")
      .funcs(nullptr, nullptr, nullptr, "rna_Image_no_renderresult_or_viewer_poll");

  srna.sdna_from("NodeTexImage", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("projection")
      .items(prop_projection_items)
      .label("Projection")
      .description("Method to project 2D image on object with a 3D texture vector")
      .translation_context(BLT_I18NCONTEXT_ID_IMAGE)
      .update("rna_Node_update");

  srna.add_enum("interpolation")
      .items(sh_tex_prop_interpolation_items)
      .label("Interpolation")
      .description("Texture interpolation")
      .update("rna_Node_update");

  srna.add_float("projection_blend", PROP_FACTOR)
      .label("Projection Blend")
      .description("For box projection, amount of blend to use between sides")
      .update("rna_Node_update");

  srna.add_enum("extension")
      .items(prop_image_extension)
      .label("Extension")
      .description("How the image is extrapolated past its original bounds")
      .translation_context(BLT_I18NCONTEXT_ID_IMAGE)
      .update("rna_Node_update");

  srna.add_pointer("image_user")
      .never_null()
      .sdna("iuser")
      .label("Image User")
      .description("Parameters defining which layer, pass and frame of the image is displayed")
      .update("rna_Node_update");
}

static void def_sh_tex_image_3d(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem source_items[] = {
      {SHD_TEX_IMAGE_3D_FILE, "FILE", 0, "File", "Read a DDS or KTX2 volume texture"},
      {SHD_TEX_IMAGE_3D_SEQUENCE, "SEQUENCE", 0, "Image Sequence", "Stack numbered image slices"},
      {SHD_TEX_IMAGE_3D_ATLAS, "ATLAS", 0, "Image Atlas", "Read slices from a grid of tiles"},
      {SHD_TEX_IMAGE_3D_VDB, "VDB", 0, "OpenVDB", "Read a named grid from an OpenVDB file"},
  };
  static const EnumPropertyItem interpolation_items[] = {
      {SHD_INTERP_LINEAR, "Linear", 0, "Linear", "Interpolate between neighboring voxels"},
      {SHD_INTERP_CLOSEST, "Closest", 0, "Closest", "Sample the closest voxel"},
  };
  static const EnumPropertyItem extension_items[] = {
      {SHD_IMAGE_EXTENSION_REPEAT, "REPEAT", 0, "Repeat", "Repeat the texture along all three axes"},
      {SHD_IMAGE_EXTENSION_EXTEND, "EXTEND", 0, "Extend", "Extend the edge voxels"},
      {SHD_IMAGE_EXTENSION_CLIP, "CLIP", 0, "Clip", "Return transparent black outside the texture"},
  };

  srna.sdna_from("NodeTexImage3D", "storage");
  srna.add_enum("source")
      .items(source_items)
      .label("Source")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
  srna.add_string("filepath", PROP_FILEPATH)
      .label("File Path")
      .description("Volume texture, image atlas, or first image in the sequence")
      .path_supports_blend_relative()
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
  srna.add_string("grid_name")
      .label("Grid Name")
      .description("OpenVDB grid to sample")
      .update("rna_Node_update");
  srna.add_int("columns")
      .label("Columns")
      .description("Number of tile columns in the atlas")
      .range(1, 32768)
      .update("rna_Node_update");
  srna.add_int("rows")
      .label("Rows")
      .description("Number of tile rows in the atlas")
      .range(1, 32768)
      .update("rna_Node_update");
  srna.add_int("slices")
      .label("Slices")
      .description("Number of slices in the volume")
      .range(1, 32768)
      .update("rna_Node_update");
  srna.add_enum("interpolation")
      .items(interpolation_items)
      .label("Interpolation")
      .update("rna_Node_update");
  srna.add_enum("extension")
      .items(extension_items)
      .default_value(SHD_IMAGE_EXTENSION_EXTEND)
      .label("Extension")
      .translation_context(BLT_I18NCONTEXT_ID_IMAGE)
      .update("rna_Node_update");
}

static void def_sh_tex_gradient(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_gradient_type[] = {
      {SHD_BLEND_LINEAR, "LINEAR", 0, "Linear", "Create a linear progression"},
      {SHD_BLEND_QUADRATIC, "QUADRATIC", 0, "Quadratic", "Create a quadratic progression"},
      {SHD_BLEND_EASING,
       "EASING",
       0,
       "Easing",
       "Create a progression easing from one step to the next"},
      {SHD_BLEND_DIAGONAL, "DIAGONAL", 0, "Diagonal", "Create a diagonal progression"},
      {SHD_BLEND_SPHERICAL, "SPHERICAL", 0, "Spherical", "Create a spherical progression"},
      {SHD_BLEND_QUADRATIC_SPHERE,
       "QUADRATIC_SPHERE",
       0,
       "Quadratic Sphere",
       "Create a quadratic progression in the shape of a sphere"},
      {SHD_BLEND_RADIAL, "RADIAL", 0, "Radial", "Create a radial progression"},
  };

  srna.sdna_from("NodeTexGradient", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("gradient_type")
      .items(prop_gradient_type)
      .label("Gradient Type")
      .description("Style of the color blending")
      .update("rna_Node_update");
}

static void def_sh_tex_noise(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_noise_type[] = {
      {SHD_NOISE_MULTIFRACTAL,
       "MULTIFRACTAL",
       0,
       "Multifractal",
       "More uneven result (varies with location), more similar to a real terrain"},
      {SHD_NOISE_RIDGED_MULTIFRACTAL,
       "RIDGED_MULTIFRACTAL",
       0,
       "Ridged Multifractal",
       "Create sharp peaks"},
      {SHD_NOISE_HYBRID_MULTIFRACTAL,
       "HYBRID_MULTIFRACTAL",
       0,
       "Hybrid Multifractal",
       "Create peaks and valleys with different roughness values"},
      {SHD_NOISE_FBM, "FBM", 0, "fBM", "The standard fractal Perlin noise"},
      {SHD_NOISE_HETERO_TERRAIN,
       "HETERO_TERRAIN",
       0,
       "Hetero Terrain",
       "Similar to Hybrid Multifractal creates a heterogeneous terrain, but with the likeness of "
       "river channels"},
  };

  srna.sdna_from("NodeTexNoise", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("noise_dimensions")
      .sdna("dimensions")
      .items(rna_enum_node_tex_dimensions_items)
      .label("Dimensions")
      .description("Number of dimensions to output noise for")
      .translation_context(BLT_I18NCONTEXT_ID_TEXTURE)
      .update("rna_ShaderNode_socket_update");

  srna.add_enum("noise_type")
      .sdna("type")
      .items(prop_noise_type)
      .default_value(SHD_NOISE_FBM)
      .label("Type")
      .description("Type of the Noise texture")
      .update("rna_ShaderNode_socket_update");

  srna.add_bool("normalize")
      .sdna("normalize")
      .default_value(true)
      .label("Normalize")
      .description("Normalize outputs to 0.0 to 1.0 range")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_tex_checker(BlenderRNA *brna, rna::StructBuilder srna)
{
  srna.sdna_from("NodeTexChecker", "storage");
  def_sh_tex(brna, srna);
}

static void def_sh_tex_brick(BlenderRNA *brna, rna::StructBuilder srna)
{
  srna.sdna_from("NodeTexBrick", "storage");
  def_sh_tex(brna, srna);

  srna.add_int("offset_frequency")
      .sdna("offset_freq")
      .default_value(2)
      .range(1, 99)
      .label("Offset Frequency")
      .description("How often rows are offset. A value of 2 gives an even/uneven pattern of rows.")
      .update("rna_Node_update");

  srna.add_int("squash_frequency")
      .sdna("squash_freq")
      .default_value(2)
      .range(1, 99)
      .label("Squash Frequency")
      .description("How often rows consist of \"squished\" bricks")
      .update("rna_Node_update");

  srna.add_float("offset")
      .sdna("offset")
      .default_value(0.5f)
      .range(0.0f, 1.0f)
      .label("Offset Amount")
      .description("Determines the brick offset of the various rows")
      .update("rna_Node_update");

  srna.add_float("squash")
      .sdna("squash")
      .default_value(1.0f)
      .range(0.0f, 99.0f)
      .label("Squash Amount")
      .description(
          "Factor to adjust the brick's width for particular rows determined by the Offset "
          "Frequency")
      .update("rna_Node_update");
}

static void def_sh_tex_magic(BlenderRNA *brna, rna::StructBuilder srna)
{
  srna.sdna_from("NodeTexMagic", "storage");
  def_sh_tex(brna, srna);

  srna.add_int("turbulence_depth")
      .sdna("depth")
      .default_value(2)
      .range(0, 10)
      .label("Depth")
      .description("Level of detail in the added turbulent noise")
      .update("rna_Node_update");
}

static void def_sh_tex_voronoi(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_distance_items[] = {
      {SHD_VORONOI_EUCLIDEAN, "EUCLIDEAN", 0, "Euclidean", "Euclidean distance"},
      {SHD_VORONOI_MANHATTAN, "MANHATTAN", 0, "Manhattan", "Manhattan distance"},
      {SHD_VORONOI_CHEBYCHEV, "CHEBYCHEV", 0, "Chebychev", "Chebychev distance"},
      {SHD_VORONOI_MINKOWSKI, "MINKOWSKI", 0, "Minkowski", "Minkowski distance"}};

  static const EnumPropertyItem prop_feature_items[] = {
      {SHD_VORONOI_F1,
       "F1",
       0,
       "F1",
       "Computes the distance to the closest point as well as its position and color"},
      {SHD_VORONOI_F2,
       "F2",
       0,
       "F2",
       "Computes the distance to the second closest point as well as its position and color"},
      {SHD_VORONOI_SMOOTH_F1,
       "SMOOTH_F1",
       0,
       "Smooth F1",
       "Smoothed version of F1. Weighted sum of neighbor voronoi cells."},
      {SHD_VORONOI_DISTANCE_TO_EDGE,
       "DISTANCE_TO_EDGE",
       0,
       "Distance to Edge",
       "Computes the distance to the edge of the voronoi cell"},
      {SHD_VORONOI_N_SPHERE_RADIUS,
       "N_SPHERE_RADIUS",
       0,
       "N-Sphere Radius",
       "Computes the radius of the n-sphere inscribed in the voronoi cell"}};

  srna.sdna_from("NodeTexVoronoi", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("voronoi_dimensions")
      .sdna("dimensions")
      .items(rna_enum_node_tex_dimensions_items)
      .label("Dimensions")
      .description("Number of dimensions to output noise for")
      .translation_context(BLT_I18NCONTEXT_ID_TEXTURE)
      .update("rna_ShaderNode_socket_update");

  srna.add_enum("distance")
      .sdna("distance")
      .items(prop_distance_items)
      .label("Distance Metric")
      .description("The distance metric used to compute the texture")
      .update("rna_ShaderNode_socket_update");

  srna.add_enum("feature")
      .sdna("feature")
      .items(prop_feature_items)
      .label("Feature Output")
      .description("The Voronoi feature that the node will compute")
      .update("rna_ShaderNode_socket_update");

  srna.add_bool("normalize")
      .sdna("normalize")
      .label("Normalize")
      .description("Normalize output Distance to 0.0 to 1.0 range")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_tex_wave(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_wave_type_items[] = {
      {SHD_WAVE_BANDS, "BANDS", 0, "Bands", "Use standard wave texture in bands"},
      {SHD_WAVE_RINGS, "RINGS", 0, "Rings", "Use wave texture in rings"},
  };

  static const EnumPropertyItem prop_wave_bands_direction_items[] = {
      {SHD_WAVE_BANDS_DIRECTION_X, "X", 0, "X", "Bands across X axis"},
      {SHD_WAVE_BANDS_DIRECTION_Y, "Y", 0, "Y", "Bands across Y axis"},
      {SHD_WAVE_BANDS_DIRECTION_Z, "Z", 0, "Z", "Bands across Z axis"},
      {SHD_WAVE_BANDS_DIRECTION_DIAGONAL, "DIAGONAL", 0, "Diagonal", "Bands across diagonal axis"},
  };

  static const EnumPropertyItem prop_wave_rings_direction_items[] = {
      {SHD_WAVE_RINGS_DIRECTION_X, "X", 0, "X", "Rings along X axis"},
      {SHD_WAVE_RINGS_DIRECTION_Y, "Y", 0, "Y", "Rings along Y axis"},
      {SHD_WAVE_RINGS_DIRECTION_Z, "Z", 0, "Z", "Rings along Z axis"},
      {SHD_WAVE_RINGS_DIRECTION_SPHERICAL,
       "SPHERICAL",
       0,
       "Spherical",
       "Rings along spherical distance"},
  };

  static const EnumPropertyItem prop_wave_profile_items[] = {
      {SHD_WAVE_PROFILE_SIN, "SIN", 0, "Sine", "Use a standard sine profile"},
      {SHD_WAVE_PROFILE_SAW, "SAW", 0, "Saw", "Use a sawtooth profile"},
      {SHD_WAVE_PROFILE_TRI, "TRI", 0, "Triangle", "Use a triangle profile"},
  };

  srna.sdna_from("NodeTexWave", "storage");
  def_sh_tex(brna, srna);

  srna.add_enum("wave_type")
      .sdna("wave_type")
      .items(prop_wave_type_items)
      .label("Wave Type")
      .update("rna_Node_update");

  srna.add_enum("bands_direction")
      .sdna("bands_direction")
      .items(prop_wave_bands_direction_items)
      .label("Bands Direction")
      .update("rna_Node_update");

  srna.add_enum("rings_direction")
      .sdna("rings_direction")
      .items(prop_wave_rings_direction_items)
      .label("Rings Direction")
      .update("rna_Node_update");

  srna.add_enum("wave_profile")
      .sdna("wave_profile")
      .items(prop_wave_profile_items)
      .label("Wave Profile")
      .update("rna_Node_update");
}

static void def_sh_tex_white_noise(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("noise_dimensions")
      .sdna("custom1")
      .items(rna_enum_node_tex_dimensions_items)
      .label("Dimensions")
      .description("Number of dimensions to output noise for")
      .translation_context(BLT_I18NCONTEXT_ID_TEXTURE)
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_sh_tex_coord(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("object")
      .sdna("id")
      .struct_type("Object")
      .editable()
      .id_refcount()
      .overridable_library()
      .label("Object")
      .description("Use coordinates from this object (for object texture coordinates output)")
      .update(NC_NODE | NA_EDITED, "rna_Node_update_relations");

  srna.add_bool("from_instancer")
      .sdna("custom1", 1)
      .label("From Instancer")
      .description("Use the parent of the instance object if possible")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_vect_transform(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_vect_type_items[] = {
      {SHD_VECT_TRANSFORM_TYPE_POINT, "POINT", 0, "Point", "Transform a point"},
      {SHD_VECT_TRANSFORM_TYPE_VECTOR, "VECTOR", 0, "Vector", "Transform a direction vector"},
      {SHD_VECT_TRANSFORM_TYPE_NORMAL,
       "NORMAL",
       0,
       "Normal",
       "Transform a normal vector with unit length"},
  };

  srna.sdna_from("NodeShaderVectTransform", "storage");

  srna.add_enum("vector_type")
      .sdna("type")
      .items(prop_vect_type_items)
      .label("Type")
      .update("rna_Node_update");

  srna.add_enum("convert_from")
      .items(rna_enum_shader_vect_transform_space_items)
      .funcs(nullptr, nullptr, "rna_NodeShaderVectTransform_space_itemf")
      .label("Convert From")
      .description("Space to convert from")
      .update("rna_Node_update");

  srna.add_enum("convert_to")
      .items(rna_enum_shader_vect_transform_space_items)
      .default_value(SHD_VECT_TRANSFORM_SPACE_OBJECT)
      .funcs(nullptr, nullptr, "rna_NodeShaderVectTransform_space_itemf")
      .label("Convert To")
      .description("Space to convert to")
      .update("rna_Node_update");
}

static void def_sh_tex_wireframe(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_bool("use_pixel_size")
      .sdna("custom1", 1)
      .label("Pixel Size")
      .description("Use screen pixel size instead of world units")
      .translation_context(BLT_I18NCONTEXT_UNIT)
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_metallic(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_metallic_distribution_items)
      .default_value(SHD_GLOSSY_MULTI_GGX)
      .label("Distribution")
      .description("Light scattering distribution on rough surface")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("fresnel_type")
      .sdna("custom2")
      .items(node_metallic_fresnel_type_items)
      .default_value(SHD_CONDUCTOR_F82)
      .label("Fresnel Type")
      .description("Fresnel method used to tint the metal")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_glossy(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_glossy_items)
      .default_value(SHD_GLOSSY_MULTI_GGX)
      .label("Distribution")
      .description("Light scattering distribution on rough surface")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_glass(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_glass_items)
      .default_value(SHD_GLOSSY_MULTI_GGX)
      .label("Distribution")
      .description("Light scattering distribution on rough surface")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sheen(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_sheen_items)
      .default_value(SHD_SHEEN_MICROFIBER)
      .label("Distribution")
      .description("Sheen shading model")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_principled(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_principled_distribution_items)
      .default_value(SHD_GLOSSY_MULTI_GGX)
      .label("Distribution")
      .description("Light scattering distribution on rough surface")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");

  srna.add_enum("subsurface_method")
      .sdna("custom2")
      .items(node_subsurface_method_items)
      .default_value(SHD_SUBSURFACE_RANDOM_WALK)
      .label("Subsurface Method")
      .description("Method for rendering subsurface scattering")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_light_evaluation(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("mode")
      .sdna("custom1")
      .items(node_light_evaluation_mode_items)
      .label("Mode")
      .description("Defines parametrization of the light evaluation")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_refraction(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("distribution")
      .sdna("custom1")
      .items(node_refraction_items)
      .label("Distribution")
      .description("Light scattering distribution on rough surface")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_scatter(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("phase")
      .sdna("custom1")
      .items(node_scatter_phase_items)
      .label("Phase")
      .description("Phase function for the scattered light")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_volume_coefficients(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("phase")
      .sdna("custom1")
      .items(node_scatter_phase_items)
      .label("Phase")
      .description("Phase function for the scattered light")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_toon(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("component")
      .sdna("custom1")
      .items(node_toon_items)
      .label("Component")
      .description("Toon BSDF component to use")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_bump(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_bool("invert")
      .sdna("custom1", 1)
      .label("Invert")
      .description("Invert the bump mapping direction to push into the surface instead of out")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_hair(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("component")
      .sdna("custom1")
      .items(node_hair_items)
      .label("Component")
      .description("Hair BSDF component to use")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

/* RNA initialization for the custom properties. */
static void def_hair_principled(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderHairPrincipled", "storage");

  srna.add_enum("model")
      .sdna("model")
      .label("Scattering model")
      .description("Select from Chiang or Huang model")
      .items(node_principled_hair_model_items)
      .default_value(SHD_PRINCIPLED_HAIR_CHIANG)
      /* Upon editing, update both the node data AND the UI representation */
      /* (This effectively shows/hides the relevant sockets) */
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");

  srna.add_enum("parametrization")
      .sdna("parametrization")
      .label("Color Parametrization")
      .description("Select the shader's color parametrization")
      .items(node_principled_hair_parametrization_items)
      .default_value(SHD_PRINCIPLED_HAIR_REFLECTANCE)
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_sh_uvmap(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_bool("from_instancer")
      .sdna("custom1", 1)
      .label("From Instancer")
      .description("Use the parent of the instance object if possible")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("NodeShaderUVMap", "storage");

  srna.add_string("uv_map")
      .label("UV Map")
      .description("UV coordinates to be used for mapping")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_vertex_color(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderVertexColor", "storage");

  srna.add_string("layer_name")
      .label("Color Attribute")
      .description("Color Attribute")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_uvalongstroke(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_bool("use_tips")
      .sdna("custom1", 1)
      .label("Use Tips")
      .description("Lower half of the texture is for tips of the stroke")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_normal_map(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_space_items[] = {
      {SHD_SPACE_TANGENT, "TANGENT", 0, "Tangent Space", "Tangent space normal mapping"},
      {SHD_SPACE_OBJECT, "OBJECT", 0, "Object Space", "Object space normal mapping"},
      {SHD_SPACE_WORLD, "WORLD", 0, "World Space", "World space normal mapping"},
      {SHD_SPACE_BLENDER_OBJECT,
       "BLENDER_OBJECT",
       0,
       "Blender Object Space",
       "Object space normal mapping, compatible with Blender render baking"},
      {SHD_SPACE_BLENDER_WORLD,
       "BLENDER_WORLD",
       0,
       "Blender World Space",
       "World space normal mapping, compatible with Blender render baking"},
  };

  static const EnumPropertyItem prop_convention_items[] = {
      {SHD_NORMAL_MAP_CONVENTION_OPENGL,
       "OPENGL",
       0,
       "OpenGL",
       "Normal map uses OpenGL convention, with Y axis in the green channel pointing up"},
      {SHD_NORMAL_MAP_CONVENTION_DIRECTX,
       "DIRECTX",
       0,
       "DirectX",
       "Normal map uses DirectX convention, with Y axis in the green channel pointing down"},
  };

  srna.sdna_from("NodeShaderNormalMap", "storage");

  srna.add_enum("space")
      .items(prop_space_items)
      .label("Space")
      .description("Space of the input normal")
      .update("rna_Node_update");

  srna.add_string("uv_map")
      .label("UV Map")
      .description("UV Map for tangent space maps")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("convention")
      .items(prop_convention_items)
      .label("Mode")
      .description("OpenGL or DirectX")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  static const EnumPropertyItem prop_base_items[] = {
      {SHD_NORMAL_MAP_BASE_ORIGINAL,
       "ORIGINAL",
       0,
       "Original Base",
       "Apply normal map relative to the smooth undisplaced surface, for normal maps that match "
       "the displacement map"},
      {SHD_NORMAL_MAP_BASE_DISPLACED,
       "DISPLACED",
       0,
       "Displaced Base",
       "Apply normal map relative to the displaced surface, for normal maps that are to be "
       "applied in addition to the displacement map"},
  };

  srna.add_enum("base")
      .items(prop_base_items)
      .label("Base")
      .description(
          "Base surface that the normal map is applied relative to, when displacement is used")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_radial_tiling(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeRadialTiling", "storage");

  srna.add_bool("normalize")
      .sdna("normalize")
      .label("Normalize")
      .description(
          "Normalize the X coordinate of the Segment Coordinates output to a [0, 1] interval and "
          "offset the Y coordinate into a [0, infinity) interval. When checked, the textures are "
          "stretched to fit into each angular segment. When not checked, the parts of the "
          "textures "
          "that don't fit into each angular segment are cropped")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void rna_def_sh_raycast_sample_attribute_item(BlenderRNA *brna)
{
  rna::StructBuilder srna = rna::add_struct(brna, "NodeRaycastSampleAttributeItem");
  srna.label("Raycast Sample Attribute Item").sdna("NodeRaycastSampleAttributeItem");

  rna_def_node_item_array_socket_item_common(srna, "RaycastSampleAttributeItemsAccessor", false);
  srna.add_enum("data_type")
      .items(rna_enum_attribute_type_items)
      .funcs(nullptr, nullptr, "rna_NodeRaycastSampleAttributeItem_data_type_itemf")
      .label("Data Type")
      .animatable(false)
      .update(NC_NODE | NA_EDITED,
              "rna_Node_ItemArray_item_update<RaycastSampleAttributeItemsAccessor>");
}

static void rna_def_sh_raycast_sample_attribute_items(BlenderRNA *brna)
{
  rna::StructBuilder srna = rna::add_struct(brna, "NodeRaycastSampleAttributeItems");
  srna.label("Items").description("Collection of capture attribute items").sdna("bNode");

  rna_def_node_item_array_new_with_socket_and_name(
      srna, "NodeRaycastSampleAttributeItem", "RaycastSampleAttributeItemsAccessor");
  rna_def_node_item_array_common_functions(
      srna, "NodeRaycastSampleAttributeItem", "RaycastSampleAttributeItemsAccessor");
}

static void def_sh_raycast(BlenderRNA *brna, rna::StructBuilder srna)
{
  rna_def_sh_raycast_sample_attribute_item(brna);
  rna_def_sh_raycast_sample_attribute_items(brna);

  srna.add_bool("only_local")
      .sdna("custom1")
      .label("Only Local")
      .description("Only raycast against the object itself")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("NodeShaderRaycast", "storage");

  srna.add_collection("sample_attribute_items")
      .sdna("sample_attribute_items", "sample_attribute_items_num")
      .struct_type("NodeRaycastSampleAttributeItem")
      .label("Items")
      .srna("NodeRaycastSampleAttributeItems");

  srna.add_int("active_index", PROP_UNSIGNED)
      .sdna("active_index")
      .label("Active Item Index")
      .description("Index of the active item")
      .animatable(false)
      .no_deg_update()
      .update(NC_NODE);

  srna.add_pointer("active_item")
      .struct_type("NodeRaycastSampleAttributeItem")
      .funcs("rna_Node_ItemArray_active_get<RaycastSampleAttributeItemsAccessor>",
             "rna_Node_ItemArray_active_set<RaycastSampleAttributeItemsAccessor>")
      .editable()
      .no_deg_update()
      .label("Active Item Index")
      .description("Index of the active item")
      .update(NC_NODE);
}

static void def_sh_displacement(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_space_items[] = {
      {SHD_SPACE_OBJECT,
       "OBJECT",
       0,
       "Object Space",
       "Displacement is in object space, affected by object scale"},
      {SHD_SPACE_WORLD,
       "WORLD",
       0,
       "World Space",
       "Displacement is in world space, not affected by object scale"},
  };

  srna.add_enum("space")
      .sdna("custom1")
      .items(prop_space_items)
      .label("Space")
      .description("Space of the input height")
      .update("rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_vector_displacement(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_space_items[] = {
      {SHD_SPACE_TANGENT,
       "TANGENT",
       0,
       "Tangent Space",
       "Tangent space vector displacement mapping"},
      {SHD_SPACE_OBJECT, "OBJECT", 0, "Object Space", "Object space vector displacement mapping"},
      {SHD_SPACE_WORLD, "WORLD", 0, "World Space", "World space vector displacement mapping"},
  };

  srna.add_enum("space")
      .sdna("custom1")
      .items(prop_space_items)
      .label("Space")
      .description("Space of the input height")
      .update("rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_tangent(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem prop_direction_type_items[] = {
      {SHD_TANGENT_RADIAL, "RADIAL", 0, "Radial", "Radial tangent around the X, Y or Z axis"},
      {SHD_TANGENT_UVMAP, "UV_MAP", 0, "UV Map", "Tangent from UV map"},
  };

  static const EnumPropertyItem prop_axis_items[] = {
      {SHD_TANGENT_AXIS_X, "X", 0, "X", "X axis"},
      {SHD_TANGENT_AXIS_Y, "Y", 0, "Y", "Y axis"},
      {SHD_TANGENT_AXIS_Z, "Z", 0, "Z", "Z axis"},
  };

  srna.sdna_from("NodeShaderTangent", "storage");

  srna.add_enum("direction_type")
      .items(prop_direction_type_items)
      .label("Direction")
      .description("Method to use for the tangent")
      .update("rna_Node_update");

  srna.add_enum("axis")
      .items(prop_axis_items)
      .default_value(SHD_TANGENT_AXIS_Z)
      .label("Axis")
      .description("Axis for radial tangents")
      .update("rna_Node_update");

  srna.add_string("uv_map")
      .label("UV Map")
      .description("UV Map for tangent generated from UV")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_bevel(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_int("samples", PROP_UNSIGNED)
      .sdna("custom1")
      .range(2, 128)
      .soft_range(2, 16)
      .default_value(4)
      .label("Samples")
      .description("Number of rays to trace per shader evaluation")
      .update("rna_Node_update");
}

static void def_sh_ambient_occlusion(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_int("samples", PROP_UNSIGNED)
      .sdna("custom1")
      .range(1, 128)
      .default_value(16)
      .label("Samples")
      .description("Number of rays to trace per shader evaluation")
      .update("rna_Node_update");

  srna.add_bool("inside")
      .sdna("custom2", SHD_AO_INSIDE)
      .label("Inside")
      .description("Trace rays towards the inside of the object")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("only_local")
      .sdna("custom2", SHD_AO_LOCAL)
      .label("Only Local")
      .description("Only consider the object itself when computing AO")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_subsurface(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_enum("falloff")
      .sdna("custom1")
      .items(node_subsurface_method_items)
      .default_value(SHD_SUBSURFACE_RANDOM_WALK)
      .label("Method")
      .description("Method for rendering subsurface scattering")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNode_socket_update");
}

static void def_sh_tex_ies(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("ies")
      .sdna("id")
      .struct_type("Text")
      .editable()
      .id_refcount()
      .overridable_library()
      .label("IES Text")
      .description("Internal IES file")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("NodeShaderTexIES", "storage");

  srna.add_string("filepath", PROP_FILEPATH)
      .label("File Path")
      .description("IES light path")
      .path_supports_blend_relative()
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("mode")
      .funcs(nullptr, "rna_ShaderNodeTexIES_mode_set")
      .items(node_ies_mode_items)
      .label("Source")
      .description("Whether the IES file is loaded from disk or from a text data-block")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_output_aov(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderOutputAOV", "storage");

  srna.add_string("aov_name")
      .sdna("name")
      .label("Name")
      .description("Name of the AOV that this output writes to")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_frame_buffer_name(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderFrameBuffer", "storage");

  srna.add_string("buffer_name")
      .sdna("buffer_name")
      .label("Buffer Name")
      .description("Name of the shared frame buffer state")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_frame_buffer(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem domain_items[] = {
      {0, "VERTEX", 0, "Vertex", "Store one value per evaluated mesh point"},
      {1, "INSTANCE", 0, "Instance", "Store one value per instance in an Instance Output zone"},
  };
  static const EnumPropertyItem data_type_items[] = {
      {SHD_FRAME_BUFFER_FLOAT, "FLOAT", 0, "Float", "Store a scalar value"},
      {SHD_FRAME_BUFFER_VECTOR, "VECTOR", 0, "Vector", "Store a three-component vector"},
  };
  srna.add_enum("domain")
      .sdna("custom2")
      .items(domain_items)
      .default_value(0)
      .label("Domain")
      .description("Elements addressed by the frame buffer")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");

  def_sh_frame_buffer_name(brna, srna);
  srna.sdna_from("NodeShaderFrameBuffer", "storage");

  srna.add_enum("data_type")
      .items(data_type_items)
      .label("Data Type")
      .description("Type of the named frame buffer state")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");

  srna.sdna_from("bNode", nullptr);
}

/* Define this bNode property before binding the other properties to node storage. */
static void def_sh_frame_source(rna::StructBuilder srna)
{
  static const EnumPropertyItem frame_source_items[] = {
      {0, "PREVIOUS", 0, "Previous Frame", "Read values stored in the previous frame"},
      {1, "CURRENT", 0, "Current Frame", "Read values written in the current frame"},
  };
  srna.add_enum("frame_source")
      .sdna("custom1")
      .items(frame_source_items)
      .default_value(0)
      .label("Frame Source")
      .description("Frame to read the buffer from")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

static void def_sh_vertex_field(BlenderRNA *brna, rna::StructBuilder srna)
{
  def_sh_frame_source(srna);
  def_sh_frame_buffer_name(brna, srna);
}

static void def_sh_read_frame_buffer(BlenderRNA *brna, rna::StructBuilder srna)
{
  static const EnumPropertyItem address_mode_items[] = {
      {SHD_FRAME_BUFFER_CURRENT, "CURRENT", 0, "Current", "Read the current element"},
      {SHD_FRAME_BUFFER_INDEX, "INDEX", 0, "Index", "Read the element at the specified index"},
  };
  def_sh_frame_source(srna);
  def_sh_frame_buffer(brna, srna);
  srna.sdna_from("NodeShaderFrameBuffer", "storage");

  srna.add_enum("address_mode")
      .items(address_mode_items)
      .label("Address Mode")
      .description("How to select the element to read")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");

  srna.sdna_from("bNode", nullptr);
}

static void def_sh_screen_buffer_name(rna::StructBuilder srna)
{
  srna.sdna_from("NodeShaderFrameBuffer", "storage");
  srna.add_string("buffer_name")
      .default_value("Screen")
      .label("Buffer Name")
      .description("Name shared by the screen buffer writer and its readers")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
  srna.sdna_from("bNode", nullptr);
}

static void def_sh_read_screen_buffer(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  /* Keep zero as the current frame for existing screen buffer readers. */
  static const EnumPropertyItem frame_source_items[] = {
      {0, "CURRENT", 0, "Current Frame", "Read values written in the current frame"},
      {1, "PREVIOUS", 0, "Previous Frame", "Read values stored in the previous frame"},
  };
  static const EnumPropertyItem interpolation_items[] = {
      {SHD_INTERP_CLOSEST, "Closest", 0, "Closest", "Sample the closest pixel"},
      {SHD_INTERP_LINEAR, "Linear", 0, "Linear", "Interpolate between neighboring pixels"},
  };
  srna.add_enum("frame_source")
      .sdna("custom2")
      .items(frame_source_items)
      .default_value(0)
      .label("Frame Source")
      .description("Frame to read the screen buffer from")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("interpolation")
      .sdna("custom1")
      .items(interpolation_items)
      .default_value(SHD_INTERP_LINEAR)
      .label("Interpolation")
      .description("How to sample the screen buffer between pixel centers")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  def_sh_screen_buffer_name(srna);
}

static void def_sh_set_screen_buffer(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem scale_items[] = {
      {1, "FULL", 0, "Full", ""},
      {2, "HALF", 0, "Half", ""},
      {4, "QUARTER", 0, "Quarter", ""},
      {8, "EIGHTH", 0, "Eighth", ""},
  };
  static const EnumPropertyItem format_items[] = {
      {0, "R16F", 0, "R16F", ""},
      {1, "RG16F", 0, "RG16F", ""},
      {2, "RGBA16F", 0, "RGBA16F", ""},
      {3, "R32F", 0, "R32F", ""},
      {4, "RG32F", 0, "RG32F", ""},
      {5, "RGBA32F", 0, "RGBA32F", ""},
  };
  static const EnumPropertyItem data_type_items[] = {
      {SOCK_RGBA, "RGBA", ICON_NODE_SOCKET_RGBA, "Color", ""},
      {SOCK_FLOAT, "FLOAT", ICON_NODE_SOCKET_FLOAT, "Float", ""},
      {SOCK_VECTOR, "VECTOR", ICON_NODE_SOCKET_VECTOR, "Vector", ""},
  };

  srna.add_enum("resolution_scale")
      .sdna_bitflag("custom1")
      .items(scale_items)
      .default_value(1)
      .label("Resolution Scale")
      .description("Fraction of the render width and height used by the screen buffer")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("cache_probe")
      .sdna("custom1", 1 << 4)
      .label("Cache Probe")
      .description("Freeze the last complete environment probe in the viewport while the visible "
                   "world updates. Disabling refreshes the lighting. No freezing for offline renders")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("format")
      .sdna("custom2")
      .items(format_items)
      .default_value(2)
      .label("Format")
      .description("Channels and floating-point precision stored per pixel")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  def_sh_screen_buffer_name(srna);
  srna.sdna_from("NodeShaderFrameBuffer", "storage");
  srna.add_enum("data_type")
      .items(data_type_items)
      .default_value(SOCK_RGBA)
      .label("Data Type")
      .description("Type of input to write to the screen buffer")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");
  srna.sdna_from("bNode", nullptr);
}

static void def_sh_combsep_color(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.sdna_from("NodeCombSepColor", "storage");

  srna.add_enum("mode")
      .items(rna_enum_node_combsep_color_items)
      .label("Mode")
      .description("Mode of color processing")
      .update(NC_NODE | NA_EDITED, "rna_Node_socket_update");
}

static void def_sh_script(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  srna.add_pointer("script")
      .sdna("id")
      .struct_type("Text")
      .editable()
      .id_refcount()
      .overridable_library()
      .label("Script")
      .description("Internal shader script to define the shader")
      .update(NC_NODE | NA_EDITED, "rna_ShaderNodeScript_update");

  srna.sdna_from("NodeShaderScript", "storage");

  srna.add_string("filepath", PROP_FILEPATH)
      .label("File Path")
      .description("Shader script path")
      .path_supports_blend_relative()
      .update(NC_NODE | NA_EDITED, "rna_ShaderNodeScript_update");

  srna.add_enum("mode")
      .funcs(nullptr, "rna_ShaderNodeScript_mode_set")
      .items(node_script_mode_items)
      .label("Script Source")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("use_auto_update")
      .sdna("flag", NODE_SCRIPT_AUTO_UPDATE)
      .label("Auto Update")
      .description(
          "Automatically update the shader when the .osl file changes (external scripts only)");

  srna.add_string("bytecode")
      .funcs("rna_ShaderNodeScript_bytecode_get",
             "rna_ShaderNodeScript_bytecode_length",
             "rna_ShaderNodeScript_bytecode_set")
      .label("Bytecode")
      .description("Compile bytecode for shader script node")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_string("bytecode_hash")
      .label("Bytecode Hash")
      .description("Hash of compile bytecode, for quick equality checking")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  /* needs to be reset to avoid bad pointer type in API functions below */
  srna.sdna_from("bNode", nullptr);

  /* API functions */

#  if 0 /* XXX TODO: use general node API for this. */
  rna::FunctionBuilder func = srna.add_function("find_socket", "rna_ShaderNodeScript_find_socket");
  func.description("Find a socket by name");
  func.add_string("name").label("Socket name").required();
  /*parm =*/func.add_bool("is_output").label("Output").description("Whether the socket is an output");
  func.add_pointer("result").struct_type("NodeSocket").function_return();

  func = srna.add_function("add_socket", "rna_ShaderNodeScript_add_socket");
  func.description("Add a socket").use_self_id();
  func.add_string("name").label("Name").required();
  func.add_enum("type")
      .label("Type")
      .items(rna_enum_node_socket_type_items)
      .default_value(SOCK_FLOAT)
      .required();
  /*parm =*/func.add_bool("is_output").label("Output").description("Whether the socket is an output");
  func.add_pointer("result").struct_type("NodeSocket").function_return();

  func = srna.add_function("remove_socket", "rna_ShaderNodeScript_remove_socket");
  func.description("Remove a socket").use_self_id();
  func.add_pointer("sock")
      .struct_type("NodeSocket")
      .label("Socket")
      .never_null()
      .required();
#  endif
}

static void def_sh_instance_output(BlenderRNA * /*brna*/, rna::StructBuilder srna)
{
  static const EnumPropertyItem transparency_order_items[] = {
      {0, "AUTO", 0, "Auto", "Use the default transparent draw order"},
      {SHD_INSTANCE_OUTPUT_BEFORE_ORIGINAL,
       "BEFORE_ORIGINAL",
       0,
       "Before Original",
       "Draw transparent instances before the original object's blended surfaces"},
      {SHD_INSTANCE_OUTPUT_AFTER_ORIGINAL,
       "AFTER_ORIGINAL",
       0,
       "After Original",
       "Draw transparent instances after the original object's blended surfaces"},
  };

  srna.add_bool("use_back_faces_only")
      .sdna("custom1", SHD_INSTANCE_OUTPUT_BACK_FACES_ONLY)
      .funcs(nullptr, "rna_InstanceOutput_back_faces_only_set")
      .animatable(false)
      .label("Back Faces Only")
      .description("Draw only the back faces of instances")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  /* Store the opt-out so existing nodes keep smooth deformation normals. */
  srna.add_bool("use_smooth_normals")
      .sdna_negative("custom2", 1)
      .animatable(false)
      .label("Smooth Normals")
      .description("Rebuild smooth normals after Position deformation. Disable to skip the extra "
                   "geometry pass and use per-face deformation instead")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_enum("transparency_order")
      .sdna_bitflag("custom1")
      .items(transparency_order_items)
      .animatable(false)
      .label("Transparency Order")
      .description("Draw order relative to the original object for blended surfaces only. "
                   "Opaque instances still write depth")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  static const EnumPropertyItem stencil_items[] = {
      {nodes::instance_stencil::None, "NONE", 0, "Off", "Draw instances normally"},
      {nodes::instance_stencil::Write,
       "WRITE",
       0,
       "Write Visible Mask",
       "Mark pixels matching the opaque scene depth without writing color or depth"},
      {nodes::instance_stencil::Test,
       "TEST",
       0,
       "Test Equal",
       "Blend this surface over matching mask pixels, ignoring scene depth"},
      {nodes::instance_stencil::Occlude,
       "OCCLUDE",
       0,
       "Occlude Only",
       "Block nearest-layer overlays behind this geometry without drawing its color"},
  };
  srna.add_enum("stencil_mode")
      .sdna_bitflag("custom1")
      .items(stencil_items)
      .animatable(false)
      .label("Stencil")
      .description("Use a private EEVEE mask after opaque surfaces and before transparency")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_int("stencil_reference")
      .funcs("rna_InstanceOutput_stencil_reference_get", "rna_InstanceOutput_stencil_reference_set")
      .range(1, 255)
      .default_value(1)
      .animatable(false)
      .label("Reference")
      .description("Use the same number for the mask and its overlay")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  static const EnumPropertyItem cull_items[] = {
      {0, "NONE", 0, "None", "Draw both sides"},
      {SHD_INSTANCE_OUTPUT_BACK_FACES_ONLY, "FRONT", 0, "Cull Front", "Draw only back faces"},
      {nodes::instance_stencil::cull_back, "BACK", 0, "Cull Back", "Draw only front faces"},
  };
  srna.add_enum("cull_mode")
      .sdna_bitflag("custom1")
      .items(cull_items)
      .animatable(false)
      .label("Cull Mode")
      .description("Faces to exclude from this instance pass")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("use_stencil_root")
      .sdna("custom1", nodes::instance_stencil::isolate_root)
      .animatable(false)
      .label("Isolate by Root")
      .description("Match only objects with the same top-level parent and reference. Enable on both mask and overlay")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_bool("use_stencil_nearest")
      .sdna("custom2", nodes::instance_stencil::nearest)
      .animatable(false)
      .label("Nearest Layer Only")
      .description("Blend only the closest geometry among enabled overlays and occluders with the same mask")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_float("stencil_max_distance")
      .sdna("custom3")
      .subtype(PROP_DISTANCE)
      .range(0.0f, FLT_MAX)
      .animatable(false)
      .label("Max Penetration")
      .description("Maximum view-axis distance between mask and overlay (zero is unlimited)")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");

  srna.add_int("stencil_queue")
      .funcs("rna_InstanceOutput_queue_get", "rna_InstanceOutput_queue_set")
      .range(0, 255)
      .animatable(false)
      .label("Overlay Queue")
      .description("Draw lower values first, after all masks and before ordinary transparency")
      .update(NC_NODE | NA_EDITED, "rna_Node_update");
}

void RNA_def_nodes_shader(BlenderRNA *brna)
{
  const auto define = [&](const char *base_name,
                          const char *struct_name,
                          void (*func)(BlenderRNA *, rna::StructBuilder) = nullptr) {
    StructRNA *srna = define_specific_node(brna, struct_name, base_name);
    if (func) {
      func(brna, srna);
    }
  };

  /* clang-format off */

  define("ShaderNode", "ShaderNodeAddShader");
  define("ShaderNode", "ShaderNodeAmbientOcclusion", def_sh_ambient_occlusion);
  define("ShaderNode", "ShaderNodeAttribute", def_sh_attribute);
  define("ShaderNode", "ShaderNodeBackground");
  define("ShaderNode", "ShaderNodeBevel", def_sh_bevel);
  define("ShaderNode", "ShaderNodeBlackbody");
  define("ShaderNode", "ShaderNodeBoneInfo", def_sh_bone_info);
  define("ShaderNode", "ShaderNodeWorldSunDirection", def_sh_world_sun_direction);
  define("ShaderNode", "ShaderNodeBrightContrast");
  define("ShaderNode", "ShaderNodeBsdfAnisotropic", def_glossy);
  define("ShaderNode", "ShaderNodeBsdfDiffuse");
  define("ShaderNode", "ShaderNodeBsdfGlass", def_glass);
  define("ShaderNode", "ShaderNodeBsdfHair", def_hair);
  define("ShaderNode", "ShaderNodeBsdfHairPrincipled", def_hair_principled);
  define("ShaderNode", "ShaderNodeBsdfMetallic", def_metallic);
  define("ShaderNode", "ShaderNodeBsdfPrincipled", def_principled);
  define("ShaderNode", "ShaderNodeBsdfOpenPBR");
  define("ShaderNode", "ShaderNodeBsdfRayPortal");
  define("ShaderNode", "ShaderNodeBsdfRefraction", def_refraction);
  define("ShaderNode", "ShaderNodeBsdfSheen", def_sheen);
  define("ShaderNode", "ShaderNodeBsdfToon", def_toon);
  define("ShaderNode", "ShaderNodeBsdfTranslucent");
  define("ShaderNode", "ShaderNodeBsdfTransparent");
  define("ShaderNode", "ShaderNodeBump", def_sh_bump);
  define("ShaderNode", "ShaderNodeCameraData");
  define("ShaderNode", "ShaderNodeClamp", def_clamp);
  define("ShaderNode", "ShaderNodeCombineColor", def_sh_combsep_color);
  define("ShaderNode", "ShaderNodeCombineXYZ");
  define("ShaderNode", "ShaderNodeDisplacement", def_sh_displacement);
  define("ShaderNode", "ShaderNodeEeveeSpecular");
  define("ShaderNode", "ShaderNodeEmission");
  define("ShaderNode", "ShaderNodeFloatCurve", def_float_curve);
  define("ShaderNode", "ShaderNodeFresnel");
  define("ShaderNode", "ShaderNodeGamma");
  define("ShaderNode", "ShaderNodeHairInfo");
  define("ShaderNode", "ShaderNodeHoldout");
  define("ShaderNode", "ShaderNodeHueSaturation");
  define("ShaderNode", "ShaderNodeIBLDiffuse");
  define("ShaderNode", "ShaderNodeIBLReflection");
  define("ShaderNode", "ShaderNodeInstanceOutputInput", def_common_zone_input);
  define("ShaderNode", "ShaderNodeInstanceOutputOutput", def_sh_instance_output);
  define("ShaderNode", "ShaderNodeInvert");
  define("ShaderNode", "ShaderNodeLayerWeight");
  define("ShaderNode", "ShaderNodeLightAccumulation");
  define("ShaderNode", "ShaderNodeLightEvaluation", def_light_evaluation);
  define("ShaderNode", "ShaderNodeLightFalloff");
  define("ShaderNode", "ShaderNodeLightInfo");
  define("ShaderNode", "ShaderNodeLightIterInternalInput");
  define("ShaderNode", "ShaderNodeLightIterInternalOutput");
  define("ShaderNode", "ShaderNodeLightPath");
  define("ShaderNode", "ShaderNodeMapping", def_sh_mapping);
  define("ShaderNode", "ShaderNodeMapRange", def_map_range);
  define("ShaderNode", "ShaderNodeMath", def_math);
  define("ShaderNode", "ShaderNodeMix", def_sh_mix);
  define("ShaderNode", "ShaderNodeMixRGB", def_mix_rgb);
  define("ShaderNode", "ShaderNodeMixShader");
  define("ShaderNode", "ShaderNodeNewGeometry");
  define("ShaderNode", "ShaderNodeNormal");
  define("ShaderNode", "ShaderNodeNormalMap", def_sh_normal_map);
  define("ShaderNode", "ShaderNodeObjectInfo");
  define("ShaderNode", "ShaderNodeOutputAOV", def_sh_output_aov);
  define("ShaderNode", "ShaderNodeOutputLight", def_sh_output);
  define("ShaderNode", "ShaderNodeOutputLineStyle", def_sh_output_linestyle);
  define("ShaderNode", "ShaderNodeOutputMaterial", def_sh_output);
  define("ShaderNode", "ShaderNodeOutputWorld", def_sh_output);
  define("ShaderNode", "ShaderNodeParticleInfo");
  define("ShaderNode", "ShaderNodePointInfo");
  define("ShaderNode", "ShaderNodeRadialTiling", def_sh_radial_tiling);
  define("ShaderNode", "ShaderNodeRaycast", def_sh_raycast);
  define("ShaderNode", "ShaderNodeReadFrameBuffer", def_sh_read_frame_buffer);
  define("ShaderNode", "ShaderNodeReadScreenBuffer", def_sh_read_screen_buffer);
  define("ShaderNode", "ShaderNodeRGB");
  define("ShaderNode", "ShaderNodeRGBCurve", def_rgb_curve);
  define("ShaderNode", "ShaderNodeRGBToBW");
  define("ShaderNode", "ShaderNodeScript", def_sh_script);
  define("ShaderNode", "ShaderNodeSeparateColor", def_sh_combsep_color);
  define("ShaderNode", "ShaderNodeSeparateXYZ");
  define("ShaderNode", "ShaderNodeSetFrameBuffer", def_sh_frame_buffer);
  define("ShaderNode", "ShaderNodeSetScreenBuffer", def_sh_set_screen_buffer);
  define("ShaderNode", "ShaderNodeShaderToRGB");
  define("ShaderNode", "ShaderNodeShadowRaycast");
  define("ShaderNode", "ShaderNodeSqueeze");
  define("ShaderNode", "ShaderNodeSubsurfaceScattering", def_sh_subsurface);
  define("ShaderNode", "ShaderNodeTangent", def_sh_tangent);
  define("ShaderNode", "ShaderNodeTexBrick", def_sh_tex_brick);
  define("ShaderNode", "ShaderNodeTexChecker", def_sh_tex_checker);
  define("ShaderNode", "ShaderNodeTexCoord", def_sh_tex_coord);
  define("ShaderNode", "ShaderNodeTexEnvironment", def_sh_tex_environment);
  define("ShaderNode", "ShaderNodeTexGabor", def_sh_tex_gabor);
  define("ShaderNode", "ShaderNodeTexGradient", def_sh_tex_gradient);
  define("ShaderNode", "ShaderNodeTexIES", def_sh_tex_ies);
  define("ShaderNode", "ShaderNodeTexImage", def_sh_tex_image);
  define("ShaderNode", "ShaderNodeTexImage3D", def_sh_tex_image_3d);
  define("ShaderNode", "ShaderNodeTexMagic", def_sh_tex_magic);
  define("ShaderNode", "ShaderNodeTexNoise", def_sh_tex_noise);
  define("ShaderNode", "ShaderNodeTexRealtimeSky", def_sh_tex_realtime_sky);
  define("ShaderNode", "ShaderNodeTexSky", def_sh_tex_sky);
  define("ShaderNode", "ShaderNodeTexVoronoi", def_sh_tex_voronoi);
  define("ShaderNode", "ShaderNodeTexWave", def_sh_tex_wave);
  define("ShaderNode", "ShaderNodeTexWhiteNoise", def_sh_tex_white_noise);
  define("ShaderNode", "ShaderNodeUVAlongStroke", def_sh_uvalongstroke);
  define("ShaderNode", "ShaderNodeUVMap", def_sh_uvmap);
  define("ShaderNode", "ShaderNodeValToRGB", def_colorramp);
  define("ShaderNode", "ShaderNodeValue");
  define("ShaderNode", "ShaderNodeVectorCurve", def_vector_curve);
  define("ShaderNode", "ShaderNodeVectorDisplacement", def_sh_vector_displacement);
  define("ShaderNode", "ShaderNodeVectorMath", def_vector_math);
  define("ShaderNode", "ShaderNodeVectorRotate", def_sh_vector_rotate);
  define("ShaderNode", "ShaderNodeVectorTransform", def_sh_vect_transform);
  define("ShaderNode", "ShaderNodeVertexColor", def_sh_vertex_color);
  define("ShaderNode", "ShaderNodeVertexFieldStatistics", def_sh_vertex_field);
  define("ShaderNode", "ShaderNodeVertexFieldNeighborhood", def_sh_vertex_field);
  define("ShaderNode", "ShaderNodeVertexInfo");
  define("ShaderNode", "ShaderNodeVertexNeighbor");
  define("ShaderNode", "ShaderNodeVolumeAbsorption");
  define("ShaderNode", "ShaderNodeVolumeInfo");
  define("ShaderNode", "ShaderNodeVolumePrincipled");
  define("ShaderNode", "ShaderNodeVolumeScatter", def_scatter);
  define("ShaderNode", "ShaderNodeVolumeCoefficients", def_volume_coefficients);
  define("ShaderNode", "ShaderNodeWavelength");
  define("ShaderNode", "ShaderNodeWireframe", def_sh_tex_wireframe);
  define("ShaderNode", "ShaderNodeGroup", def_group);

  /* clang-format on */
}

}  // namespace blender

#endif
