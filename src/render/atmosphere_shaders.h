#pragma once
// 物理大气、体积云、多级 HDR Bloom、丁达尔光束、光学星芒与自动曝光 GLSL 450 着色器集合

namespace geocloud::atmosphere_shaders {

// -----------------------------------------------------------------------------
// 天空视图和空气透视共用相同的大气参数、透射率与多次散射查表方法。
// -----------------------------------------------------------------------------
inline constexpr const char* kAtmosphereLutCommon = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D uTransLut;
layout(set = 0, binding = 1) uniform sampler2D uMultiScatLut;
layout(set = 0, binding = 2) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;

const float PI = 3.14159265359;
const float R_BOTTOM = 6371000.0;
const float R_TOP = 6471000.0;
const float H_RAYLEIGH = 8000.0;
const float H_MIE = 1200.0;
const vec3 SIGMA_R = vec3(5.802e-6, 13.558e-6, 33.100e-6);
const vec3 SIGMA_M_SCAT = vec3(3.996e-6);
const vec3 SIGMA_M_EXT = vec3(4.400e-6);
const vec3 SIGMA_OZONE = vec3(0.650e-6, 1.881e-6, 0.085e-6);

vec2 raySphere(vec3 ro, vec3 rd, float rad) {
  float b = dot(ro, rd);
  float c = dot(ro, ro) - rad * rad;
  float disc = b * b - c;
  if (disc < 0.0) return vec2(-1.0);
  float s = sqrt(disc);
  return vec2(-b - s, -b + s);
}

vec3 sampleTransmittance(float r, float mu) {
  float H = sqrt(max(0.0, R_TOP * R_TOP - R_BOTTOM * R_BOTTOM));
  float rho = sqrt(max(0.0, r * r - R_BOTTOM * R_BOTTOM));
  float d = max(0.0, -r * mu + sqrt(max(0.0, r * r * (mu * mu - 1.0) + R_TOP * R_TOP)));
  float dMin = R_TOP - r;
  float dMax = rho + H;
  float xMu = clamp((d - dMin) / max(1e-5, dMax - dMin), 0.0, 1.0);
  float xR = clamp(rho / H, 0.0, 1.0);
  vec2 uv = vec2(0.5 / 256.0 + xMu * (1.0 - 1.0 / 256.0),
                 0.5 / 64.0 + xR * (1.0 - 1.0 / 64.0));
  return texture(uTransLut, uv).rgb;
}

vec3 sampleMultiScat(float r, float sunCos) {
  float u = clamp(sunCos * 0.5 + 0.5, 0.0, 1.0);
  float v = clamp((r - R_BOTTOM) / (R_TOP - R_BOTTOM), 0.0, 1.0);
  vec2 uv = vec2(0.5 / 32.0 + u * (1.0 - 1.0 / 32.0),
                 0.5 / 32.0 + v * (1.0 - 1.0 / 32.0));
  return texture(uMultiScatLut, uv).rgb;
}

void sampleMedium(float r, out vec3 rayleighS, out vec3 mieS, out vec3 ext) {
  float h = max(0.0, r - R_BOTTOM);
  float dR = exp(-h / H_RAYLEIGH);
  float dM = exp(-h / H_MIE);
  float dO = max(0.0, 1.0 - abs(h - 25000.0) / 15000.0);
  rayleighS = SIGMA_R * dR;
  mieS = SIGMA_M_SCAT * dM;
  ext = rayleighS + SIGMA_M_EXT * dM + SIGMA_OZONE * dO;
}

float rayleighPhase(float cosTheta) {
  return (3.0 / (16.0 * PI)) * (1.0 + cosTheta * cosTheta);
}

float hgPhase(float cosTheta, float g) {
  float g2 = g * g;
  return (1.0 - g2) / (4.0 * PI * pow(max(1e-4, 1.0 + g2 - 2.0 * g * cosTheta), 1.5));
}

float drainePhase(float cosTheta, float g, float alpha) {
  float g2 = g * g;
  float hg = (1.0 - g2) / (4.0 * PI * pow(max(1e-4, 1.0 + g2 - 2.0 * g * cosTheta), 1.5));
  float norm = (1.0 + alpha * cosTheta * cosTheta) / (1.0 + alpha * (1.0 + 2.0 * g2) / 3.0);
  return hg * norm;
}
)glsl";

// Hillaire (EGSR 2020) 实时 Sky-View LUT（192x108，地平线非线性加密 + 32 步高精度积分）
inline constexpr const char* kSkyViewLutFrag = R"glsl(
float hgDrainePhase(float cosTheta) {
  return mix(hgPhase(cosTheta, 0.78), drainePhase(cosTheta, 0.52, 1.10), 0.36);
}

void main() {
  if (ubo.data[5].w < 0.5 || ubo.data[22].w < 0.5) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  vec3 ro = ubo.data[0].xyz;
  vec3 skyUp = normalize(ubo.data[20].xyz);
  vec3 skyForward = normalize(ubo.data[21].xyz);
  vec3 skyRight = normalize(ubo.data[22].xyz);
  vec3 wgsScale = vec3(1.0, 1.0, 6378137.0 / 6356752.314245179);
  vec3 sunSphere = normalize(normalize(ubo.data[4].xyz) * wgsScale);
  float sunIntensity = ubo.data[4].w * 10.0;
  bool enableLighting = ubo.data[10].z > 0.5;

  // 非线性仰角映射：在地平线（v = 0.5）附近二次加密，消除黄昏与霞光带状断层
  float v = clamp(vUv.y, 0.0, 1.0);
  float viewLat = (v >= 0.5)
      ? (pow((v - 0.5) * 2.0, 2.0) * (PI * 0.5))
      : (-pow((0.5 - v) * 2.0, 2.0) * (PI * 0.5));
  float az = (vUv.x - 0.5) * (2.0 * PI);
  vec3 horizDir = cos(az) * skyForward + sin(az) * skyRight;
  vec3 rd = normalize(cos(viewLat) * horizDir + sin(viewLat) * skyUp);

  vec2 hitAtm = raySphere(ro, rd, R_TOP);
  if (hitAtm.y <= 0.0) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }
  float tStart = max(0.0, hitAtm.x);
  float tEnd = hitAtm.y;
  vec2 hitPlanet = raySphere(ro, rd, R_BOTTOM - 500.0);
  if (hitPlanet.x > 0.0) tEnd = min(tEnd, hitPlanet.x);
  if (tEnd <= tStart) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  float cosSunView = dot(rd, sunSphere);
  float phaseR = rayleighPhase(cosSunView);
  float phaseM = hgDrainePhase(cosSunView);
  vec3 inScat = vec3(0.0);
  vec3 trans = vec3(1.0);

  const int STEPS = 32;
  float span = tEnd - tStart;
  float prevF = 0.0;
  for (int i = 0; i < STEPS; ++i) {
    // 非线性步进分布（幂次 1.45）：低层稠密大气步长更密，高层稀疏大气步长渐宽
    float nextF = pow(float(i + 1) / float(STEPS), 1.45);
    float midF = 0.5 * (prevF + nextF);
    float dt = (nextF - prevF) * span;
    prevF = nextF;

    vec3 p = ro + rd * (tStart + midF * span);
    float r = max(R_BOTTOM, length(p));
    vec3 upP = p / r;
    float rawCos = dot(upP, sunSphere);
    vec3 sunTrans;
    vec3 multi;
    if (enableLighting) {
      float cosHorizon = -sqrt(max(0.0, 1.0 - (R_BOTTOM * R_BOTTOM) / (r * r)));
      float sunAbove = rawCos - cosHorizon;
      float sunVis = smoothstep(-0.06, 0.04, sunAbove);
      float msVis = smoothstep(-0.18, 0.08, sunAbove);
      sunTrans = sampleTransmittance(r, max(rawCos, cosHorizon + 0.004)) * sunVis;
      multi = sampleMultiScat(r, rawCos) * msVis;
    } else {
      float effCos = mix(max(rawCos, 0.30), rawCos, smoothstep(-0.25, 0.35, rawCos));
      sunTrans = sampleTransmittance(r, effCos);
      multi = sampleMultiScat(r, effCos);
    }

    vec3 rS, mS, ext;
    sampleMedium(r, rS, mS, ext);
    vec3 stepTrans = exp(-ext * dt);
    vec3 S = sunTrans * (rS * phaseR + mS * phaseM) + multi * (rS + mS);
    vec3 sint = mix(S * dt, S * (1.0 - stepTrans) / max(vec3(1e-12), ext), greaterThan(ext, vec3(1e-12)));
    inScat += trans * sint * sunIntensity;
    trans *= stepTrans;
  }

  float meanTrans = dot(trans, vec3(0.2126, 0.7152, 0.0722));
  outColor = vec4(max(inScat, vec3(0.0)), clamp(meanTrans, 0.0, 1.0));
}
)glsl";

// -----------------------------------------------------------------------------
// Hillaire (EGSR 2020) 视锥体空气透视 3D LUT（16 切片 x 32x32 打包为 512x32 图集）
// 供地形、3D Tiles 与近地体积云共享完全一致的物理空气透视散射与透射率
// -----------------------------------------------------------------------------
inline constexpr const char* kAerialPerspLutFrag = R"glsl(
float hgDrainePhase(float cosTheta) {
  return mix(hgPhase(cosTheta, 0.62), drainePhase(cosTheta, 0.42, 0.80), 0.30);
}

void main() {
  if (ubo.data[5].w < 0.5 || ubo.data[22].w < 0.5) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  int px = int(floor(gl_FragCoord.x));
  int slice = clamp(px / 32, 0, 15);
  int lx = px - slice * 32;
  vec2 cellUv = vec2((float(lx) + 0.5) / 32.0, vUv.y);
  vec2 ndc = vec2(cellUv.x * 2.0 - 1.0, 1.0 - cellUv.y * 2.0);

  float tanHalf = ubo.data[1].w;
  float aspect = ubo.data[2].w;
  vec3 rayView = vec3(ndc.x * aspect * tanHalf, ndc.y * tanHalf, -1.0);
  vec3 rdEcef = normalize(ubo.data[1].xyz + ubo.data[2].xyz * rayView.x + ubo.data[3].xyz * rayView.y);
  vec3 wgsScale = vec3(1.0, 1.0, 6378137.0 / 6356752.314245179);
  vec3 rd = normalize(rdEcef * wgsScale);
  vec3 ro = ubo.data[0].xyz;
  vec3 sunSphere = normalize(normalize(ubo.data[4].xyz) * wgsScale);
  float sunIntensity = ubo.data[4].w * 10.0;
  bool enableLighting = ubo.data[10].z > 0.5;

  float sFrac = (float(slice) + 0.5) / 16.0;
  float sliceDist = ubo.data[21].w * sFrac * sFrac;

  vec2 hitAtm = raySphere(ro, rd, R_TOP);
  if (hitAtm.y <= 0.0) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }
  float tStart = max(0.0, hitAtm.x);
  float tEnd = min(hitAtm.y, sliceDist);
  // 远处切片不能继续穿过不透明的地球，否则表面附近的插值会累计地下散射。
  vec2 hitGround = raySphere(ro, rd, R_BOTTOM);
  if (hitGround.x > 0.0) tEnd = min(tEnd, hitGround.x);
  if (tEnd <= tStart) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  float cosSunView = dot(rd, sunSphere);
  float phaseR = rayleighPhase(cosSunView);
  float phaseM = hgDrainePhase(cosSunView);
  vec3 inScat = vec3(0.0);
  vec3 trans = vec3(1.0);

  const int STEPS = 20;
  float dt = (tEnd - tStart) / float(STEPS);
  for (int i = 0; i < STEPS; ++i) {
    float t = tStart + (float(i) + 0.5) * dt;
    vec3 p = ro + rd * t;
    float r = max(R_BOTTOM, length(p));
    vec3 upP = p / r;
    float rawCos = dot(upP, sunSphere);
    vec3 sunTrans;
    vec3 multi;
    if (enableLighting) {
      float cosHorizon = -sqrt(max(0.0, 1.0 - (R_BOTTOM * R_BOTTOM) / (r * r)));
      float sunAbove = rawCos - cosHorizon;
      float sunVis = smoothstep(-0.06, 0.04, sunAbove);
      float msVis = smoothstep(-0.18, 0.08, sunAbove);
      sunTrans = sampleTransmittance(r, max(rawCos, cosHorizon + 0.004)) * sunVis;
      multi = sampleMultiScat(r, rawCos) * msVis;
    } else {
      float effCos = mix(max(rawCos, 0.30), rawCos, smoothstep(-0.25, 0.35, rawCos));
      sunTrans = sampleTransmittance(r, effCos);
      multi = sampleMultiScat(r, effCos);
    }

    vec3 rS, mS, ext;
    sampleMedium(r, rS, mS, ext);
    vec3 stepTrans = exp(-ext * dt);
    vec3 S = sunTrans * (rS * phaseR + mS * phaseM) + multi * (rS + mS);
    vec3 sint = mix(S * dt, S * (1.0 - stepTrans) / max(vec3(1e-12), ext), greaterThan(ext, vec3(1e-12)));
    inScat += trans * sint * sunIntensity;
    trans *= stepTrans;
  }

  float meanTrans = dot(trans, vec3(0.2126, 0.7152, 0.0722));
  outColor = vec4(max(inScat, vec3(0.0)), clamp(meanTrans, 0.0, 1.0));
}
)glsl";

// 首帧初始化历史云图缓冲（确保 Vulkan 布局安全转入 SHADER_READ_ONLY_OPTIMAL）
inline constexpr const char* kCloudInitHistoryFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
void main() {
  outColor = vec4(0.0, 0.0, 0.0, 1.0);
}
)glsl";

// -----------------------------------------------------------------------------
// 近地 3D 体积云光线步进（双尺度球面天气场 + 高度幂次积云塑形 + 两级正交旋转 3D FBM 雕刻 +
// 水滴 Mie 散射近似 + 视角联动三项 Beer-Lambert + 高度联动 Powder +
// Hillaire 能量守恒解析积分 + 实时 Sky-View 天光 / Aerial Perspective 融合 + 高空卷云）
// -----------------------------------------------------------------------------
// 主射线、自阴影与地表投影共用同一片天气场。三平面投影在日期变更线和两极连续，
// 与观察位置无关。风以绕地轴的转角表示，避免长时间模拟后浮点平移量丢失精度。
inline constexpr const char* kCloudCoordinates = R"glsl(
vec3 advectCloud(vec3 p) {
  vec2 cs = ubo.data[15].yw;
  return vec3(mat2(cs.x, -cs.y, cs.y, cs.x) * p.xy, p.z);
}

vec4 weatherAt(vec3 uv, vec3 w) {
  vec4 field = vec4(0.0);
  if (w.x > 0.0) field += w.x * textureLod(uWeather, uv.yz, 0.0);
  if (w.y > 0.0) field += w.y * textureLod(uWeather, uv.zx, 0.0);
  if (w.z > 0.0) field += w.z * textureLod(uWeather, uv.xy, 0.0);
  return field;
}

vec3 projectionWeights(vec3 n) {
  vec3 w = smoothstep(vec3(0.40), vec3(0.86), abs(n));
  return w / (w.x + w.y + w.z);
}

)glsl";

inline constexpr const char* kCloudWeather = R"glsl(
vec2 weatherUv(vec3 n) {
  return vec2(atan(n.y, n.x) / (2.0 * PI) + 0.5,
              clamp(asin(clamp(n.z, -1.0, 1.0)) / PI + 0.5, 0.5 / 512.0, 511.5 / 512.0));
}

vec2 cloudWeather(vec3 n) {
  vec4 global = textureLod(uGlobalWeather, weatherUv(n), 0.0);
  vec3 q = advectCloud(n);
  vec3 w = projectionWeights(q);
  vec3 pos = q * R_BOTTOM;
  vec2 evolution = ubo.data[24].zw;
  float region = weatherAt(pos / 48000.0 + vec3(evolution * 0.028, evolution.x * 0.02), w).r;
  float cell = weatherAt(pos / 18000.0 + vec3(evolution.y * 0.04, evolution * 0.035), w).g;
  float offset = ubo.data[14].y - 0.53 + global.r;
  float front = smoothstep(0.16, 0.68, region + 0.85 * offset);
  float local = smoothstep(0.19, 0.79, cell + offset);
  float sheet = global.g * smoothstep(0.14, 0.36, ubo.data[14].y + global.r);
  local = mix(local, sqrt(local), sheet * 0.75);
  return vec2(front * local, sheet);
}

float cumulusWeather(vec3 n) {
  return cloudWeather(n).x;
}
)glsl";

// 天气场在固定地球坐标中生成。积云阈值、平云和卷云的形状沿用原公式，
// 不再按纬度、海陆或千公里阴晴区平移阈值。风只平流云场。
inline constexpr const char* kGlobalWeatherFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uWeather;
layout(set = 0, binding = 1) uniform AtmosphereUbo { vec4 data[25]; } ubo;
const float PI = 3.14159265359;
const float R_BOTTOM = 6371000.0;
)glsl";

inline constexpr const char* kGlobalWeatherMain = R"glsl(
void main() {
  float lon = (vUv.x - 0.5) * (2.0 * PI);
  float lat = (vUv.y - 0.5) * PI;
  vec3 n = vec3(cos(lat) * cos(lon), cos(lat) * sin(lon), sin(lat));
  vec3 q = advectCloud(n);
  vec3 w = projectionWeights(q);
  vec3 pos = q * R_BOTTOM;
  vec2 slow = ubo.data[24].xy;
  vec2 fast = ubo.data[24].zw;
  // 纹理本身含 4～6 个主周期，以下长度是平铺周期，实际云区尺度约为其四分之一。
  vec4 macro = weatherAt(pos / 4800000.0 + vec3(slow * 0.13, slow.x * 0.09), w);
  vec3 warp = vec3(macro.gb - 0.5, macro.a - 0.5) * 0.38;
  vec4 synoptic = weatherAt(pos / 1200000.0 + warp + vec3(fast * 0.045, fast.y * 0.035), w);
  float largeArea = smoothstep(0.28, 0.72, macro.r);
  float system = smoothstep(0.29, 0.71, synoptic.g);
  // 连续锋面仍按原来的噪声形成平云，强度取原先海陆权重的中值，不再随纬度变化。
  float ribbon = (1.0 - smoothstep(0.025, 0.13, abs(synoptic.g - 0.58)))
               * smoothstep(0.35, 0.65, largeArea);
  float sheet = clamp((0.65 * ribbon + 0.50 * smoothstep(0.54, 0.78, system)) * 0.675, 0.0, 1.0);
  outColor = vec4(0.0, sheet, 0.5, smoothstep(0.40, 0.70, synoptic.b) * 0.5);
}
)glsl";

inline constexpr const char* kCloudRaymarchFragPart1 = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D uSceneDepth;
layout(set = 0, binding = 1) uniform sampler2D uTransLut;
layout(set = 0, binding = 2) uniform sampler3D uValueNoise;
layout(set = 0, binding = 3) uniform sampler2D uWeather;
layout(set = 0, binding = 4) uniform sampler2D uSkyViewLut;
layout(set = 0, binding = 5) uniform sampler2D uAerialPerspLut;
layout(set = 0, binding = 7) uniform sampler2D uGlobalWeather;
layout(set = 0, binding = 6) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;

const float PI = 3.14159265359;
const float R_BOTTOM = 6371000.0;
const float R_TOP = 6471000.0;

vec2 raySphere(vec3 ro, vec3 rd, float rad) {
  float b = dot(ro, rd);
  float c = dot(ro, ro) - rad * rad;
  float disc = b * b - c;
  if (disc < 0.0) return vec2(-1.0);
  float s = sqrt(disc);
  return vec2(-b - s, -b + s);
}

float ign(vec2 p) {
  return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

float valueNoise3D(vec3 x) {
  vec3 i = floor(x);
  vec3 f = fract(x);
  f = f * f * (3.0 - 2.0 * f);
  return textureLod(uValueNoise, (i + f + 0.5) / 32.0, 0.0).r;
}

float cloudErosion(vec3 p) {
  // 正交变换轮换每层的格点方向，避免放大后出现同方向的条纹。
  const mat3 rotate = mat3(2, -1, 2, 2, 2, -1, -1, 2, 2) / 3.0;
  vec3 q = rotate * p * 2.07;
  return dot(vec3(valueNoise3D(p), valueNoise3D(q), valueNoise3D(rotate * q * 2.13)),
             vec3(0.56, 0.29, 0.15));
}

// 用双瓣 HG 和水滴后向散射峰近似 Mie 相位，前向峰仅作用于直射光。
float cloudPhase(float mu, float g) {
  float d = 1.0 + g * g - 2.0 * g * mu;
  return (1.0 - g * g) / (4.0 * PI * d * sqrt(d));
}

float waterDropletMiePhase(float mu) {
  float rainbow = (mu + 0.76) / 0.095;
  return 0.58 * cloudPhase(mu, 0.84) + 0.37 * cloudPhase(mu, -0.24)
       + 0.05 * exp(-rainbow * rainbow);
}

vec3 sampleTransmittance(float r, float mu) {
  float H = sqrt(max(0.0, R_TOP * R_TOP - R_BOTTOM * R_BOTTOM));
  float rho = sqrt(max(0.0, r * r - R_BOTTOM * R_BOTTOM));
  float d = max(0.0, -r * mu + sqrt(max(0.0, r * r * (mu * mu - 1.0) + R_TOP * R_TOP)));
  float dMin = R_TOP - r;
  float dMax = rho + H;
  float xMu = clamp((d - dMin) / max(1e-5, dMax - dMin), 0.0, 1.0);
  float xR = clamp(rho / H, 0.0, 1.0);
  vec2 uv = vec2(0.5 / 256.0 + xMu * (1.0 - 1.0 / 256.0),
                 0.5 / 64.0 + xR * (1.0 - 1.0 / 64.0));
  return textureLod(uTransLut, uv, 0.0).rgb;
}

vec3 sampleSkyViewDir(vec3 dir, vec3 skyUp, vec3 skyForward, vec3 skyRight) {
  float lat = asin(clamp(dot(dir, skyUp), -1.0, 1.0));
  float v = (lat >= 0.0)
      ? (0.5 + 0.5 * sqrt(lat / (PI * 0.5)))
      : (0.5 - 0.5 * sqrt(-lat / (PI * 0.5)));
  float az = atan(dot(dir, skyRight), dot(dir, skyForward));
  float u = fract(az / (2.0 * PI) + 0.5);
  return textureLod(uSkyViewLut, vec2(u, clamp(v, 0.5 / 108.0, 1.0 - 0.5 / 108.0)), 0.0).rgb;
}

vec4 sampleAerialPersp(vec2 uv, float distM, float maxDist) {
  float sNorm = sqrt(clamp(distM / max(1.0, maxDist), 0.0, 1.0));
  float sCoord = sNorm * 16.0 - 0.5;
  float s0 = clamp(floor(sCoord), 0.0, 15.0);
  float s1 = min(s0 + 1.0, 15.0);
  float f = clamp(sCoord - s0, 0.0, 1.0);
  float uLocal = clamp(uv.x, 0.5 / 32.0, 31.5 / 32.0);
  float vLocal = clamp(uv.y, 0.5 / 32.0, 31.5 / 32.0);
  vec4 c0 = textureLod(uAerialPerspLut, vec2((s0 + uLocal) / 16.0, vLocal), 0.0);
  vec4 c1 = textureLod(uAerialPerspLut, vec2((s1 + uLocal) / 16.0, vLocal), 0.0);
  vec4 ap = mix(c0, c1, f);
  float nearW = smoothstep(0.0, 0.5 / 16.0, sNorm);
  return mix(vec4(0.0, 0.0, 0.0, 1.0), ap, nearW);
}

)glsl";

inline constexpr const char* kCloudRaymarchFragPart2 = R"glsl(
// 高度只决定垂直轮廓，噪声固定在随风转动的地球坐标系中。粗采样给出密度上界。
float sampleCloudDensity(vec3 p, float rMin, float thickness, bool coarse, out float h) {
  float radius = length(p);
  h = (radius - rMin) / thickness;
  if (h <= 0.0 || h >= 1.0) return 0.0;

  vec3 q = advectCloud(p);
  vec2 weatherType = cloudWeather(p / radius);
  float weather = weatherType.x;
  float sheet = weatherType.y;
  if (weather <= 0.0) return 0.0;
  float profile = smoothstep(0.0, 0.23, h) * (1.0 - smoothstep(0.38, 1.0, h));
  float exponent = mix(0.38, 1.65, smoothstep(0.12, 0.65, h));
  float layerProfile = smoothstep(0.0, 0.12, h) * (1.0 - smoothstep(0.22, 0.52, h));
  profile = mix(profile, layerProfile, sheet);
  exponent = mix(exponent, 0.45, sheet);
  float body = pow(weather * profile, exponent);
  if (body <= 0.0) return 0.0;

  float shape = body - mix(0.73, 0.36, sheet) * cloudErosion(q / 460.0);
  if (shape <= 0.0) return 0.0;
  if (!coarse) shape -= mix(0.24, 0.10, sheet) * cloudErosion(q / 93.0);
  // 用无量纲柱光学厚度换算每米消光系数，薄云层也能形成清晰边缘。
  return smoothstep(0.0, 0.30, shape) * (54.0 / thickness) * ubo.data[14].z;
}

void main() {
  if (ubo.data[5].w < 0.5 || ubo.data[14].x < 0.5) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  float coverage = clamp(ubo.data[14].y, 0.0, 1.0);
  float densityMul = clamp(ubo.data[14].z, 0.0, 2.0);
  vec2 ndc = vec2(vUv.x * 2.0 - 1.0, 1.0 - vUv.y * 2.0);
  float tanHalf = ubo.data[1].w;
  float aspect = ubo.data[2].w;
  vec3 rayView = vec3(ndc.x * aspect * tanHalf, ndc.y * tanHalf, -1.0);
  vec3 rdEcef = normalize(ubo.data[1].xyz + ubo.data[2].xyz * rayView.x + ubo.data[3].xyz * rayView.y);
  vec3 wgsScale = vec3(1.0, 1.0, 6378137.0 / 6356752.314245179);
  vec3 rd = normalize(rdEcef * wgsScale);
  vec3 ro = ubo.data[0].xyz;
  vec3 sunSphere = normalize(normalize(ubo.data[4].xyz) * wgsScale);
  bool enableLighting = ubo.data[10].z > 0.5;

  float cloudAlt = ubo.data[14].w;
  float effThick = ubo.data[15].x;
  float rMin = R_BOTTOM + cloudAlt;
  float rMax = rMin + effThick;
  float camR = length(ro);
  float camAlt = max(0.0, camR - R_BOTTOM);
  // 仅保留近地视角体积云：35-90 km 平滑淡出，全球/高轨视角直接早退
  float altFade = 1.0 - smoothstep(35000.0, 90000.0, camAlt);
  if (altFade <= 1e-3) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  vec3 skyUp = normalize(ubo.data[20].xyz);
  vec3 skyForward = normalize(ubo.data[21].xyz);
  vec3 skyRight = normalize(ubo.data[22].xyz);

  // 地形深度距离（供主积云与高空卷云共同做精确遮挡）
  float surfDist = 1e9;
  float depth = textureLod(uSceneDepth, vUv, 0.0).r;
  if (depth > 1e-12) {
    float nearM = ubo.data[5].x;
    float farM = ubo.data[5].y;
    float zEye = (farM * nearM) / max(1e-12, depth * (farM - nearM) + nearM);
    float rayScale = length(rdEcef * wgsScale) * ubo.data[0].w;
    surfDist = zEye * length(rayView) * rayScale;
  }

  // 实时物理天空辐射照度（循环外仅 3 次查表 Hillaire Sky-View LUT）+ 地表暖色反弹光
  vec3 skyZenith = textureLod(uSkyViewLut, vec2(0.5, 1.0), 0.0).rgb;
  vec3 skySunSide = sampleSkyViewDir(normalize(skyUp * 0.42 + skyForward * 0.91), skyUp, skyForward, skyRight);
  vec3 skyAntiSun = sampleSkyViewDir(normalize(skyUp * 0.42 - skyForward * 0.91), skyUp, skyForward, skyRight);
  vec3 skyAmbBase = (skyZenith * 0.52 + skySunSide * 0.28 + skyAntiSun * 0.20) * 0.72;

  // 太阳直射保留银边，限制大面积受光云顶的曝光，避免后处理抹平细节。
  float sunPowerScale = ubo.data[4].w * 26.0;
  float camSunCos = dot(skyUp, sunSphere);
  float groundSunVis = enableLighting ? smoothstep(-0.05, 0.14, camSunCos) : 1.0;
  vec3 groundSunCol = sampleTransmittance(R_BOTTOM + 200.0, max(camSunCos, 0.02)) * groundSunVis;
  vec3 groundBounce = vec3(0.30, 0.28, 0.25) * groundSunCol * (ubo.data[4].w * (0.28 + 0.72 * max(camSunCos, 0.0)));

  vec3 accumLight = vec3(0.0);
  float transmittance = 1.0;
  float accumT = 0.0;
  float accumW = 0.0;

  // 1) 主体积积云层光线步进（云下仰视 / 云中穿梭 / 云上俯瞰三态求交）
  vec2 hitMax = raySphere(ro, rd, rMax);
  vec2 hitMin = raySphere(ro, rd, rMin);
  vec2 hitPlanet = raySphere(ro, rd, R_BOTTOM);
  float tStart = 0.0;
  float tEnd = 0.0;
  bool validCumulus = (hitMax.y > 0.0);
  if (validCumulus) {
    if (camR < rMin) {
      if (hitPlanet.x > 0.0) {
        validCumulus = false;
      } else {
        tStart = max(0.0, hitMin.y);
        tEnd = min(hitMax.y, tStart + 58000.0);
      }
    } else if (camR <= rMax) {
      tStart = 0.0;
      bool entersInner = hitMin.y > 0.0 && hitMin.x >= 0.0;
      tEnd = min(entersInner ? hitMin.x : hitMax.y, 58000.0);
    } else {
      tStart = max(0.0, hitMax.x);
      tEnd = (hitMin.x > 0.0) ? hitMin.x : hitMax.y;
      tEnd = min(tEnd, tStart + 75000.0);
    }
    tEnd = min(tEnd, surfDist);
    if (tEnd <= tStart + 1.0) validCumulus = false;
  }

  float mu = clamp(dot(sunSphere, rd), -1.0, 1.0);
  float phaseFunc = waterDropletMiePhase(mu);
  // 多次散射方向性逐渐减弱，逆光只让薄的轮廓保留强前向瓣。
  float scatterAmount = 1.0 - 0.96 * smoothstep(0.24, 0.98, mu);

  if (validCumulus) {
    float span = tEnd - tStart;
    // 密度积分始终覆盖整个可见区间。空域仅查粗噪声，非空时才做细节与光照。
    int steps = int(clamp(ceil(span / 95.0), 24.0, 56.0));
    // 沿云层掠射时把更多步数留给近景，短射线与远处云层保留均匀采样。
    float bias = 0.92 * smoothstep(4000.0, 24000.0, span) * (1.0 - smoothstep(0.0, 14000.0, tStart));
    float prevT = tStart;
    float frameJitter = fract(ign(gl_FragCoord.xy) + 0.61803398875 * ubo.data[16].w);
    float maxLightDist = min(effThick, 3600.0);
    for (int stepIdx = 0; stepIdx < steps; ++stepIdx) {
      if (transmittance < 0.015) break;
      float f = float(stepIdx + 1) / float(steps);
      float nextT = tStart + span * mix(f, f * f, bias);
      float curDt = nextT - prevT;
      float t = mix(prevT, nextT, frameJitter);
      prevT = nextT;
      vec3 p = ro + rd * t;
      float cloudH;
      float dens = sampleCloudDensity(p, rMin, effThick, false, cloudH);
      if (dens <= 0.0) continue;

      float r = length(p);
      vec3 upP = p / r;
      float rawSunCos = dot(upP, sunSphere);
      float cosHorizon = -sqrt(max(0.0, 1.0 - (R_BOTTOM * R_BOTTOM) / (r * r)));
      float sunVis = enableLighting ? smoothstep(-0.06, 0.05, rawSunCos - cosHorizon) : 1.0;
      float lookupCos = enableLighting ? max(rawSunCos, cosHorizon + 0.005)
                                       : mix(max(rawSunCos, 0.30), rawSunCos, smoothstep(-0.25, 0.35, rawSunCos));
      vec3 sunCol = sampleTransmittance(r, lookupCos) * sunVis;

      // 二次分布的 8 段自阴影积分，近处更密。离开球壳或光学厚度足够大即可停止。
      float lightOD = 0.0;
      float lJitter = fract(frameJitter + float(stepIdx) * 0.381966);
      float startL = 0.0;
      for (int l = 1; l <= 8 && sunVis > 0.0; ++l) {
        float endL = maxLightDist * float(l * l) / 64.0;
        float distL = mix(startL, endL, 0.2 + 0.6 * lJitter);
        float hLight;
        float coarse = sampleCloudDensity(p + sunSphere * distL, rMin, effThick, true, hLight);
        if (hLight >= 1.0 || hLight <= 0.0) break;
        lightOD += coarse * (endL - startL);
        if (lightOD > 50.0) break;
        startL = endL;
      }

      // 三个不同消光尺度分别近似直射、少量散射和扩散光。
      vec3 visibility = exp(-lightOD * vec3(0.82, 0.17, 0.038));
      float powder = 1.0 - exp(-dens * effThick * mix(0.21, 0.065, cloudH));
      float rim = mix(0.32, 1.18, powder);
      float direct = phaseFunc * visibility.x * rim;
      float diffuse = dot(visibility.yz, vec2(0.047, 0.026)) * scatterAmount;
      float sunTerm = direct + diffuse * mix(0.6, 1.0, powder);

      // 实时物理天光环境散射（高处偏清透天蓝/霞光，云底偏暖色地表反弹光）
      vec3 ambCol = (0.48 + 0.62 * cloudH) * skyAmbBase * mix(0.45, 1.0, exp(-lightOD * 0.18))
                  + groundBounce * max(0.0, 1.0 - 2.0 * cloudH);
      vec3 radiance = ambCol + sunCol * (sunPowerScale * sunTerm);

      // Hillaire 精确能量守恒解析积分：T * radiance * (1 - exp(-dens * curDt))
      float stepTrans = exp(-dens * curDt);
      float stepOp = 1.0 - stepTrans;
      float contrib = transmittance * stepOp;
      accumLight += contrib * radiance;
      accumT += contrib * t;
      accumW += contrib;
      transmittance *= stepTrans;
    }
  }

  // 2) 主云顶上方 2.6 km 的薄卷云，由大尺度遮罩和拉伸的条带纹理生成。
  float rCirrus = rMax + 2600.0;
  vec2 hitCirrus = raySphere(ro, rd, rCirrus);
  float tCirrus = (camR < rCirrus) ? hitCirrus.y : hitCirrus.x;
  if (tCirrus > 100.0 && tCirrus < min(surfDist, 115000.0) && (camR >= rCirrus || hitPlanet.x <= 0.0)) {
    vec3 pc = ro + rd * tCirrus;
    float rc = length(pc);
    vec3 cDir = pc / rc;
    vec3 cn = advectCloud(cDir);
    vec3 w = projectionWeights(cn);
    float mask = weatherAt(cn * (R_BOTTOM / 145000.0), w).b;
    float streak = weatherAt(cn * vec3(180.0, 490.0, 700.0), w).a;
    float cDistFade = 1.0 - smoothstep(45000.0, 100000.0, tCirrus);
    float cirrusWeather = textureLod(uGlobalWeather, weatherUv(cDir), 0.0).a;
    float cAlpha = 0.20 * cirrusWeather * smoothstep(0.35, 0.75, mask) * smoothstep(0.38, 0.72, streak)
                 * cDistFade * min(1.0, coverage * 2.0) * min(1.0, densityMul);
    if (cAlpha > 0.004) {
      float rawSunCos = dot(cDir, sunSphere);
      float cosHorizon = -sqrt(max(0.0, 1.0 - (R_BOTTOM * R_BOTTOM) / (rc * rc)));
      float sunVis = enableLighting ? smoothstep(-0.06, 0.05, rawSunCos - cosHorizon) : 1.0;
      float lookupCos = enableLighting ? max(rawSunCos, cosHorizon + 0.005)
                                       : mix(max(rawSunCos, 0.30), rawSunCos, smoothstep(-0.25, 0.35, rawSunCos));
      vec3 cSun = sampleTransmittance(rc, lookupCos) * sunVis;
      vec3 cLight = cSun * (ubo.data[4].w * (1.2 + phaseFunc * 14.0)) + skyAmbBase * 0.9;
      if (camR < rCirrus) {
        float w = transmittance * cAlpha;
        accumLight += w * cLight;
        accumT += w * tCirrus;
        accumW += w;
        transmittance *= (1.0 - cAlpha);
      } else {
        accumLight = cAlpha * cLight + (1.0 - cAlpha) * accumLight;
        accumT = cAlpha * tCirrus + (1.0 - cAlpha) * accumT;
        accumW = cAlpha + (1.0 - cAlpha) * accumW;
        transmittance *= (1.0 - cAlpha);
      }
    }
  }

  float rawOp = 1.0 - transmittance;
  if (rawOp * altFade < 0.003) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  // 3) 物理空气透视融合（与地形共用 Aerial Perspective 3D LUT）：远云自然消融于天际蓝紫薄雾
  float meanT = accumW > 1e-4 ? (accumT / accumW) : tStart;
  if (ubo.data[7].w > 0.5 && ubo.data[6].y > 0.5) {
    vec4 ap = sampleAerialPersp(vUv, meanT, ubo.data[21].w);
    float apTrans = clamp(ap.a, 0.0, 1.0);
    accumLight = accumLight * apTrans + ap.rgb * 0.78 * rawOp;
  }

  float cloudOp = rawOp * altFade;
  outColor = vec4(max(accumLight * altFade, vec3(0.0)), clamp(1.0 - cloudOp, 0.0, 1.0));
}
)glsl";

// -----------------------------------------------------------------------------
// 体积云 YCoCg 空间方差钳位时域重投影降噪（Salvi 2016 + 3D 中层云重投影防拖影）
// -----------------------------------------------------------------------------
inline constexpr const char* kCloudResolveFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D uCloudRaw;
layout(set = 0, binding = 1) uniform sampler2D uCloudHistory;
layout(set = 0, binding = 2) uniform sampler2D uSceneDepth;
layout(set = 0, binding = 3) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;

const float R_BOTTOM = 6371000.0;

vec2 raySphere(vec3 ro, vec3 rd, float rad) {
  float b = dot(ro, rd);
  float c = dot(ro, ro) - rad * rad;
  float disc = b * b - c;
  if (disc < 0.0) return vec2(-1.0);
  float s = sqrt(disc);
  return vec2(-b - s, -b + s);
}

vec3 rgbToYCoCg(vec3 c) {
  float Y  = dot(c, vec3( 0.25, 0.50,  0.25));
  float Co = dot(c, vec3( 0.50, 0.00, -0.50));
  float Cg = dot(c, vec3(-0.25, 0.50, -0.25));
  return vec3(Y, Co, Cg);
}

vec3 yCoCgToRgb(vec3 ycc) {
  float r = ycc.x + ycc.y - ycc.z;
  float g = ycc.x + ycc.z;
  float b = ycc.x - ycc.y - ycc.z;
  return max(vec3(r, g, b), vec3(0.0));
}

void main() {
  vec4 cur = texture(uCloudRaw, vUv);
  if (ubo.data[5].w < 0.5 || ubo.data[14].x < 0.5 || ubo.data[19].w < 0.5) {
    outColor = cur;
    return;
  }

  vec3 ro = ubo.data[0].xyz;
  float camR = length(ro);
  float camAlt = max(0.0, camR - R_BOTTOM);
  if (camAlt >= 90000.0) {
    outColor = vec4(0.0, 0.0, 0.0, 1.0);
    return;
  }

  // 避免山脊前方的空像素混入背后的历史云层。
  if (cur.a >= 1.0 && textureLod(uSceneDepth, vUv, 0.0).r > 1e-12) {
    outColor = cur;
    return;
  }

  // 对亮度、色度和透射率分别做 3×3 邻域方差钳位。
  vec2 texel = 1.0 / vec2(textureSize(uCloudRaw, 0));
  vec4 m1 = vec4(0.0);
  vec4 m2 = vec4(0.0);
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      vec4 rawS = texture(uCloudRaw, clamp(vUv + vec2(float(x), float(y)) * texel, texel * 0.5, 1.0 - texel * 0.5));
      vec4 s = vec4(rgbToYCoCg(rawS.rgb), rawS.a);
      m1 += s;
      m2 += s * s;
    }
  }
  vec4 mean = m1 * (1.0 / 9.0);
  vec4 stddev = sqrt(max(vec4(0.0), m2 * (1.0 / 9.0) - mean * mean));
  const float kSigma = 0.95;
  vec4 boxMin = mean - stddev * kSigma;
  vec4 boxMax = mean + stddev * kSigma;

  // 解析定位紧凑云层中面 3D 世界坐标并重投影到上一帧屏幕 UV
  vec2 ndc = vec2(vUv.x * 2.0 - 1.0, 1.0 - vUv.y * 2.0);
  float tanHalf = ubo.data[1].w;
  float aspect = ubo.data[2].w;
  vec3 rayView = vec3(ndc.x * aspect * tanHalf, ndc.y * tanHalf, -1.0);
  vec3 rdEcef = normalize(ubo.data[1].xyz + ubo.data[2].xyz * rayView.x + ubo.data[3].xyz * rayView.y);
  vec3 wgsScale = vec3(1.0, 1.0, 6378137.0 / 6356752.314245179);
  vec3 rd = normalize(rdEcef * wgsScale);

  float effThick = ubo.data[15].x;
  float rMid = R_BOTTOM + ubo.data[14].w + effThick * 0.42;
  vec2 hitMid = raySphere(ro, rd, rMid);
  float tMid = (camR < rMid) ? hitMid.y : hitMid.x;
  if (tMid <= 50.0) tMid = 15000.0;
  tMid = clamp(tMid, 150.0, 85000.0);
  // 保留相机相对精度。逆向补偿两帧间天气场绕地轴的位移。
  vec3 offset = rd * tMid;
  vec3 pCloud = ro + offset;
  vec2 deltaCS = ubo.data[23].zw;
  offset.xy += mat2(deltaCS.x, -deltaCS.y, deltaCS.y, deltaCS.x) * pCloud.xy;

  vec3 prevRo = ubo.data[16].xyz;
  vec3 prevFwd = ubo.data[17].xyz;
  float prevTanHalf = ubo.data[17].w;
  vec3 prevRight = ubo.data[18].xyz;
  float prevAspect = ubo.data[18].w;
  vec3 prevUp = ubo.data[19].xyz;

  vec3 invWgs = vec3(1.0, 1.0, 6356752.314245179 / 6378137.0);
  vec3 prevDelta = ((ro - prevRo) + offset) * invWgs;
  float pz = dot(prevDelta, prevFwd);
  if (pz <= 1.0) {
    outColor = cur;
    return;
  }
  float prevNdcX = dot(prevDelta, prevRight) / (pz * prevTanHalf * prevAspect);
  float prevNdcY = dot(prevDelta, prevUp) / (pz * prevTanHalf);
  vec2 prevUv = vec2(prevNdcX * 0.5 + 0.5, 0.5 - prevNdcY * 0.5);
  if (any(lessThan(prevUv, vec2(0.0))) || any(greaterThan(prevUv, vec2(1.0)))) {
    outColor = cur;
    return;
  }

  vec4 histRaw = textureLod(uCloudHistory, prevUv, 0.0);
  vec4 histYcc = clamp(vec4(rgbToYCoCg(histRaw.rgb), histRaw.a), boxMin, boxMax);
  vec4 curYcc = vec4(rgbToYCoCg(cur.rgb), cur.a);
  float velPx = length((prevUv - vUv) * vec2(textureSize(uCloudRaw, 0)));
  // 静止时累积更多历史样本，快速拖动时增加当前帧权重。
  float blendW = mix(0.90, 0.45, smoothstep(0.5, 10.0, velPx));
  vec4 resolvedYcc = mix(curYcc, histYcc, blendW);
  outColor = vec4(yCoCgToRgb(resolvedYcc.rgb), clamp(resolvedYcc.a, 0.0, 1.0));
}
)glsl";

inline constexpr const char* kCloudCopyFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uSrc;
void main() {
  outColor = texture(uSrc, vUv);
}
)glsl";

inline constexpr const char* kAtmosphereVert = R"glsl(
#version 450
layout(location = 0) out vec2 vUv;
void main() {
  vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
  vUv = pos;
  gl_Position = vec4(pos * 2.0 - 1.0, 0.0, 1.0);
}
)glsl";

inline constexpr const char* kAtmosphereFragPart1 = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D uSceneColor;
layout(set = 0, binding = 1) uniform sampler2D uSceneDepth;
layout(set = 0, binding = 2) uniform sampler2D uTransLut;
layout(set = 0, binding = 3) uniform sampler2D uMultiScatLut;
layout(set = 0, binding = 4) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;
layout(set = 0, binding = 5) uniform sampler2D uClouds;
layout(set = 0, binding = 6) uniform sampler2D uWeather;
layout(set = 0, binding = 7) uniform sampler2D uSkyViewLut;
layout(set = 0, binding = 8) uniform sampler2D uAerialPerspLut;
layout(set = 0, binding = 9) uniform sampler2D uGlobalWeather;

const float PI = 3.14159265359;
const float R_BOTTOM = 6371000.0;
const float R_TOP = 6471000.0;
const float H_RAYLEIGH = 8000.0;
const float H_MIE = 1200.0;
const vec3 SIGMA_R = vec3(5.802e-6, 13.558e-6, 33.100e-6);
const vec3 SIGMA_M_SCAT = vec3(3.996e-6);
const vec3 SIGMA_M_EXT = vec3(4.400e-6);
const vec3 SIGMA_OZONE = vec3(0.650e-6, 1.881e-6, 0.085e-6);

vec2 raySphere(vec3 ro, vec3 rd, float rad) {
  float b = dot(ro, rd);
  float c = dot(ro, ro) - rad * rad;
  float disc = b * b - c;
  if (disc < 0.0) return vec2(-1.0);
  float s = sqrt(disc);
  return vec2(-b - s, -b + s);
}

vec3 sampleTransmittance(float r, float mu) {
  float H = sqrt(max(0.0, R_TOP * R_TOP - R_BOTTOM * R_BOTTOM));
  float rho = sqrt(max(0.0, r * r - R_BOTTOM * R_BOTTOM));
  float d = max(0.0, -r * mu + sqrt(max(0.0, r * r * (mu * mu - 1.0) + R_TOP * R_TOP)));
  float dMin = R_TOP - r;
  float dMax = rho + H;
  float xMu = clamp((d - dMin) / max(1e-5, dMax - dMin), 0.0, 1.0);
  float xR = clamp(rho / H, 0.0, 1.0);
  vec2 uv = vec2(0.5 / 256.0 + xMu * (1.0 - 1.0 / 256.0),
                 0.5 / 64.0 + xR * (1.0 - 1.0 / 64.0));
  return texture(uTransLut, uv).rgb;
}

vec3 sampleMultiScat(float r, float sunCos) {
  vec2 uv = vec2(clamp(sunCos * 0.5 + 0.5, 0.0, 1.0),
                 clamp((r - R_BOTTOM) / (R_TOP - R_BOTTOM), 0.0, 1.0));
  uv = 0.5 / 32.0 + uv * (1.0 - 1.0 / 32.0);
  return texture(uMultiScatLut, uv).rgb;
}

void sampleMedium(float r, out vec3 rayleighS, out vec3 mieS, out vec3 ext) {
  float h = max(0.0, r - R_BOTTOM);
  float dR = exp(-h / H_RAYLEIGH);
  float dM = exp(-h / H_MIE);
  float dO = max(0.0, 1.0 - abs(h - 25000.0) / 15000.0);
  rayleighS = SIGMA_R * dR;
  mieS = SIGMA_M_SCAT * dM;
  ext = rayleighS + SIGMA_M_EXT * dM + SIGMA_OZONE * dO;
}

float rayleighPhase(float cosTheta) {
  return (3.0 / (16.0 * PI)) * (1.0 + cosTheta * cosTheta);
}

float hgPhase(float cosTheta, float g) {
  float g2 = g * g;
  float num = (1.0 - g2);
  float den = 4.0 * PI * pow(max(1e-4, 1.0 + g2 - 2.0 * g * cosTheta), 1.5);
  return num / den;
}

float drainePhase(float cosTheta, float g, float alpha) {
  float g2 = g * g;
  float hg = (1.0 - g2) / (4.0 * PI * pow(max(1e-4, 1.0 + g2 - 2.0 * g * cosTheta), 1.5));
  float norm = (1.0 + alpha * cosTheta * cosTheta) / (1.0 + alpha * (1.0 + 2.0 * g2) / 3.0);
  return hg * norm;
}

// UE5.4+ 同款 HG + Draine 混合气溶胶相位函数（Jendersie & d'Eon, EGSR 2023），
// 相比单一 HG 相位函数在太阳周围 1°-5° 的气溶胶前向光晕过渡更接近实测曲线。
float hgDrainePhase(float cosTheta, bool isSky) {
  if (isSky) {
    return mix(hgPhase(cosTheta, 0.78), drainePhase(cosTheta, 0.52, 1.10), 0.36);
  }
  return mix(hgPhase(cosTheta, 0.62), drainePhase(cosTheta, 0.42, 0.80), 0.30);
}

float hash31(vec3 p) {
  p = fract(p * vec3(443.8975, 397.2973, 491.1871));
  p += dot(p, p.yxz + 19.19);
  return fract((p.x + p.y) * p.z);
}

vec3 hash33(vec3 p) {
  p = fract(p * vec3(443.8975, 397.2973, 491.1871));
  p += dot(p, p.yxz + 19.19);
  return fract((p.xxy + p.yxx) * p.zyx);
}

float starLayer(vec3 dir, float scale, float threshold, float sharpness) {
  vec3 p = dir * scale;
  vec3 cell = floor(p);
  vec3 rnd = hash33(cell);
  if (rnd.x < threshold) return 0.0;
  vec3 center = cell + 0.3 + 0.4 * rnd;
  float dist = length(p - center);
  float lum = pow(smoothstep(0.25, 0.0, dist), sharpness);
  float mag = pow((rnd.x - threshold) / (1.0 - threshold), 2.5);
  return lum * mag;
}

void renderSpaceBackground(vec3 rdEcef, vec3 rdEci, vec3 sunDir, vec3 moonDir,
                           bool showStars, bool showSun, bool showMoon,
                           out vec3 starCol, out vec3 celestialCol) {
  starCol = vec3(0.0);
  celestialCol = vec3(0.0);
  if (showStars) {
    // 恒星与银道面绑定在惯性天球（ECI）中，随地球自转/时钟推进自然旋转
    vec3 galNormal = normalize(vec3(0.45, -0.75, 0.48));
    float planeDist = abs(dot(rdEci, galNormal));
    float galBand = exp(-planeDist * planeDist * 14.0);

    float s1 = starLayer(rdEci, 52.0, 0.962, 6.0);
    float s2 = starLayer(rdEci, 120.0, 0.972, 7.2);
    float galThresh = mix(0.992, 0.942, galBand);
    float s3 = starLayer(rdEci, 225.0, galThresh, 8.0) * (0.20 + 0.80 * galBand);
    vec3 temp1 = mix(vec3(0.76, 0.86, 1.0), vec3(1.0, 0.86, 0.72), hash31(floor(rdEci * 52.0) + 7.0));
    vec3 temp2 = mix(vec3(0.80, 0.88, 1.0), vec3(1.0, 0.92, 0.82), hash31(floor(rdEci * 120.0) + 13.0));
    vec3 temp3 = mix(vec3(0.78, 0.87, 1.0), vec3(1.0, 0.93, 0.85), hash31(floor(rdEci * 225.0) + 29.0));
    starCol += temp1 * s1 * 1.55 + temp2 * s2 * 0.62 + temp3 * s3 * 0.42;
  }
  if (showMoon) {
    float cosM = dot(rdEcef, moonDir);
    if (cosM > 0.99982) {
      float disc = smoothstep(0.99990, 0.999965, cosM);
      vec3 offset = rdEcef - moonDir * cosM;
      const float rMoon = 0.0046;
      vec3 upRef = abs(moonDir.z) < 0.9 ? vec3(0.0, 0.0, 1.0) : vec3(1.0, 0.0, 0.0);
      vec3 mRight = normalize(cross(upRef, moonDir));
      vec3 mUp = cross(moonDir, mRight);
      vec2 uv = vec2(dot(offset, mRight), dot(offset, mUp)) / rMoon;
      float r2 = dot(uv, uv);
      if (r2 < 1.0) {
        float zN = sqrt(max(0.0, 1.0 - r2));
        vec3 moonNormal = normalize(mRight * uv.x + mUp * uv.y - moonDir * zN);
        float phase = smoothstep(-0.08, 0.14, dot(moonNormal, sunDir));
        // 程序化月海明暗纹理
        float mare = 0.82 + 0.18 * sin(uv.x * 5.2 + 1.1) * cos(uv.y * 4.7 - 0.6)
                   + 0.08 * sin((uv.x + uv.y) * 9.5);
        vec3 moonAlbedo = vec3(0.88, 0.90, 0.94) * clamp(mare, 0.55, 1.05);
        celestialCol += moonAlbedo * (0.03 + 0.97 * phase) * disc * 2.2;
      }
    }
  }
  if (showSun) {
    float cosS = dot(rdEcef, sunDir);
    float disc = smoothstep(0.99990, 0.999965, cosS);
    float innerMask = smoothstep(0.985, 0.996, cosS);
    float innerCorona = pow(max(cosS, 0.0), 900.0) * 2.0 * innerMask;
    celestialCol += vec3(1.0, 0.95, 0.86) * (disc * 55.0 + innerCorona);
  }
}

vec3 rgb2hsv(vec3 c) {
  vec4 K = vec4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
  vec4 p = mix(vec4(c.bg, K.wz), vec4(c.gb, K.xy), step(c.b, c.g));
  vec4 q = mix(vec4(p.xyw, c.r), vec4(c.r, p.yzx), step(p.x, c.r));
  float d = q.x - min(q.w, q.y);
  float e = 1.0e-10;
  return vec3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

vec3 hsv2rgb(vec3 c) {
  vec4 K = vec4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
  vec3 p = abs(fract(c.xxx + K.xyz) * 6.0 - K.www);
  return c.z * mix(K.xxx, clamp(p - K.xxx, 0.0, 1.0), c.y);
}

vec3 applyAtmosphereShift(vec3 col, float hueS, float satS, float brightS) {
  if (abs(hueS) < 1e-4 && abs(satS) < 1e-4 && abs(brightS) < 1e-4) return col;
  float luma = max(1e-6, max(col.r, max(col.g, col.b)));
  vec3 normCol = col / luma;
  vec3 hsv = rgb2hsv(normCol);
  hsv.x = fract(hsv.x + hueS * 0.5);
  hsv.y = clamp(hsv.y + satS, 0.0, 1.0);
  vec3 shifted = hsv2rgb(hsv) * luma;
  shifted *= max(0.0, 1.0 + brightS);
  return shifted;
}

vec3 acesToneMap(vec3 x) {
  const float a = 2.51;
  const float b = 0.03;
  const float c = 2.43;
  const float d = 0.59;
  const float e = 0.14;
  return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

)glsl";

inline constexpr const char* kAtmosphereFragPart2 = R"glsl(
void integrateAtmosphere(vec3 ro, vec3 rd, float tStart, float tEnd, vec3 sunDirSphere,
                         int steps, float intensity, bool isSky, bool enableLighting,
                         out vec3 inScat, out vec3 trans) {
  inScat = vec3(0.0);
  trans = vec3(1.0);
  if (tEnd <= tStart) return;

  float dt = (tEnd - tStart) / float(steps);
  float cosSunView = dot(rd, sunDirSphere);
  float phaseR = rayleighPhase(cosSunView);
  float phaseM = hgDrainePhase(cosSunView, isSky);

  for (int i = 0; i < steps; ++i) {
    float t = tStart + (float(i) + 0.5) * dt;
    vec3 p = ro + rd * t;
    float r = max(R_BOTTOM, length(p));
    vec3 upP = p / r;

    float rawCos = dot(upP, sunDirSphere);
    vec3 sunTrans;
    vec3 multi;
    if (enableLighting) {
      // 真实昼夜晨昏线：按高度对应的几何地平线俯角判定地球本体遮挡
      float cosHorizon = -sqrt(max(0.0, 1.0 - (R_BOTTOM * R_BOTTOM) / (r * r)));
      float sunAbove = rawCos - cosHorizon;
      float sunVis = smoothstep(-0.06, 0.04, sunAbove);
      float msVis = smoothstep(-0.18, 0.08, sunAbove);
      float lookupCos = max(rawCos, cosHorizon + 0.004);
      sunTrans = sampleTransmittance(r, lookupCos) * sunVis;
      multi = sampleMultiScat(r, rawCos) * msVis;
    } else {
      // 全亮模式：背阳面平滑抬升等效太阳高度角，使全地球视角天空与大气保持明亮通透
      float effCos = mix(max(rawCos, 0.30), rawCos, smoothstep(-0.25, 0.35, rawCos));
      sunTrans = sampleTransmittance(r, effCos);
      multi = sampleMultiScat(r, effCos);
    }

    vec3 rS, mS, ext;
    sampleMedium(r, rS, mS, ext);
    vec3 stepTrans = exp(-ext * dt);

    vec3 S = sunTrans * (rS * phaseR + mS * phaseM) + multi * (rS + mS);
    vec3 sint = mix(S * dt, S * (1.0 - stepTrans) / max(vec3(1e-12), ext), greaterThan(ext, vec3(1e-12)));
    inScat += trans * sint * intensity;
    trans *= stepTrans;
  }
}

vec4 sampleSkyViewLut(vec3 rd) {
  vec3 skyUp = normalize(ubo.data[20].xyz);
  vec3 skyForward = normalize(ubo.data[21].xyz);
  vec3 skyRight = normalize(ubo.data[22].xyz);
  float lat = asin(clamp(dot(rd, skyUp), -1.0, 1.0));
  float v = (lat >= 0.0)
      ? (0.5 + 0.5 * sqrt(lat / (PI * 0.5)))
      : (0.5 - 0.5 * sqrt(-lat / (PI * 0.5)));
  float az = atan(dot(rd, skyRight), dot(rd, skyForward));
  float u = fract(az / (2.0 * PI) + 0.5);
  return texture(uSkyViewLut, vec2(u, clamp(v, 0.5 / 108.0, 1.0 - 0.5 / 108.0)));
}

vec4 sampleAerialPerspLut(vec2 uv, float distM) {
  float maxDist = ubo.data[21].w;
  float sNorm = sqrt(clamp(distM / max(1.0, maxDist), 0.0, 1.0));
  float sCoord = sNorm * 16.0 - 0.5;
  float s0 = clamp(floor(sCoord), 0.0, 15.0);
  float s1 = min(s0 + 1.0, 15.0);
  float f = clamp(sCoord - s0, 0.0, 1.0);
  float uLocal = clamp(uv.x, 0.5 / 32.0, 31.5 / 32.0);
  float vLocal = clamp(uv.y, 0.5 / 32.0, 31.5 / 32.0);
  vec4 c0 = texture(uAerialPerspLut, vec2((s0 + uLocal) / 16.0, vLocal));
  vec4 c1 = texture(uAerialPerspLut, vec2((s1 + uLocal) / 16.0, vLocal));
  vec4 ap = mix(c0, c1, f);
  float nearW = smoothstep(0.0, 0.5 / 16.0, sNorm);
  return mix(vec4(0.0, 0.0, 0.0, 1.0), ap, nearW);
}

// 深度感知双边上采样：消除半分辨率体积云在山脊与建筑剪影处的漏光与锯齿
vec4 sampleCloudBilateral(vec2 uv, float fullDepth) {
  vec2 cloudSize = vec2(textureSize(uClouds, 0));
  vec2 invSize = 1.0 / max(cloudSize, vec2(1.0));
  vec2 fCoord = uv * cloudSize - 0.5;
  vec2 base = floor(fCoord);
  vec2 frac = clamp(fCoord - base, 0.0, 1.0);
  float nearM = ubo.data[5].x;
  float farM = ubo.data[5].y;
  bool fullIsSky = (fullDepth <= 1e-12);
  float fullZ = fullIsSky ? farM : ((farM * nearM) / max(1e-12, fullDepth * (farM - nearM) + nearM));

  vec4 sum = vec4(0.0);
  float wSum = 0.0;
  for (int dy = 0; dy <= 1; ++dy) {
    for (int dx = 0; dx <= 1; ++dx) {
      vec2 tapUv = clamp((base + vec2(float(dx), float(dy)) + 0.5) * invSize, invSize * 0.5, 1.0 - invSize * 0.5);
      float bilinearW = ((dx == 0) ? (1.0 - frac.x) : frac.x) * ((dy == 0) ? (1.0 - frac.y) : frac.y);
      float tapD = texture(uSceneDepth, tapUv).r;
      bool tapIsSky = (tapD <= 1e-12);
      float depthW = 1.0;
      if (fullIsSky != tapIsSky) {
        depthW = 0.02;
      } else if (!fullIsSky) {
        float tapZ = (farM * nearM) / max(1e-12, tapD * (farM - nearM) + nearM);
        float relDiff = abs(fullZ - tapZ) / max(80.0, fullZ * 0.12);
        depthW = exp(-relDiff * 2.5);
      }
      float w = bilinearW * depthW + 1e-4;
      sum += texture(uClouds, tapUv) * w;
      wSum += w;
    }
  }
  return sum / max(1e-5, wSum);
}

void main() {
  vec4 sceneCol = texture(uSceneColor, vUv);
  float depth = texture(uSceneDepth, vUv).r;
  if (ubo.data[5].w < 0.5) {
    // empty 模式透传原色（alpha = 0 跳过 Bloom 与色调映射）
    outColor = vec4(sceneCol.rgb, 0.0);
    return;
  }

  vec2 ndc = vec2(vUv.x * 2.0 - 1.0, 1.0 - vUv.y * 2.0);
  float tanHalf = ubo.data[1].w;
  float aspect = ubo.data[2].w;
  vec3 rayView = vec3(ndc.x * aspect * tanHalf, ndc.y * tanHalf, -1.0);
  vec3 rdEcef = normalize(ubo.data[1].xyz + ubo.data[2].xyz * rayView.x + ubo.data[3].xyz * rayView.y);

  vec3 wgsScale = vec3(1.0, 1.0, 6378137.0 / 6356752.314245179);
  vec3 rd = normalize(rdEcef * wgsScale);
  vec3 ro = ubo.data[0].xyz;
  vec3 sunDir = normalize(ubo.data[4].xyz);
  vec3 sunSphere = normalize(sunDir * wgsScale);
  float sunIntensity = ubo.data[4].w * 10.0;

  bool showStars = ubo.data[6].x > 0.5;
  bool showSkyAtm = ubo.data[6].y > 0.5;
  bool showGroundAtm = ubo.data[6].z > 0.5;
  bool showSun = ubo.data[6].w > 0.5 && (showStars || showSkyAtm);
  bool showMoon = ubo.data[8].w > 0.5 && (showStars || showSkyAtm);
  bool fogEnabled = ubo.data[7].w > 0.5;
  bool enableLighting = ubo.data[10].z > 0.5;
  float fogScale = clamp(ubo.data[5].z, 0.0, 10.0);
  vec3 moonDir = normalize(ubo.data[8].xyz);
  float cosGmst = ubo.data[9].x;
  float sinGmst = ubo.data[9].y;
  // ECEF -> ECI（绕 +Z 逆旋转 GMST）驱动恒星与银道面随真实时间旋转
  vec3 rdEci = normalize(vec3(
      cosGmst * rdEcef.x - sinGmst * rdEcef.y,
      sinGmst * rdEcef.x + cosGmst * rdEcef.y,
      rdEcef.z));

  float camAlt = max(0.0, length(ro) - R_BOTTOM);
  float lutBlend = (ubo.data[22].w > 0.5) ? (1.0 - smoothstep(85000.0, 115000.0, camAlt)) : 0.0;

  if (depth <= 1e-12) {
    // 天空像素输出真实线性 HDR 辐射度（alpha = 1.0），交由多级 HDR Bloom 与 ACES 合成
    vec3 starCol, celestialCol;
    renderSpaceBackground(rdEcef, rdEci, sunDir, moonDir, showStars, showSun, showMoon, starCol, celestialCol);
    vec3 hdrSky = starCol + celestialCol;
    if (showSkyAtm) {
      vec2 hitAtm = raySphere(ro, rd, R_TOP);
      if (hitAtm.y > 0.0) {
        vec3 inScat = vec3(0.0);
        vec3 trans = vec3(1.0);
        if (lutBlend > 0.995) {
          // 近地/中空：直接 1 次查表 Hillaire Sky-View LUT（32 步非线性积分，地平线霞光丝滑无条纹）
          inScat = sampleSkyViewLut(rd).rgb;
          float camR = max(R_BOTTOM + 1.0, length(ro));
          float muView = dot(rd, ro / camR);
          vec2 hitPlanet = raySphere(ro, rd, R_BOTTOM - 500.0);
          trans = (hitPlanet.x > 0.0) ? vec3(0.0) : sampleTransmittance(camR, max(muView, -0.02));
        } else {
          float tStart = max(0.0, hitAtm.x);
          float tEnd = hitAtm.y;
          vec2 hitPlanet = raySphere(ro, rd, R_BOTTOM - 500.0);
          if (hitPlanet.x > 0.0) {
            tEnd = min(tEnd, hitPlanet.x);
          }
          integrateAtmosphere(ro, rd, tStart, tEnd, sunSphere, 20, sunIntensity, true, enableLighting, inScat, trans);
          if (lutBlend > 0.005) {
            inScat = mix(inScat, sampleSkyViewLut(rd).rgb, lutBlend);
          }
        }
        inScat = applyAtmosphereShift(inScat, ubo.data[7].x, ubo.data[7].y, ubo.data[7].z);
        float skyLuma = dot(inScat, vec3(0.2126, 0.7152, 0.0722));
        float starFade = 1.0 - smoothstep(0.008, 0.09, skyLuma);
        hdrSky = (starCol * starFade + celestialCol) * trans + inScat;
      }
    }
    if (ubo.data[14].x > 0.5 && camAlt < 90000.0) {
      vec4 cloud = sampleCloudBilateral(vUv, 0.0);
      float cTrans = clamp(cloud.a, 0.0, 1.0);
      hdrSky = hdrSky * cTrans + cloud.rgb;
    }
    outColor = vec4(hdrSky, 1.0);
    return;
  }

  // 地表与 3D Tiles 像素输出线性颜色（alpha = 0.5），既保留原色调又能自然承接太阳边缘溢光
  vec3 outLin = pow(max(sceneCol.rgb, vec3(0.0)), vec3(2.2));
  float nearM = ubo.data[5].x;
  float farM = ubo.data[5].y;
  float zEye = (farM * nearM) / max(1e-12, depth * (farM - nearM) + nearM);
  // 按射线方向精确换算椭球空间步长，并在高轨平滑过渡到解析椭球交距以消除低 LOD 海洋瓦片折弦网格
  float rayScale = length(rdEcef * wgsScale) * ubo.data[0].w;
  float distM = zEye * length(rayView) * rayScale;
  vec2 hitPlanet = raySphere(ro, rd, R_BOTTOM);
  float orbitalDist = hitPlanet.x > 0.0 ? hitPlanet.x : distM;
  float effSurfDist = mix(distM, orbitalDist, smoothstep(30000.0, 150000.0, camAlt));

  // 沿太阳方向投射到积云密度较高的下部，共用云体的风场与天气阈值。
  float cloudAltFade = 1.0 - smoothstep(35000.0, 90000.0, camAlt);
  if (ubo.data[14].x > 0.5 && ubo.data[15].z > 1e-3 && cloudAltFade > 1e-3) {
    vec3 pSurf = ro + rd * effSurfDist;
    float surfR = length(pSurf);
    float cloudBaseR = R_BOTTOM + ubo.data[14].w;
    if (surfR < cloudBaseR) {
      vec3 surfUp = pSurf / max(1.0, surfR);
      float sunCosSurf = dot(surfUp, sunSphere);
      if (sunCosSurf > 0.04) {
        float shadowR = cloudBaseR + ubo.data[15].x * 0.26;
        float tShadow = raySphere(pSurf, sunSphere, shadowR).y;
        vec3 n = normalize(pSurf + sunSphere * tShadow);
        float cShadow = smoothstep(0.07, 0.38, cumulusWeather(n));
        float sunFade = smoothstep(0.04, 0.22, sunCosSurf);
        float shade = 1.0 - cShadow * ubo.data[15].z * sunFade * cloudAltFade * clamp(ubo.data[14].z, 0.0, 1.5);
        outLin *= clamp(shade, 0.35, 1.0);
      }
    }
  }

  if (showGroundAtm && fogEnabled && fogScale > 0.0) {
    vec2 hitAtm = raySphere(ro, rd, R_TOP);
    if (hitAtm.y > 0.0) {
      float inOrbital = smoothstep(50000.0, 500000.0, camAlt);
      float tStart = max(0.0, hitAtm.x);
      float tEnd = min(hitAtm.y, effSurfDist);
      if (tEnd > tStart) {
        vec3 inScat = vec3(0.0);
        vec3 trans = vec3(1.0);
        // LUT 的最后一个样本在 120.125 km，提前平滑淡出，避免 128 km 处切换计算路径。
        float maxLutDist = max(1.0, ubo.data[21].w);
        float lastLutDist = maxLutDist * (15.5 / 16.0) * (15.5 / 16.0);
        float lutWeight = lutBlend * (1.0 - smoothstep(lastLutDist * 0.72, lastLutDist, effSurfDist));
        vec4 ap = vec4(0.0, 0.0, 0.0, 1.0);
        if (lutWeight > 0.0) ap = sampleAerialPerspLut(vUv, effSurfDist);
        if (lutWeight < 1.0) {
          // 积分与 LUT 使用相同的光照强度、相位函数和 20 步采样。
          integrateAtmosphere(ro, rd, tStart, tEnd, sunSphere, 20, sunIntensity, false, enableLighting, inScat, trans);
          if (lutWeight > 0.0) {
            inScat = mix(inScat, ap.rgb, lutWeight);
            trans = mix(trans, vec3(clamp(ap.a, 0.0, 1.0)), lutWeight);
          }
        } else {
          inScat = ap.rgb;
          trans = vec3(clamp(ap.a, 0.0, 1.0));
        }
        inScat *= mix(0.45, 0.26, inOrbital);
        inScat = applyAtmosphereShift(inScat, ubo.data[7].x, ubo.data[7].y, ubo.data[7].z);

        float opticalFactor = clamp(fogScale, 0.0, 2.5);
        float nearFade = smoothstep(250.0, 3500.0, distM);
        float blendW = clamp((inOrbital > 0.01 ? mix(0.75, 0.55, inOrbital) : 0.80) * opticalFactor * nearFade, 0.0, 1.0);
        vec3 effTrans = mix(vec3(1.0), trans, blendW);
        vec3 hazeLin = acesToneMap(inScat * mix(1.0, 0.75, inOrbital)) * blendW;
        outLin = outLin * effTrans + hazeLin;
        outLin = mix(outLin, 1.0 - exp(-outLin * 1.35), blendW * 0.45);
      }

      // 贴地指数高度雾（Exponential Height Fog 解析封闭积分，高轨自动淡出，低谷/海面起雾、高山探出雾海）
      float hfDensity = max(0.0, ubo.data[9].z) * clamp(fogScale, 0.0, 2.5);
      float hfFalloff = max(1e-5, ubo.data[9].w);
      float hfBaseH = ubo.data[10].x;
      float hfMaxOp = clamp(ubo.data[10].y, 0.0, 0.95);
      float hfAltFade = 1.0 - smoothstep(15000.0, 50000.0, camAlt);
      if (hfDensity > 1e-7 && hfMaxOp > 1e-4 && hfAltFade > 1e-3 && distM > 100.0) {
        vec3 pSurf = ro + rd * distM;
        float hSurf = max(0.0, length(pSurf) - R_BOTTOM);
        float h0 = max(-200.0, camAlt - hfBaseH);
        float dh = hSurf - camAlt;
        float x = clamp(hfFalloff * dh, -35.0, 35.0);
        float avgF = abs(x) < 1e-3 ? (1.0 - 0.5 * x + x * x / 6.0) : ((1.0 - exp(-x)) / x);
        float tau = hfDensity * min(distM, 80000.0) * exp(-hfFalloff * max(0.0, h0)) * avgF;
        float nearHf = smoothstep(120.0, 1800.0, distM);
        float hfAlpha = clamp((1.0 - exp(-max(0.0, tau))) * nearHf * hfAltFade, 0.0, hfMaxOp);
        if (hfAlpha > 1e-4) {
          vec3 upCam = normalize(ro);
          float rawSunCos = dot(upCam, sunSphere);
          vec3 hfColor;
          if (enableLighting) {
            float sunVis = smoothstep(-0.14, 0.06, rawSunCos);
            float dayFactor = smoothstep(-0.12, 0.24, rawSunCos);
            vec3 sunTint = sampleTransmittance(R_BOTTOM + min(camAlt, 8000.0), max(rawSunCos, 0.005)) * sunVis;
            vec3 nightMist = vec3(0.035, 0.055, 0.11);
            vec3 dayMist = vec3(0.32, 0.46, 0.68) * (0.40 + 0.60 * clamp(rawSunCos, 0.0, 1.0));
            vec3 coolMist = mix(nightMist, dayMist, dayFactor);
            vec3 warmGlow = vec3(0.95, 0.78, 0.58) * sunTint;
            float fwdScatter = pow(max(dot(rd, sunSphere), 0.0), 6.0) * sunVis;
            hfColor = mix(coolMist, warmGlow, (0.20 + 0.56 * fwdScatter) * sunVis);
          } else {
            float effSunCos = mix(max(rawSunCos, 0.30), rawSunCos, smoothstep(-0.25, 0.35, rawSunCos));
            vec3 sunTint = sampleTransmittance(R_BOTTOM + min(camAlt, 8000.0), effSunCos);
            vec3 coolMist = vec3(0.32, 0.46, 0.68) * (0.55 + 0.45 * clamp(effSunCos, 0.0, 1.0));
            vec3 warmGlow = vec3(0.95, 0.80, 0.62) * sunTint;
            float fwdScatter = pow(max(dot(rd, sunSphere), 0.0), 6.0);
            hfColor = mix(coolMist, warmGlow, 0.22 + 0.52 * fwdScatter);
          }
          hfColor = applyAtmosphereShift(hfColor, ubo.data[7].x, ubo.data[7].y, ubo.data[7].z);
          outLin = mix(outLin, clamp(hfColor, 0.0, 1.0), hfAlpha);
        }
      }
    }
  }
  // 前景云与天空中的云共用 HDR 曝光。alpha 从地表的 0.5 连续过渡至不透明云的 1.0。
  if (ubo.data[14].x > 0.5 && cloudAltFade > 1e-3 &&
      (camAlt >= ubo.data[14].w || length(ro + rd * distM) > R_BOTTOM + ubo.data[14].w)) {
    vec4 cloud = sampleCloudBilateral(vUv, depth);
    float cTrans = clamp(cloud.a, 0.0, 1.0);
    outColor = vec4(clamp(outLin, 0.0, 1.0) * cTrans + cloud.rgb, 1.0 - 0.5 * cTrans);
    return;
  }
  outColor = vec4(clamp(outLin, 0.0, 1.0), 0.5);
}
)glsl";

// Jimenez (SIGGRAPH 2014) 13-tap 降采样 + 归一化 Karis 均值软阈值高亮提取（Mip 0）
inline constexpr const char* kBloomPrefilterFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uSrc;

vec3 sampleHdr(vec2 uv) {
  vec4 s = texture(uSrc, uv);
  return s.a < 0.25 ? vec3(0.0) : max(s.rgb, vec3(0.0));
}

float luma(vec3 c) {
  return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

vec3 softThreshold(vec3 c) {
  const float threshold = 2.0;
  const float knee = 1.0;
  float br = max(c.r, max(c.g, c.b));
  float soft = clamp(br - threshold + knee, 0.0, 2.0 * knee);
  soft = (soft * soft) / (4.0 * knee + 1e-5);
  float contrib = max(soft, br - threshold) / max(br, 1e-5);
  return min(c * contrib, vec3(48.0));
}

void main() {
  vec2 d = 1.0 / vec2(textureSize(uSrc, 0));
  vec3 a = sampleHdr(vUv + vec2(-2.0 * d.x,  2.0 * d.y));
  vec3 b = sampleHdr(vUv + vec2( 0.0,        2.0 * d.y));
  vec3 c = sampleHdr(vUv + vec2( 2.0 * d.x,  2.0 * d.y));
  vec3 f = sampleHdr(vUv + vec2(-2.0 * d.x,  0.0));
  vec3 e = sampleHdr(vUv);
  vec3 g = sampleHdr(vUv + vec2( 2.0 * d.x,  0.0));
  vec3 h = sampleHdr(vUv + vec2(-2.0 * d.x, -2.0 * d.y));
  vec3 i = sampleHdr(vUv + vec2( 0.0,       -2.0 * d.y));
  vec3 j = sampleHdr(vUv + vec2( 2.0 * d.x, -2.0 * d.y));
  vec3 k = sampleHdr(vUv + vec2(-1.0 * d.x,  1.0 * d.y));
  vec3 l = sampleHdr(vUv + vec2( 1.0 * d.x,  1.0 * d.y));
  vec3 m = sampleHdr(vUv + vec2(-1.0 * d.x, -1.0 * d.y));
  vec3 n = sampleHdr(vUv + vec2( 1.0 * d.x, -1.0 * d.y));

  vec3 g0 = softThreshold((k + l + m + n) * 0.25);
  vec3 g1 = softThreshold((a + b + e + f) * 0.25);
  vec3 g2 = softThreshold((b + c + e + g) * 0.25);
  vec3 g3 = softThreshold((f + e + h + i) * 0.25);
  vec3 g4 = softThreshold((e + g + i + j) * 0.25);

  float w0 = 0.500 / (1.0 + luma(g0));
  float w1 = 0.125 / (1.0 + luma(g1));
  float w2 = 0.125 / (1.0 + luma(g2));
  float w3 = 0.125 / (1.0 + luma(g3));
  float w4 = 0.125 / (1.0 + luma(g4));
  vec3 col = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(1e-5, w0 + w1 + w2 + w3 + w4);
  outColor = vec4(col, 1.0);
}
)glsl";

// Jimenez (SIGGRAPH 2014) 13-tap 能量守恒降采样（Mip 1..5）
inline constexpr const char* kBloomDownsampleFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uSrc;

void main() {
  vec2 d = 1.0 / vec2(textureSize(uSrc, 0));
  vec3 a = texture(uSrc, vUv + vec2(-2.0 * d.x,  2.0 * d.y)).rgb;
  vec3 b = texture(uSrc, vUv + vec2( 0.0,        2.0 * d.y)).rgb;
  vec3 c = texture(uSrc, vUv + vec2( 2.0 * d.x,  2.0 * d.y)).rgb;
  vec3 f = texture(uSrc, vUv + vec2(-2.0 * d.x,  0.0)).rgb;
  vec3 e = texture(uSrc, vUv).rgb;
  vec3 g = texture(uSrc, vUv + vec2( 2.0 * d.x,  0.0)).rgb;
  vec3 h = texture(uSrc, vUv + vec2(-2.0 * d.x, -2.0 * d.y)).rgb;
  vec3 i = texture(uSrc, vUv + vec2( 0.0,       -2.0 * d.y)).rgb;
  vec3 j = texture(uSrc, vUv + vec2( 2.0 * d.x, -2.0 * d.y)).rgb;
  vec3 k = texture(uSrc, vUv + vec2(-1.0 * d.x,  1.0 * d.y)).rgb;
  vec3 l = texture(uSrc, vUv + vec2( 1.0 * d.x,  1.0 * d.y)).rgb;
  vec3 m = texture(uSrc, vUv + vec2(-1.0 * d.x, -1.0 * d.y)).rgb;
  vec3 n = texture(uSrc, vUv + vec2( 1.0 * d.x, -1.0 * d.y)).rgb;

  vec3 col = e * 0.125;
  col += (a + c + h + j) * 0.03125;
  col += (b + f + g + i) * 0.0625;
  col += (k + l + m + n) * 0.125;
  outColor = vec4(max(col, vec3(0.0)), 1.0);
}
)glsl";

// Jimenez (SIGGRAPH 2014) 3x3 Tent 滤波叠加升采样（与 Additive Blend 配合逐级回传）
inline constexpr const char* kBloomUpsampleFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uSrc;

void main() {
  vec2 d = 1.25 / vec2(textureSize(uSrc, 0));
  vec3 a = texture(uSrc, vUv + vec2(-d.x,  d.y)).rgb;
  vec3 b = texture(uSrc, vUv + vec2( 0.0,  d.y)).rgb;
  vec3 c = texture(uSrc, vUv + vec2( d.x,  d.y)).rgb;
  vec3 f = texture(uSrc, vUv + vec2(-d.x,  0.0)).rgb;
  vec3 e = texture(uSrc, vUv).rgb;
  vec3 g = texture(uSrc, vUv + vec2( d.x,  0.0)).rgb;
  vec3 h = texture(uSrc, vUv + vec2(-d.x, -d.y)).rgb;
  vec3 i = texture(uSrc, vUv + vec2( 0.0, -d.y)).rgb;
  vec3 j = texture(uSrc, vUv + vec2( d.x, -d.y)).rgb;

  vec3 tent = (a + c + h + j + 2.0 * (b + f + g + i) + 4.0 * e) * (1.0 / 16.0);
  outColor = vec4(tent * 0.85, 1.0);
}
)glsl";

// Mitchell (GPU Gems 3, 2007) 屏幕空间丁达尔光束（半分辨率 32 步径向散射 + 像素抖动消条纹）
inline constexpr const char* kLightShaftsFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uSceneDepth;
layout(set = 0, binding = 1) uniform sampler2D uClouds;
layout(set = 0, binding = 2) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;

float ign(vec2 p) {
  return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

void main() {
  float lsIntensity = ubo.data[10].w;
  float sunWeight = ubo.data[11].z;
  float camAlt = ubo.data[11].w;
  // 高轨深空、背对太阳或关闭开关时直接早退，保持深空零底噪与极低开销
  float altFade = 1.0 - smoothstep(25000.0, 95000.0, camAlt);
  if (ubo.data[5].w < 0.5 || lsIntensity <= 1e-4 || sunWeight <= 1e-3 || altFade <= 1e-3) {
    outColor = vec4(0.0);
    return;
  }

  vec2 sunUv = ubo.data[11].xy;
  vec2 delta = (vUv - sunUv);
  float aspect = ubo.data[2].w;
  float distSun = length(vec2(delta.x * aspect, delta.y));
  // 远离太阳核心 1.25 屏高外平滑归零，避免边缘拉伸噪声
  float radialMask = smoothstep(1.25, 0.0, distSun);
  if (radialMask <= 1e-4) {
    outColor = vec4(0.0);
    return;
  }

  const int NUM_SAMPLES = 32;
  vec2 stepUv = delta * (0.88 / float(NUM_SAMPLES));
  float jitter = ign(gl_FragCoord.xy);
  vec2 sampleUv = vUv - stepUv * jitter;

  float illumDecay = 1.0;
  float accum = 0.0;
  for (int i = 0; i < NUM_SAMPLES; ++i) {
    if (sampleUv.x >= 0.0 && sampleUv.x <= 1.0 && sampleUv.y >= 0.0 && sampleUv.y <= 1.0) {
      float d = texture(uSceneDepth, sampleUv).r;
      if (d <= 1e-12) {
        float cTrans = (ubo.data[14].x > 0.5) ? clamp(texture(uClouds, sampleUv).a, 0.0, 1.0) : 1.0;
        vec2 sd = sampleUv - sunUv;
        float r = length(vec2(sd.x * aspect, sd.y));
        // 太阳核心及其周边大气亮区作为丁达尔辐射源，云隙遮挡产生真实云缝光柱
        float src = (exp(-r * 6.5) * 0.85 + exp(-r * 22.0) * 1.45) * cTrans;
        accum += src * illumDecay;
      }
    }
    sampleUv -= stepUv;
    illumDecay *= 0.945;
  }

  float shaft = (accum / float(NUM_SAMPLES)) * lsIntensity * sunWeight * altFade * radialMask;
  vec3 tint = ubo.data[12].rgb;
  // 极低阈值截断避免 8-bit 编码在夜空产生压缩色块
  vec3 col = max(tint * shaft * 1.35 - vec3(0.0025), vec3(0.0));
  outColor = vec4(col, 1.0);
}
)glsl";

// Reinhard (2002) HDR 对数亮度降采样（32x18，跳过纯黑宇宙像素以免太空视角把地球过曝）
inline constexpr const char* kLumaDownFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uHdrColor;

void main() {
  vec2 texel = 1.0 / vec2(textureSize(uHdrColor, 0));
  vec2 cell = 1.0 / vec2(32.0, 18.0);
  float logSum = 0.0;
  float wSum = 0.0;
  // 每格 3x3 稀疏采样，精确统计整幅有效画面对数亮度
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      vec2 uv = clamp(vUv + vec2(float(x), float(y)) * cell * 0.30, texel, 1.0 - texel);
      vec4 s = texture(uHdrColor, uv);
      if (s.a < 0.25) continue;
      float lum = dot(max(s.rgb, vec3(0.0)), vec3(0.2126, 0.7152, 0.0722));
      // 剔除纯黑深空背景像素（< 0.012），并对极端太阳圆盘像素做限幅防单像素压爆曝光
      if (lum > 0.012) {
        float clampedLum = clamp(lum, 0.012, 12.0);
        logSum += log(clampedLum);
        wSum += 1.0;
      }
    }
  }
  outColor = vec4(logSum, wSum, 0.0, 1.0);
}
)glsl";

// 最终合成：叠加多级 HDR Bloom + 丁达尔光束 + 6 角光学星芒/镜头光晕 + 自动曝光 + ACES Filmic + 8-bit 抖动
inline constexpr const char* kCompositeFrag = R"glsl(
#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;
layout(set = 0, binding = 0) uniform sampler2D uHdrColor;
layout(set = 0, binding = 1) uniform sampler2D uBloom;
layout(set = 0, binding = 2) uniform sampler2D uBloomMid;
layout(set = 0, binding = 3) uniform sampler2D uLightShafts;
layout(set = 0, binding = 4) uniform sampler2D uLuma;
layout(set = 0, binding = 5) uniform sampler2D uSceneDepth;
layout(set = 0, binding = 7) uniform sampler2D uClouds;
layout(set = 0, binding = 6) uniform AtmosphereUbo {
  vec4 data[25];
} ubo;

vec3 acesToneMap(vec3 x) {
  const float a = 2.51;
  const float b = 0.03;
  const float c = 2.43;
  const float d = 0.59;
  const float e = 0.14;
  return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float computeAutoExposure() {
  if (ubo.data[13].x < 0.5) {
    return exp2(ubo.data[13].y);
  }
  float logSum = 0.0;
  float wSum = 0.0;
  // 8x5 双线性覆盖 32x18 全图统计，零闪烁、零 GPU 同步停顿
  for (int j = 0; j < 5; ++j) {
    float v = (float(j) + 0.5) / 5.0;
    for (int i = 0; i < 8; ++i) {
      float u = (float(i) + 0.5) / 8.0;
      vec2 lw = texture(uLuma, vec2(u, v)).rg;
      logSum += lw.x;
      wSum += lw.y;
    }
  }
  if (wSum < 0.5) {
    return exp2(ubo.data[13].y);
  }
  float avgLum = exp(logSum / wSum);
  // 适度温和的自动曝光曲线（直视太阳柔和收暗，阴暗峡谷轻度提亮，不破坏原有卫星影调）
  float targetEv = clamp(pow(0.24 / max(avgLum, 0.02), 0.42), ubo.data[13].z, ubo.data[13].w);
  return targetEv * exp2(ubo.data[13].y);
}

vec3 computeOpticalFlare(vec2 uv) {
  float flareIntensity = ubo.data[12].w;
  float sunWeight = ubo.data[11].z;
  if (flareIntensity <= 1e-4 || sunWeight <= 1e-3) return vec3(0.0);

  vec2 sunUv = ubo.data[11].xy;
  if (sunUv.x < -0.15 || sunUv.x > 1.15 || sunUv.y < -0.15 || sunUv.y > 1.15) return vec3(0.0);

  // 5 点交叉遮挡测试：太阳被山峰/地球遮住时自动隐藏衍射星芒与镜头光晕
  vec2 px = 2.0 / vec2(textureSize(uSceneDepth, 0));
  float vis = 0.0;
  vis += texture(uSceneDepth, clamp(sunUv, vec2(0.001), vec2(0.999))).r <= 1e-12 ? 0.36 : 0.0;
  vis += texture(uSceneDepth, clamp(sunUv + vec2(px.x, 0.0), vec2(0.001), vec2(0.999))).r <= 1e-12 ? 0.16 : 0.0;
  vis += texture(uSceneDepth, clamp(sunUv - vec2(px.x, 0.0), vec2(0.001), vec2(0.999))).r <= 1e-12 ? 0.16 : 0.0;
  vis += texture(uSceneDepth, clamp(sunUv + vec2(0.0, px.y), vec2(0.001), vec2(0.999))).r <= 1e-12 ? 0.16 : 0.0;
  vis += texture(uSceneDepth, clamp(sunUv - vec2(0.0, px.y), vec2(0.001), vec2(0.999))).r <= 1e-12 ? 0.16 : 0.0;
  if (ubo.data[14].x > 0.5) vis *= textureLod(uClouds, sunUv, 0.0).a;
  if (vis <= 0.01) return vec3(0.0);

  float aspect = ubo.data[2].w;
  vec2 d = uv - sunUv;
  vec2 dA = vec2(d.x * aspect, d.y);
  float dist = length(dA);
  vec3 tint = ubo.data[12].rgb;

  // 1) 轻雅 6 角光圈衍射星芒
  float angle = atan(dA.y, dA.x) + 0.2618;
  float spikes6 = pow(abs(cos(angle * 3.0)), 32.0);
  float anamorphic = pow(abs(cos(atan(dA.y, dA.x))), 48.0) * 0.45;
  float starburst = (spikes6 * exp(-dist * 15.0) + anamorphic * exp(-dist * 9.5)) * smoothstep(0.32, 0.0, dist);
  vec3 flare = tint * starburst * 0.85;

  // 2) 淡雅镜头鬼影（沿屏幕中心对称分布的 3 枚低饱和光环）
  vec2 ghostVec = (vec2(0.5) - sunUv);
  float g1 = exp(-pow(length((uv - (sunUv + ghostVec * 0.65)) * vec2(aspect, 1.0)) * 18.0, 2.0));
  float g2 = exp(-pow(length((uv - (sunUv + ghostVec * 1.42)) * vec2(aspect, 1.0)) * 11.0, 2.0));
  float r3 = length((uv - (sunUv + ghostVec * 1.85)) * vec2(aspect, 1.0));
  float g3 = exp(-pow((r3 - 0.055) * 42.0, 2.0));
  flare += vec3(1.0, 0.84, 0.56) * g1 * 0.075
         + vec3(0.58, 0.82, 1.0) * g2 * 0.055
         + vec3(0.76, 0.68, 1.0) * g3 * 0.045;

  // 3) 采样中层 Bloom 叠加微弱屏幕对称折射光斑
  vec2 flipped = vec2(1.0) - uv;
  float centerWeight = smoothstep(0.75, 0.0, length((flipped - vec2(0.5)) * vec2(aspect, 1.0)));
  vec3 ghostSample = max(texture(uBloomMid, flipped).rgb - vec3(0.08), vec3(0.0)) * 0.014 * centerWeight;
  flare += ghostSample * tint;

  return max(flare * vis * sunWeight * flareIntensity - vec3(0.0025), vec3(0.0));
}

void main() {
  vec4 hdr = texture(uHdrColor, vUv);
  if (hdr.a < 0.25) {
    outColor = vec4(hdr.rgb, 1.0);
    return;
  }

  float exposure = computeAutoExposure();
  float bloomGain = ubo.data[3].w;
  // 轻微截断极低底噪，确保远离太阳的深空在 8-bit 编码下严格保持纯黑 RGB(0,0,0)
  vec3 bloom = max(texture(uBloom, vUv).rgb - vec3(0.002), vec3(0.0)) * (0.068 * bloomGain);
  vec3 shafts = max(texture(uLightShafts, vUv).rgb, vec3(0.0));
  vec3 flare = computeOpticalFlare(vUv);
  vec3 optics = bloom + shafts + flare;

  vec3 finalLin = acesToneMap((hdr.rgb + optics) * exposure);
  if (hdr.a < 1.0) {
    // 无云的地表保留原有影像色调。云覆盖地平线时两侧都按天空曝光处理。
    vec3 outLin = hdr.rgb * mix(1.0, exposure, 0.65) + optics;
    float opticW = clamp(dot(optics, vec3(0.3333)) * 1.8, 0.0, 1.0);
    vec3 surface = mix(clamp(outLin, 0.0, 1.0), acesToneMap(outLin * 1.18), opticW);
    finalLin = mix(surface, finalLin, smoothstep(0.5, 0.98, hdr.a));
  }
  vec3 finalRgb = pow(clamp(finalLin, 0.0, 1.0), vec3(1.0 / 2.2));

  float maxC = max(finalRgb.r, max(finalRgb.g, finalRgb.b));
  float ditherW = smoothstep(0.004, 0.02, maxC);
  float noise = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453);
  finalRgb = clamp(finalRgb + vec3((noise - 0.5) * ditherW / 255.0), 0.0, 1.0);
  outColor = vec4(finalRgb, 1.0);
}
)glsl";


} // namespace geocloud::atmosphere_shaders
