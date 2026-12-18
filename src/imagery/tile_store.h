#pragma once
#include "web_mercator.h"
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

namespace imagery {

struct TileBytes {
  std::vector<std::uint8_t> data;
  std::string contentType;
  std::string sourceUrlOrPath;
};

class TileStore {
public:
  virtual ~TileStore() = default;
  // 方案原生 z/x/y。缺失/阻塞/错误时返回 nullopt。
  virtual std::optional<TileBytes> fetch(int z, int x, int y) const = 0;
};

class FileTileStore final : public TileStore {
public:
  // 根路径 + 相对模板，如 "{z}/{x}/{y}.png"
  FileTileStore(std::string rootDir, std::string relativeTemplate = "{z}/{x}/{y}.tif")
    : root_(std::move(rootDir)), tmpl_(std::move(relativeTemplate)) {}

  std::optional<TileBytes> fetch(int z, int x, int y) const override {
    namespace fs = std::filesystem;
    const fs::path path = fs::path(root_) / formatTilePath(tmpl_, z, x, y);
    std::error_code ec;
    if (!fs::exists(path, ec) || ec) return std::nullopt;
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    TileBytes out;
    out.sourceUrlOrPath = path.string();
    out.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (out.data.empty()) return std::nullopt;
    return out;
  }

private:
  std::string root_;
  std::string tmpl_;
};

inline bool imageryHttpEnabled(){
  const char* e = std::getenv("GEOCLOUD_IMAGERY_HTTP");
  return e && (e[0] == '1' || e[0] == 'y' || e[0] == 'Y' || e[0] == 't' || e[0] == 'T');
}

inline std::unordered_set<std::string> defaultImageryHostWhitelist(){
  // 默认不内置任何第三方瓦片主机，需由调用方显式传入白名单。
  return {};
}

class HttpTileStore final : public TileStore {
public:
  // urlTemplate 用 {z}/{x}/{y} 或 WMTS 占位符。主机须在白名单。
  // 仅 GEOCLOUD_IMAGERY_HTTP=1 时拉取（杀开关默认关）。
  HttpTileStore(std::string urlTemplate,
                std::unordered_set<std::string> whitelist = defaultImageryHostWhitelist(),
                int timeoutMs = 8000)
    : tmpl_(std::move(urlTemplate)), whitelist_(std::move(whitelist)), timeoutMs_(timeoutMs) {}

  void setWhitelist(std::unordered_set<std::string> w){ whitelist_ = std::move(w); }

  std::optional<TileBytes> fetch(int z, int x, int y) const override {
    if (!imageryHttpEnabled()) return std::nullopt;
    const std::string url = formatTilePath(tmpl_, z, x, y);
    std::string host, path;
    bool https = false;
    if (!parseUrl(url, https, host, path)) return std::nullopt;
    if (!hostAllowed(host)) return std::nullopt;
    return httpGet(url, https, host, path);
  }

  const std::string& urlTemplate() const { return tmpl_; }

private:
  static std::string toLower(std::string s){
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
  }

  bool hostAllowed(const std::string& host) const {
    const std::string h = toLower(host);
    return whitelist_.count(h) > 0;
  }

  static bool parseUrl(const std::string& url, bool& https, std::string& host, std::string& path){
    const std::string httpsPrefix = "https://";
    const std::string httpPrefix = "http://";
    std::string rest;
    if (url.compare(0, httpsPrefix.size(), httpsPrefix) == 0) {
      https = true; rest = url.substr(httpsPrefix.size());
    } else if (url.compare(0, httpPrefix.size(), httpPrefix) == 0) {
      https = false; rest = url.substr(httpPrefix.size());
    } else return false;
    const size_t slash = rest.find('/');
    host = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    path = (slash == std::string::npos) ? "/" : rest.substr(slash);
    if (host.empty()) return false;
    // 白名单 host 键去掉 userinfo/端口；host 可含 :port
    const size_t colon = host.find(':');
    if (colon != std::string::npos) host = host.substr(0, colon);
    return true;
  }

#if defined(_WIN32)
  static std::wstring widen(const std::string& s){
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
  }

  static std::string proxyFromEnv(){
    for (const char* k : {"HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"}) {
      if (const char* v = std::getenv(k); v && *v) {
        std::string p = v;
        // 去掉 scheme
        const auto cut = p.find("://");
        if (cut != std::string::npos) p = p.substr(cut + 3);
        while (!p.empty() && (p.back() == '/' || p.back() == ' ')) p.pop_back();
        return p;
      }
    }
    return {};
  }

  std::optional<TileBytes> httpGet(const std::string& url, bool https,
                                   const std::string& host, const std::string& path) const {
    const std::wstring whost = widen(host);
    const std::wstring wpath = widen(path);
    const std::string proxy = proxyFromEnv();
    HINTERNET session = nullptr;
    if (!proxy.empty()) {
      const std::wstring wproxy = widen(proxy);
      session = WinHttpOpen(L"geocloud-geo",
                            WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                            wproxy.c_str(),
                            WINHTTP_NO_PROXY_BYPASS,
                            0);
    } else {
      session = WinHttpOpen(L"geocloud-geo",
                            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                            WINHTTP_NO_PROXY_NAME,
                            WINHTTP_NO_PROXY_BYPASS,
                            0);
    }
    if (!session) return std::nullopt;
    WinHttpSetTimeouts(session, timeoutMs_, timeoutMs_, timeoutMs_, timeoutMs_);
    HINTERNET connect = WinHttpConnect(session, whost.c_str(),
                                       https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT, 0);
    if (!connect) { WinHttpCloseHandle(session); return std::nullopt; }
    DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", wpath.c_str(),
                                           nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
      WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
      return std::nullopt;
    }
    BOOL ok = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
    if (ok) ok = WinHttpReceiveResponse(request, nullptr);
    if (!ok) {
      WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
      return std::nullopt;
    }
    DWORD status = 0, statusSize = sizeof(status);
    WinHttpQueryHeaders(request,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) {
      WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
      return std::nullopt;
    }
    TileBytes out;
    out.sourceUrlOrPath = url;
    for (;;) {
      DWORD avail = 0;
      if (!WinHttpQueryDataAvailable(request, &avail)) break;
      if (avail == 0) break;
      const size_t old = out.data.size();
      out.data.resize(old + avail);
      DWORD read = 0;
      if (!WinHttpReadData(request, out.data.data() + old, avail, &read)) {
        out.data.clear();
        break;
      }
      out.data.resize(old + read);
    }
    WinHttpCloseHandle(request); WinHttpCloseHandle(connect); WinHttpCloseHandle(session);
    if (out.data.empty()) return std::nullopt;
    return out;
  }
#else
  std::optional<TileBytes> httpGet(const std::string&, bool, const std::string&, const std::string&) const {
    return std::nullopt;
  }
#endif

  std::string tmpl_;
  std::unordered_set<std::string> whitelist_;
  int timeoutMs_ = 8000;
};

} // namespace imagery
