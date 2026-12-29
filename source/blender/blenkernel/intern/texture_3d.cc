/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "BKE_texture_3d.hh"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <string_view>
#include <utility>

#include <OpenImageIO/imageio.h>
#include <zlib.h>
#include <zstd.h>

#include "BLI_fileops.hh"
#include "BLI_math_half.hh"
#include "BLI_memory_utils.hh"
#include "BLI_path_utils.hh"
#include "BLI_utildefines.hh"

#include "DNA_node_types.h"

#ifdef WITH_OPENVDB
#  include "BKE_volume_grid.hh"
#  include "BKE_volume_grid_file_cache.hh"
#  include "BKE_volume_render.hh"
#  include <openvdb/openvdb.h>
#endif

namespace blender::bke {
namespace {

/* Bound the RGBA32F allocation to 256 MiB, independently of compression and sparsity. */
constexpr int max_extent = 2048;
constexpr int64_t max_voxels = 256 * 256 * 256;
constexpr size_t max_file_size = 512 * 1024 * 1024;

bool valid_size(const int3 size)
{
  return size.x > 0 && size.y > 0 && size.z > 0 && size.x <= max_extent && size.y <= max_extent &&
         size.z <= max_extent && int64_t(size.x) * size.y * size.z <= max_voxels;
}

void store_pixel(float *dst, const float *src, const int channels, const bool gray_alpha = false)
{
  const bool gray = channels == 1 || gray_alpha;
  dst[0] = src[0];
  dst[1] = gray ? src[0] : src[1];
  dst[2] = gray ? src[0] : (channels > 2 ? src[2] : 0.0f);
  dst[3] = gray_alpha ? src[1] : (channels == 4 ? src[3] : 1.0f);
}

/* DDS and KTX2 use little-endian fields. Avoid unaligned reads in packed pixels and blocks. */
template<typename T> T read_le(const uint8_t *p)
{
  T value;
  memcpy(&value, p, sizeof(T));
  if constexpr (std::endian::native == std::endian::big) {
    auto *bytes = reinterpret_cast<uint8_t *>(&value);
    std::reverse(bytes, bytes + sizeof(T));
  }
  return value;
}

enum class Encoding { UNorm8, UNorm16, Half, Float, BC1, BC2, BC3, BC4, BC5 };

struct Format {
  uint32_t dxgi;
  uint32_t vk;
  Encoding encoding;
  int channels;
  int bytes; /* Per pixel or per 4x4 block. */
  bool bgr = false;
};

/* Corresponding DXGI_FORMAT and VkFormat codes. sRGB variants keep their encoded values. */
constexpr Format formats[] = {
    {61, 9, Encoding::UNorm8, 1, 1},       {49, 16, Encoding::UNorm8, 2, 2},
    {0, 23, Encoding::UNorm8, 3, 3},       {0, 30, Encoding::UNorm8, 3, 3, true},
    {28, 37, Encoding::UNorm8, 4, 4},      {87, 44, Encoding::UNorm8, 4, 4, true},
    {88, 0, Encoding::UNorm8, 3, 4, true}, {56, 70, Encoding::UNorm16, 1, 2},
    {35, 77, Encoding::UNorm16, 2, 4},     {11, 91, Encoding::UNorm16, 4, 8},
    {54, 76, Encoding::Half, 1, 2},        {34, 83, Encoding::Half, 2, 4},
    {0, 90, Encoding::Half, 3, 6},         {10, 97, Encoding::Half, 4, 8},
    {41, 100, Encoding::Float, 1, 4},      {16, 103, Encoding::Float, 2, 8},
    {6, 106, Encoding::Float, 3, 12},      {2, 109, Encoding::Float, 4, 16},
    {0, 131, Encoding::BC1, 3, 8},         {71, 133, Encoding::BC1, 4, 8},
    {74, 135, Encoding::BC2, 4, 16},       {77, 137, Encoding::BC3, 4, 16},
    {80, 139, Encoding::BC4, 1, 8},        {83, 141, Encoding::BC5, 2, 16},
};

const Format *find_format(uint32_t code, const bool dds)
{
  if (code == 0) {
    return nullptr;
  }
  if (dds) {
    if (ELEM(code, 29, 72, 75, 78, 91, 93)) {
      code = code == 91 ? 87 : (code == 93 ? 88 : code - 1);
    }
  }
  else if (ELEM(code, 15, 22, 29, 36, 43, 50)) {
    code -= 6;
  }
  else if (ELEM(code, 132, 134, 136, 138)) {
    code--;
  }
  for (const Format &format : formats) {
    if ((dds ? format.dxgi : format.vk) == code) {
      return &format;
    }
  }
  return nullptr;
}

/* BC3 alpha and BC4/5 channels share two endpoints and sixteen 3-bit indices. */
float bc_channel(const uint8_t *block, const int pixel)
{
  const int index = (read_le<uint64_t>(block) >> (16 + 3 * pixel)) & 7;
  const int a = block[0], b = block[1];
  if (index < 2) {
    return block[index] / 255.0f;
  }
  if (a <= b && index >= 6) {
    return float(index - 6);
  }
  const int steps = a > b ? 7 : 5;
  return (a * (steps + 1 - index) + b * (index - 1)) / (steps * 255.0f);
}

void decode_bc(const Format &format, const uint8_t *block, const int pixel, float *dst)
{
  const Encoding enc = format.encoding;
  if (enc == Encoding::BC4 || enc == Encoding::BC5) {
    dst[0] = bc_channel(block, pixel);
    dst[1] = enc == Encoding::BC4 ? dst[0] : bc_channel(block + 8, pixel);
    dst[2] = enc == Encoding::BC4 ? dst[0] : 0.0f;
    dst[3] = 1.0f;
    return;
  }
  const uint8_t *color = block + (enc == Encoding::BC1 ? 0 : 8);
  const uint16_t a = read_le<uint16_t>(color), b = read_le<uint16_t>(color + 2);
  const int index = (read_le<uint32_t>(color + 4) >> (2 * pixel)) & 3;
  const bool three_colors = enc == Encoding::BC1 && a <= b;
  const bool black = three_colors && index == 3;
  const float t = index < 2 ? float(index) : (three_colors ? 0.5f : (index - 1) / 3.0f);
  const int shifts[] = {11, 5, 0};
  for (int c = 0; c < 3; c++) {
    const int mask = c == 1 ? 63 : 31;
    const int u = (a >> shifts[c]) & mask, v = (b >> shifts[c]) & mask;
    dst[c] = black ? 0.0f : (u + (v - u) * t) / mask;
  }
  if (enc == Encoding::BC2) {
    dst[3] = ((read_le<uint64_t>(block) >> (4 * pixel)) & 15) / 15.0f;
  }
  else if (enc == Encoding::BC3) {
    dst[3] = bc_channel(block, pixel);
  }
  else {
    dst[3] = black && format.channels == 4 ? 0.0f : 1.0f;
  }
}

void decode_pixel(const Format &format, const uint8_t *pixel, float *dst)
{
  float values[4];
  for (int c = 0; c < format.channels; c++) {
    switch (format.encoding) {
      case Encoding::UNorm8:
        values[c] = pixel[c] / 255.0f;
        break;
      case Encoding::UNorm16:
        values[c] = read_le<uint16_t>(pixel + 2 * c) / 65535.0f;
        break;
      case Encoding::Half:
        values[c] = math::half_to_float(read_le<uint16_t>(pixel + 2 * c));
        break;
      case Encoding::Float:
        values[c] = read_le<float>(pixel + 4 * c);
        break;
      default:
        BLI_assert_unreachable();
        return;
    }
  }
  if (format.bgr) {
    std::swap(values[0], values[2]);
  }
  store_pixel(dst, values, format.channels);
}

struct Level {
  Format format{};
  uint64_t offset = 0;
  uint64_t length = 0;
  uint64_t decoded_length = 0;
  uint32_t pitch = 0;
  uint32_t compression = 0;
  bool flip_x = false, flip_y = true, flip_z = false;
};

bool dds_header(fstream &file, const uint8_t *h, int3 &size, Level &level)
{
  /* Offsets include the 4-byte magic. Require DDSD_DEPTH and DDSCAPS2_VOLUME, not a
   * one-layer 2D texture or a cube. A DX10 header must also describe a non-array 3D resource. */
  const uint32_t flags = read_le<uint32_t>(h + 8);
  const uint32_t caps2 = read_le<uint32_t>(h + 112);
  if (read_le<uint32_t>(h + 4) != 124 || read_le<uint32_t>(h + 76) != 32 || !(flags & 0x800000) ||
      !(caps2 & 0x200000) || (caps2 & 0xfe00))
  {
    return false;
  }
  size = int3(int(read_le<uint32_t>(h + 16)),
              int(read_le<uint32_t>(h + 12)),
              int(read_le<uint32_t>(h + 24)));
  if (flags & 0x8) {
    level.pitch = read_le<uint32_t>(h + 20);
  }
  level.offset = 128;
  const uint32_t pf = read_le<uint32_t>(h + 80);
  if (pf & 4) {
    const uint32_t fourcc = read_le<uint32_t>(h + 84);
    uint32_t dxgi = 0;
    if (memcmp(h + 84, "DX10", 4) == 0) {
      uint8_t dx[20];
      if (!file.read(reinterpret_cast<char *>(dx), sizeof(dx)) || read_le<uint32_t>(dx + 4) != 4 ||
          (read_le<uint32_t>(dx + 8) & 4) || read_le<uint32_t>(dx + 12) != 1)
      {
        return false;
      }
      level.offset += sizeof(dx);
      dxgi = read_le<uint32_t>(dx);
    }
    else if (fourcc >= 111 && fourcc <= 116) {
      /* D3DFMT_{R,G*R,A*B*G*R}{16,32}F. */
      constexpr uint32_t legacy_float[] = {54, 34, 10, 41, 16, 2};
      dxgi = legacy_float[fourcc - 111];
    }
    else if (memcmp(h + 84, "DXT1", 4) == 0) {
      dxgi = 71;
    }
    else if (memcmp(h + 84, "DXT3", 4) == 0) {
      dxgi = 74;
    }
    else if (memcmp(h + 84, "DXT5", 4) == 0) {
      dxgi = 77;
    }
    else if (memcmp(h + 84, "ATI1", 4) == 0 || memcmp(h + 84, "BC4U", 4) == 0) {
      dxgi = 80;
    }
    else if (memcmp(h + 84, "ATI2", 4) == 0 || memcmp(h + 84, "BC5U", 4) == 0) {
      dxgi = 83;
    }
    const Format *format = find_format(dxgi, true);
    if (!format) {
      return false;
    }
    level.format = *format;
    return true;
  }
  const uint32_t bits = read_le<uint32_t>(h + 88);
  const uint32_t r = read_le<uint32_t>(h + 92), g = read_le<uint32_t>(h + 96);
  const uint32_t b = read_le<uint32_t>(h + 100), a = read_le<uint32_t>(h + 104);
  if ((pf & (0x20000 | 0x40)) && !g && !b && !a &&
      ((bits == 8 && r == 255) || (bits == 16 && r == 65535)))
  {
    level.format = *find_format(bits == 8 ? 61 : 56, true);
    return true;
  }
  if (!(pf & 0x40) || !ELEM(bits, 24, 32) || g != 0xff00 ||
      !((r == 255 && b == 0xff0000) || (r == 0xff0000 && b == 255)) ||
      (a && (a != 0xff000000 || bits != 32)))
  {
    return false;
  }
  level.format = {0, 0, Encoding::UNorm8, a ? 4 : 3, int(bits / 8), b == 255};
  return true;
}

bool ktx_orientation(fstream &file, const uint32_t offset, const uint32_t length, Level &level)
{
  if (length > 1024 * 1024 || length % 4 != 0) {
    return false;
  }
  Array<uint8_t> kv(length);
  if (!file.seekg(offset).read(reinterpret_cast<char *>(kv.data()), length)) {
    return false;
  }
  for (uint32_t pos = 0; pos < length;) {
    const uint32_t bytes = read_le<uint32_t>(kv.data() + pos);
    pos += 4;
    if (bytes == 0 || bytes > length - pos) {
      return false;
    }
    const std::string_view entry(reinterpret_cast<char *>(kv.data() + pos), bytes);
    constexpr char key[] = "KTXorientation";
    if (entry.starts_with(std::string_view(key, sizeof(key)))) {
      const std::string_view value = entry.substr(sizeof(key));
      if (value.size() < 3 || !ELEM(value[0], 'r', 'l') || !ELEM(value[1], 'd', 'u') ||
          !ELEM(value[2], 'i', 'o'))
      {
        return false;
      }
      level.flip_x = value[0] == 'l';
      level.flip_y = value[1] == 'd';
      level.flip_z = value[2] == 'o';
    }
    pos += (bytes + 3) & ~3u;
  }
  return true;
}

bool ktx_header(fstream &file, const uint8_t *h, int3 &size, Level &level)
{
  const Format *format = find_format(read_le<uint32_t>(h + 12), false);
  const uint32_t levels = std::max(1u, read_le<uint32_t>(h + 40));
  level.compression = read_le<uint32_t>(h + 44);
  if (!format || read_le<uint32_t>(h + 32) != 0 || read_le<uint32_t>(h + 36) != 1 || levels > 12 ||
      !ELEM(level.compression, 0, 2, 3))
  {
    return false;
  }
  level.format = *format;
  const uint32_t component_size = format->encoding >= Encoding::BC1 ?
                                      1 :
                                      format->bytes / format->channels;
  if (read_le<uint32_t>(h + 16) != component_size) {
    return false;
  }
  size = int3(int(read_le<uint32_t>(h + 20)),
              int(read_le<uint32_t>(h + 24)),
              int(read_le<uint32_t>(h + 28)));
  /* Level zero is the first index entry, not necessarily the first payload in the file. */
  level.offset = read_le<uint64_t>(h + 80);
  level.length = read_le<uint64_t>(h + 88);
  level.decoded_length = read_le<uint64_t>(h + 96);
  const uint32_t dfd = read_le<uint32_t>(h + 48), dfd_size = read_le<uint32_t>(h + 52);
  const uint32_t kvd = read_le<uint32_t>(h + 56), kvd_size = read_le<uint32_t>(h + 60);
  const uint32_t index_end = 80 + levels * 24;
  if (level.offset < index_end || !level.length || !level.decoded_length ||
      (dfd_size && (dfd < index_end || uint64_t(dfd) + dfd_size > level.offset)) ||
      read_le<uint64_t>(h + 72) != 0)
  {
    return false;
  }
  return !kvd_size || (kvd >= index_end && uint64_t(kvd) + kvd_size <= level.offset &&
                       ktx_orientation(file, kvd, kvd_size, level));
}

bool load_native(const char *path, int3 &size, Array<float> &rgba, std::string &error)
{
  const size_t file_size = BLI_file_size(path);
  fstream file(path, std::ios::in | std::ios::binary);
  uint8_t h[128];
  if (file_size > max_file_size || !file.read(reinterpret_cast<char *>(h), 104)) {
    error = "Cannot read 3D texture header or file exceeds 512 MiB";
    return false;
  }
  constexpr uint8_t ktx_id[] = {0xab, 0x4b, 0x54, 0x58, 0x20, 0x32, 0x30, 0xbb, 13, 10, 26, 10};
  const bool dds = memcmp(h, "DDS ", 4) == 0;
  Level level;
  if (dds) {
    if (!file.read(reinterpret_cast<char *>(h + 104), 24) || !dds_header(file, h, size, level)) {
      error = "Invalid or unsupported DDS volume texture";
      return false;
    }
  }
  else if (memcmp(h, ktx_id, sizeof(ktx_id)) != 0 || !ktx_header(file, h, size, level)) {
    error = "Expected a supported 3D DDS or KTX2 texture";
    return false;
  }
  if (!valid_size(size)) {
    error = "Invalid or oversized 3D texture dimensions";
    return false;
  }
  const Format &format = level.format;
  const bool bc = format.encoding >= Encoding::BC1;
  const int block = bc ? 4 : 1;
  const uint32_t row_bytes = ((size.x + block - 1) / block) * format.bytes;
  const uint32_t pitch = level.pitch ? level.pitch : row_bytes;
  const uint64_t slice_bytes = uint64_t(pitch) * ((size.y + block - 1) / block);
  const uint64_t bytes = slice_bytes * size.z;
  if (dds) {
    level.length = level.decoded_length = bytes;
  }
  if (pitch < row_bytes || bytes > max_file_size || level.offset > file_size ||
      level.length > file_size - level.offset || level.decoded_length != bytes ||
      (level.compression == 0 && level.length != bytes))
  {
    error = "Invalid or truncated 3D texture level";
    return false;
  }
  Array<uint8_t> raw(level.length);
  if (!file.seekg(level.offset).read(reinterpret_cast<char *>(raw.data()), raw.size())) {
    error = "Cannot read 3D texture level";
    return false;
  }
  if (level.compression != 0) {
    Array<uint8_t> decoded(bytes);
    uLongf output_size = uLongf(bytes);
    const bool ok = level.compression == 2 ?
                        ZSTD_decompress(decoded.data(), bytes, raw.data(), raw.size()) == bytes :
                        uncompress(decoded.data(), &output_size, raw.data(), uLong(raw.size())) ==
                                Z_OK &&
                            output_size == bytes;
    if (!ok) {
      error = "Cannot decompress KTX2 texture level";
      return false;
    }
    raw = std::move(decoded);
  }
  rgba.reinitialize(4 * size.x * size.y * size.z);
  for (int z = 0; z < size.z; z++) {
    const int dst_z = level.flip_z ? size.z - 1 - z : z;
    for (int y = 0; y < size.y; y++) {
      const int dst_y = level.flip_y ? size.y - 1 - y : y;
      const uint8_t *row = raw.data() + slice_bytes * z + pitch * (y / block);
      float *dst = rgba.data() + 4 * size.x * (dst_y + size.y * dst_z);
      for (int x = 0; x < size.x; x++) {
        float *out = dst + 4 * (level.flip_x ? size.x - 1 - x : x);
        const uint8_t *src = row + format.bytes * (x / block);
        if (bc) {
          decode_bc(format, src, 4 * (y % 4) + x % 4, out);
        }
        else {
          decode_pixel(format, src, out);
        }
      }
    }
  }
  return true;
}

bool load_images(const char *path,
                 const bool sequence,
                 const int columns,
                 const int rows,
                 const int count,
                 int3 &size,
                 Array<float> &rgba,
                 std::string &error)
{
  const bool png = BLI_path_extension_check(path, ".png");
  if (!png && !BLI_path_extension_check(path, ".exr")) {
    error = "Expected a PNG or OpenEXR image";
    return false;
  }
  if (count < 1 || count > max_extent || rows < 1 || columns < 1 ||
      int64_t(rows) * columns > max_extent)
  {
    error = "Invalid 3D texture slice count or atlas layout";
    return false;
  }
  int first = 0;
  unsigned short digits = 0;
  char head[FILE_MAX], tail[FILE_MAX];
  if (sequence) {
    first = BLI_path_sequence_decode(path, head, tail, &digits);
    if (!digits || first > std::numeric_limits<int>::max() - (count - 1)) {
      error = "Select the first numbered slice of the image sequence";
      return false;
    }
  }
  OIIO::ImageSpec config;
  config.attribute("oiio:UnassociatedAlpha", 1);
  for (int frame = 0; frame < count; frame++) {
    char filename[FILE_MAX + 10];
    if (sequence) {
      BLI_path_sequence_encode(filename, head, tail, digits, first + frame);
    }
    const char *name = sequence ? filename : path;
    auto input = OIIO::ImageInput::create(png ? "png" : "openexr");
    OIIO::ImageSpec spec;
    if (BLI_file_size(name) > max_file_size || !input || !input->open(name, spec, config)) {
      error = std::string("Cannot open 3D texture slice: ") + name;
      return false;
    }
    if (spec.deep || spec.depth != 1 || spec.nchannels < 1 || spec.nchannels > 4 ||
        spec.width % columns || spec.height % rows)
    {
      error = "Expected a flat image with 1 to 4 channels and evenly sized tiles";
      return false;
    }
    const int3 shape(spec.width / columns, spec.height / rows, count * rows * columns);
    if (!valid_size(shape) || (frame > 0 && shape != size)) {
      error = "Invalid, oversized or inconsistent 3D texture slice dimensions";
      return false;
    }
    if (frame == 0) {
      size = shape;
      rgba.reinitialize(4 * size.x * size.y * size.z);
    }
    Array<float> pixels(spec.width * spec.height * spec.nchannels);
    if (!input->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, pixels.data())) {
      error = std::string("Cannot decode 3D texture slice: ") + name;
      return false;
    }
    /* OIIO starts at the top. Reverse rows within each tile, not the order of tile rows. */
    /* In particular, an RGBZ OpenEXR has four channels but no alpha. */
    const int channels = spec.nchannels == 4 && spec.alpha_channel == -1 ? 3 : spec.nchannels;
    const bool gray_alpha = channels == 2 && spec.alpha_channel == 1;
    for (int tile = 0; tile < rows * columns; tile++) {
      for (int y = 0; y < size.y; y++) {
        const int image_y = (tile / columns + 1) * size.y - 1 - y;
        const int start = image_y * spec.width + (tile % columns) * size.x;
        const float *src = pixels.data() + start * spec.nchannels;
        float *dst = rgba.data() + 4 * size.x * ((frame + tile) * size.y + y);
        for (int x = 0; x < size.x; x++) {
          store_pixel(dst + 4 * x, src + spec.nchannels * x, channels, gray_alpha);
        }
      }
    }
  }
  return true;
}

#ifdef WITH_OPENVDB
bool load_vdb(
    const char *path, const char *grid_name, int3 &size, Array<float> &rgba, std::string &error)
{
  if (!grid_name || !grid_name[0] || BLI_file_size(path) > max_file_size) {
    error = "Expected a named grid in a readable VDB file up to 512 MiB";
    return false;
  }
  const GVolumeGrid grid = volume_grid::file_cache::get_grid_from_file(path, grid_name);
  if (!grid || !ELEM(volume_grid::get_channels_num(grid->grid_type()), 1, 3)) {
    error = "Expected a scalar or vector VDB grid named " + std::string(grid_name);
    return false;
  }
  VolumeTreeAccessToken token;
  const openvdb::CoordBBox bounds = grid->grid(token).evalActiveVoxelBoundingBox();
  if (!grid->error_message().empty() || bounds.empty()) {
    error = "Empty or unreadable VDB grid";
    return false;
  }
  /* Compute extents in 64 bits before OpenVDB computes them in signed 32-bit coordinates. */
  for (int i = 0; i < 3; i++) {
    const int64_t extent = int64_t(bounds.max()[i]) - bounds.min()[i] + 1;
    if (extent < 1 || extent > max_extent || bounds.min()[i] < -(1 << 30) ||
        bounds.max()[i] > (1 << 30))
    {
      error = "VDB grid exceeds 3D texture bounds";
      return false;
    }
    size[i] = int(extent);
  }
  DenseFloatVolumeGrid dense{};
  if (!valid_size(size) || !BKE_volume_grid_dense_floats(nullptr, &grid.get(), &dense)) {
    error = "Cannot expand VDB grid within the 3D texture size limit";
    return false;
  }
  BLI_SCOPED_DEFER([&] { BKE_volume_dense_float_grid_clear(&dense); });
  const int voxels = size.x * size.y * size.z;
  rgba.reinitialize(4 * voxels);
  for (int i = 0; i < voxels; i++) {
    store_pixel(rgba.data() + i * 4, dense.voxels + i * dense.channels, dense.channels);
  }
  return true;
}
#endif

}  // namespace

bool texture_3d_load(const char *path,
                     int source,
                     int columns,
                     int rows,
                     int slices,
                     const char *grid_name,
                     int3 &size,
                     Array<float> &rgba,
                     std::string &error)
{
  size = int3(0);
  rgba = Array<float>();
  error.clear();
  if (!path || !path[0] || strlen(path) >= FILE_MAX || !BLI_path_is_abs_from_cwd(path)) {
    error = "Expected an absolute 3D texture path";
    return false;
  }
  bool ok = false;
  try {
    switch (source) {
      case SHD_TEX_IMAGE_3D_FILE:
        ok = load_native(path, size, rgba, error);
        break;
      case SHD_TEX_IMAGE_3D_SEQUENCE:
        ok = load_images(path, true, 1, 1, slices, size, rgba, error);
        break;
      case SHD_TEX_IMAGE_3D_ATLAS:
        ok = load_images(path, false, columns, rows, 1, size, rgba, error);
        break;
      case SHD_TEX_IMAGE_3D_VDB:
#ifdef WITH_OPENVDB
        ok = load_vdb(path, grid_name, size, rgba, error);
#else
        UNUSED_VARS(grid_name);
        error = "OpenVDB support is not enabled";
#endif
        break;
      default:
        error = "Unknown 3D texture source";
    }
  }
  catch (const std::exception &e) {
    error = e.what();
  }
  if (!ok) {
    size = int3(0);
    rgba = Array<float>();
  }
  return ok;
}

}  // namespace blender::bke
