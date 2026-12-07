/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "BKE_attribute.hh"
#include "BKE_idprop.hh"
#include "BKE_image.hh"
#include "BKE_light.h"
#include "BKE_material.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"
#include "BKE_object.hh"
#include "BLI_array.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix.hh"
#include "BLI_math_matrix_c.hh"
#include "BLI_math_vector.hh"
#include "BLI_vector.hh"
#include "DNA_image_types.h"
#include "DNA_light_types.h"
#include "DNA_material_types.h"
#include "DNA_mesh_types.h"
#include "DNA_node_types.h"
#include "DNA_object_types.h"
#include "GPU_capabilities.hh"
#include "GPU_index_buffer.hh"
#include "GPU_ray_tracing.hh"
#include "GPU_shader.hh"
#include "GPU_storage_buffer.hh"
#include "GPU_vertex_buffer.hh"
#include "IMB_colormanagement.hh"
#include "IMB_imbuf.hh"
#include "eevee_instance.hh"
#include "eevee_world_irradiance.hh"

namespace blender::eevee {
namespace {
constexpr int max_cells = 4096;
constexpr int legacy_max_cells = 256;
constexpr int cell_table_size = max_cells * 2;
constexpr float base_spacing = 0.5f;
constexpr int records_per_cell = 10;

template<typename T> void hash_records(uint64_t &hash, Span<T> records)
{
  for (const uint8_t byte : records.template cast<uint8_t>()) {
    hash = (hash ^ byte) * 1099511628211ull;
  }
}

uint cell_hash(const int3 cell)
{
  const uint hash = uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^
                    uint(cell.z) * 83492791u;
  return (hash ^ (hash >> 16)) & (cell_table_size - 1);
}
constexpr int max_images = 128;
constexpr int max_image_dimension = 4096;
constexpr int max_image_pixels = 4 * 1024 * 1024;
constexpr int max_textured_primitives = 256 * 1024;

using Buffer = std::unique_ptr<gpu::StorageBuf, decltype(&GPU_storagebuf_free)>;

bool marked(const IDProperty *property)
{
  return property && ((property->type == IDP_BOOLEAN && IDP_bool_get(property)) ||
                      (property->type == IDP_INT && IDP_int_get(property)));
}

float3 emission_get(const IDProperty *property)
{
  if (!property || property->type != IDP_ARRAY || property->len != 3) {
    return float3(0.0f);
  }
  float3 emission;
  for (int axis = 0; axis < 3; axis++) {
    float value;
    switch (property->subtype) {
      case IDP_DOUBLE:
        value = float(IDP_array_double_get(property)[axis]);
        break;
      case IDP_FLOAT:
        value = IDP_array_float_get(property)[axis];
        break;
      case IDP_INT:
        value = float(IDP_array_int_get(property)[axis]);
        break;
      default:
        return float3(0.0f);
    }
    emission[axis] = std::isfinite(value) ? math::clamp(value, 0.0f, 65504.0f) : 0.0f;
  }
  return emission;
}
struct MaterialColor {
  float3 rgb = float3(0.0f);
  blender::Image *image = nullptr;
};

/* This detached cache does not evaluate shader graphs. Only these terminal nodes and
 * a directly linked Image Texture using the default UVs are evaluated at a hit. */
MaterialColor material_color(const blender::Material *material, const int node_type)
{
  if (!material || !material->nodetree ||
      material->surface_render_method != MA_SURFACE_METHOD_DEFERRED)
  {
    return {};
  }

  const bNodeTree &tree = *material->nodetree;
  const bNode *output = nullptr;
  for (const bNode &node : tree.nodes) {
    if (node.type_legacy != SH_NODE_OUTPUT_MATERIAL || !(node.flag & NODE_DO_OUTPUT) ||
        !ELEM(node.custom1, SHD_OUTPUT_ALL, SHD_OUTPUT_EEVEE))
    {
      continue;
    }
    output = &node;
    if (node.custom1 == SHD_OUTPUT_EEVEE) {
      break;
    }
  }
  if (!output) {
    return {};
  }
  const bNodeSocket *surface = bke::node_find_socket(*output, SOCK_IN, "Surface"_ustr);
  const bNode *source = nullptr;
  for (const bNodeLink &link : tree.links) {
    if (link.tosock == surface && (link.flag & NODE_LINK_VALID) && !link.is_muted()) {
      source = link.fromnode;
      break;
    }
  }
  if (!source || source->is_muted()) {
    return {};
  }
  const bool principled = source->type_legacy == SH_NODE_BSDF_PRINCIPLED;
  const bool emission = node_type == SH_NODE_EMISSION;
  if (!principled && source->type_legacy != node_type) {
    return {};
  }
  if (principled) {
    const auto constant = [&](const UString name, const float required) {
      const bNodeSocket *socket = bke::node_find_socket(*source, SOCK_IN, name);
      if (!socket || !socket->default_value) {
        return false;
      }
      for (const bNodeLink &link : tree.links) {
        if (link.tosock == socket) {
          return false;
        }
      }
      return socket->default_value_typed<bNodeSocketValueFloat>()->value == required;
    };
    if (!constant("Alpha"_ustr, 1.0f) ||
        (!emission && (!constant("Transmission Weight"_ustr, 0.0f) ||
                       !constant("Subsurface Weight"_ustr, 0.0f) ||
                       !constant("Metallic"_ustr, 0.0f))))
    {
      return {};
    }
  }
  const UString color_name = !principled ? "Color"_ustr :
                             emission    ? "Emission Color"_ustr :
                                           "Base Color"_ustr;
  const bNodeSocket *color = bke::node_find_socket(*source, SOCK_IN, color_name);
  const UString strength_name = principled ? "Emission Strength"_ustr : "Strength"_ustr;
  const bNodeSocket *strength = emission ? bke::node_find_socket(*source, SOCK_IN, strength_name) :
                                           nullptr;
  if (!color || !color->default_value ||
      (node_type == SH_NODE_EMISSION && (!strength || !strength->default_value)))
  {
    return {};
  }
  const bNodeLink *color_link = nullptr;
  for (const bNodeLink &link : tree.links) {
    if (strength && link.tosock == strength) {
      return {};
    }
    if (link.tosock == color) {
      if (color_link || !(link.flag & NODE_LINK_VALID) || link.is_muted()) {
        return {};
      }
      color_link = &link;
    }
  }
  const float energy = strength ? strength->default_value_typed<bNodeSocketValueFloat>()->value :
                                  1.0f;
  if (color_link) {
    const bNode *texture = color_link->fromnode;
    if (!texture || texture->type_legacy != SH_NODE_TEX_IMAGE || texture->is_muted() ||
        color_link->fromsock != bke::node_find_socket(*texture, SOCK_OUT, "Color"_ustr) ||
        !texture->storage || !std::isfinite(energy) || energy <= 0.0f)
    {
      return {};
    }
    const NodeTexImage &tex = *static_cast<const NodeTexImage *>(texture->storage);
    const TexMapping &mapping = tex.base.tex_mapping;
    if (tex.projection != SHD_PROJ_FLAT || tex.interpolation != SHD_INTERP_LINEAR ||
        tex.extension != SHD_IMAGE_EXTENSION_REPEAT ||
        (!(mapping.flag & TEXMAP_UNIT_MATRIX) && !is_identity_m4(mapping.mat)) ||
        (mapping.flag & (TEXMAP_CLIP_MIN | TEXMAP_CLIP_MAX)))
    {
      return {};
    }
    const bNodeSocket *vector = bke::node_find_socket(*texture, SOCK_IN, "Vector"_ustr);
    const bNodeSocket *alpha = bke::node_find_socket(*texture, SOCK_OUT, "Alpha"_ustr);
    if (!vector || !alpha) {
      return {};
    }
    for (const bNodeLink &link : tree.links) {
      if (link.tosock == vector || link.fromsock == alpha) {
        return {};
      }
    }
    blender::Image *image = id_cast<blender::Image *>(texture->id);
    if (!image || !ELEM(image->source, IMA_SRC_FILE, IMA_SRC_GENERATED) ||
        !ELEM(image->type, IMA_TYPE_IMAGE, IMA_TYPE_UV_TEST) || (image->flag & IMA_USE_VIEWS))
    {
      return {};
    }
    return {float3(energy), image};
  }

  const float *rgba = color->default_value_typed<bNodeSocketValueRGBA>()->value;
  float3 radiance;
  for (int axis : IndexRange(3)) {
    const float value = rgba[axis] * energy;
    radiance[axis] = std::isfinite(value) ? math::clamp(value, 0.0f, 65504.0f) : 0.0f;
  }
  return {radiance, nullptr};
}

/* Copy scene-linear texels so ray hits never hold borrowed ImBuf memory. */
int image_upload(blender::Image *image, Vector<uint4> &meta, Vector<float4> &pixels)
{
  if (meta.size() >= max_images || pixels.size() >= max_image_pixels) {
    return 0;
  }
  void *lock = nullptr;
  ImBuf *buffer = BKE_image_acquire_ibuf(image, nullptr, &lock);
  if (!buffer || buffer->x <= 0 || buffer->y <= 0 || buffer->x > max_image_dimension ||
      buffer->y > max_image_dimension ||
      (!buffer->float_data() && !buffer->byte_data()) ||
      (buffer->float_data() && !ELEM(buffer->channels, 1, 3, 4)) ||
      IMB_get_pixel_count(buffer) > size_t(max_image_pixels - pixels.size()))
  {
    BKE_image_release_ibuf(image, buffer, lock);
    return 0;
  }
  const int offset = int(pixels.size());
  pixels.resize(offset + int(IMB_get_pixel_count(buffer)));
  MutableSpan<float4> texels = pixels.as_mutable_span().drop_front(offset);
  IMB_colormanagement_imbuf_to_float_texture(
      texels.cast<float>().data(), 0, 0, buffer->x, buffer->y, buffer, true);
  meta.append(uint4(offset, buffer->x, buffer->y, 0));
  BKE_image_release_ibuf(image, buffer, lock);
  for (float4 &texel : texels) {
    for (const int channel : IndexRange(3)) {
      if (!std::isfinite(texel[channel])) {
        texel[channel] = 0.0f;
      }
    }
  }
  return int(meta.size());
}

/* Keep the texture buffer bindings valid even in constant-only scenes. */
template<typename T> Buffer upload_texture_buffer(Span<T> data, const char *name)
{
  const T dummy(0);
  return Buffer(GPU_storagebuf_create_ex(data.is_empty() ? sizeof(T) : data.size_in_bytes(),
                                         data.is_empty() ? &dummy : data.data(),
                                         GPU_USAGE_STATIC,
                                         name),
                GPU_storagebuf_free);
}

struct MeshGeometry {
  gpu::VertBufPtr vertices;
  gpu::IndexBufPtr indices;
  gpu::BottomLevelASPtr blas;
};

/* Keep the index stream and hit records in identical, unsorted triangle order. */
MeshGeometry build_geometry(const Mesh &mesh)
{
  const Span<float3> positions = mesh.vert_positions();
  const Span<int> corners = mesh.corner_verts();
  Vector<uint3> indices;
  for (const int3 &tri : mesh.corner_tris()) {
    indices.append(uint3(corners[tri.x], corners[tri.y], corners[tri.z]));
  }
  GPUVertFormat format{};
  const uint attr = GPU_vertformat_attr_add(&format, "pos", gpu::VertAttrType::SFLOAT_32_32_32);
  MeshGeometry geometry;
  geometry.vertices.reset(GPU_vertbuf_create_with_format(format));
  GPU_vertbuf_data_alloc(*geometry.vertices, positions.size());
  GPU_vertbuf_attr_fill(geometry.vertices.get(), attr, positions.data());
  geometry.indices.reset(GPU_indexbuf_build_from_memory(
      GPU_PRIM_TRIS, indices.as_span().cast<uint32_t>().data(), indices.size(), 0, positions.size() - 1, false));
  geometry.blas.reset(GPU_ray_tracing_blas_alloc("EEVEE Irradiance Mesh"));
  geometry.blas->add_geometry(*geometry.indices, *geometry.vertices);
  geometry.blas->build();
  return geometry;
}
}  // namespace

struct WorldIrradiance::State {
  Vector<MeshGeometry> geometries;
  gpu::TopLevelASPtr scene_as;
  Vector<int> instance_offsets;
  Buffer instance_buf{nullptr, GPU_storagebuf_free};
  Vector<Bounds<float3>> receiver_bounds;
  Vector<float4> positions;
  Buffer cell_table_buf{nullptr, GPU_storagebuf_free};
  float spacing = base_spacing;
  bool automatic = false;
  Vector<float4> suns;
  Buffer sun_buf{nullptr, GPU_storagebuf_free};
  /* Three float4 records per primitive: emission, diffuse color, local normal.
   * The w lanes hold 1-based image, image, and UV record indices (0 means absent). */
  Vector<float4> surfaces;
  Vector<float4> hit_uvs;
  Vector<uint4> image_meta;
  Vector<float4> image_pixels;
  Map<blender::Image *, int> image_indices;
  Buffer hit_uvs_buf{nullptr, GPU_storagebuf_free};
  Buffer image_meta_buf{nullptr, GPU_storagebuf_free};
  Buffer image_pixels_buf{nullptr, GPU_storagebuf_free};
  Buffer cell_buf{nullptr, GPU_storagebuf_free};
  Buffer surfaces_buf{nullptr, GPU_storagebuf_free};
  Buffer cache_buf{nullptr, GPU_storagebuf_free};
  gpu::StaticShader update_shader{"eevee_world_irradiance_update"};
  gpu::StaticShader resolve_shader{"eevee_world_irradiance_resolve"};
  Buffer params_buf{nullptr, GPU_storagebuf_free};
  uint64_t geometry_hash = 0;
  uint64_t history_hash = 0;
  int history_count = 0;
  int history_frame = 0;
  bool ready = false;
};

WorldIrradiance::WorldIrradiance(Instance &inst) : inst_(inst) {}
WorldIrradiance::~WorldIrradiance()
{
  if (empty_query_) {
    GPU_storagebuf_free(empty_query_);
  }
}

void WorldIrradiance::begin_sync()
{
  if (!empty_query_) {
    const float4 empty(0.0f);
    empty_query_ = GPU_storagebuf_create_ex(sizeof(empty), &empty, GPU_USAGE_STATIC,
                                            "Disabled Irradiance Query");
  }
  query_table_ = query_cache_ = query_params_ = empty_query_;
  const char *enabled = std::getenv("BLENDER_EEVEE_WORLD_IRRADIANCE");
  const bool automatic = (inst_.scene->eevee.flag & SCE_EEVEE_WORLD_DIFFUSE) != 0;
  const bool legacy = enabled && std::strcmp(enabled, "1") == 0;
  if ((!automatic && !legacy) || !GPU_ray_query_support() || inst_.is_baking())
  {
    state_.reset();
    return;
  }
  if (!state_) {
    state_ = std::make_unique<State>();
  }
  State &state = *state_;
  state.geometry_hash = 14695981039346656037ull;
  state.scene_as.reset();
  state.geometries.clear();
  state.instance_offsets.clear();
  state.automatic = automatic;
  state.spacing = base_spacing;
  state.receiver_bounds.clear();
  state.positions.clear();
  state.suns.clear();
  state.surfaces.clear();
  state.hit_uvs.clear();
  state.image_meta.clear();
  state.image_pixels.clear();
  state.image_indices.clear();
  state.ready = false;
}

void WorldIrradiance::sync_light(const draw::ObjectRef &ref)
{
  if (!state_ || !inst_.use_scene_lights() || (ref.object->visibility_flag & OB_HIDE_DIFFUSE)) {
    return;
  }
  const blender::Light &light = DRW_object_get_data_for_drawing<const blender::Light>(*ref.object);
  const bool is_sun = light.type == LA_SUN;
  const bool is_spot = light.type == LA_SPOT;
  const bool is_area = light.type == LA_AREA;
  if (!(is_sun || is_spot || is_area || light.type == LA_LOCAL)) {
    return;
  }
  const bool is_ellipse = is_area && ELEM(light.area_shape, LA_AREA_DISK, LA_AREA_ELLIPSE);
  const float kind = is_sun ? 0.0f : is_spot ? 2.0f : is_area ? (is_ellipse ? 4.0f : 3.0f) : 1.0f;
  const float3 color = BKE_light_color(light) * (BKE_light_power(light) * light.diff_fac);
  int count = 0;
  for (int offset = 0; offset < state_->suns.size(); offset += 5) {
    count += (state_->suns[offset + 1].w == 0.0f) == is_sun;
  }
  for (const int i : IndexRange(ref.instances_count())) {
    if (count >= (is_sun ? 8 : 32)) {
      break;
    }
    const float4x4 transform = ref.object_to_world(i);
    const float3 direction = math::normalize(float3(transform.z_axis()));
    if ((is_sun || is_spot || is_area) && math::length_squared(direction) == 0.0f) {
      continue;
    }
    float3 energy = color;
    float3 axis_x(0.0f), axis_y(0.0f);
    float cutoff = 0.0f, blend = 0.0f;
    float radius_squared = light.radius * light.radius;
    if (is_area) {
      const float size_y = ELEM(light.area_shape, LA_AREA_RECT, LA_AREA_ELLIPSE) ?
                               light.area_sizey :
                               light.area_size;
      axis_x = float3(transform.x_axis()) * (light.area_size * 0.5f);
      axis_y = float3(transform.y_axis()) * (size_y * 0.5f);
      const float area = 4.0f * math::length(math::cross(axis_x, axis_y)) *
                         (is_ellipse ? 0.7853981634f : 1.0f);
      if (area <= 0.0f) {
        continue;
      }
      /* Squared radius of one of the four equal-area quadrature patches. */
      radius_squared = area * (0.3183098862f / 4.0f);
      /* Convert flux to radiance times area; quadrature divides by the sample count. */
      energy *= (light.mode & LA_UNNORMALIZED ? area : 1.0f) * 0.3183098862f;
    }
    else if (!is_sun) {
      /* Convert punctual light flux to intensity. */
      energy *= (light.mode & LA_UNNORMALIZED ? BKE_light_area(light, transform) : 1.0f) *
                0.07957747155f;
      if (is_spot) {
        const float scale_z = math::length(float3(transform.z_axis()));
        const float3 x = transform.x_axis();
        const float3 y = transform.y_axis();
        axis_x = math::normalize(x) * (scale_z / math::max(math::length(x), 1e-8f));
        axis_y = math::normalize(y) * (scale_z / math::max(math::length(y), 1e-8f));
        cutoff = std::cos(light.spotsize * 0.5f);
        blend = (1.0f - cutoff) * light.spotblend;
      }
    }
    state_->suns.append(float4(is_sun ? direction : float3(transform.location()),
                              (light.mode & LA_SHADOW) ? 1.0f : 0.0f));
    state_->suns.append(float4(energy, kind));
    state_->suns.append(float4(direction, cutoff));
    state_->suns.append(float4(axis_x, blend));
    state_->suns.append(float4(axis_y, radius_squared));
    count++;
  }
}

void WorldIrradiance::sync_mesh(draw::ObjectRef &ref)
{
  if (!state_) {
    return;
  }
  State &state = *state_;
  Object *object = ref.object;
  const IDProperty *props = object->id.properties;
  const IDProperty *emission_override = props ?
                                            IDP_GetPropertyFromGroup(props, "eevee_irradiance_emission") :
                                            nullptr;
  const bool receiver = state.automatic ||
                        (props && marked(IDP_GetPropertyFromGroup(props, "eevee_irradiance_receiver")));
  const bool occluder = state.automatic ||
                        (props && marked(IDP_GetPropertyFromGroup(props, "eevee_irradiance_occluder")));
  if (receiver) {
    if (const std::optional<Bounds<float3>> bounds = BKE_object_boundbox_get(object)) {
      for (int i : IndexRange(ref.instances_count())) {
        const float4x4 transform = ref.object_to_world(i);
        float3 lo(1e30f), hi(-1e30f);
        for (int corner : IndexRange(8)) {
          const float3 local((corner & 1) ? bounds->max.x : bounds->min.x,
                             (corner & 2) ? bounds->max.y : bounds->min.y,
                             (corner & 4) ? bounds->max.z : bounds->min.z);
          const float3 p = math::transform_point(transform, local);
          lo = math::min(lo, p);
          hi = math::max(hi, p);
        }
        state.receiver_bounds.append({lo, hi});
      }
    }
  }
  const Mesh *mesh = BKE_object_get_evaluated_mesh(object);
  if (!mesh || mesh->corner_tris().is_empty()) {
    return;
  }
  VArray<float2> uvs;
  const StringRef uv_name = mesh->default_uv_map_name();
  if (!uv_name.is_empty() && state.hit_uvs.size() / 2 < max_textured_primitives) {
    uvs = mesh->attributes().lookup<float2>(uv_name, bke::AttrDomain::Corner).varray;
  }
  auto encode_color = [&](const MaterialColor &color) {
    if (!color.image) {
      return float4(color.rgb, 0.0f);
    }
    if (!uvs) {
      return float4(0.0f);
    }
    const int *cached_index = state.image_indices.lookup_ptr(color.image);
    if (cached_index) {
      return float4(color.rgb, float(*cached_index));
    }
    const int index = image_upload(color.image, state.image_meta, state.image_pixels);
    if (!index) {
      return float4(0.0f);
    }
    state.image_indices.add_new(color.image, index);
    return float4(color.rgb, float(index));
  };
  struct SurfaceColor {
    float4 emission;
    float4 diffuse;
  };
  Vector<SurfaceColor> materials;
  bool emits = false;
  bool has_textured_emission = false;
  for (int slot = 0; slot < max_ii(1, object->totcol); slot++) {
    const blender::Material *material = BKE_object_material_get_eval(object, slot + 1);
    const float4 emission = emission_override ? float4(emission_get(emission_override), 0.0f) :
                                                encode_color(
                                                    material_color(material, SH_NODE_EMISSION));
    materials.append({emission, float4(0.0f)});
    emits |= emission != float4(0.0f);
    has_textured_emission |= emission.w != 0.0f;
  }
  if (!occluder && !emits) {
    return;
  }
  for (const int slot : materials.index_range()) {
    const blender::Material *material = BKE_object_material_get_eval(object, slot + 1);
    const MaterialColor diffuse = material_color(material, SH_NODE_BSDF_DIFFUSE);
    materials[slot].diffuse = encode_color({math::min(diffuse.rgb, float3(1.0f)), diffuse.image});
  }
  const Span<int3> triangles = mesh->corner_tris();
  const Span<int> tri_faces = mesh->corner_tri_faces();
  const Span<int> corners = mesh->corner_verts();
  const Span<float3> positions = mesh->vert_positions();
  const VArray<int> material_indices = mesh->attributes().lookup_or_default<int>(
      "material_index", bke::AttrDomain::Face, 0).varray;
  const int primitive_offset = int(state.surfaces.size() / 3);
  const int64_t uv_offset = state.hit_uvs.size();
  bool emits_on_triangle = false;
  for (const int i : triangles.index_range()) {
    const int3 tri = triangles[i];
    const float3 a = positions[corners[tri.x]];
    const float3 b = positions[corners[tri.y]];
    const float3 c = positions[corners[tri.z]];
    const float3 normal = math::normalize(math::cross(b - a, c - a));
    SurfaceColor color = materials[math::clamp(material_indices[tri_faces[i]],
                                               0,
                                               int(materials.size()) - 1)];
    float uv_record = 0.0f;
    if (color.emission.w != 0.0f || color.diffuse.w != 0.0f) {
      if (state.hit_uvs.size() / 2 < max_textured_primitives) {
        const float2 uv0 = uvs[tri.x];
        const float2 uv1 = uvs[tri.y];
        const float2 uv2 = uvs[tri.z];
        /* Reject non-finite UVs and values too large for meaningful fractional coordinates. */
        const auto valid_uv = [](const float2 uv) {
          return std::abs(uv.x) <= 1000000.0f && std::abs(uv.y) <= 1000000.0f;
        };
        if (valid_uv(uv0) && valid_uv(uv1) && valid_uv(uv2)) {
          uv_record = float(state.hit_uvs.size() / 2 + 1);
          state.hit_uvs.append(float4(uv0.x, uv0.y, uv1.x, uv1.y));
          state.hit_uvs.append(float4(uv2.x, uv2.y, 0.0f, 0.0f));
        }
      }
      if (uv_record == 0.0f) {
        if (color.emission.w != 0.0f) {
          color.emission = float4(0.0f);
        }
        if (color.diffuse.w != 0.0f) {
          color.diffuse = float4(0.0f);
        }
      }
    }
    emits_on_triangle |= color.emission != float4(0.0f);
    state.surfaces.append(color.emission);
    state.surfaces.append(color.diffuse);
    state.surfaces.append(float4(normal, uv_record));
  }
  if (!occluder && has_textured_emission && !emits_on_triangle) {
    state.surfaces.resize(int64_t(primitive_offset) * 3);
    state.hit_uvs.resize(uv_offset);
    return;
  }
  if (state.automatic) {
    hash_records(state.geometry_hash, positions);
    hash_records(state.geometry_hash, corners);
    hash_records(state.geometry_hash, triangles);
  }
  state.geometries.append(build_geometry(*mesh));
  if (!state.scene_as) {
    state.scene_as.reset(GPU_ray_tracing_tlas_alloc("EEVEE World Irradiance"));
  }
  for (const int i : IndexRange(ref.instances_count())) {
    const float4x4 transform = ref.object_to_world(i);
    if (state.scene_as->add_instance(*state.geometries.last().blas, transform).id >= 0) {
      if (state.automatic) {
        hash_records(state.geometry_hash, Span<float4x4>(&transform, 1));
      }
      state.instance_offsets.append(primitive_offset);
    }
  }
}

void WorldIrradiance::update()
{
  if (!state_ || state_->receiver_bounds.is_empty() || state_->instance_offsets.is_empty()) {
    return;
  }
  State &state = *state_;
  gpu::Shader *update = state.update_shader.get();
  if (!update || (!state.automatic && state.ready)) {
    return;
  }
  if (!state.ready) {
    const int limit = state.automatic ? max_cells : legacy_max_cells;
    Array<int4> table(cell_table_size, int4(0));
    /* Coarsen the grid when the scene exceeds the cell budget so objects later in
     * synchronization order still receive indirect light. */
    for (;;) {
      bool full = false;
      table.fill(int4(0));
      state.positions.clear();
      for (const Bounds<float3> &bounds : state.receiver_bounds) {
        const float3 lo = math::floor(bounds.min / state.spacing);
        const float3 hi = math::ceil(bounds.max / state.spacing);
        if (!(math::reduce_min(lo) >= -1000000.0f && math::reduce_max(hi) <= 1000000.0f)) {
          continue;
        }
        const int3 low(lo), high(hi);
        for (int z = low.z; z <= high.z && !full; z++) {
          for (int y = low.y; y <= high.y && !full; y++) {
            for (int x = low.x; x <= high.x; x++) {
              const int3 cell(x, y, z);
              uint slot = cell_hash(cell);
              while (table[slot].w != 0 && int3(table[slot].x, table[slot].y, table[slot].z) != cell) {
                slot = (slot + 1) & (cell_table_size - 1);
              }
              if (table[slot].w == 0) {
                if (state.positions.size() == limit) {
                  full = true;
                  break;
                }
                state.positions.append(float4(float3(cell) * state.spacing, 0.0f));
                table[slot] = int4(cell, int(state.positions.size()));
              }
            }
          }
        }
        if (full) {
          break;
        }
      }
      if (!full || !state.automatic) {
        break;
      }
      state.spacing *= 2.0f;
    }
    if (state.positions.is_empty()) {
      return;
    }
    state.cell_table_buf = upload_texture_buffer(table.as_span(), "Irradiance Cell Lookup");

    state.scene_as->build();
    state.cell_buf.reset(GPU_storagebuf_create_ex(
        state.positions.size() * sizeof(float4), state.positions.data(), GPU_USAGE_STATIC, "Irradiance Cells"));
    state.instance_buf.reset(GPU_storagebuf_create_ex(state.instance_offsets.as_span().size_in_bytes(),
                                                      state.instance_offsets.data(),
                                                      GPU_USAGE_STATIC,
                                                      "Irradiance Instance Offsets"));
    state.surfaces_buf.reset(GPU_storagebuf_create_ex(
        state.surfaces.size() * sizeof(float4), state.surfaces.data(), GPU_USAGE_STATIC, "Irradiance Surfaces"));
    state.hit_uvs_buf = upload_texture_buffer(state.hit_uvs.as_span(), "Irradiance Hit UVs");
    state.image_meta_buf = upload_texture_buffer(state.image_meta.as_span(),
                                                  "Irradiance Image Metadata");
    state.image_pixels_buf = upload_texture_buffer(state.image_pixels.as_span(),
                                                    "Irradiance Image Pixels");
    uint64_t hash = state.geometry_hash;
    hash_records(hash, state.positions.as_span());
    hash_records(hash, state.instance_offsets.as_span());
    if (state.automatic) {
      hash_records(hash, state.suns.as_span());
      hash_records(hash, state.surfaces.as_span());
      hash_records(hash, state.hit_uvs.as_span());
      hash_records(hash, state.image_meta.as_span());
      hash_records(hash, state.image_pixels.as_span());
      hash_records(hash, Span<float>(&state.spacing, 1));
    }
    const int frame = inst_.scene->r.cfra;
    const int64_t frame_step = int64_t(frame) - state.history_frame;
    if (!state.cache_buf || hash != state.history_hash || frame_step < 0 || frame_step > 1 ||
        !state.automatic)
    {
      state.history_count = 0;
      state.cache_buf.reset(GPU_storagebuf_create_ex(
          state.positions.size() * records_per_cell * sizeof(float4),
          nullptr,
          GPU_USAGE_DEVICE_ONLY,
          "Irradiance Coefficients"));
    }
    state.history_frame = frame;
    state.history_hash = hash;
    const float4 params(state.spacing, float(cell_table_size - 1), 0.0f, 0.0f);
    state.params_buf.reset(GPU_storagebuf_create_ex(sizeof(params), &params, GPU_USAGE_STATIC,
                                                   "Irradiance Query Parameters"));
    state.sun_buf = upload_texture_buffer(state.suns.as_span(), "Irradiance Lights");
    state.ready = true;
  }
  query_table_ = state.cell_table_buf.get();
  query_cache_ = state.cache_buf.get();
  query_params_ = state.params_buf.get();
  PassSimple pass("World Irradiance Update");
  pass.shader_set(update);
  pass.bind_ssbo("cell_pos", state.cell_buf.get());
  pass.bind_ssbo("instance_offsets", state.instance_buf.get());
  pass.bind_ssbo("hit_surfaces", state.surfaces_buf.get());
  pass.bind_ssbo("hit_uvs", state.hit_uvs_buf.get());
  pass.bind_ssbo("image_meta", state.image_meta_buf.get());
  pass.bind_ssbo("image_pixels", state.image_pixels_buf.get());
  pass.bind_ssbo("sun_data", state.sun_buf.get());
  pass.push_constant("sun_count", int(state.suns.size() / 5));
  pass.bind_ssbo("cache_out", state.cache_buf.get());
  pass.bind_tlas("scene_as", state.scene_as.get());
  const int cell_count = int(state.positions.size());
  pass.push_constant("cell_count", cell_count);
  pass.push_constant("spacing", state.spacing);
  const uint seed = state.automatic ? uint(state.history_frame) * 0x9e3779b9u +
                                        uint(inst_.sampling.sample_index()) : 0u;
  pass.push_constant("seed", int(seed & 0x7fffffffu));
  pass.push_constant("history_weight", float(state.history_count) / (state.history_count + 1));
  pass.dispatch(int3((cell_count + 31) / 32, 1, 1));
  pass.barrier(GPU_BARRIER_SHADER_STORAGE);
  inst_.manager->submit(pass);
  state.history_count = math::min(state.history_count + 1, 31);
}

void WorldIrradiance::resolve(draw::View &view)
{
  if (!state_ || !state_->ready) {
    return;
  }
  gpu::Shader *resolve = state_->resolve_shader.get();
  if (!resolve) {
    return;
  }
  PassSimple pass("World Irradiance Resolve");
  pass.state_set(DRW_STATE_WRITE_COLOR | DRW_STATE_BLEND_ADD_FULL);
  pass.shader_set(resolve);
  bind_resources(pass);
  inst_.gbuffer.bind_resources(pass);
  inst_.hiz_buffer.front.bind_resources(pass);
  pass.draw_procedural(GPU_PRIM_TRIS, 1, 3);
  inst_.manager->submit(pass, view);
}
}  // namespace blender::eevee
