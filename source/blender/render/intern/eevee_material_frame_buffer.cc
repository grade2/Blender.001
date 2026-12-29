/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "RE_eevee_material_frame_buffer.hh"

namespace blender::eevee {

void MaterialFrameBufferHistory::begin_frame(const int frame)
{
  if (frame_started_ && frame == frame_) {
    return;
  }

  previous_.clear();
  if (frame_started_ && committed_ && int64_t(frame) == int64_t(frame_) + 1) {
    previous_.swap(current_);
  }
  current_.clear();
  frame_ = frame;
  frame_started_ = true;
  committed_ = false;
}

const MaterialFrameBufferSnapshot *MaterialFrameBufferHistory::previous(
    const MaterialFrameBufferKey &key) const
{
  const auto it = previous_.find(key);
  return it == previous_.end() ? nullptr : &it->second;
}

void MaterialFrameBufferHistory::stage(const MaterialFrameBufferKey &key,
                                       MaterialFrameBufferSnapshot snapshot)
{
  if (frame_started_ && !committed_) {
    current_.insert_or_assign(key, std::move(snapshot));
  }
}

void MaterialFrameBufferHistory::check_zone_count(const MaterialFrameBufferKey &zone, int count)
{
  /* Drop both sides of the transaction, including an already captured same-frame result. */
  const auto changed = [&](const auto &item) {
    const MaterialFrameBufferKey &key = item.first;
    return key.zone_id == zone.zone_id && key.object_uid == zone.object_uid &&
           key.material_uid == zone.material_uid && key.material_slot == zone.material_slot &&
           item.second.points.size() != count;
  };
  std::erase_if(previous_, changed);
  std::erase_if(current_, changed);
}

void MaterialFrameBufferHistory::commit()
{
  if (frame_started_) {
    committed_ = true;
  }
}

void MaterialFrameBufferHistory::discard()
{
  if (!committed_) {
    current_.clear();
  }
}

}  // namespace blender::eevee
