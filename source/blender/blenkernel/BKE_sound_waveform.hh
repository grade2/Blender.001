/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include <memory>
#include <optional>

namespace blender {
struct bSound;

namespace bke {

/** A batch-local sampler. Do not share its decoder or PCM blocks across threads. */
class SoundWaveformSampler {
 public:
  enum class Interpolation { Nearest, Linear, Cubic };

  struct Result {
    float height = 0.0f;
    float maximum = 0.0f;
    float minimum = 0.0f;
    float rms = 0.0f;
  };

  explicit SoundWaveformSampler(const bSound &sound);
  ~SoundWaveformSampler();

  /** The native rate in Hz, or zero for an unavailable reader. */
  int sample_rate() const;

  /** Sample signed PCM and optionally summarize [start, end) in fractional audio frames.
   * A missing channel means to average the channels before measuring the waveform. */
  Result sample(double start,
                double end,
                std::optional<int> channel,
                Interpolation interpolation,
                bool statistics);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace bke
}  // namespace blender
