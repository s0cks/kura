#include <algorithm>
#include <csetjmp>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <jpeglib.h>
#include <memory>
#include <png.h>
#include <print>
#include <string>
#include <unordered_map>
#include <vector>

#include "compiler/backend/gir.h"
#include "compiler/backend/ir.h"
#include "compiler/backend/runtime_abi.h"
#include "compiler/backend/runtime_input.h"
#include "runtime/view.h"

namespace {
struct Picture {
  uint64_t id = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  std::vector<uint8_t> rgba{};
  bool loaded = false;
};

auto ReadFile(const std::string& path, std::vector<uint8_t>* bytes) -> bool {
  std::ifstream file(path, std::ios::binary);
  if (!file)
    return false;
  bytes->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !bytes->empty();
}

auto DecodePng(const std::vector<uint8_t>& bytes, Picture* out) -> bool {
  png_image png{};
  png.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&png, bytes.data(), bytes.size())) {
    png_image_free(&png);
    return false;
  }
  png.format = PNG_FORMAT_RGBA;
  // a picture that is larger than a renderer is: it wouldn't be drawn, and what it takes to hold is a lot
  if (static_cast<uint64_t>(png.width) * png.height > (1ull << 28)) {
    png_image_free(&png);
    return false;
  }
  out->width = png.width;
  out->height = png.height;
  out->rgba.resize(PNG_IMAGE_SIZE(png));
  if (!png_image_finish_read(&png, nullptr, out->rgba.data(), 0, nullptr)) {
    png_image_free(&png);
    return false;
  }
  return true;
}

auto DecodeJpeg(const std::vector<uint8_t>& bytes, Picture* out) -> bool {
  jpeg_decompress_struct jpeg{};
  jpeg_error_mgr error{};
  jpeg.err = jpeg_std_error(&error);
  // libjpeg ends a program that it can't read: what it says is left out, and the read is stopped with `longjmp`
  struct Guard {
    static void Exit(j_common_ptr info) {
      std::longjmp(*static_cast<std::jmp_buf*>(info->client_data), 1);
    }
    static void Quiet(j_common_ptr, int) {}
  };
  std::jmp_buf stop;
  jpeg.client_data = &stop;
  error.error_exit = &Guard::Exit;
  error.emit_message = &Guard::Quiet;
  if (setjmp(stop) != 0) {
    jpeg_destroy_decompress(&jpeg);
    return false;
  }

  jpeg_create_decompress(&jpeg);
  jpeg_mem_src(&jpeg, bytes.data(), bytes.size());
  if (jpeg_read_header(&jpeg, TRUE) != JPEG_HEADER_OK) {
    jpeg_destroy_decompress(&jpeg);
    return false;
  }
  jpeg.out_color_space = JCS_RGB;
  if (static_cast<uint64_t>(jpeg.image_width) * jpeg.image_height > (1ull << 28)) {
    jpeg_destroy_decompress(&jpeg);
    return false;
  }
  jpeg_start_decompress(&jpeg);
  out->width = jpeg.output_width;
  out->height = jpeg.output_height;
  out->rgba.assign(static_cast<size_t>(out->width) * out->height * 4, 255);
  std::vector<uint8_t> row(static_cast<size_t>(out->width) * 3);
  while (jpeg.output_scanline < jpeg.output_height) {
    auto* scanline = row.data();
    const auto y = jpeg.output_scanline;
    jpeg_read_scanlines(&jpeg, &scanline, 1);
    auto* pixel = &out->rgba[static_cast<size_t>(y) * out->width * 4];
    for (uint32_t x = 0; x < out->width; x++) {
      pixel[x * 4 + 0] = row[x * 3 + 0];
      pixel[x * 4 + 1] = row[x * 3 + 1];
      pixel[x * 4 + 2] = row[x * 3 + 2];
    }
  }
  jpeg_finish_decompress(&jpeg);
  jpeg_destroy_decompress(&jpeg);
  return true;
}

// A file is what its first bytes say it is, not what it is called.
auto Decode(const std::vector<uint8_t>& bytes, Picture* out) -> bool {
  static constexpr uint8_t kPng[] = {0x89, 'P', 'N', 'G'};
  if (bytes.size() >= sizeof(kPng) && std::memcmp(bytes.data(), kPng, sizeof(kPng)) == 0)
    return DecodePng(bytes, out);
  if (bytes.size() >= 3 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[2] == 0xFF)
    return DecodeJpeg(bytes, out);
  return false;
}

// What is read is kept by the file's name; a file that couldn't be read is kept too, so it is told of once.
auto Find(const std::string& path) -> const Picture& {
  static std::unordered_map<std::string, std::unique_ptr<Picture>> pictures{};
  static uint64_t next_id = 1;
  if (const auto it = pictures.find(path); it != pictures.end())
    return *it->second;

  auto picture = std::make_unique<Picture>();
  picture->id = next_id++;
  std::vector<uint8_t> bytes{};
  if (!ReadFile(path, &bytes))
    std::cerr << "#image: can't read the file \"" << path << "\"" << std::endl;
  else if (!Decode(bytes, picture.get()))
    std::cerr << "#image: \"" << path << "\" isn't a PNG or a JPEG that can be read" << std::endl;
  else
    picture->loaded = true;
  return *(pictures[path] = std::move(picture));
}

struct Placement {
  KuraRect dst{};
  KuraRect src{};
};

// The part of the picture and where it goes, for the way the box asks it to fit. The picture is `iw` by `ih` pixels.
auto Fit(const KuraRect& box, const double iw, const double ih, const uint64_t fit, Placement* out) -> bool {
  using kura::DrawImageInstr;
  if (box.width <= 0 || box.height <= 0 || iw <= 0 || ih <= 0)
    return false;

  const double bw = box.width;
  const double bh = box.height;
  const auto set = [](KuraRect* rect, const double x, const double y, const double w, const double h) {
    *rect = KuraRect{static_cast<float>(x), static_cast<float>(y), static_cast<float>(w), static_cast<float>(h)};
  };

  switch (fit) {
    case DrawImageInstr::kFitFill:
      set(&out->src, 0, 0, iw, ih);
      out->dst = box;
      return true;
    case DrawImageInstr::kFitCover: {
      // as much of the picture as the box takes at the scale that fills it
      const auto scale = std::max(bw / iw, bh / ih);
      const auto sw = bw / scale;
      const auto sh = bh / scale;
      set(&out->src, (iw - sw) / 2, (ih - sh) / 2, sw, sh);
      out->dst = box;
      return true;
    }
    case DrawImageInstr::kFitNone: {
      // at its own size, in the middle, and only what is in the box
      const auto left = box.x + (bw - iw) / 2;
      const auto top = box.y + (bh - ih) / 2;
      const auto x0 = std::max<double>(left, box.x);
      const auto y0 = std::max<double>(top, box.y);
      const auto x1 = std::min<double>(left + iw, box.x + bw);
      const auto y1 = std::min<double>(top + ih, box.y + bh);
      if (x1 <= x0 || y1 <= y0)
        return false;
      set(&out->dst, x0, y0, x1 - x0, y1 - y0);
      set(&out->src, x0 - left, y0 - top, x1 - x0, y1 - y0);
      return true;
    }
    case DrawImageInstr::kFitContain:
    default: {
      const auto scale = std::min(bw / iw, bh / ih);
      const auto dw = iw * scale;
      const auto dh = ih * scale;
      set(&out->src, 0, 0, iw, ih);
      set(&out->dst, box.x + (bw - dw) / 2, box.y + (bh - dh) / 2, dw, dh);
      return true;
    }
  }
}
}  // namespace

extern "C" {
void kura_rt_draw_image(const KuraRect* rect, const uint64_t source_tag, const uint64_t source_bits, const uint64_t fit,
                        const uint64_t opacity_bits) {
  if (rect == nullptr || source_tag != kura::rt::kTagString || source_bits == 0)
    return;

  double opacity = 1.0;
  std::memcpy(&opacity, &opacity_bits, sizeof(opacity));
  opacity = std::clamp(opacity, 0.0, 1.0);
  if (opacity <= 0.0)
    return;

  const auto& picture = Find(std::string(kura::rt::StringView(source_bits)));
  if (!picture.loaded)
    return;

  Placement placement{};
  if (!Fit(*rect, picture.width, picture.height, fit, &placement))
    return;

  const KuraImage image{picture.id, picture.width, picture.height, picture.rgba.data()};
  kura_rt_render_image(&placement.dst, &image, &placement.src, static_cast<float>(opacity));
}
}
