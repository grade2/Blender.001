/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "BLI_span.hh"

#include "BLI_string_ref.hh"

namespace blender::compositor {

class Context;
class Result;

enum class FrameBufferWriteStatus { Stored, Duplicate, Invalid };

struct FrameBufferScope {
  uint64_t runtime;
  uint64_t durable;
};

/** Host-owned history. GPU-backed transactions and destruction require the host GPU context. */
class FrameBufferStore {
  struct Impl;
  std::unique_ptr<Impl> impl_;

 public:
  FrameBufferStore();
  ~FrameBufferStore();

  void set_checkpoint_path(std::string path);
  void remove_checkpoint();

  void begin_frame(int frame, Span<std::string> expected_views = {});
  void begin_view(Context &context, uint64_t identity, uint64_t durable_identity = 0);
  void commit_frame();
  void discard_frame();
  void clear();
  bool failed() const;

  bool read(StringRef view, FrameBufferScope scope, StringRef name, Result &result) const;
  FrameBufferWriteStatus write(StringRef view,
                               FrameBufferScope scope,
                               StringRef name,
                               const Result &result);
};

}  // namespace blender::compositor
