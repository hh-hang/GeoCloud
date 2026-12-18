#include "video_backend.h"

#include "amf_backend.h"
#include "nvenc_backend.h"

#include <windows.h>

#include <cctype>
#include <cstdlib>
#include <stdexcept>
#include <string>

std::unique_ptr<IVideoBackend> createVideoBackend(VideoBackendKind kind) {
  if (kind == VideoBackendKind::Auto) {
    if (const char* raw = std::getenv("GEOCLOUD_VIDEO_BACKEND"); raw && *raw) {
      std::string s(raw);
      for (char& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
      if (s == "nvenc" || s == "cuda" || s == "nvidia") kind = VideoBackendKind::Nvenc;
      else if (s == "amf" || s == "amd") kind = VideoBackendKind::Amf;
    }
  }

#ifdef GEOCLOUD_HAS_NVENC
  if (kind == VideoBackendKind::Nvenc) {
    return createNvencBackend();
  }
#else
  if (kind == VideoBackendKind::Nvenc) {
    throw std::runtime_error("NVIDIA NVENC backend is not compiled in this build");
  }
#endif

#ifdef GEOCLOUD_HAS_AMF
  if (kind == VideoBackendKind::Amf) {
    return createAmfBackend();
  }
#else
  if (kind == VideoBackendKind::Amf) {
    throw std::runtime_error("AMD AMF backend is not compiled in this build (run scripts/install_deps.ps1 to fetch .local-deps/amf)");
  }
#endif

#if defined(GEOCLOUD_HAS_NVENC) && defined(GEOCLOUD_HAS_AMF)
  if (HMODULE nv = LoadLibraryW(L"nvEncodeAPI64.dll")) {
    FreeLibrary(nv);
    return createNvencBackend();
  }
  return createAmfBackend();
#elif defined(GEOCLOUD_HAS_NVENC)
  return createNvencBackend();
#elif defined(GEOCLOUD_HAS_AMF)
  return createAmfBackend();
#else
  throw std::runtime_error("No hardware video backend compiled");
#endif
}
