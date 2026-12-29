/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>
#include <string>
#include <utility>

#include "BLI_fileops.hh"
#include "BLI_generic_array.hh"
#include "BLI_implicit_sharing.hh"

#include "GPU_state.hh"
#include "GPU_texture.hh"

#include "COM_context.hh"
#include "COM_frame_buffer_store.hh"
#include "COM_result.hh"

namespace blender::compositor {
namespace {

struct OwnedTexture {
  gpu::Texture *texture;

  explicit OwnedTexture(gpu::Texture *texture) : texture(texture) {}
  ~OwnedTexture()
  {
    GPU_texture_free(texture);
  }
};

struct Buffer {
  /* The in-memory map is keyed by runtime scope; only the durable scope is written to disk. */
  uint64_t durable_scope = 0;
  ResultType type;
  ResultPrecision precision;
  ResultStorageType storage;
  Domain domain;
  MetaDataPtr meta_data = MetaData::create();
  ImplicitSharingPtr<ImplicitSharedValue<GArray<>>> cpu;
  ImplicitSharingPtr<ImplicitSharedValue<OwnedTexture>> gpu;

  Buffer(ResultType type,
         ResultPrecision precision,
         ResultStorageType storage,
         const Domain &domain)
      : type(type), precision(precision), storage(storage), domain(domain)
  {
  }

  explicit Buffer(const Result &result)
      : Buffer(result.type(), result.precision(), result.storage_type(), result.domain())
  {
    meta_data = result.meta_data().copy();
  }

  bool copy_from(const Result &result, const bool checkpoint)
  {
    if (storage == ResultStorageType::SingleValue) {
      const GPointer value = result.single_value();
      cpu = ImplicitSharingPtr(
          new ImplicitSharedValue<GArray<>>(GSpan(*value.type(), value.get(), 1)));
      return true;
    }
    if (storage == ResultStorageType::CPUImage) {
      cpu = ImplicitSharingPtr(new ImplicitSharedValue<GArray<>>(result.cpu_data()));
      return true;
    }

    gpu::Texture *source = result.gpu_texture();
    const gpu::TextureFormat format = GPU_texture_format(source);
    const int2 size = domain.data_size;
    gpu::Texture *texture =
        type == ResultType::Float4x4 ?
            GPU_texture_create_2d_array(
                "Frame Buffer", size.x, size.y, 4, 1, format, GPU_TEXTURE_USAGE_GENERAL, nullptr) :
            GPU_texture_create_2d(
                "Frame Buffer", size.x, size.y, 1, format, GPU_TEXTURE_USAGE_GENERAL, nullptr);
    if (!texture) {
      return false;
    }
    gpu = ImplicitSharingPtr(new ImplicitSharedValue<OwnedTexture>(texture));
    GPU_memory_barrier(GPU_BARRIER_TEXTURE_UPDATE);
    GPU_texture_copy(texture, source);
    if (checkpoint) {
      Result cpu_result = result.download_to_cpu();
      cpu = ImplicitSharingPtr(new ImplicitSharedValue<GArray<>>(cpu_result.cpu_data()));
    }
    return true;
  }

  void share_with(Result &result) const
  {
    result.set_type(type);
    result.set_precision(precision);
    if (storage == ResultStorageType::SingleValue) {
      result.allocate_single_value();
      const GMutablePointer value = result.single_value();
      value.type()->copy_assign(cpu->data.as_span().data(), value.get());
    }
    else if (storage == ResultStorageType::GPUImage) {
      if (gpu) {
        result.share_data(gpu->data.texture, ImplicitSharingPtr<>(gpu));
      }
      else {
        /* A recovered buffer is loaded on CPU and restored using the current GPU context. */
        Result cpu_result = result;
        cpu_result.share_data(
            cpu->data.as_span().data(), domain.data_size, ImplicitSharingPtr<>(cpu));
        cpu_result.domain() = domain;
        Result restored = cpu_result.upload_to_gpu(false);
        if (!restored.is_allocated()) {
          return;
        }
        result.share_data(restored);
      }
    }
    else {
      result.share_data(cpu->data.as_span().data(), domain.data_size, ImplicitSharingPtr<>(cpu));
    }
    result.domain() = domain;
    MetaData &destination = result.meta_data_for_write();
    destination.is_non_color_data = meta_data->is_non_color_data;
    destination.cryptomatte = meta_data->cryptomatte;
    destination.fields = meta_data->fields;
  }
};

struct View {
  uint64_t identity;
  uint64_t durable_identity;
  Domain domain;
  bool use_gpu;
  ResultPrecision precision;
  std::map<std::pair<uint64_t, std::string>, Buffer> buffers;

  bool compatible_with(const View &other, const bool recovered = false) const
  {
    const bool same_identity = recovered ? durable_identity != 0 &&
                                               durable_identity == other.durable_identity :
                                           identity == other.identity;
    return same_identity && domain == other.domain &&
           domain.pixel_size == other.domain.pixel_size && use_gpu == other.use_gpu &&
           precision == other.precision;
  }
};

struct Frame {
  int number;
  std::map<std::string, View, std::less<>> views;
};

/* The checkpoint is private to this build and machine. Encode field by field so padding and
 * pointer values are never written. A size limit also bounds recovery from malformed files. */
class CheckpointIO {
 public:
  FILE *file;
  bool reading;
  bool ok = true;
  static constexpr uint64_t max_payload_size = uint64_t(1) << 30;
  uint64_t remaining = max_payload_size;
  uint64_t hash = 14695981039346656037ULL;

  void bytes(void *data, const size_t size)
  {
    if (!ok || size > remaining) {
      ok = false;
      return;
    }
    remaining -= size;
    if (size == 0) {
      return;
    }
    ok = (reading ? std::fread(data, 1, size, file) : std::fwrite(data, 1, size, file)) == size;
    if (ok) {
      for (const unsigned char byte : Span(static_cast<const unsigned char *>(data), size)) {
        hash = (hash ^ byte) * 1099511628211ULL;
      }
    }
  }

  template<typename T> void value(T &value)
  {
    bytes(&value, sizeof(value));
  }

  void string(std::string &text)
  {
    uint64_t size = text.size();
    value(size);
    if (!ok || size > std::min(remaining, uint64_t(1) << 26)) {
      ok = false;
      return;
    }
    if (reading) {
      text.resize(size);
    }
    bytes(text.data(), size);
  }

  void domain(Domain &domain)
  {
    for (int i = 0; i < 2; i++) {
      value(domain.data_size[i]);
      value(domain.display_size[i]);
      value(domain.data_offset[i]);
      value(domain.pixel_size[i]);
    }
    for (int x = 0; x < 3; x++) {
      for (int y = 0; y < 3; y++) {
        value(domain.transformation[x][y]);
        ok &= std::isfinite(domain.transformation[x][y]);
      }
    }
    auto &options = domain.realization_options;
    value(options.interpolation);
    value(options.extension_x);
    value(options.extension_y);
    ok &= domain.data_size.x > 0 && domain.data_size.y > 0 && domain.display_size.x > 0 &&
          domain.display_size.y > 0 && domain.pixel_size.x > 0 && domain.pixel_size.y > 0 &&
          std::isfinite(domain.pixel_size.x) && std::isfinite(domain.pixel_size.y) &&
          options.interpolation <= Interpolation::Anisotropic &&
          options.extension_x <= Extension::Clip && options.extension_y <= Extension::Clip;
  }

  void metadata(MetaData &data)
  {
    uint8_t non_color = data.is_non_color_data;
    value(non_color);
    data.is_non_color_data = non_color != 0;
    string(data.cryptomatte.hash);
    string(data.cryptomatte.conversion);
    string(data.cryptomatte.manifest);
    uint64_t count = data.fields.size();
    value(count);
    if (count > 65536) {
      ok = false;
      return;
    }
    if (reading) {
      for (uint64_t i = 0; ok && i < count; i++) {
        std::string key, text;
        string(key);
        string(text);
        ok &= data.fields.add(std::move(key), std::move(text));
      }
    }
    else {
      for (const auto item : data.fields.items()) {
        std::string key = item.key;
        std::string text = item.value;
        string(key);
        string(text);
      }
    }
  }
};

static void checkpoint_buffer(CheckpointIO &io, Buffer &buffer, const bool use_gpu)
{
  io.value(buffer.type);
  io.value(buffer.precision);
  io.value(buffer.storage);
  io.domain(buffer.domain);
  io.metadata(buffer.meta_data.ensure_mutable_inplace());
  const bool single = buffer.storage == ResultStorageType::SingleValue;
  if (!io.ok || buffer.type > ResultType::Float4x4 || buffer.precision > ResultPrecision::Half ||
      (!single &&
       buffer.storage != (use_gpu ? ResultStorageType::GPUImage : ResultStorageType::CPUImage)))
  {
    io.ok = false;
    return;
  }
  const CPPType &type = Result::cpp_type(buffer.type);
  const int64_t count = single ? 1 :
                                 int64_t(buffer.domain.data_size.x) * buffer.domain.data_size.y;
  if (uint64_t(count) > io.remaining / type.size) {
    io.ok = false;
    return;
  }
  const size_t size = size_t(count) * type.size;
  if (io.reading) {
    auto *data = new ImplicitSharedValue<GArray<>>(type, count);
    io.bytes(data->data.as_mutable_span().data(), size);
    /* Reject invalid native bool representations before a recovered value can be used. */
    if (buffer.type == ResultType::Bool) {
      const auto bytes = Span(static_cast<const uint8_t *>(data->data.as_span().data()), size);
      io.ok &= std::all_of(bytes.begin(), bytes.end(), [](const uint8_t b) { return b <= 1; });
    }
    buffer.cpu = ImplicitSharingPtr(data);
  }
  else if (buffer.cpu && buffer.cpu->data.as_span().size() == count) {
    io.bytes(const_cast<void *>(buffer.cpu->data.as_span().data()), size);
  }
  else {
    io.ok = false;
  }
}

static void checkpoint_frame(CheckpointIO &io, Frame &frame)
{
  constexpr uint64_t checkpoint_version = 0x424C464255460002ULL;
  uint64_t version = checkpoint_version;
  io.value(version);
  io.ok &= version == checkpoint_version;
  io.value(frame.number);
  uint64_t view_count = frame.views.size();
  io.value(view_count);
  if (view_count > 256) {
    io.ok = false;
    return;
  }
  auto process_view = [&](std::string &name, View &view) {
    io.string(name);
    io.value(view.durable_identity);
    io.domain(view.domain);
    uint8_t gpu = view.use_gpu;
    io.value(gpu);
    view.use_gpu = gpu != 0;
    io.value(view.precision);
    uint64_t count = view.buffers.size();
    io.value(count);
    io.ok &= view.durable_identity != 0 && view.precision <= ResultPrecision::Half && gpu <= 1 &&
             count <= 65536;
    if (io.reading) {
      for (uint64_t i = 0; io.ok && i < count; i++) {
        std::pair<uint64_t, std::string> key;
        io.value(key.first);
        io.string(key.second);
        Buffer buffer(ResultType::Float,
                      ResultPrecision::Full,
                      ResultStorageType::SingleValue,
                      Domain::identity());
        checkpoint_buffer(io, buffer, view.use_gpu);
        io.ok &= !key.second.empty() &&
                 view.buffers.emplace(std::move(key), std::move(buffer)).second;
      }
    }
    else {
      for (auto &[key, buffer] : view.buffers) {
        std::string name = key.second;
        io.value(buffer.durable_scope);
        io.string(name);
        checkpoint_buffer(io, buffer, view.use_gpu);
      }
    }
  };
  if (io.reading) {
    for (uint64_t i = 0; io.ok && i < view_count; i++) {
      std::string name;
      View view{0, 0, Domain::identity(), false, ResultPrecision::Full, {}};
      process_view(name, view);
      io.ok &= frame.views.emplace(std::move(name), std::move(view)).second;
    }
  }
  else {
    for (auto &[key, view] : frame.views) {
      std::string name = key;
      process_view(name, view);
    }
  }
  if (io.ok) {
    if (io.reading) {
      uint64_t checksum;
      io.ok = std::fread(&checksum, sizeof(checksum), 1, io.file) == 1 && checksum == io.hash &&
              std::fgetc(io.file) == EOF && !std::ferror(io.file);
    }
    else {
      io.ok = std::fwrite(&io.hash, sizeof(io.hash), 1, io.file) == 1;
    }
  }
}

static bool has_expected_views(const Frame &frame, Span<std::string> expected)
{
  return frame.views.size() == expected.size() &&
         std::all_of(expected.begin(), expected.end(), [&](const std::string &view) {
           return frame.views.contains(view);
         });
}

}  // namespace

struct FrameBufferStore::Impl {
  std::optional<Frame> staging;
  std::optional<Frame> committed;
  /* Preserve t-1 while the viewport re-evaluates t without moving the timeline. */
  std::optional<Frame> previous;
  bool failed = false;
  bool attempted_recovery = false;
  std::string checkpoint_path;
  std::optional<Frame> recovered;
  Vector<std::string> expected_views;

  const Frame *read_frame() const
  {
    const int64_t target = int64_t(staging->number) - 1;
    if (committed && committed->number == target) {
      return &*committed;
    }
    if (previous && previous->number == target && committed &&
        committed->number == staging->number)
    {
      return &*previous;
    }
    if (recovered && recovered->number == target) {
      return &*recovered;
    }
    return nullptr;
  }
};

FrameBufferStore::FrameBufferStore() : impl_(std::make_unique<Impl>()) {}
FrameBufferStore::~FrameBufferStore() = default;

void FrameBufferStore::set_checkpoint_path(std::string path)
{
  impl_->checkpoint_path = std::move(path);
}

void FrameBufferStore::remove_checkpoint()
{
  if (!impl_->checkpoint_path.empty()) {
    BLI_delete(impl_->checkpoint_path.c_str(), false, false);
  }
}

void FrameBufferStore::begin_frame(const int frame, const Span<std::string> expected_views)
{
  impl_->staging = Frame{frame, {}};
  impl_->failed = false;
  impl_->expected_views = Vector<std::string>(expected_views);
  if (!impl_->attempted_recovery && !impl_->checkpoint_path.empty() && !expected_views.is_empty())
  {
    impl_->attempted_recovery = true;
    const char *path = impl_->checkpoint_path.c_str();
    const size_t size = BLI_file_size(path);
    const size_t checksum_size = sizeof(uint64_t);
    if (size > checksum_size && size - checksum_size <= CheckpointIO::max_payload_size) {
      if (FILE *file = BLI_fopen(path, "rb")) {
        Frame recovered{0, {}};
        CheckpointIO io{file, true};
        io.remaining = size - checksum_size;
        checkpoint_frame(io, recovered);
        std::fclose(file);
        if (io.ok && io.remaining == 0 && int64_t(recovered.number) + 1 == frame &&
            has_expected_views(recovered, expected_views))
        {
          impl_->recovered = std::move(recovered);
        }
      }
    }
  }
}

void FrameBufferStore::begin_view(Context &context,
                                  const uint64_t identity,
                                  const uint64_t durable_identity)
{
  BLI_assert(impl_->staging);
  impl_->staging->views.try_emplace(std::string(context.get_view_name()),
                                    View{identity,
                                         durable_identity,
                                         context.get_compositing_domain(),
                                         context.use_gpu(),
                                         context.get_precision(),
                                         {}});
}

void FrameBufferStore::commit_frame()
{
  if (!impl_->staging) {
    return;
  }
  if (!this->failed()) {
    if (!impl_->committed || impl_->committed->number != impl_->staging->number) {
      if (impl_->committed && int64_t(impl_->committed->number) + 1 == impl_->staging->number) {
        impl_->previous = std::move(impl_->committed);
      }
      else {
        impl_->previous.reset();
      }
    }
    else if (impl_->previous) {
      /* Invalidate older data on an identity change even if the timeline did not move. */
      std::erase_if(impl_->previous->views, [&](const auto &entry) {
        const auto current = impl_->staging->views.find(entry.first);
        return current == impl_->staging->views.end() ||
               !current->second.compatible_with(entry.second);
      });
    }
    if (!impl_->checkpoint_path.empty() && !impl_->expected_views.is_empty() &&
        has_expected_views(*impl_->staging, impl_->expected_views))
    {
      const std::string temporary = impl_->checkpoint_path + ".part";
      if (FILE *file = BLI_fopen(temporary.c_str(), "wb")) {
        CheckpointIO io{file, false};
        checkpoint_frame(io, *impl_->staging);
        const bool closed = std::fclose(file) == 0;
        if (!io.ok || !closed ||
            BLI_rename_overwrite(temporary.c_str(), impl_->checkpoint_path.c_str()) != 0)
        {
          BLI_delete(temporary.c_str(), false, false);
        }
      }
    }
    for (auto &[view_name, view] : impl_->staging->views) {
      for (auto &[key, buffer] : view.buffers) {
        if (buffer.storage == ResultStorageType::GPUImage) {
          buffer.cpu = nullptr;
        }
      }
    }
    impl_->committed = std::move(impl_->staging);
  }
  this->discard_frame();
}

void FrameBufferStore::discard_frame()
{
  impl_->staging.reset();
  impl_->recovered.reset();
  impl_->failed = false;
}

void FrameBufferStore::clear()
{
  this->discard_frame();
  impl_->committed.reset();
  impl_->previous.reset();
}

bool FrameBufferStore::failed() const
{
  return impl_->failed || (impl_->staging && !impl_->expected_views.is_empty() &&
                           !has_expected_views(*impl_->staging, impl_->expected_views));
}

bool FrameBufferStore::read(const StringRef view,
                            const FrameBufferScope scope,
                            const StringRef name,
                            Result &result) const
{
  if (!impl_->staging || name.is_empty()) {
    return false;
  }
  const Frame *frame = impl_->read_frame();
  if (!frame) {
    return false;
  }
  const std::string view_name(view);
  const auto current = impl_->staging->views.find(view_name);
  const auto previous = frame->views.find(view_name);
  const bool recovered = impl_->recovered && frame == &*impl_->recovered;
  if (current == impl_->staging->views.end() || previous == frame->views.end() ||
      !current->second.compatible_with(previous->second, recovered))
  {
    return false;
  }
  const uint64_t scope_key = recovered ? scope.durable : scope.runtime;
  const auto buffer = previous->second.buffers.find({scope_key, std::string(name)});
  if (buffer == previous->second.buffers.end()) {
    return false;
  }
  buffer->second.share_with(result);
  return result.is_allocated();
}

FrameBufferWriteStatus FrameBufferStore::write(const StringRef view,
                                               const FrameBufferScope scope,
                                               const StringRef name,
                                                const Result &result)
{
  if (!impl_->staging || name.is_empty()) {
    return FrameBufferWriteStatus::Invalid;
  }
  if (!result.is_allocated() || result.type() > ResultType::Float4x4) {
    impl_->failed = true;
    return FrameBufferWriteStatus::Invalid;
  }
  const auto current = impl_->staging->views.find(std::string(view));
  if (current == impl_->staging->views.end()) {
    return FrameBufferWriteStatus::Invalid;
  }
  auto [buffer, inserted] = current->second.buffers.try_emplace(
      std::pair{scope.runtime, std::string(name)}, result);
  if (!inserted) {
    impl_->failed = true;
    return FrameBufferWriteStatus::Duplicate;
  }
  buffer->second.durable_scope = scope.durable;
  if (!buffer->second.copy_from(result, !impl_->checkpoint_path.empty())) {
    current->second.buffers.erase(buffer);
    impl_->failed = true;
    return FrameBufferWriteStatus::Invalid;
  }
  return FrameBufferWriteStatus::Stored;
}

}  // namespace blender::compositor
