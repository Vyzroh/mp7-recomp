#include "video_options.hpp"

#include <cstdio>

namespace gp7 {
namespace {

void Unsupported(const char *key, const std::string &value) {
  std::printf("[native] config: %s=%s not supported, ignored\n", key, value.c_str());
}

} // namespace

VideoOptions VideoOptionsFromConfig(const moderngekko::frontend::ConfigResult &config,
                                    int frame_rate_cap) {
  VideoOptions options;

  // LoadConfig turned the resolution label into Dolphin's EFB scale ("auto" = 0).
  if (config.dolphin_scale >= 0 && config.dolphin_scale <= 12) {
    options.efb_scale = config.dolphin_scale;
    std::printf("[native] video: resolution=%s -> GFX_EFB_SCALE=%d%s\n", config.resolution.c_str(),
                options.efb_scale, options.efb_scale == 0 ? " (fit the window)" : "");
  } else {
    Unsupported("resolution", config.resolution);
  }

  const std::string &aa = config.antialiasing;
  if (aa == "none") {
    options.msaa = 1;
  } else if (aa.size() == 5 && (aa.starts_with("msaa") || aa.starts_with("ssaa")) &&
             (aa[4] == '2' || aa[4] == '4' || aa[4] == '8')) {
    options.msaa = static_cast<unsigned int>(aa[4] - '0');
    options.ssaa = aa.starts_with("ssaa");
  } else {
    Unsupported("antialiasing", aa);
  }
  if (aa == "none" || options.msaa > 1)
    std::printf("[native] video: antialiasing=%s -> GFX_MSAA=%u GFX_SSAA=%d\n", aa.c_str(),
                options.msaa, options.ssaa);

  const std::string &af = config.anisotropic_filtering;
  static constexpr const char *kAnisotropy[] = {"1x", "2x", "4x", "8x", "16x"};
  bool af_known = af == "default";
  for (int i = 0; i < 5 && !af_known; ++i) {
    if (af == kAnisotropy[i]) {
      options.anisotropy_log2 = i;
      af_known = true;
    }
  }
  if (af_known)
    std::printf("[native] video: anisotropic_filtering=%s -> GFX_ENHANCE_MAX_ANISOTROPY=%d%s\n", af.c_str(),
                options.anisotropy_log2, options.anisotropy_log2 < 0 ? " (game default)" : "");
  else
    Unsupported("anisotropic_filtering", af);

  const std::string &sf = config.scaling_filter;
  if (sf == "default" || sf == "bilinear" || sf == "bicubic" || sf == "sharp_bilinear" || sf == "area") {
    options.scaling_filter = sf;
    std::printf("[native] video: scaling_filter=%s -> GFX_ENHANCE_OUTPUT_RESAMPLING=%s\n", sf.c_str(),
                sf == "default"        ? "Default" :
                sf == "bilinear"       ? "Bilinear" :
                sf == "bicubic"        ? "CatmullRom" :
                sf == "sharp_bilinear" ? "SharpBilinear" :
                                         "AreaSampling");
  } else {
    Unsupported("scaling_filter", sf);
  }

  options.vsync = config.vsync;
  std::printf("[native] video: vsync=%s -> GFX_VSYNC=%d\n", config.vsync ? "true" : "false", options.vsync);

  // Only 30 is a cap; any other value presents every field.
  options.frame_rate_cap = frame_rate_cap == 30 ? 30 : 60;
  std::printf("[native] video: frame_rate_cap=%d -> present cap %d\n", frame_rate_cap,
              options.frame_rate_cap);

  const std::string &sm = config.shader_mode;
  if (sm == "hybrid" || sm == "async_skip") {
    options.shader_mode = sm;
    std::printf("[native] video: shader_mode=%s -> GFX_SHADER_COMPILATION_MODE=%s\n", sm.c_str(),
                sm == "hybrid" ? "AsynchronousUberShaders" : "AsynchronousSkipRendering");
  } else {
    Unsupported("shader_mode", sm);
  }
  return options;
}

} // namespace gp7
