// 大气透射率 / 多重散射 LUT 与 3D 体积云程序化噪声预计算 + 太阳/天空物理光照解算
#include "atmosphere_lut.h"
#include "../geo/ephemeris.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace geocloud {
namespace {
using Vec3d = AtmVec3d;
constexpr double kPi = 3.14159265358979323846;
constexpr double kRBottom = 6371000.0;
constexpr double kRTop = 6471000.0;
constexpr double kHRayleigh = 8000.0;
constexpr double kHMie = 1200.0;
constexpr double kWgsA = 6378137.0;
constexpr double kWgsB = 6356752.314245179;


Vec3d operator+(const Vec3d& a, const Vec3d& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3d operator-(const Vec3d& a, const Vec3d& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3d operator*(const Vec3d& a, const Vec3d& b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
Vec3d operator*(const Vec3d& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
Vec3d operator*(double s, const Vec3d& a) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3d& a, const Vec3d& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double len(const Vec3d& a) { return std::sqrt(dot(a, a)); }
Vec3d normalize(const Vec3d& a) {
  const double l = len(a);
  return l > 1e-12 ? Vec3d{a.x / l, a.y / l, a.z / l} : Vec3d{0.0, 0.0, 1.0};
}

constexpr Vec3d kRayleighScat{5.802e-6, 13.558e-6, 33.100e-6};
constexpr Vec3d kMieScat{3.996e-6, 3.996e-6, 3.996e-6};
constexpr Vec3d kMieExt{4.400e-6, 4.400e-6, 4.400e-6};
constexpr Vec3d kOzoneAbs{0.650e-6, 1.881e-6, 0.085e-6};

double safeSqrt(double v) { return std::sqrt(std::max(0.0, v)); }

double raySphereExitT(const Vec3d& p, const Vec3d& d, double radius) {
  const double b = dot(p, d);
  const double c = dot(p, p) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) return -1.0;
  return -b + std::sqrt(disc);
}

bool raySphereHitsPlanet(const Vec3d& p, const Vec3d& d, double radius) {
  const double b = dot(p, d);
  const double c = dot(p, p) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) return false;
  return (-b - std::sqrt(disc)) > 0.0;
}

void sampleMedium(double r, Vec3d& sigmaScat, Vec3d& sigmaExt) {
  const double h = std::max(0.0, r - kRBottom);
  const double dR = std::exp(-h / kHRayleigh);
  const double dM = std::exp(-h / kHMie);
  const double dO = std::max(0.0, 1.0 - std::abs(h - 25000.0) / 15000.0);
  sigmaScat = kRayleighScat * dR + kMieScat * dM;
  sigmaExt = kRayleighScat * dR + kMieExt * dM + kOzoneAbs * dO;
}

Vec3d integrateTransmittance(double r, double mu) {
  const Vec3d pos{0.0, 0.0, r};
  const Vec3d dir{safeSqrt(1.0 - mu * mu), 0.0, mu};
  const double tMax = raySphereExitT(pos, dir, kRTop);
  if (tMax <= 0.0) return {1.0, 1.0, 1.0};
  constexpr int kSteps = 40;
  const double dt = tMax / double(kSteps);
  Vec3d tau{};
  for (int i = 0; i < kSteps; ++i) {
    const double t = (double(i) + 0.5) * dt;
    const Vec3d sampleP = pos + dir * t;
    Vec3d scat, ext;
    sampleMedium(len(sampleP), scat, ext);
    tau = tau + ext * dt;
  }
  return {std::exp(-tau.x), std::exp(-tau.y), std::exp(-tau.z)};
}

vsg::ref_ptr<vsg::vec4Array2D> buildTransmittanceLut() {
  constexpr int W = 256;
  constexpr int H = 64;
  auto img = vsg::vec4Array2D::create(W, H);
  img->properties.format = VK_FORMAT_R32G32B32A32_SFLOAT;
  img->properties.origin = vsg::TOP_LEFT;
  const double H_geom = safeSqrt(kRTop * kRTop - kRBottom * kRBottom);
  for (int y = 0; y < H; ++y) {
    const double v = (double(y) + 0.5) / double(H);
    const double xR = std::clamp((v - 0.5 / H) / (1.0 - 1.0 / H), 0.0, 1.0);
    const double rho = H_geom * xR;
    const double r = safeSqrt(rho * rho + kRBottom * kRBottom);
    const double dMin = kRTop - r;
    const double dMax = rho + H_geom;
    for (int x = 0; x < W; ++x) {
      const double u = (double(x) + 0.5) / double(W);
      const double xMu = std::clamp((u - 0.5 / W) / (1.0 - 1.0 / W), 0.0, 1.0);
      const double d = dMin + xMu * (dMax - dMin);
      const double mu = (d <= 1e-6) ? 1.0 : std::clamp((H_geom * H_geom - rho * rho - d * d) / (2.0 * r * d), -1.0, 1.0);
      const Vec3d t = integrateTransmittance(r, mu);
      img->set(x, y, vsg::vec4{float(t.x), float(t.y), float(t.z), 1.0f});
    }
  }
  return img;
}

Vec3d lookupTransmittanceImpl(const vsg::vec4Array2D& lut, double r, double mu) {
  const int W = int(lut.width());
  const int H = int(lut.height());
  const double H_geom = safeSqrt(kRTop * kRTop - kRBottom * kRBottom);
  const double rho = safeSqrt(r * r - kRBottom * kRBottom);
  const double d = std::max(0.0, -r * mu + safeSqrt(r * r * (mu * mu - 1.0) + kRTop * kRTop));
  const double dMin = kRTop - r;
  const double dMax = rho + H_geom;
  const double xMu = (dMax > dMin + 1e-6) ? std::clamp((d - dMin) / (dMax - dMin), 0.0, 1.0) : 0.0;
  const double xR = std::clamp(rho / H_geom, 0.0, 1.0);
  const double fx = std::clamp(xMu * double(W - 1), 0.0, double(W - 1));
  const double fy = std::clamp(xR * double(H - 1), 0.0, double(H - 1));
  const int x0 = int(fx), y0 = int(fy);
  const int x1 = std::min(x0 + 1, W - 1), y1 = std::min(y0 + 1, H - 1);
  const double tx = fx - x0, ty = fy - y0;
  const auto c00 = lut.at(x0, y0), c10 = lut.at(x1, y0);
  const auto c01 = lut.at(x0, y1), c11 = lut.at(x1, y1);
  const auto lerp = [](float a, float b, double t) { return a + (b - a) * float(t); };
  return {
      lerp(lerp(c00.x, c10.x, tx), lerp(c01.x, c11.x, tx), ty),
      lerp(lerp(c00.y, c10.y, tx), lerp(c01.y, c11.y, tx), ty),
      lerp(lerp(c00.z, c10.z, tx), lerp(c01.z, c11.z, tx), ty),
  };
}

vsg::ref_ptr<vsg::vec4Array2D> buildMultiScatteringLut(const vsg::vec4Array2D& transLut) {
  constexpr int W = 32;
  constexpr int H = 32;
  auto img = vsg::vec4Array2D::create(W, H);
  img->properties.format = VK_FORMAT_R32G32B32A32_SFLOAT;
  img->properties.origin = vsg::TOP_LEFT;
  constexpr int kDirs = 64;
  constexpr int kSteps = 20;
  const double golden = kPi * (3.0 - std::sqrt(5.0));

  for (int y = 0; y < H; ++y) {
    const double v = (double(y) + 0.5) / double(H);
    const double r = kRBottom + std::clamp(v, 0.0, 1.0) * (kRTop - kRBottom);
    const Vec3d origin{0.0, 0.0, r};
    for (int x = 0; x < W; ++x) {
      const double u = (double(x) + 0.5) / double(W);
      const double sunCos = std::clamp(u * 2.0 - 1.0, -1.0, 1.0);
      const Vec3d sunDir{safeSqrt(1.0 - sunCos * sunCos), 0.0, sunCos};

      Vec3d l2Sum{}, fMsSum{};
      for (int i = 0; i < kDirs; ++i) {
        const double z = 1.0 - 2.0 * (double(i) + 0.5) / double(kDirs);
        const double rad = safeSqrt(1.0 - z * z);
        const double phi = golden * double(i);
        const Vec3d dir{rad * std::cos(phi), rad * std::sin(phi), z};

        double tMax = raySphereExitT(origin, dir, kRTop);
        if (raySphereHitsPlanet(origin, dir, kRBottom)) {
          const double b = dot(origin, dir);
          const double disc = b * b - (dot(origin, origin) - kRBottom * kRBottom);
          if (disc >= 0.0) tMax = std::min(tMax, -b - std::sqrt(disc));
        }
        if (tMax <= 0.0) continue;

        const double dt = tMax / double(kSteps);
        Vec3d throughput{1.0, 1.0, 1.0};
        Vec3d lRay{}, fMsRay{};
        const double isotropicPhase = 1.0 / (4.0 * kPi);
        for (int s = 0; s < kSteps; ++s) {
          const double t = (double(s) + 0.5) * dt;
          const Vec3d p = origin + dir * t;
          const double rp = len(p);
          Vec3d scat, ext;
          sampleMedium(rp, scat, ext);
          const Vec3d stepTrans{std::exp(-ext.x * dt), std::exp(-ext.y * dt), std::exp(-ext.z * dt)};
          const Vec3d sint{
              ext.x > 1e-12 ? scat.x * (1.0 - stepTrans.x) / ext.x : scat.x * dt,
              ext.y > 1e-12 ? scat.y * (1.0 - stepTrans.y) / ext.y : scat.y * dt,
              ext.z > 1e-12 ? scat.z * (1.0 - stepTrans.z) / ext.z : scat.z * dt,
          };
          fMsRay = fMsRay + throughput * sint;

          const Vec3d upP = normalize(p);
          const double cosSun = dot(upP, sunDir);
          if (!raySphereHitsPlanet(p, sunDir, kRBottom)) {
            const Vec3d tSun = lookupTransmittanceImpl(transLut, rp, cosSun);
            lRay = lRay + throughput * sint * tSun * isotropicPhase;
          }
          throughput = throughput * stepTrans;
        }
        const double weight = 1.0 / double(kDirs);
        l2Sum = l2Sum + lRay * weight;
        fMsSum = fMsSum + fMsRay * weight;
      }
      const Vec3d psi{
          l2Sum.x / std::max(0.05, 1.0 - fMsSum.x),
          l2Sum.y / std::max(0.05, 1.0 - fMsSum.y),
          l2Sum.z / std::max(0.05, 1.0 - fMsSum.z),
      };
      img->set(x, y, vsg::vec4{float(psi.x), float(psi.y), float(psi.z), 1.0f});
    }
  }
  return img;
}

const vsg::ref_ptr<vsg::vec4Array2D>& cachedTransmittanceLutImpl() {
  static auto lut = buildTransmittanceLut();
  return lut;
}

const vsg::ref_ptr<vsg::vec4Array2D>& cachedMultiScatLutImpl() {
  static auto lut = buildMultiScatteringLut(*cachedTransmittanceLutImpl());
  return lut;
}

// -----------------------------------------------------------------------------
// 云体使用 32³ 单通道值噪声，天气与卷云使用可平铺的 2D 分形噪声。
// -----------------------------------------------------------------------------
inline uint32_t hashU32(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

inline uint32_t hashCellU32(int x, int y, int z, uint32_t seed) {
  return hashU32(uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(z) * 2147483647u + seed);
}

inline float hashCellF(int x, int y, int z, uint32_t seed) {
  return float(hashCellU32(x, y, z, seed) & 0x00FFFFFFu) / float(0x01000000u);
}

inline float quinticFade(float t) {
  return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
}

const vsg::ref_ptr<vsg::ubyteArray3D>& cachedCloudNoiseImpl() {
  static auto noise = [] {
    constexpr int n = 32;
    auto image = vsg::ubyteArray3D::create(n, n, n);
    image->properties.format = VK_FORMAT_R8_UNORM;
    for (uint32_t i = 0; i < n * n * n; ++i) {
      // 直接取散列的高 8 位，UNORM 采样时由硬件归一化。
      (*image)[i] = static_cast<uint8_t>(hashU32(i + 131u) >> 24);
    }
    return image;
  }();
  return noise;
}

float tileableGradPerlin2D(float u, float v, int cells, uint32_t seed) {
  const float fx = u * float(cells);
  const float fy = v * float(cells);
  const int x0 = int(std::floor(fx));
  const int y0 = int(std::floor(fy));
  const float tx = fx - float(x0);
  const float ty = fy - float(y0);
  const float sx = quinticFade(tx);
  const float sy = quinticFade(ty);
  auto corner = [&](int dx, int dy) {
    const int cx = ((x0 + dx) % cells + cells) % cells;
    const int cy = ((y0 + dy) % cells + cells) % cells;
    const float ang = hashCellF(cx, cy, 0, seed) * float(2.0 * kPi);
    return std::cos(ang) * (tx - float(dx)) + std::sin(ang) * (ty - float(dy));
  };
  const float c00 = corner(0, 0), c10 = corner(1, 0);
  const float c01 = corner(0, 1), c11 = corner(1, 1);
  const float x0v = c00 + (c10 - c00) * sx;
  const float x1v = c01 + (c11 - c01) * sx;
  return std::clamp(0.5f + 0.5f * (x0v + (x1v - x0v) * sy), 0.0f, 1.0f);
}

float tileableFbm2D(float u, float v, int baseCells, int octaves, uint32_t seed) {
  float sum = 0.0f, norm = 0.0f, amp = 0.5f;
  int freq = baseCells;
  for (int i = 0; i < octaves; ++i) {
    sum += tileableGradPerlin2D(u, v, freq, seed + uint32_t(i * 97)) * amp;
    norm += amp;
    freq *= 2;
    amp *= 0.5f;
  }
  return norm > 0.0f ? std::clamp(sum / norm, 0.0f, 1.0f) : 0.5f;
}

vsg::ref_ptr<vsg::ubvec4Array2D> buildCloudWeather2D() {
  // R/G 分别控制云群与局部积云，B/A 控制高空卷云的覆盖与条带。
  constexpr int N = 256;
  auto img = vsg::ubvec4Array2D::create(N, N);
  img->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
  img->properties.origin = vsg::TOP_LEFT;
  auto toByte = [](float x) { return uint8_t(std::clamp(x * 255.0f + 0.5f, 0.0f, 255.0f)); };
  auto stretch = [](float val, float lo, float hi) {
    return std::clamp((val - lo) / std::max(1e-4f, hi - lo), 0.0f, 1.0f);
  };
  for (int y = 0; y < N; ++y) {
    const float v = (float(y) + 0.5f) / float(N);
    for (int x = 0; x < N; ++x) {
      const float u = (float(x) + 0.5f) / float(N);
      const float wMain = stretch(tileableFbm2D(u, v, 4, 5, 2111u), 0.22f, 0.78f);
      const float wAux = stretch(tileableFbm2D(std::fmod(u + 0.37f, 1.0f), std::fmod(v + 0.61f, 1.0f), 6, 4, 2417u), 0.24f, 0.76f);
      const float cMacro = stretch(tileableFbm2D(u, v, 3, 4, 2719u), 0.24f, 0.76f);
      const float cStreak = stretch(tileableFbm2D(std::fmod(u * 2.0f, 1.0f), v, 6, 4, 3109u), 0.24f, 0.76f);
      img->set(x, y, vsg::ubvec4{toByte(wMain), toByte(wAux), toByte(cMacro), toByte(cStreak)});
    }
  }
  return img;
}

const vsg::ref_ptr<vsg::ubvec4Array2D>& cachedCloudWeather2DImpl() {
  static auto tex = buildCloudWeather2D();
  return tex;
}


} // namespace

AtmVec3d lookupTransmittance(const vsg::vec4Array2D& lut, double r, double mu) {
  return lookupTransmittanceImpl(lut, r, mu);
}
const vsg::ref_ptr<vsg::vec4Array2D>& cachedTransmittanceLut() { return cachedTransmittanceLutImpl(); }
const vsg::ref_ptr<vsg::vec4Array2D>& cachedMultiScatLut() { return cachedMultiScatLutImpl(); }
const vsg::ref_ptr<vsg::ubyteArray3D>& cachedCloudNoise() { return cachedCloudNoiseImpl(); }
const vsg::ref_ptr<vsg::ubvec4Array2D>& cachedCloudWeather2D() { return cachedCloudWeather2DImpl(); }

SolarLightingState computeSolarLighting(const AtmosphereSettings& settings,
                                        const vsg::dvec3& cameraEcef) {
  SolarLightingState out{};
  const auto celestial = geo::computeCelestialState(settings.unixTimeSec);
  const vsg::dvec3 sunTo{celestial.sunEcef[0], celestial.sunEcef[1], celestial.sunEcef[2]};
  const vsg::dvec3 moonTo{celestial.moonEcef[0], celestial.moonEcef[1], celestial.moonEcef[2]};
  out.sunDirection = -sunTo;
  out.moonDirection = -moonTo;

  if (!settings.enableLighting) {
    out.sunColor = {1.0f, 1.0f, 1.0f};
    out.sunIntensity = 0.0f;
    out.skyAmbientColor = {1.0f, 1.0f, 1.0f};
    out.skyAmbientIntensity = 1.0f;
    out.moonColor = {1.0f, 1.0f, 1.0f};
    out.moonIntensity = 0.0f;
    return out;
  }

  auto smoothstep = [](double e0, double e1, double x) {
    const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  };
  auto mixVec3 = [](const vsg::vec3& a, const vsg::vec3& b, float t) {
    return a * (1.0f - t) + b * t;
  };

  const double camR = vsg::length(cameraEcef);
  const vsg::dvec3 camUp = camR > 1e5 ? (cameraEcef / camR) : vsg::dvec3{0.0, 0.0, 1.0};
  const double camAlt = std::max(0.0, camR - kRBottom);
  const float orbitalW = float(smoothstep(400000.0, 2500000.0, camAlt));
  const float intensityScale = std::clamp(0.75f + 0.25f * (settings.atmosphereLightIntensity / 50.0f), 0.25f, 2.0f);

  // 近地/区域光照：按相机所在经纬度查询 Transmittance LUT，呈现正午暖白 -> 黄昏金红 -> 夜晚冷蓝
  const double sunCos = vsg::dot(camUp, sunTo);
  const double moonCos = vsg::dot(camUp, moonTo);
  const float sunVis = float(smoothstep(-0.08, 0.10, sunCos));
  const float dayW = float(smoothstep(-0.08, 0.28, sunCos));
  const float twilightW = float(smoothstep(-0.18, 0.02, sunCos)) * (1.0f - dayW);
  const float nightW = 1.0f - float(smoothstep(-0.14, 0.08, sunCos));

  const Vec3d tr = lookupTransmittance(*cachedTransmittanceLut(), kRBottom + std::min(camAlt, 12000.0), std::max(sunCos, 0.005));
  const double maxCh = std::max({tr.x, tr.y, tr.z, 1e-4});
  // 保持真实大气透射色相（正午接近白、低仰角自然偏金红），适度压缩亮度动态范围以免黄昏地形过暗
  const vsg::vec3 localSunColor{
      float(std::pow(std::clamp(tr.x / maxCh, 0.05, 1.0), 0.72)),
      float(std::pow(std::clamp(tr.y / maxCh, 0.05, 1.0), 0.72)),
      float(std::pow(std::clamp(tr.z / maxCh, 0.05, 1.0), 0.72)),
  };
  const float localSunInt = (0.72f + 0.36f * float(std::clamp(maxCh, 0.0, 1.0))) * sunVis * intensityScale;

  // 天空半球环境光：白天偏天蓝、黄昏带紫蓝暮光、夜晚保持可读的深银蓝底色
  const vsg::vec3 daySky{0.58f, 0.74f, 0.98f};
  const vsg::vec3 twilightSky{0.52f, 0.56f, 0.84f};
  const vsg::vec3 nightSky{0.40f, 0.54f, 0.80f};
  vsg::vec3 localSkyCol = mixVec3(nightSky, daySky, dayW);
  localSkyCol = mixVec3(localSkyCol, twilightSky, twilightW * 0.75f);
  const float localSkyInt = (0.15f + 0.19f * dayW + 0.07f * twilightW) * intensityScale;

  const float moonVis = float(smoothstep(-0.06, 0.15, moonCos));
  const float localMoonInt = 0.20f * nightW * (0.35f + 0.65f * moonVis) * intensityScale;

  // 高轨全球视角：保证整个向阳半球受中性日光直射、晨昏线由 N·L 自然过渡、背阳面保留柔和天蓝底色
  const vsg::vec3 orbitalSunColor{1.0f, 0.98f, 0.94f};
  const float orbitalSunInt = 1.08f * intensityScale;
  const vsg::vec3 orbitalSkyColor{0.48f, 0.62f, 0.88f};
  const float orbitalSkyInt = 0.17f * intensityScale;
  const float orbitalMoonInt = 0.10f * intensityScale;

  out.sunColor = mixVec3(localSunColor, orbitalSunColor, orbitalW);
  out.sunIntensity = localSunInt * (1.0f - orbitalW) + orbitalSunInt * orbitalW;
  out.skyAmbientColor = mixVec3(localSkyCol, orbitalSkyColor, orbitalW);
  out.skyAmbientIntensity = localSkyInt * (1.0f - orbitalW) + orbitalSkyInt * orbitalW;
  out.moonColor = {0.64f, 0.76f, 0.98f};
  out.moonIntensity = localMoonInt * (1.0f - orbitalW) + orbitalMoonInt * orbitalW;
  return out;
}


} // namespace geocloud
