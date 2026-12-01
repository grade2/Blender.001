/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "BLI_span.hh"
#include "BLI_vector.hh"
#include "NOD_compute_types.hh"
#include "draw_compute_shared.hh"
#include <string>

namespace blender::gpu {
class Shader;
class StorageBuf;
}  // namespace blender::gpu
namespace blender::draw::compute {
using Instance = ComputeInstance;
using StreamHeader = ComputeStreamHeader;
using GeometryDraw = ComputeGeometryDraw;
using IndirectCommand = ComputeIndirectCommand;

/** Frame evaluation owner. Embed once in draw::Manager, never once per material/pass.
 * All counts remain on the GPU. The host uploads only source records and finite graph IR.
 * Stages execute in declared order, separated by a storage barrier. */
class Runtime {
 private:
  gpu::StorageBuf *records_ = nullptr;
  gpu::StorageBuf *headers_ = nullptr;
  gpu::StorageBuf *seeds_ = nullptr;
  gpu::StorageBuf *instructions_ = nullptr;
  gpu::StorageBuf *expressions_ = nullptr;
  gpu::StorageBuf *matrices_ = nullptr;
  gpu::StorageBuf *commands_ = nullptr;
  gpu::StorageBuf *roots_ = nullptr;
  gpu::StorageBuf *buffers_ = nullptr;
  gpu::StorageBuf *geometry_draws_ = nullptr;
  gpu::StorageBuf *bucket_records_ = nullptr;
  gpu::Shader *shader_ = nullptr;
  gpu::Shader *bucket_shader_ = nullptr;
  uint32_t record_capacity_ = 0;
  uint32_t output_stream_ = 0;
  uint32_t output_offset_ = 0;
  uint32_t stream_count_ = 0;
  uint32_t bucket_count_ = 0;
  std::string error_;

 public:
  struct Context {
    float seconds = 0.0f;
    float frame = 0.0f;
    float3 camera_position = float3(0.0f);
    float3 camera_direction = float3(0.0f, 0.0f, -1.0f);
    float2 viewport_size = float2(1.0f);
  };
  Runtime() = default;
  ~Runtime();
  Runtime(const Runtime &) = delete;
  Runtime &operator=(const Runtime &) = delete;
  /** Identity is stable,parent,root,copy; geometry.x is a prepared geometry handle.
   * Transform is object-to-world; Transform stages append object-local TRS.
   * Current stages copy seeds. Each later stage refers only to preceding stage IDs.
   * Buffer stages use the same bounded slot layout but float4 elements.
   * max 128 expressions, 256 stages, 65536 records total, 4096 per stream.
   * The first deterministic implementation uses a serial GPU invocation per stage;
   * these explicit limits bound dispatch work, not a claim of parallel scalability. */
  bool evaluate(const nodes::compute::Program &program, Span<Instance> seeds);
  bool evaluate(const nodes::compute::Program &program,
                Span<Instance> seeds,
                const Context &context);
  /** Stable bucket compaction for selected geometry handle and determinant sign.
   * Commands are indexed indirect structs, stride sizeof(IndirectCommand).
   * bucket=geometryIndex*2+negativeDeterminant. The final instance mapping is in
   * bucket_records(), with commands[bucket].first_instance giving its offset.
   * GeometryDraw must describe actual cached mesh index ranges. */
  bool build_draw_commands(Span<GeometryDraw> geometry);
  void reset();
  gpu::StorageBuf *records() const
  {
    return records_;
  }
  gpu::StorageBuf *stream_headers() const
  {
    return headers_;
  }
  gpu::StorageBuf *indirect_commands() const
  {
    return commands_;
  }
  gpu::StorageBuf *buffer_values() const
  {
    return buffers_;
  }
  gpu::StorageBuf *bucket_records() const
  {
    return bucket_records_;
  }
  uint32_t output_stream() const
  {
    return output_stream_;
  }
  uint32_t output_offset() const
  {
    return output_offset_;
  }
  uint32_t record_capacity() const
  {
    return record_capacity_;
  }
  uint32_t bucket_count() const
  {
    return bucket_count_;
  }
  const std::string &error() const
  {
    return error_;
  }
};
}  // namespace blender::draw::compute
