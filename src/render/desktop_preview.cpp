#include "desktop_preview.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace geocloud {

struct DesktopPreview::Impl {
  using Event = std::unique_ptr<void, decltype(&CloseHandle)>;
#ifdef GEOCLOUD_HAS_CUDA
  struct FreePinned {
    void operator()(void* data) const { if (data) cudaFreeHost(data); }
  };
#endif

  const int width;
  const int height;
  const int port;
  Event stop{CreateEventW(nullptr, TRUE, FALSE, nullptr), &CloseHandle};
  Event changed{CreateEventW(nullptr, FALSE, FALSE, nullptr), &CloseHandle};
#ifdef GEOCLOUD_HAS_CUDA
  std::unique_ptr<void, FreePinned> staging;
#endif
  std::atomic<bool> open{false};
  std::chrono::steady_clock::time_point nextCapture{};
  bool captureFailed = false;
  std::mutex pixelsMutex;
  std::vector<unsigned char> pixels;
  bool hasFrame = false;
  std::thread ui;

  Impl(int w, int h, int wsPort)
    : width(w), height(h), port(wsPort), pixels(size_t(w) * h * 4) {
    if (!stop || !changed) throw std::runtime_error("could not create preview events");
    ui = std::thread([this] { runWindow(); });
  }

#ifdef GEOCLOUD_HAS_CUDA
  bool ensureCudaStaging() {
    if (staging) return true;
    void* buffer = nullptr;
    const auto result = cudaMallocHost(&buffer, pixels.size());
    if (result != cudaSuccess) {
      captureFailed = true;
      std::cerr << "[DESKTOP PREVIEW] CUDA pinned allocation failed: " << cudaGetErrorString(result) << '\n';
      return false;
    }
    staging.reset(buffer);
    return true;
  }
#endif

  ~Impl() {
    SetEvent(stop.get());
    if (ui.joinable()) ui.join();
  }

  static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    if (message == WM_NCCREATE) {
      const auto* creation = reinterpret_cast<const CREATESTRUCTW*>(lp);
      SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT && self) {
      self->paint(window);
      return 0;
    }
    if (message == WM_DESTROY) {
      if (self) self->open.store(false);
      PostQuitMessage(0);
      return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
  }

  void runWindow() {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW klass{};
    klass.style = CS_HREDRAW | CS_VREDRAW;
    klass.hInstance = instance;
    klass.lpszClassName = L"GeoCloudDesktopPreview";
    klass.lpfnWndProc = windowProc;
    klass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    if (!RegisterClassW(&klass)) {
      std::cerr << "[DESKTOP PREVIEW] RegisterClassW failed: " << GetLastError() << '\n';
      return;
    }
    const auto title = L"GeoCloud - 后端原始画面 " + std::to_wstring(width) + L"×" +
      std::to_wstring(height) + L" · 端口 " + std::to_wstring(port);
    RECT initial{0, 0, 960, 540};
    AdjustWindowRect(&initial, WS_OVERLAPPEDWINDOW, FALSE);
    const auto window = CreateWindowExW(0, klass.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, initial.right - initial.left, initial.bottom - initial.top,
      nullptr, nullptr, instance, this);
    if (window) {
      SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_SHOWWINDOW);
      open.store(true);
      std::cout << "[DESKTOP PREVIEW] window ready for port " << port << std::endl;
      const HANDLE events[] = {stop.get(), changed.get()};
      bool running = true;
      while (running) {
        const auto wait = MsgWaitForMultipleObjects(2, events, FALSE, INFINITE, QS_ALLINPUT);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
        if (wait == WAIT_OBJECT_0 + 1) InvalidateRect(window, nullptr, FALSE);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
          if (message.message == WM_QUIT) {
            running = false;
            break;
          }
          TranslateMessage(&message);
          DispatchMessageW(&message);
        }
      }
      open.store(false);
      if (IsWindow(window)) DestroyWindow(window);
    } else {
      std::cerr << "[DESKTOP PREVIEW] CreateWindowExW failed: " << GetLastError() << '\n';
    }
    UnregisterClassW(klass.lpszClassName, instance);
  }

  void paint(HWND window) {
    PAINTSTRUCT ps{};
    const auto dc = BeginPaint(window, &ps);
    RECT area{};
    GetClientRect(window, &area);
    const auto black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    {
      std::lock_guard lock(pixelsMutex);
      if (hasFrame) {
        const double scale = std::min(double(area.right) / width, double(area.bottom) / height);
        const int w = int(width * scale);
        const int h = int(height * scale);
        const int x = (area.right - w) / 2;
        const int y = (area.bottom - h) / 2;
        // Keep the previous image visible until StretchDIBits replaces it.
        const RECT bars[] = {
          {0, 0, area.right, y}, {0, y + h, area.right, area.bottom},
          {0, y, x, y + h}, {x + w, y, area.right, y + h}
        };
        for (const auto& bar : bars) {
          if (!IsRectEmpty(&bar)) FillRect(dc, &bar, black);
        }
        BITMAPV4HEADER format{};
        format.bV4Size = sizeof(format);
        format.bV4Width = width;
        format.bV4Height = -height;
        format.bV4Planes = 1;
        format.bV4BitCount = 32;
        format.bV4V4Compression = BI_BITFIELDS;
        format.bV4RedMask = 0x000000ff;
        format.bV4GreenMask = 0x0000ff00;
        format.bV4BlueMask = 0x00ff0000;
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchDIBits(dc, x, y, w, h,
          0, 0, width, height, pixels.data(), reinterpret_cast<const BITMAPINFO*>(&format), DIB_RGB_COLORS, SRCCOPY);
      } else {
        FillRect(dc, &ps.rcPaint, black);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(224, 224, 224));
        DrawTextW(dc, L"等待服务端画面", -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      }
    }
    EndPaint(window, &ps);
  }
};

DesktopPreview::DesktopPreview(int width, int height, int port) : impl_(std::make_unique<Impl>(width, height, port)) {}
DesktopPreview::~DesktopPreview() = default;

bool DesktopPreview::isOpen() const { return impl_->open.load(); }

bool DesktopPreview::shouldCapture() {
  auto& preview = *impl_;
  const auto now = std::chrono::steady_clock::now();
  if (!isOpen() || preview.captureFailed || now < preview.nextCapture) return false;
  preview.nextCapture = now + std::chrono::milliseconds(33);
  return true;
}

void DesktopPreview::publishRgba(const void* rgbaData, size_t rowBytes) {
  auto& preview = *impl_;
  if (!isOpen() || !rgbaData) return;
  std::unique_lock lock(preview.pixelsMutex, std::try_to_lock);
  if (!lock.owns_lock()) return;
  const size_t dstRowBytes = size_t(preview.width) * 4;
  if (rowBytes == dstRowBytes) {
    std::memcpy(preview.pixels.data(), rgbaData, preview.pixels.size());
  } else {
    const auto* src = static_cast<const unsigned char*>(rgbaData);
    for (int y = 0; y < preview.height; ++y) {
      std::memcpy(preview.pixels.data() + size_t(y) * dstRowBytes, src + size_t(y) * rowBytes, dstRowBytes);
    }
  }
  if (!preview.hasFrame) std::cout << "[DESKTOP PREVIEW] first RGBA frame ready" << std::endl;
  preview.hasFrame = true;
  lock.unlock();
  SetEvent(preview.changed.get());
}

#ifdef GEOCLOUD_HAS_CUDA
bool DesktopPreview::queue(cudaMipmappedArray_t image, cudaStream_t stream) {
  auto& preview = *impl_;
  const auto now = std::chrono::steady_clock::now();
  if (!isOpen() || preview.captureFailed || now < preview.nextCapture) return false;
  if (!preview.ensureCudaStaging()) return false;
  preview.nextCapture = now + std::chrono::milliseconds(33);
  cudaArray_t level = nullptr;
  auto result = cudaGetMipmappedArrayLevel(&level, image, 0);
  if (result == cudaSuccess) {
    const auto rowBytes = size_t(preview.width) * 4;
    result = cudaMemcpy2DFromArrayAsync(preview.staging.get(), rowBytes, level, 0, 0,
      rowBytes, preview.height, cudaMemcpyDeviceToHost, stream);
  }
  if (result != cudaSuccess) {
    preview.captureFailed = true;
    std::cerr << "[DESKTOP PREVIEW] capture disabled: " << cudaGetErrorString(result) << '\n';
    return false;
  }
  return true;
}

void DesktopPreview::publish() {
  auto& preview = *impl_;
  if (!isOpen() || !preview.staging) return;
  std::unique_lock lock(preview.pixelsMutex, std::try_to_lock);
  if (!lock.owns_lock()) return;
  std::memcpy(preview.pixels.data(), preview.staging.get(), preview.pixels.size());
  if (!preview.hasFrame) std::cout << "[DESKTOP PREVIEW] first RGBA frame ready" << std::endl;
  preview.hasFrame = true;
  lock.unlock();
  SetEvent(preview.changed.get());
}
#endif

} // namespace geocloud
