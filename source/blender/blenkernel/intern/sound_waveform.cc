/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_sound_waveform.hh"

#include <algorithm>
#include <cmath>
#include <limits>

#include "BLI_array.hh"
#include "BLI_utildefines.hh"

#ifdef WITH_AUDASPACE
#  include <Exception.h>
#  include <IReader.h>

#  include "sound_reader_cache.hh"
#endif

namespace blender::bke {

struct SoundWaveformSampler::Impl {
  int rate = 0;
#ifdef WITH_AUDASPACE
  static constexpr int block_size = 4096;
  static constexpr int preroll = 2000;
  static constexpr int max_length = std::numeric_limits<int>::max();

  /* Keep adjacent blocks resident for interpolation and reverse traversal. */
  struct Block {
    int start = -1;
    int offset = 0;
    Array<float> pcm;
  } blocks[2];

  SoundReaderLease reader;
  int channels = 0;
  int length = 0;
  int next = -1;

  bool seek_checked(const int target)
  {
    reader->seek(target);
    const int actual = reader->getPosition();
    return actual == target;
  }

  /** The reader cursor is local to this lease. Only seek when skipping blocks. */
  const float *frame(const int index)
  {
    if (index < 0 || index >= length) {
      return nullptr;
    }
    const int number = index / block_size;
    const int start = number * block_size;
    Block &block = blocks[number % 2];
    if (block.start != start) {
      if (block.pcm.is_empty()) {
        block.pcm.reinitialize((block_size + preroll) * channels);
      }
      /* Like frequency sampling, discard the first decoded frames after a seek. */
      const int skip = next == start ? 0 : std::min(start, preroll);
      if (next != start && !seek_checked(start - skip)) {
        reader.discard();
        rate = 0;
        length = 0;
        return nullptr;
      }
      const int requested = skip + std::min(block_size, length - start);
      int count = requested;
      bool eos = false;
      reader->read(count, eos, block.pcm.data());
      next = start - skip + count;
      if (eos || count < requested) {
        length = next;
      }
      block.start = start;
      block.offset = skip;
      if (index >= length) {
        return nullptr;
      }
    }
    return block.pcm.data() + (index - start + block.offset) * channels;
  }

  float value(const float *pcm, const std::optional<int> channel) const
  {
    if (channel) {
      return pcm[*channel];
    }
    double sum = 0;
    for (int i = 0; i < channels; ++i) {
      sum += pcm[i];
    }
    return float(sum / channels);
  }

  float interpolate(const double position,
                    const std::optional<int> channel,
                    const Interpolation interpolation)
  {
    if (position < 0 || position >= length) {
      return 0;
    }
    const int index = int(position);
    const float *pcm = frame(index);
    if (!pcm) {
      return 0;
    }
    const float a = value(pcm, channel);
    const double t = position - index;
    if (t == 0 || (interpolation == Interpolation::Nearest && t < 0.5)) {
      return a;
    }
    pcm = frame(index + 1);
    if (!pcm) {
      return a;
    }
    const float b = value(pcm, channel);
    if (interpolation == Interpolation::Nearest) {
      return b;
    }
    if (interpolation == Interpolation::Linear) {
      return float(std::lerp(double(a), double(b), t));
    }
    pcm = frame(index - 1);
    const double prev = pcm ? value(pcm, channel) : a;
    pcm = frame(index + 2);
    const double after = pcm ? value(pcm, channel) : b;
    const double delta = double(b) - a;
    const double m0 = 0.5 * (b - prev);
    const double m1 = 0.5 * (after - a);
    return float(a + t * (m0 + t * (3 * delta - 2 * m0 - m1 + t * (m0 + m1 - 2 * delta))));
  }

  Result sample(const double start,
                const double end,
                const std::optional<int> channel,
                const Interpolation interpolation,
                const bool statistics)
  {
    if (!reader || (channel && (*channel < 0 || *channel >= channels)) || !std::isfinite(start) ||
        !std::isfinite(end) || end < start)
    {
      return {};
    }
    Result result;
    result.height = interpolate(start, channel, interpolation);
    if (!statistics) {
      return result;
    }
    const int first = int(std::ceil(std::clamp(start, 0.0, double(length))));
    const int last = int(std::ceil(std::clamp(end, 0.0, double(length))));
    int i = first;
    double sum_squares = 0;
    result.maximum = std::numeric_limits<float>::lowest();
    result.minimum = std::numeric_limits<float>::max();
    while (i < last) {
      const float *pcm = frame(i);
      if (!pcm) {
        break;
      }
      const int count = std::min(std::min(last, length) - i, block_size - i % block_size);
      for (int j = 0; j < count; ++j, pcm += channels) {
        const float x = value(pcm, channel);
        result.maximum = std::max(result.maximum, x);
        result.minimum = std::min(result.minimum, x);
        sum_squares += double(x) * x;
      }
      i += count;
    }
    if (i == first) {
      result.maximum = result.minimum = result.height;
      result.rms = std::abs(result.height);
    }
    else {
      result.rms = float(std::sqrt(sum_squares / (i - first)));
    }
    return result;
  }
#endif
};

SoundWaveformSampler::SoundWaveformSampler(const bSound &sound) : impl_(std::make_unique<Impl>())
{
#ifdef WITH_AUDASPACE
  try {
    impl_->reader = sound_reader_acquire(sound);
    if (!impl_->reader) {
      return;
    }
    const aud::Specs specs = impl_->reader->getSpecs();
    if (!(specs.rate >= 1 && specs.rate <= Impl::max_length) || specs.channels <= 0 ||
        specs.channels > aud::CHANNELS_SURROUND71)
    {
      impl_->reader.discard();
      return;
    }
    /* Some readers return remaining frames, not the total. The lease can be reused. */
    if (impl_->reader->getPosition() != 0 && !impl_->seek_checked(0)) {
      impl_->reader.discard();
      return;
    }
    impl_->rate = int(specs.rate);
    impl_->channels = specs.channels;
    impl_->next = 0;
    const int length = impl_->reader->getLength();
    impl_->length = length < 0 ? Impl::max_length : length;
  }
  catch (const aud::Exception &) {
    impl_->reader.discard();
    impl_->rate = 0;
  }
#else
  UNUSED_VARS(sound);
#endif
}

SoundWaveformSampler::~SoundWaveformSampler() = default;

int SoundWaveformSampler::sample_rate() const
{
  return impl_->rate;
}

SoundWaveformSampler::Result SoundWaveformSampler::sample(const double start,
                                                          const double end,
                                                          const std::optional<int> channel,
                                                          const Interpolation interpolation,
                                                          const bool statistics)
{
#ifdef WITH_AUDASPACE
  try {
    const Result result = impl_->sample(start, end, channel, interpolation, statistics);
    /* A failed seek must not leak partial statistics or an interpolated endpoint. */
    return impl_->reader ? result : Result{};
  }
  catch (const aud::Exception &) {
    impl_->reader.discard();
    impl_->rate = 0;
  }
#else
  UNUSED_VARS(start, end, channel, interpolation, statistics);
#endif
  return {};
}

}  // namespace blender::bke
