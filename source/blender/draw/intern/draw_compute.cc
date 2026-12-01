/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "draw_compute.hh"

#include "BLI_set.hh"
#include "GPU_capabilities.hh"
#include "GPU_compute.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include <algorithm>
#include <limits>

namespace blender::draw::compute {
namespace {
void release(gpu::StorageBuf *&buffer)
{
  if (buffer != nullptr) {
    GPU_storagebuf_free(buffer);
    buffer = nullptr;
  }
}
template<typename T> gpu::StorageBuf *upload(Span<T> values, const char *name)
{
  return GPU_storagebuf_create_ex(std::max(sizeof(T), size_t(values.size_in_bytes())),
                                  values.is_empty() ? nullptr : values.data(),
                                  GPU_USAGE_DYNAMIC,
                                  name);
}
void bind(gpu::Shader *shader, const char *name, gpu::StorageBuf *buffer)
{
  GPU_storagebuf_bind(buffer, GPU_shader_get_ssbo_binding(shader, name));
}
}  // namespace

Runtime::~Runtime()
{
  reset();
  if (shader_) {
    GPU_shader_free(shader_);
  }
  if (bucket_shader_) {
    GPU_shader_free(bucket_shader_);
  }
}
void Runtime::reset()
{
  release(records_);
  release(headers_);
  release(seeds_);
  release(instructions_);
  release(expressions_);
  release(matrices_);
  release(commands_);
  release(roots_);
  release(buffers_);
  release(geometry_draws_);
  release(bucket_records_);
  record_capacity_ = output_stream_ = output_offset_ = stream_count_ = bucket_count_ = 0;
  error_.clear();
}

bool Runtime::evaluate(const nodes::compute::Program &program, Span<Instance> seeds)
{
  return evaluate(program, seeds, Context{});
}

bool Runtime::evaluate(const nodes::compute::Program &program,
                       Span<Instance> seeds,
                       const Context &context)
{
  using namespace nodes::compute;
  reset();
  auto fail = [&](const char *message) {
    error_ = message;
    return false;
  };
  if (program.instructions.is_empty() || program.instructions.size() > 256 ||
      program.expressions.size() > 128 || program.outputs.is_empty() || seeds.size() > 4096)
  {
    return fail(
        "Compute runtime requires 1..256 stages, <=128 expressions, outputs and <=4096 seeds");
  }
  if (program.capacities.size() != program.instructions.size()) {
    return fail("Compute stream capacities do not match the instruction table");
  }
  auto buffer_operation = [](Op op) {
    return uint32_t(op) >= uint32_t(Op::BufferAllocate) &&
           uint32_t(op) <= uint32_t(Op::BufferReduce);
  };
  if (program.matrices.size() > 16) {
    return fail("Compute matrix table exceeds 16 matrices");
  }
  if (program.attributes.size() > 8)
    return fail("Compute program exceeds eight named instance attributes");
  Set<std::string> attribute_names;
  for (const auto &attribute : program.attributes) {
    if (attribute.name.empty() || !attribute_names.add(attribute.name) ||
        uint32_t(attribute.type) > 4)
      return fail("Invalid named instance attribute schema");
  }
  Vector<StreamHeader> headers;
  Vector<ComputeInstruction> instructions;
  Vector<ComputeExpression> expressions;
  uint32_t total = 0;
  auto expression_valid = [&](int e) { return e >= -1 && e < program.expressions.size(); };
  for (const int64_t i : program.instructions.index_range()) {
    const Instruction &instruction = program.instructions[i];
    const uint32_t capacity = program.capacities[i];
    if (instruction.dst != i || capacity == 0 || capacity > 4096 ||
        capacity != instruction.capacity || total + capacity > 65536)
    {
      return fail("Compute stream capacity/destination is invalid or exceeds the explicit budget");
    }
    if (instruction.op != Op::Current && instruction.op != Op::BufferAllocate &&
        instruction.src_a >= i)
    {
      return fail("Compute instruction references a stream before its producing stage");
    }
    if (instruction.op == Op::Join && instruction.src_b >= i) {
      return fail("Join references an unavailable second stream");
    }
    if (!expression_valid(instruction.value) || !expression_valid(instruction.translation) ||
        !expression_valid(instruction.rotation) || !expression_valid(instruction.scale) ||
        !expression_valid(instruction.index))
    {
      return fail("Compute instruction references an invalid value expression");
    }
    if (instruction.op == Op::BufferRead ||
        uint32_t(instruction.op) > uint32_t(Op::TransformMatrix))
    {
      return fail("Buffer Read is a value expression, not an executable buffer stage");
    }
    if (instruction.op == Op::SelectLOD && instruction.geometry_count == 0) {
      return fail("Geometry LOD selection has no prepared geometry levels");
    }
    const bool buffer_op = buffer_operation(instruction.op);
    if (instruction.op != Op::Current && instruction.op != Op::BufferAllocate) {
      const bool source_buffer = buffer_operation(program.instructions[instruction.src_a].op);
      if (source_buffer != buffer_op) {
        return fail("Compute stage mixes instance and buffer stream domains");
      }
    }
    if (instruction.op == Op::Join && buffer_operation(program.instructions[instruction.src_b].op))
    {
      return fail("Join only accepts instance streams");
    }
    Vector<int> dependencies;
    if (instruction.op == Op::TransformMatrix) {
      if (instruction.matrix < 0 || instruction.matrix >= program.matrices.size()) {
        return fail("Matrix transform references a missing matrix expression");
      }
      for (int element : program.matrices[instruction.matrix].elements) {
        if (element < 0 || !expression_valid(element)) {
          return fail("Matrix element references a missing scalar expression");
        }
        dependencies.append(element);
      }
    }
    for (int e : {instruction.value,
                  instruction.translation,
                  instruction.rotation,
                  instruction.scale,
                  instruction.index})
    {
      if (e >= 0) {
        dependencies.append(e);
      }
    }
    Set<int> visited;
    while (!dependencies.is_empty()) {
      const int e = dependencies.pop_last();
      if (!visited.add(e)) {
        continue;
      }
      const Expression &value = program.expressions[e];
      const bool resource = ELEM(value.op,
                                 ValueOp::BufferRead,
                                 ValueOp::BufferValid,
                                 ValueOp::StreamCount,
                                 ValueOp::StreamCapacity,
                                 ValueOp::StreamOverflow);
      if (resource && (value.a < 0 || value.a >= i)) {
        return fail("Compute resource read must follow its producing dispatch stage");
      }
      if (ELEM(value.op, ValueOp::BufferRead, ValueOp::BufferValid) &&
          !buffer_operation(program.instructions[value.a].op))
      {
        return fail("Buffer read requires a buffer stream");
      }
      const bool named = ELEM(value.op, ValueOp::NamedAttribute, ValueOp::NamedAttributeExists);
      for (int operand : {(resource || named) ? -1 : value.a, value.b, value.c}) {
        if (operand >= e || operand < -1) {
          return fail("Compute expression dependency is not a finite ordered DAG");
        }
        if (operand >= 0) {
          dependencies.append(operand);
        }
      }
    }
    headers.append({total, 0, capacity, 0});
    total += capacity;
    ComputeInstruction gpu_instruction{};
    const uint32_t source_a = ELEM(instruction.op, Op::Current, Op::BufferAllocate) ?
                                  0u :
                                  instruction.src_a;
    gpu_instruction.operation = uint4(
        uint32_t(instruction.op), source_a, instruction.src_b, instruction.dst);
    gpu_instruction.expressions = int4(
        instruction.value, instruction.translation, instruction.rotation, instruction.scale);
    gpu_instruction.options = int4(instruction.index,
                                   int(instruction.geometry_start),
                                   int(instruction.geometry_count),
                                   instruction.matrix);
    if (instruction.op == Op::SetAttribute &&
        (instruction.attribute_slot < 0 ||
         instruction.attribute_slot >= program.attributes.size()))
      return fail("Set Attribute references an invalid named field");
    gpu_instruction.attribute_info = int4(instruction.attribute_slot,
                                     instruction.attribute_slot >= 0 ?
                                         int(program.attributes[instruction.attribute_slot].type) :
                                         0,
                                     0,
                                     0);
    instructions.append(gpu_instruction);
  }
  for (int64_t i : program.expressions.index_range()) {
    const Expression &e = program.expressions[i];
    bool is_buffer = ELEM(e.op, ValueOp::BufferRead, ValueOp::BufferValid);
    bool is_resource = is_buffer || ELEM(e.op,
                                         ValueOp::StreamCount,
                                         ValueOp::StreamCapacity,
                                         ValueOp::StreamOverflow);
    bool is_named = ELEM(e.op, ValueOp::NamedAttribute, ValueOp::NamedAttributeExists);
    if (is_named && (e.a < 0 || e.a >= program.attributes.size()))
      return fail("Named Attribute references an invalid field");
    if (uint32_t(e.op) > uint32_t(ValueOp::NamedAttributeExists) ||
        (!is_resource && !is_named && (e.a < -1 || e.a >= i)) || e.b < -1 || e.b >= i ||
        e.c < -1 || e.c >= i || (is_resource && (e.a < 0 || e.a >= program.instructions.size())))
    {
      return fail("Compute expressions must be a finite ordered DAG with valid buffer handles");
    }
    expressions.append({int4(int(e.op), e.a, e.b, e.c), e.value});
  }
  uint32_t output_capacity = 0;
  for (uint32_t root : program.outputs) {
    if (root >= headers.size() || buffer_operation(program.instructions[root].op)) {
      return fail("Instance Output requires an existing instance stream");
    }
    output_capacity += headers[root].capacity;
    if (total + output_capacity > 65536) {
      return fail("Parallel output streams exceed the total instance record budget");
    }
  }
  output_stream_ = uint32_t(headers.size());
  output_offset_ = total;
  headers.append({total, 0, output_capacity, 0});
  total += output_capacity;
  record_capacity_ = total;
  if (size_t(total) * sizeof(Instance) > GPU_max_storage_buffer_size()) {
    return fail("Compute record arena exceeds the active backend storage buffer limit");
  }
  stream_count_ = uint32_t(headers.size());
  records_ = GPU_storagebuf_create_ex(
      sizeof(Instance) * total, nullptr, GPU_USAGE_DYNAMIC, "ComputeInstances");
  headers_ = upload(headers.as_span(), "ComputeStreamHeaders");
  seeds_ = upload(seeds, "ComputeSeeds");
  instructions_ = upload(instructions.as_span(), "ComputeInstructions");
  expressions_ = upload(expressions.as_span(), "ComputeExpressions");
  Vector<int4> matrices;
  for (const MatrixExpression &matrix : program.matrices) {
    for (int column = 0; column < 4; column++) {
      matrices.append(int4(matrix.elements[column * 4],
                           matrix.elements[column * 4 + 1],
                           matrix.elements[column * 4 + 2],
                           matrix.elements[column * 4 + 3]));
    }
  }
  matrices_ = upload(matrices.as_span(), "ComputeMatrices");
  roots_ = upload(program.outputs.as_span(), "ComputeRoots");
  buffers_ = GPU_storagebuf_create_ex(
      sizeof(float4) * total, nullptr, GPU_USAGE_DYNAMIC, "ComputeBufferValues");
  commands_ = GPU_storagebuf_create_ex(
      sizeof(IndirectCommand) * headers.size(), nullptr, GPU_USAGE_DYNAMIC, "ComputeStreamCounts");
  if (!shader_) {
    shader_ = GPU_shader_create_from_info_name("draw_compute_instances");
  }
  if (!shader_ || !records_ || !headers_ || !seeds_ || !instructions_ || !expressions_ ||
      !roots_ || !matrices_ || !buffers_ || !commands_)
  {
    return fail("Could not allocate or compile the GPU compute instance runtime");
  }
  GPU_shader_bind(shader_);
  bind(shader_, "compute_records", records_);
  bind(shader_, "compute_headers", headers_);
  bind(shader_, "compute_seeds", seeds_);
  bind(shader_, "compute_instructions", instructions_);
  bind(shader_, "compute_expressions", expressions_);
  bind(shader_, "compute_buffers", buffers_);
  bind(shader_, "compute_commands", commands_);
  bind(shader_, "compute_roots", roots_);
  bind(shader_, "compute_matrices", matrices_);
  GPU_shader_uniform_1i(shader_, "expression_count", int(expressions.size()));
  GPU_shader_uniform_1i(shader_, "seed_count", int(seeds.size()));
  GPU_shader_uniform_1i(shader_, "root_count", int(program.outputs.size()));
  GPU_shader_uniform_1i(shader_, "final_stream", int(output_stream_));
  GPU_shader_uniform_1f(shader_, "context_seconds", context.seconds);
  GPU_shader_uniform_1f(shader_, "context_frame", context.frame);
  GPU_shader_uniform_3fv(shader_, "camera_position", context.camera_position);
  GPU_shader_uniform_3fv(shader_, "camera_direction", context.camera_direction);
  GPU_shader_uniform_2fv(shader_, "viewport_size", context.viewport_size);
  for (uint32_t stage = 0; stage < stream_count_; stage++) {
    GPU_shader_uniform_1i(shader_, "stage", int(stage));
    GPU_compute_dispatch(shader_, 1, 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE);
  }
  GPU_memory_barrier(GPU_BARRIER_COMMAND | GPU_BARRIER_SHADER_STORAGE);
  GPU_shader_unbind();
  return true;
}

bool Runtime::build_draw_commands(Span<GeometryDraw> geometry)
{
  if (!records_ || geometry.is_empty() || geometry.size() > 256) {
    error_ = "Geometry buckets require an evaluated stream and 1..256 prepared geometry ranges";
    return false;
  }
  Set<uint32_t> handles;
  for (const GeometryDraw &draw : geometry) {
    if (!handles.add(draw.geometry_id)) {
      error_ = "Geometry draw handles must be unique to keep bucket capacity bounded";
      return false;
    }
  }
  release(geometry_draws_);
  release(bucket_records_);
  release(commands_);
  geometry_draws_ = upload(geometry, "ComputeGeometryDraws");
  bucket_records_ = GPU_storagebuf_create_ex(
      sizeof(Instance) * record_capacity_, nullptr, GPU_USAGE_DYNAMIC, "ComputeBucketRecords");
  bucket_count_ = uint32_t(geometry.size()) * 2;
  commands_ = GPU_storagebuf_create_ex(sizeof(IndirectCommand) * bucket_count_,
                                       nullptr,
                                       GPU_USAGE_DYNAMIC,
                                       "ComputeGeometryCommands");
  if (!bucket_shader_) {
    bucket_shader_ = GPU_shader_create_from_info_name("draw_compute_buckets");
  }
  if (!bucket_shader_ || !geometry_draws_ || !bucket_records_ || !commands_) {
    error_ = "Could not allocate or compile GPU geometry bucket resources";
    return false;
  }
  GPU_shader_bind(bucket_shader_);
  bind(bucket_shader_, "compute_records", records_);
  bind(bucket_shader_, "compute_headers", headers_);
  bind(bucket_shader_, "compute_geometry_draws", geometry_draws_);
  bind(bucket_shader_, "compute_bucket_records", bucket_records_);
  bind(bucket_shader_, "compute_bucket_commands", commands_);
  GPU_shader_uniform_1i(bucket_shader_, "final_stream", int(output_stream_));
  GPU_shader_uniform_1i(bucket_shader_, "geometry_count", int(geometry.size()));
  GPU_compute_dispatch(bucket_shader_, 1, 1, 1);
  GPU_memory_barrier(GPU_BARRIER_COMMAND | GPU_BARRIER_SHADER_STORAGE);
  GPU_storagebuf_sync_as_indirect_buffer(commands_);
  GPU_shader_unbind();
  return true;
}
}  // namespace blender::draw::compute
