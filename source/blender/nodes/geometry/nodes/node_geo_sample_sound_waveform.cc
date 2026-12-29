/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <cmath>

#include "BKE_sound_waveform.hh"

#include "NOD_rna_define.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_sample_sound_waveform_cc {

using Sampler = bke::SoundWaveformSampler;
using Interpolation = Sampler::Interpolation;

enum class Mode : int16_t { Window, Step, Time };

static void node_declare(NodeDeclarationBuilder &b)
{
  const bNode *node = b.node_or_null();
  const Mode mode = node ? Mode(node->custom1) : Mode::Window;
  b.add_input<decl::Sound>("Sound"_ustr).optional_label();
  b.add_input<decl::Int>("Index"_ustr)
      .default_input_type(NODE_DEFAULT_INPUT_INDEX_FIELD)
      .structure_type(StructureType::Field)
      .available(mode != Mode::Time)
      .description("Sample number, defaulting to the current element index");
  b.add_input<decl::Int>("Count"_ustr)
      .default_value(1024)
      .min(1)
      .available(mode == Mode::Window)
      .description(
          "Number of equal intervals in the window, independent of the audio sample rate");
  b.add_input<decl::Float>("Start Time"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .available(mode != Mode::Time)
      .description("Time in seconds at index zero");
  b.add_input<decl::Float>("Window Duration"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .default_value(0.05f)
      .min(0.0f)
      .available(mode == Mode::Window)
      .description("Time in seconds covered by all intervals together");
  b.add_input<decl::Float>("Time Step"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .default_value(1.0f / 48000.0f)
      .min(0.0f)
      .available(mode == Mode::Step)
      .description("Time in seconds between consecutive indices");
  b.add_input<decl::Float>("Time"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .structure_type(StructureType::Dynamic)
      .available(mode == Mode::Time)
      .description("Time in seconds from the beginning of the sound");
  b.add_input<decl::Float>("Duration"_ustr)
      .subtype(PROP_TIME_ABSOLUTE)
      .min(0.0f)
      .structure_type(StructureType::Dynamic)
      .available(mode == Mode::Time)
      .description("Interval for statistics in seconds, or zero for a single sample");
  b.add_input<decl::Bool>("All Channels"_ustr)
      .default_value(true)
      .structure_type(StructureType::Dynamic)
      .description("Average all channels before sampling");
  b.add_input<decl::Int>("Channel"_ustr)
      .min(0)
      .structure_type(StructureType::Dynamic)
      .description("Zero-based channel index when All Channels is disabled");

  b.add_output<decl::Float>("Wave Height"_ustr)
      .propagate_references()
      .structure_type(StructureType::Dynamic)
      .description("Signed amplitude at the start of the interval");
  b.add_output<decl::Float>("Maximum"_ustr)
      .propagate_references()
      .structure_type(StructureType::Dynamic)
      .description("Highest sample in the interval, excluding the end");
  b.add_output<decl::Float>("Minimum"_ustr)
      .propagate_references()
      .structure_type(StructureType::Dynamic)
      .description("Lowest sample in the interval, excluding the end");
  b.add_output<decl::Float>("RMS"_ustr)
      .propagate_references()
      .structure_type(StructureType::Dynamic)
      .description("Root mean square of samples in the interval");
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "mode", UI_ITEM_NONE, "", ICON_NONE);
  layout.prop(ptr, "interpolation", UI_ITEM_NONE, "", ICON_NONE);
}

class WaveformFunction : public mf::MultiFunction {
 private:
  const bSound &sound_;
  const Mode mode_;
  const Interpolation interpolation_;
  const int count_;

 public:
  WaveformFunction(const bSound &sound, Mode mode, Interpolation interpolation, int count)
      : sound_(sound), mode_(mode), interpolation_(interpolation), count_(count)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder("Sample Sound Waveform", signature);
      builder.single_input<int>("Index");
      builder.single_input<float>("Time");
      builder.single_input<float>("Duration");
      builder.single_input<bool>("All Channels");
      builder.single_input<int>("Channel");
      builder.single_output<float>("Wave Height", mf::ParamFlag::SupportsUnusedOutput);
      builder.single_output<float>("Maximum", mf::ParamFlag::SupportsUnusedOutput);
      builder.single_output<float>("Minimum", mf::ParamFlag::SupportsUnusedOutput);
      builder.single_output<float>("RMS", mf::ParamFlag::SupportsUnusedOutput);
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<int> &indices = params.readonly_single_input<int>(0, "Index");
    const VArray<float> &times = params.readonly_single_input<float>(1, "Time");
    const VArray<float> &durations = params.readonly_single_input<float>(2, "Duration");
    const VArray<bool> &mix = params.readonly_single_input<bool>(3, "All Channels");
    const VArray<int> &channels = params.readonly_single_input<int>(4, "Channel");
    MutableSpan<float> height = params.uninitialized_single_output_if_required<float>(
        5, "Wave Height");
    MutableSpan<float> maximum = params.uninitialized_single_output_if_required<float>(6,
                                                                                       "Maximum");
    MutableSpan<float> minimum = params.uninitialized_single_output_if_required<float>(7,
                                                                                       "Minimum");
    MutableSpan<float> rms = params.uninitialized_single_output_if_required<float>(8, "RMS");
    const bool statistics = !maximum.is_empty() || !minimum.is_empty() || !rms.is_empty();

    Sampler sampler(sound_);
    const int sample_rate = sampler.sample_rate();
    auto to_frames = [sample_rate](const float seconds) {
      const double frames = double(seconds) * sample_rate;
      /* Recover exact sample boundaries and nearest ties only when they round-trip through
       * the socket. A distinct float immediately after the boundary must stay after it. */
      const double half = std::round(frames * 2.0) * 0.5;
      return sample_rate > 0 && float(half / sample_rate) == seconds ? half : frames;
    };
    mask.foreach_index([&](const int i) {
      const int index = indices[i];
      const double origin = to_frames(times[i]);
      const double duration = to_frames(durations[i]);
      const bool valid = index >= 0 && (mode_ != Mode::Window || index < count_) &&
                         (mode_ == Mode::Time ? duration >= 0.0 : duration > 0.0);
      auto store = [&](MutableSpan<float> output, const float value) {
        if (!output.is_empty()) {
          output[i] = value;
        }
      };
      if (!valid) {
        store(height, 0.0f);
        store(maximum, 0.0f);
        store(minimum, 0.0f);
        store(rms, 0.0f);
        return;
      }
      /* Compute both boundaries from the same origin, also for sparse and shuffled masks. */
      const double start = origin + double(index) * duration / count_;
      const double end = origin + (double(index) + 1.0) * duration / count_;
      const std::optional<int> channel = mix[i] ? std::nullopt : std::optional<int>(channels[i]);
      const auto result = sampler.sample(start, end, channel, interpolation_, statistics);
      store(height, result.height);
      store(maximum, result.maximum);
      store(minimum, result.minimum);
      store(rms, result.rms);
    });
  }
};

static void node_geo_exec(GeoNodeExecParams params)
{
  const bSound *sound = params.extract_input<bSound *>("Sound"_ustr);
  if (!sound) {
    params.set_default_remaining_outputs();
    return;
  }
  const Mode mode = Mode(params.node().custom1);
  const Interpolation interpolation = Interpolation(params.node().custom2);
  const int count = mode == Mode::Window ? params.extract_input<int>("Count"_ustr) : 1;
  auto input = [&](const UString name) { return params.extract_input<SocketValueVariant>(name); };
  SocketValueVariant index = mode == Mode::Time ? SocketValueVariant(0) : input("Index"_ustr);
  SocketValueVariant time = input(mode == Mode::Time ? "Time"_ustr : "Start Time"_ustr);
  SocketValueVariant duration = input(mode == Mode::Window ? "Window Duration"_ustr :
                                      mode == Mode::Step   ? "Time Step"_ustr :
                                                             "Duration"_ustr);
  SocketValueVariant mix = input("All Channels"_ustr);
  SocketValueVariant channel = input("Channel"_ustr);

  const std::array names = {"Wave Height"_ustr, "Maximum"_ustr, "Minimum"_ustr, "RMS"_ustr};
  std::array<SocketValueVariant, 4> values;
  std::array<SocketValueVariant *, 4> outputs{};
  for (const int i : IndexRange(4)) {
    if (params.output_is_required(names[i])) {
      outputs[i] = &values[i];
    }
  }
  std::string error;
  if (!execute_multi_function_on_value_variant(
          std::make_shared<WaveformFunction>(*sound, mode, interpolation, count),
          {&index, &time, &duration, &mix, &channel},
          outputs,
          params.user_data(),
          error))
  {
    params.set_default_remaining_outputs();
    params.error_message_add(NodeWarningType::Error, std::move(error));
    return;
  }
  for (const int i : IndexRange(4)) {
    if (outputs[i]) {
      params.set_output(names[i], std::move(values[i]));
    }
  }
}

static void node_rna(StructRNA *srna)
{
  static const EnumPropertyItem modes[] = {
      {int(Mode::Window), "WINDOW", 0, "Window", "Divide a time window into equal intervals"},
      {int(Mode::Step), "STEP", 0, "Step", "Advance by a fixed time per index"},
      {int(Mode::Time), "TIME", 0, "Time", "Sample at an explicit time"},
  };
  static const EnumPropertyItem interpolations[] = {
      {int(Interpolation::Nearest), "NEAREST", 0, "Nearest", "Use the closest sample"},
      {int(Interpolation::Linear), "LINEAR", 0, "Linear", "Interpolate between two samples"},
      {int(Interpolation::Cubic), "CUBIC", 0, "Cubic", "Use Catmull-Rom interpolation"},
  };
  RNA_def_node_enum(srna,
                    "mode",
                    "Mode",
                    "How to determine sample times",
                    modes,
                    NOD_inline_enum_accessors(custom1),
                    int(Mode::Window));
  RNA_def_node_enum(srna,
                    "interpolation",
                    "Interpolation",
                    "How to interpolate wave height",
                    interpolations,
                    NOD_inline_enum_accessors(custom2),
                    int(Interpolation::Linear));
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeSampleSoundWaveform"_ustr);
  ntype.ui_name = "Sample Sound Waveform";
  ntype.ui_description = "Sample signed amplitude and interval statistics from a sound data-block";
  ntype.nclass = NODE_CLASS_CONVERTER;
  ntype.declare = node_declare;
  ntype.initfunc = [](bNodeTree *, bNode *node) {
    node->custom2 = int16_t(Interpolation::Linear);
  };
  ntype.geometry_node_execute = node_geo_exec;
  ntype.draw_buttons = node_layout;
  ntype.default_width = bke::NodeWidth::_180;
  bke::node_register_type(ntype);
  node_rna(ntype.rna_ext.srna);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_sample_sound_waveform_cc
