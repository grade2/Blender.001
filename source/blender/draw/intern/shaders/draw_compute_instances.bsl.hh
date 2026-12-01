/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "draw_compute_shared.hh"
#include "gpu_shader_math_vector_safe.bsl.hh"

namespace draw {
struct ComputeInstances {
  [[storage(0, read_write)]] ComputeInstance (&compute_records)[];
  [[storage(1, read_write)]] ComputeStreamHeader (&compute_headers)[];
  [[storage(2, read)]] ComputeInstance (&compute_seeds)[];
  [[storage(3, read)]] ComputeInstruction (&compute_instructions)[];
  [[storage(4, read)]] ComputeExpression (&compute_expressions)[];
  [[storage(5, read_write)]] int4 (&compute_buffers)[];
  [[storage(6, read_write)]] ComputeIndirectCommand (&compute_commands)[];
  [[storage(7, read)]] uint (&compute_roots)[];
  [[storage(8, read)]] int4 (&compute_matrices)[];
  [[push_constant]] int stage;
  [[push_constant]] int expression_count;
  [[push_constant]] int seed_count;
  [[push_constant]] int root_count;
  [[push_constant]] int final_stream;
  [[push_constant]] float context_seconds;
  [[push_constant]] float context_frame;
  [[push_constant]] float3 camera_position;
  [[push_constant]] float3 camera_direction;
  [[push_constant]] float2 viewport_size;

  uint hash_value(uint x) const
  {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    return x ^ (x >> 16u);
  }

  float4 buffer_load(uint stream, uint index) const
  {
    int4 value = compute_buffers[compute_headers[stream].offset + index];
    uint opcode = compute_instructions[stream].operation.x;
    return opcode >= 11u && opcode <= 13u ? float4(value) : intBitsToFloat(value);
  }

  float4 evaluate(int target, ComputeInstance item, uint index) const
  {
    if (target < 0) {
      return float4(0.0f);
    }
    float4 values[128];
    for (int n = 0; n < expression_count; n++) {
      ComputeExpression expr = compute_expressions[n];
      int opcode = expr.operation.x;
      int ai = expr.operation.y;
      int bi = expr.operation.z;
      int ci = expr.operation.w;
      float4 a = ai >= 0 && ai < n ? values[ai] : float4(0.0f);
      float4 b = bi >= 0 && bi < n ? values[bi] : float4(0.0f);
      float4 c = ci >= 0 && ci < n ? values[ci] : float4(0.0f);
      float4 result = expr.value;
      switch (opcode) {
        case 0:
          break; /* Constant. */
        case 1:
          result = float4(float(index));
          break;
        case 2:
          result = float4(float(item.identity.w));
          break;
        case 3:
          result = float4(float(item.identity.x));
          break;
        case 4:
          result = float4(float(item.identity.y));
          break;
        case 5:
          result = float4(item.transform[3].xyz, 0.0f);
          break;
        case 6:
          result = a + b;
          break;
        case 7:
          result = a - b;
          break;
        case 8:
          result = a * b;
          break;
        case 9:
          result = float4(b.x != 0.0f ? a.x / b.x : 0.0f,
                          b.y != 0.0f ? a.y / b.y : 0.0f,
                          b.z != 0.0f ? a.z / b.z : 0.0f,
                          b.w != 0.0f ? a.w / b.w : 0.0f);
          break;
        case 10:
          result = min(a, b);
          break;
        case 11:
          result = max(a, b);
          break;
        case 12:
          result = float4(a.x < b.x ? 1.0f : 0.0f);
          break;
        case 13:
          result = float4(a.x > b.x ? 1.0f : 0.0f);
          break;
        case 14:
          result = float4(a.x == b.x ? 1.0f : 0.0f);
          break;
        case 15:
          result = a.x != 0.0f ? b : c;
          break;
        case 16:
          result = float4(a.x, b.x, c.x, 0.0f);
          break;
        case 17:
          result = float4(a.x);
          break;
        case 18:
          result = float4(a.y);
          break;
        case 19:
          result = float4(a.z);
          break;
        case 20:
          result = float4(length(a.xyz));
          break;
        case 21:
          result = float4(safe_normalize(a.xyz), 0.0f);
          break;
        case 22:
          result = sin(a);
          break;
        case 23:
          result = cos(a);
          break;
        case 24:
          result = floor(a);
          break;
        case 25:
          result = abs(a);
          break;
        case 26:
          result = float4(float(hash_value(floatBitsToUint(a.x))) / 4294967295.0f);
          break;
        case 27:
        case 28: {
          /* BufferRead/Valid use a as a stage handle, not a value expression. */
          bool valid = ai >= 0 && ai < stage && !isnan(b.x) && !isinf(b.x) && b.x >= 0.0f &&
                       b.x < float(compute_headers[ai].count);
          uint at = valid ? uint(b.x) : 0u;
          if (opcode == 28) {
            result = float4(valid ? 1.0f : 0.0f);
          }
          else {
            result = valid ? buffer_load(uint(ai), at) : float4(0.0f);
          }
          break;
        }
        case 29:
        case 30:
        case 31: {
          if (ai >= 0 && ai < stage) {
            ComputeStreamHeader header = compute_headers[ai];
            result = float4(float(opcode == 29 ? header.count :
                                  opcode == 30 ? header.capacity :
                                                 header.overflow));
          }
          else {
            result = float4(0.0f);
          }
          break;
        }
        case 32:
          result = float4(context_seconds);
          break;
        case 33:
          result = float4(context_frame);
          break;
        case 34:
          result = float4(camera_position, 0.0f);
          break;
        case 35:
          result = float4(camera_direction, 0.0f);
          break;
        case 36:
          result = float4(viewport_size, 0.0f, 0.0f);
          break;
        case 37:
        case 38: {
          bool exists = ai >= 0 && ai < 8 && (item.attribute_mask.x & (1u << uint(ai))) != 0u;
          result = float4(0.0f);
          if (opcode == 38) {
            result = float4(exists ? 1.0f : 0.0f);
          }
          else if (exists) {
            result = item.attributes[ai];
            if (int(expr.value.x) == 1) {
              result = float4(float(floatBitsToInt(result.x)));
            }
            if (int(expr.value.x) == 2) {
              result = float4(result.x != 0.0f ? 1.0f : 0.0f);
            }
          }
          break;
        }
      }
      values[n] = result;
      if (n == target) {
        return result;
      }
    }
    return float4(0.0f);
  }

  float4x4 trs(float3 p, float3 e, float3 s) const
  {
    float3 c = cos(e), q = sin(e);
    /* Euler XYZ: Rz * Ry * Rx, with independently scaled columns. */
    return float4x4(float4(c.z * c.y * s.x, q.z * c.y * s.x, -q.y * s.x, 0.0f),
                    float4((c.z * q.y * q.x - q.z * c.x) * s.y,
                           (q.z * q.y * q.x + c.z * c.x) * s.y,
                           c.y * q.x * s.y,
                           0.0f),
                    float4((c.z * q.y * c.x + q.z * q.x) * s.z,
                           (q.z * q.y * c.x - c.z * q.x) * s.z,
                           c.y * c.x * s.z,
                           0.0f),
                    float4(p, 1.0f));
  }

  bool valid_integer(float value) const
  {
    return !isnan(value) && !isinf(value) && value >= -2147483648.0f && value < 2147483648.0f;
  }

  bool valid_instance(ComputeInstance item) const
  {
    for (int col = 0; col < 4; col++) {
      for (int row = 0; row < 4; row++) {
        if (isnan(item.transform[col][row]) || isinf(item.transform[col][row])) {
          return false;
        }
      }
    }
    float det = dot(item.transform[0].xyz, cross(item.transform[1].xyz, item.transform[2].xyz));
    return !isnan(det) && !isinf(det) && abs(det) > 1e-20f;
  }

  void append(ComputeInstance item, ComputeStreamHeader &dst)
  {
    if (!valid_instance(item)) {
      dst.overflow = 1u;
      return;
    }
    if (dst.count < dst.capacity) {
      compute_records[dst.offset + dst.count] = item;
      dst.count++;
    }
    else {
      dst.overflow = 1u;
    }
  }
};

[[compute, local_size(1)]] void compute_instances_main([[resource_table]] ComputeInstances &srt)
{
  ComputeStreamHeader dst = srt.compute_headers[srt.stage];
  dst.count = 0u;
  dst.overflow = 0u;
  if (srt.stage == srt.final_stream) {
    for (int r = 0; r < srt.root_count; r++) {
      ComputeStreamHeader src = srt.compute_headers[srt.compute_roots[r]];
      dst.overflow |= src.overflow;
      for (uint i = 0u; i < src.count; i++) {
        ComputeInstance item = srt.compute_records[src.offset + i];
        srt.append(item, dst);
      }
    }
  }
  else {
    ComputeInstruction instruction = srt.compute_instructions[srt.stage];
    uint opcode = instruction.operation.x;
    ComputeStreamHeader src = srt.compute_headers[instruction.operation.y];
    ComputeInstance dummy;
    dummy.transform = float4x4(1.0f);
    dummy.identity = uint4(0u);
    dummy.geometry = uint4(0u);
    dummy.bounds_min = dummy.bounds_max = dummy.custom = float4(0.0f);
    dummy.attribute_mask = uint4(0u);
    if (opcode == 0u) {
      for (int i = 0; i < srt.seed_count; i++) {
        ComputeInstance item = srt.compute_seeds[i];
        srt.append(item, dst);
      }
    }
    else if (opcode >= 7u && opcode <= 16u) {
      /* Buffer operations share the stream descriptor, but have float4 storage. */
      dst.overflow = opcode == 7u ? 0u : src.overflow;
      uint length = opcode == 7u ? dst.capacity : min(src.count, dst.capacity);
      if (opcode != 7u && src.count > dst.capacity) {
        dst.overflow = 1u;
      }
      for (uint i = 0u; i < length; i++) {
        uint source_opcode = srt.compute_instructions[instruction.operation.y].operation.x;
        if (opcode >= 11u && opcode <= 13u && source_opcode >= 11u && source_opcode <= 13u) {
          srt.compute_buffers[dst.offset + i] = srt.compute_buffers[src.offset + i];
        }
        else {
          float4 value = opcode == 7u ? float4(0.0f) : srt.buffer_load(instruction.operation.y, i);
          if (opcode >= 11u && opcode <= 13u) {
            if (srt.valid_integer(value.x)) {
              srt.compute_buffers[dst.offset + i] = int4(int(value.x), 0, 0, 0);
            }
            else {
              dst.overflow = 1u;
              srt.compute_buffers[dst.offset + i] = int4(0);
            }
          }
          else {
            srt.compute_buffers[dst.offset + i] = floatBitsToInt(value);
          }
        }
      }
      dst.count = length;
      if (opcode == 8u) { /* Fill. */
        for (uint i = 0u; i < dst.count; i++) {
          srt.compute_buffers[dst.offset + i] = floatBitsToInt(
              srt.evaluate(instruction.expressions.x, dummy, i));
        }
      }
      if (opcode == 9u || (opcode >= 11u && opcode <= 13u)) { /* Write / atomic update. */
        float index = srt.evaluate(instruction.options.x, dummy, 0u).x;
        bool valid_index = !isnan(index) && !isinf(index) && index >= 0.0f &&
                           index < float(dst.count);
        uint at = valid_index ? uint(index) : 0u;
        if (!valid_index) {
          dst.overflow = 1u;
        }
        else {
          float4 v = srt.evaluate(instruction.expressions.x, dummy, at);
          if (opcode == 9u) {
            srt.compute_buffers[dst.offset + at] = floatBitsToInt(v);
          }
          else if (!srt.valid_integer(v.x)) {
            dst.overflow = 1u;
          }
          else if (opcode == 11u) {
            atomicAdd(srt.compute_buffers[dst.offset + at].x, int(v.x));
          }
          else if (opcode == 12u) {
            atomicMin(srt.compute_buffers[dst.offset + at].x, int(v.x));
          }
          else {
            atomicMax(srt.compute_buffers[dst.offset + at].x, int(v.x));
          }
        }
      }
      if (opcode == 14u) { /* Stable compact: nonzero .x values. */
        dst.count = 0u;
        dst.overflow = src.overflow;
        for (uint i = 0u; i < src.count; i++) {
          float4 value = srt.buffer_load(instruction.operation.y, i);
          bool selected = instruction.expressions.x < 0 ?
                              value.x != 0.0f :
                              srt.evaluate(instruction.expressions.x, dummy, i).x != 0.0f;
          if (selected) {
            if (dst.count < dst.capacity) {
              srt.compute_buffers[dst.offset + dst.count++] = floatBitsToInt(value);
            }
            else {
              dst.overflow = 1u;
            }
          }
        }
      }
      if (opcode == 15u || opcode == 16u) { /* Exclusive sum / reduction. */
        float4 sum = float4(0.0f);
        uint scan_length = opcode == 16u ? src.count : length;
        if (opcode == 16u) {
          dst.overflow = src.overflow;
        }
        for (uint i = 0u; i < scan_length; i++) {
          float4 value = srt.buffer_load(instruction.operation.y, i);
          if (opcode == 15u) {
            srt.compute_buffers[dst.offset + i] = floatBitsToInt(sum);
          }
          sum += value;
        }
        if (opcode == 16u) {
          srt.compute_buffers[dst.offset] = floatBitsToInt(sum);
          dst.count = 1u;
        }
      }
    }
    else {
      dst.overflow = src.overflow;
      for (uint i = 0u; i < src.count; i++) {
        ComputeInstance item = srt.compute_records[src.offset + i];
        if (opcode == 1u) { /* Duplicate Copies; Original remains the input stream. */
          float desired = srt.evaluate(instruction.expressions.x, item, i).x;
          if (isnan(desired) || isinf(desired)) {
            dst.overflow = 1u;
            continue;
          }
          uint copies = uint(clamp(desired, 0.0f, 65536.0f));
          if (desired > 65536.0f) {
            dst.overflow = 1u;
          }
          for (uint copy = 0u; copy < copies; copy++) {
            ComputeInstance child = item;
            child.identity.y = item.identity.x;
            uint parent_key = srt.hash_value(item.identity.x + 0x85ebca6bu);
            uint stage_key = srt.hash_value(uint(srt.stage + 1) * 0x9e3779b9u);
            child.identity.x = srt.hash_value(srt.hash_value(parent_key ^ stage_key) ^
                                              srt.hash_value(copy + 0xc2b2ae35u));
            child.identity.w = copy;
            srt.append(child, dst);
            if (dst.count == dst.capacity && copy + 1u < copies) {
              dst.overflow = 1u;
              break;
            }
          }
        }
        else {
          if (opcode == 2u) {
            float3 p = srt.evaluate(instruction.expressions.y, item, i).xyz;
            float3 e = srt.evaluate(instruction.expressions.z, item, i).xyz;
            float3 scale = instruction.expressions.w < 0 ?
                               float3(1.0f) :
                               srt.evaluate(instruction.expressions.w, item, i).xyz;
            item.transform = item.transform * srt.trs(p, e, scale);
          }
          if (opcode == 17u) {
            float4x4 matrix;
            for (int column = 0; column < 4; column++) {
              int4 expressions = srt.compute_matrices[instruction.options.w * 4 + column];
              matrix[column] = float4(srt.evaluate(expressions.x, item, i).x,
                                      srt.evaluate(expressions.y, item, i).x,
                                      srt.evaluate(expressions.z, item, i).x,
                                      srt.evaluate(expressions.w, item, i).x);
            }
            item.transform = item.transform * matrix;
          }
          if (opcode == 4u && srt.evaluate(instruction.expressions.x, item, i).x != 0.0f) {
            continue;
          }
          if (opcode == 5u) {
            uint levels = uint(instruction.options.z);
            float desired = srt.evaluate(instruction.expressions.x, item, i).x;
            if (isnan(desired) || isinf(desired)) {
              dst.overflow = 1u;
              continue;
            }
            uint level = uint(clamp(desired, 0.0f, float(max(levels, 1u) - 1u)));
            item.geometry.x = uint(instruction.options.y) + level;
            item.geometry.y = level;
          }
          if (opcode == 6u) {
            float4 value = srt.evaluate(instruction.expressions.x, item, i);
            int slot = instruction.attribute_info.x;
            int type = instruction.attribute_info.y;
            if (slot >= 0 && slot < 8) {
              if (type == 1) {
                value = float4(intBitsToFloat(int(value.x)), 0.0f, 0.0f, 0.0f);
              }
              else if (type == 2) {
                value = float4(value.x != 0.0f ? 1.0f : 0.0f);
              }
              else if (type == 0) {
                value = float4(value.x);
              }
              item.attributes[slot] = value;
              item.attribute_mask.x |= 1u << uint(slot);
            }
          }
          srt.append(item, dst);
        }
      }
      if (opcode == 3u) { /* Join appends B after all of A. */
        ComputeStreamHeader b = srt.compute_headers[instruction.operation.z];
        dst.overflow |= b.overflow;
        for (uint i = 0u; i < b.count; i++) {
          ComputeInstance item = srt.compute_records[b.offset + i];
          srt.append(item, dst);
        }
      }
    }
  }
  srt.compute_headers[srt.stage] = dst;
  ComputeIndirectCommand cmd;
  cmd.index_count = 0u;
  cmd.instance_count = dst.count;
  cmd.first_index = cmd.base_vertex = 0u;
  cmd.first_instance = dst.offset;
  cmd.pad0 = cmd.pad1 = cmd.pad2 = 0u;
  srt.compute_commands[srt.stage] = cmd;
}
PipelineCompute compute_instances(compute_instances_main);
}  // namespace draw
