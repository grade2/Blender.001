/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include "../tests/draw_testing.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "draw_compute.hh"
#include <limits>

namespace blender::draw {

static void test_compute_instances_duplicate_join_overflow()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program program;
  Expression count;
  count.value = float4(3.0f);
  program.expressions.append(count);
  program.capacities = {1, 2, 4};
  Instruction current;
  current.op = Op::Current;
  current.capacity = 1;
  program.instructions.append(current);
  Instruction copies;
  copies.op = Op::DuplicateCopies;
  copies.src_a = 0;
  copies.dst = 1;
  copies.capacity = 2;
  copies.value = 0;
  program.instructions.append(copies);
  Instruction join;
  join.op = Op::Join;
  join.src_a = 0;
  join.src_b = 1;
  join.dst = 2;
  join.capacity = 4;
  program.instructions.append(join);
  program.outputs.append(2);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  seed.identity = uint4(7, 0, 13, 0);
  seed.geometry = uint4(0);
  ASSERT_TRUE(runtime.evaluate(program, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::StreamHeader> headers(program.instructions.size() + 1);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  EXPECT_EQ(headers[0].count, 1u);
  EXPECT_EQ(headers[1].count, 2u);
  EXPECT_EQ(headers[1].overflow, 1u);
  EXPECT_EQ(headers[2].count, 3u);
  EXPECT_EQ(headers[2].overflow, 1u);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  EXPECT_EQ(records[headers[1].offset].identity.w, 0u);
  EXPECT_EQ(records[headers[1].offset + 1].identity.w, 1u);
  EXPECT_EQ(records[headers[1].offset].identity.y, 7u);
  EXPECT_EQ(records[headers[2].offset].identity.x, 7u);
  EXPECT_NE(records[headers[1].offset].identity.x, records[headers[1].offset + 1].identity.x);
}
DRAW_TEST(compute_instances_duplicate_join_overflow)

static void test_compute_instances_transform_buckets()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 3, 3, 3};
  Expression count;
  count.value = float4(3.0f);
  p.expressions.append(count);
  Expression copy;
  copy.op = ValueOp::CopyIndex;
  p.expressions.append(copy);
  Expression zero;
  zero.value = float4(0.0f);
  p.expressions.append(zero);
  Expression position;
  position.op = ValueOp::CombineXYZ;
  position.a = 1;
  position.b = 2;
  position.c = 2;
  p.expressions.append(position);
  Expression scale;
  scale.value = float4(-1.0f, 2.0f, 1.0f, 0.0f);
  p.expressions.append(scale);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction duplicate;
  duplicate.op = Op::DuplicateCopies;
  duplicate.dst = 1;
  duplicate.value = 0;
  duplicate.capacity = 3;
  p.instructions.append(duplicate);
  Instruction transform;
  transform.op = Op::Transform;
  transform.src_a = 1;
  transform.dst = 2;
  transform.translation = 3;
  transform.scale = 4;
  transform.capacity = 3;
  p.instructions.append(transform);
  Instruction lod;
  lod.op = Op::SelectLOD;
  lod.src_a = 2;
  lod.dst = 3;
  lod.capacity = 3;
  lod.value = 1;
  lod.geometry_count = 3;
  p.instructions.append(lod);
  p.outputs.append(3);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  seed.identity = uint4(42, 0, 17, 0);
  seed.geometry = uint4(2, 0, 0, 0);
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  compute::GeometryDraw geometry[] = {{36, 4, 0, 0}, {18, 40, 0, 1}, {6, 58, 0, 2}};
  ASSERT_TRUE(runtime.build_draw_commands(Span<compute::GeometryDraw>(geometry, 3)));
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::IndirectCommand> commands(runtime.bucket_count());
  GPU_storagebuf_read(runtime.indirect_commands(), commands.data());
  for (uint32_t g = 0; g < 3; g++) {
    EXPECT_EQ(commands[g * 2].instance_count, 0u);
    EXPECT_EQ(commands[g * 2 + 1].instance_count, 1u);
    EXPECT_EQ(commands[g * 2 + 1].index_count, geometry[g].index_count);
    EXPECT_EQ(commands[g * 2 + 1].first_index, geometry[g].first_index);
  }
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.bucket_records(), records.data());
  for (uint32_t i = 0; i < 3; i++) {
    EXPECT_EQ(records[i].transform[3].x, float(i));
    EXPECT_EQ(records[i].transform[0].x, -1.0f);
    EXPECT_EQ(records[i].identity.y, 42u);
  }
}
DRAW_TEST(compute_instances_transform_buckets)

static void test_compute_buffer_stages_scan_compact()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 4, 4, 4, 4};
  Expression index;
  index.op = ValueOp::Index;
  p.expressions.append(index);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction alloc;
  alloc.op = Op::BufferAllocate;
  alloc.dst = 1;
  alloc.capacity = 4;
  p.instructions.append(alloc);
  Instruction fill;
  fill.op = Op::BufferFill;
  fill.src_a = 1;
  fill.dst = 2;
  fill.capacity = 4;
  fill.value = 0;
  p.instructions.append(fill);
  Instruction scan;
  scan.op = Op::BufferPrefixSum;
  scan.src_a = 2;
  scan.dst = 3;
  scan.capacity = 4;
  p.instructions.append(scan);
  Instruction compact;
  compact.op = Op::BufferCompact;
  compact.src_a = 2;
  compact.dst = 4;
  compact.capacity = 4;
  p.instructions.append(compact);
  p.outputs.append(0);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::StreamHeader> headers(p.instructions.size() + 1);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  Vector<float4> values(runtime.record_capacity());
  GPU_storagebuf_read(runtime.buffer_values(), values.data());
  EXPECT_EQ(values[headers[3].offset + 0].x, 0.0f);
  EXPECT_EQ(values[headers[3].offset + 1].x, 0.0f);
  EXPECT_EQ(values[headers[3].offset + 2].x, 1.0f);
  EXPECT_EQ(values[headers[3].offset + 3].x, 3.0f);
  EXPECT_EQ(headers[4].count, 3u);
  EXPECT_EQ(values[headers[4].offset + 0].x, 1.0f);
  EXPECT_EQ(values[headers[4].offset + 2].x, 3.0f);
}
DRAW_TEST(compute_buffer_stages_scan_compact)

static void test_compute_buffer_atomic_readback()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 2, 2, 1};
  Expression operand;
  operand.value = float4(7.0f);
  p.expressions.append(operand);
  Expression zero;
  p.expressions.append(zero);
  Expression read;
  read.op = ValueOp::BufferRead;
  read.a = 2;
  read.b = 1;
  p.expressions.append(read);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction alloc;
  alloc.op = Op::BufferAllocate;
  alloc.dst = 1;
  alloc.capacity = 2;
  p.instructions.append(alloc);
  Instruction atomic;
  atomic.op = Op::BufferAtomicAdd;
  atomic.src_a = 1;
  atomic.dst = 2;
  atomic.capacity = 2;
  atomic.value = 0;
  atomic.index = 1;
  p.instructions.append(atomic);
  Instruction attribute;
  attribute.attribute_slot = 0;
  p.attributes.append({"test_value", AttributeType::Float});
  attribute.op = Op::SetAttribute;
  attribute.dst = 3;
  attribute.capacity = 1;
  attribute.value = 2;
  p.instructions.append(attribute);
  p.outputs.append(3);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::StreamHeader> headers(p.instructions.size() + 1);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  Vector<int4> raw(runtime.record_capacity());
  GPU_storagebuf_read(runtime.buffer_values(), raw.data());
  EXPECT_EQ(raw[headers[2].offset].x, 7);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  EXPECT_EQ(records[headers[3].offset].attributes[0].x, 7.0f);
}
DRAW_TEST(compute_buffer_atomic_readback)

static void test_compute_instances_empty_nested_info()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 4, 8, 8};
  Expression count;
  count.value = float4(2.0f);
  p.expressions.append(count);
  Expression info;
  info.op = ValueOp::StreamCount;
  info.a = 2;
  p.expressions.append(info);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction copy;
  copy.op = Op::DuplicateCopies;
  copy.dst = 1;
  copy.capacity = 4;
  copy.value = 0;
  p.instructions.append(copy);
  copy.src_a = 1;
  copy.dst = 2;
  copy.capacity = 8;
  p.instructions.append(copy);
  Instruction attr;
  attr.attribute_slot = 0;
  p.attributes.append({"count", AttributeType::Float});
  attr.op = Op::SetAttribute;
  attr.src_a = 2;
  attr.dst = 3;
  attr.capacity = 8;
  attr.value = 1;
  p.instructions.append(attr);
  p.outputs.append(3);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  seed.identity.x = 19;
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::StreamHeader> headers(5);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  EXPECT_EQ(headers[2].count, 4u);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  EXPECT_EQ(records[headers[2].offset].identity.y, records[headers[1].offset].identity.x);
  EXPECT_EQ(records[headers[3].offset].attributes[0].x, 4.0f);
  p.expressions[0].value = float4(0.0f);
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  EXPECT_EQ(headers[1].count, 0u);
  EXPECT_EQ(headers[2].count, 0u);
  EXPECT_EQ(headers[4].count, 0u);
}
DRAW_TEST(compute_instances_empty_nested_info)

static void test_compute_rejects_invalid_programs()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 1};
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction second;
  second.op = Op::Transform;
  second.dst = 1;
  second.capacity = 1;
  p.instructions.append(second);
  p.outputs.append(1);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  Span<compute::Instance> seeds(&seed, 1);
  p.instructions[1].value = 99;
  EXPECT_FALSE(runtime.evaluate(p, seeds));
  EXPECT_FALSE(runtime.error().empty());
  EXPECT_EQ(runtime.records(), nullptr);
  p.instructions[1].value = -1;
  p.instructions[1].op = Op::BufferFill;
  EXPECT_FALSE(runtime.evaluate(p, seeds));
  EXPECT_EQ(runtime.records(), nullptr);
  p.instructions[1].op = Op::Transform;
  Expression read;
  read.op = ValueOp::BufferRead;
  read.a = 1;
  p.expressions.append(read);
  p.instructions[1].translation = 0;
  EXPECT_FALSE(runtime.evaluate(p, seeds));
  EXPECT_EQ(runtime.records(), nullptr);
  p.expressions[0].op = ValueOp::Add;
  p.expressions[0].a = 999;
  EXPECT_FALSE(runtime.evaluate(p, seeds));
  EXPECT_EQ(runtime.records(), nullptr);
  p.instructions[1].translation = -1;
  p.expressions[0].op = ValueOp::StreamCount;
  p.expressions[0].a = 999;
  EXPECT_FALSE(runtime.evaluate(p, seeds));
  EXPECT_EQ(runtime.records(), nullptr);
}
DRAW_TEST(compute_rejects_invalid_programs)

static void test_compute_context_values()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 1};
  Expression camera;
  camera.op = ValueOp::CameraPosition;
  p.expressions.append(camera);
  Expression seconds;
  seconds.op = ValueOp::TimeSeconds;
  p.expressions.append(seconds);
  Expression frame;
  frame.op = ValueOp::Frame;
  p.expressions.append(frame);
  Expression view;
  view.op = ValueOp::ViewportSize;
  p.expressions.append(view);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction transform;
  transform.op = Op::Transform;
  transform.dst = 1;
  transform.capacity = 1;
  transform.translation = 0;
  p.instructions.append(transform);
  p.outputs.append(1);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  compute::Runtime::Context context;
  context.camera_position = float3(2.0f, 3.0f, 4.0f);
  context.seconds = 7.0f;
  context.frame = 21.0f;
  context.viewport_size = float2(1280.0f, 720.0f);
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1), context)) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  EXPECT_EQ(records[runtime.output_offset()].transform[3].xyz(), context.camera_position);
  p.attributes.append({"context", AttributeType::Float});
  p.instructions[1].attribute_slot = 0;
  p.instructions[1].op = Op::SetAttribute;
  p.instructions[1].translation = -1;
  for (int expression : {1, 2, 3}) {
    p.instructions[1].value = expression;
    ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1), context))
        << runtime.error();
    GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
    GPU_storagebuf_read(runtime.records(), records.data());
    EXPECT_EQ(records[runtime.output_offset()].attributes[0].x,
              expression == 1 ? 7.0f :
              expression == 2 ? 21.0f :
                                1280.0f);
  }
}
DRAW_TEST(compute_context_values)

static void test_compute_numerical_guards()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 1};
  Expression scale;
  scale.value = float4(0.0f);
  p.expressions.append(scale);
  Instruction current;
  current.capacity = 1;
  p.instructions.append(current);
  Instruction transform;
  transform.op = Op::Transform;
  transform.dst = 1;
  transform.capacity = 1;
  transform.scale = 0;
  p.instructions.append(transform);
  p.outputs.append(1);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  Vector<compute::StreamHeader> headers(3);
  for (float invalid : {0.0f, std::numeric_limits<float>::infinity()}) {
    p.expressions[0].value = float4(invalid);
    ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
    GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
    GPU_storagebuf_read(runtime.stream_headers(), headers.data());
    EXPECT_EQ(headers[1].count, 0u);
    EXPECT_EQ(headers[1].overflow, 1u);
  }
  p.instructions[1].scale = -1;
  seed.transform[0][0] = std::numeric_limits<float>::quiet_NaN();
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(runtime.stream_headers(), headers.data());
  EXPECT_EQ(headers[0].count, 0u);
  EXPECT_EQ(headers[0].overflow, 1u);
}
DRAW_TEST(compute_numerical_guards)

static void test_compute_distinct_source_copy_identity()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {2, 4};
  Expression count;
  count.value = float4(2.0f);
  p.expressions.append(count);
  Instruction source;
  source.capacity = 2;
  p.instructions.append(source);
  Instruction copies;
  copies.op = Op::DuplicateCopies;
  copies.dst = 1;
  copies.capacity = 4;
  copies.value = 0;
  p.instructions.append(copies);
  p.outputs.append(1);
  compute::Instance seeds[2]{};
  for (int i = 0; i < 2; i++) {
    seeds[i].transform = float4x4::identity();
    seeds[i].identity = uint4(7 - i, 0, 13 + i, 0);
  }
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(seeds, 2))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  const uint offset = runtime.output_offset();
  for (uint a = 0; a < 4; a++) {
    for (uint b = a + 1; b < 4; b++) {
      EXPECT_NE(records[offset + a].identity.x, records[offset + b].identity.x);
    }
  }
  Vector<uint32_t> first;
  for (uint i = 0; i < 4; i++) {
    first.append(records[offset + i].identity.x);
  }
  seeds[0].identity.z += 100u;
  seeds[1].identity.z += 100u;
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(seeds, 2))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  GPU_storagebuf_read(runtime.records(), records.data());
  for (uint i = 0; i < 4; i++) {
    EXPECT_EQ(records[offset + i].identity.x, first[i]);
  }
}
DRAW_TEST(compute_distinct_source_copy_identity)

static void test_compute_hash_seed_bits()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 1};
  Expression seed_value;
  seed_value.value = float4(-1.25f);
  p.expressions.append(seed_value);
  Expression hash;
  hash.op = ValueOp::Hash;
  hash.a = 0;
  p.expressions.append(hash);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction attribute;
  attribute.attribute_slot = 0;
  p.attributes.append({"test_value", AttributeType::Float});
  attribute.op = Op::SetAttribute;
  attribute.dst = 1;
  attribute.capacity = 1;
  attribute.value = 1;
  p.instructions.append(attribute);
  p.outputs.append(1);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  uint32_t bits = 0xbfa00000u; /* IEEE754 -1.25. */
  bits ^= bits >> 16u;
  bits *= 0x7feb352du;
  bits ^= bits >> 15u;
  bits *= 0x846ca68bu;
  bits ^= bits >> 16u;
  EXPECT_NEAR(
      records[runtime.output_offset()].attributes[0].x, float(bits) / 4294967295.0f, 1e-7f);
}
DRAW_TEST(compute_hash_seed_bits)

static void test_compute_matrix_affine_shear()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.capacities = {1, 1};
  MatrixExpression matrix;
  float4x4 affine = float4x4::identity();
  affine[0][0] = -2.0f;
  affine[1][0] = 0.75f;
  affine[2][1] = -0.25f;
  affine[3] = float4(3.0f, 4.0f, 5.0f, 1.0f);
  for (int column = 0; column < 4; column++) {
    for (int row = 0; row < 4; row++) {
      Expression value;
      value.value = float4(affine[column][row]);
      matrix.elements[column * 4 + row] = p.expressions.size();
      p.expressions.append(value);
    }
  }
  p.matrices.append(matrix);
  Instruction current;
  current.capacity = 1;
  p.instructions.append(current);
  Instruction transform;
  transform.op = Op::TransformMatrix;
  transform.dst = 1;
  transform.capacity = 1;
  transform.matrix = 0;
  p.instructions.append(transform);
  p.outputs.append(1);
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  seed.transform[0][0] = 2.0f;
  seed.transform[3].x = 10.0f;
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  const float4x4 expected = seed.transform * affine;
  for (int column = 0; column < 4; column++) {
    for (int row = 0; row < 4; row++) {
      EXPECT_EQ(records[runtime.output_offset()].transform[column][row], expected[column][row]);
    }
  }
}
DRAW_TEST(compute_matrix_affine_shear)

#include "draw_compute_attribute_test.inc"

}  // namespace blender::draw
