
/* Names are compiler layout entries, while fields and presence remain instance-local. */
static void test_compute_named_attribute_fields()
{
  using namespace nodes::compute;
  compute::Runtime runtime;
  Program p;
  p.attributes = {{"density", AttributeType::Float},
                  {"species", AttributeType::Int},
                  {"absent", AttributeType::Float},
                  {"observed", AttributeType::Float}};
  p.capacities = {1, 1, 1, 1, 2};
  Expression density;
  density.value = float4(2.5f);
  p.expressions.append(density);
  Expression species;
  species.value = float4(-7.0f);
  p.expressions.append(species);
  Expression absent;
  absent.op = ValueOp::NamedAttributeExists;
  absent.a = 2;
  p.expressions.append(absent);
  Expression copies;
  copies.value = float4(2.0f);
  p.expressions.append(copies);
  Instruction source;
  source.capacity = 1;
  p.instructions.append(source);
  Instruction write;
  write.op = Op::SetAttribute;
  write.dst = 1;
  write.capacity = 1;
  write.attribute_slot = 0;
  write.value = 0;
  p.instructions.append(write);
  write.src_a = 1;
  write.dst = 2;
  write.attribute_slot = 1;
  write.value = 1;
  p.instructions.append(write);
  write.src_a = 2;
  write.dst = 3;
  write.attribute_slot = 3;
  write.value = 2;
  p.instructions.append(write);
  Instruction duplicate;
  duplicate.op = Op::DuplicateCopies;
  duplicate.src_a = 3;
  duplicate.dst = 4;
  duplicate.capacity = 2;
  duplicate.value = 3;
  p.instructions.append(duplicate);
  p.outputs = {4};
  compute::Instance seed{};
  seed.transform = float4x4::identity();
  ASSERT_TRUE(runtime.evaluate(p, Span<compute::Instance>(&seed, 1))) << runtime.error();
  GPU_memory_barrier(GPU_BARRIER_BUFFER_UPDATE);
  Vector<compute::Instance> records(runtime.record_capacity());
  GPU_storagebuf_read(runtime.records(), records.data());
  for (int i = 0; i < 2; i++) {
    const auto &item = records[runtime.output_offset() + i];
    EXPECT_EQ(item.attributes[0].x, 2.5f);
    int species_bits;
    memcpy(&species_bits, &item.attributes[1].x, sizeof(species_bits));
    EXPECT_EQ(species_bits, -7);
    EXPECT_EQ(item.attributes[3].x, 0.0f);
    EXPECT_EQ(item.attribute_mask.x, 11u);
  }
}
DRAW_TEST(compute_named_attribute_fields)
