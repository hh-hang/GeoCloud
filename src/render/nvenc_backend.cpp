#include "nvenc_backend.h"

#ifdef GEOCLOUD_HAS_NVENC

#include <windows.h>
#include <cuda.h>
#include <cuda_runtime.h>
#include <nvEncodeAPI.h>

#include "h264_utils.h"
#include "interop.h"
#include "nv12_convert.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

#define NV_CUCHK(x) do { auto _s = (x); if (_s != CUDA_SUCCESS) throw std::runtime_error(std::string(#x) + ": CUresult=" + std::to_string(_s)); } while (0)
#define NV_RTCHK(x) do { auto _s = (x); if (_s != cudaSuccess) throw std::runtime_error(std::string(#x) + ": " + cudaGetErrorString(_s)); } while (0)

void nvRequire(bool v, const char* msg) {
  if (!v) throw std::runtime_error(msg);
}

struct CudaThreadGuard final : EncoderThreadGuard {
  CUcontext previous = nullptr;
  explicit CudaThreadGuard(CUcontext ctx) {
    NV_CUCHK(cuCtxPushCurrent(ctx));
    CUcontext current = nullptr;
    NV_CUCHK(cuCtxGetCurrent(&current));
    nvRequire(current == ctx, "Encoder CUDA context mismatch");
  }
  ~CudaThreadGuard() override {
    cuCtxPopCurrent(&previous);
  }
};

class NvencVideoBackend final : public IVideoBackend {
public:
  ~NvencVideoBackend() override {
    for (auto& slot : vk_.slots) {
      if (slot.stream) cudaStreamSynchronize(slot.stream);
    }
    if (enc_) {
      if (locked_) api_.nvEncUnlockBitstream(enc_, output_);
      if (mapped_) api_.nvEncUnmapInputResource(enc_, mapped_);
      for (auto r : registrations_) if (r) api_.nvEncUnregisterResource(enc_, r);
      for (auto b : outputs_) if (b) api_.nvEncDestroyBitstreamBuffer(enc_, b);
      for (auto ev : completionEvents_) {
        NV_ENC_EVENT_PARAMS ep{};
        ep.version = NV_ENC_EVENT_PARAMS_VER;
        ep.completionEvent = ev;
        api_.nvEncUnregisterAsyncEvent(enc_, &ep);
      }
      api_.nvEncDestroyEncoder(enc_);
    }
    for (auto ev : completionEvents_) CloseHandle(ev);
    if (start_) cudaEventDestroy(start_);
    if (stop_) cudaEventDestroy(stop_);
    if (dll_) FreeLibrary(dll_);
  }

  void init(const VideoBackendConfig& cfg) override {
    deviceOrdinal_ = cfg.ordinal;
    frameWidth_ = cfg.quality.w;
    frameHeight_ = cfg.quality.h;
    frameRate_ = cfg.quality.fps;
    vk_.frameWidth = frameWidth_;
    vk_.frameHeight = frameHeight_;

    NV_CUCHK(cuInit(0));
    NV_RTCHK(cudaSetDevice(cfg.ordinal));
    NV_RTCHK(cudaFree(nullptr));
    CUcontext ctx = nullptr;
    NV_CUCHK(cuCtxGetCurrent(&ctx));
    nvRequire(ctx != nullptr, "No CUDA context");
    encoderContext_ = ctx;

    cudaDeviceProp prop{};
    NV_RTCHK(cudaGetDeviceProperties(&prop, cfg.ordinal));
    std::cout << "[OK] GPU: " << prop.name << " | CUDA ordinal=" << cfg.ordinal
              << " | SM " << prop.major << prop.minor << "\n";
    CUdevice dev;
    NV_CUCHK(cuDeviceGet(&dev, cfg.ordinal));
    CUuuid uuid{};
    NV_CUCHK(cuDeviceGetUuid(&uuid, dev));
    std::cout << "[INFO] CUDA UUID: ";
    for (int i = 0; i < 16; i++) {
      if (i == 4 || i == 6 || i == 8 || i == 10) std::cout << '-';
      std::cout << std::hex << std::setw(2) << std::setfill('0') << (int)(unsigned char)uuid.bytes[i];
    }
    std::cout << std::dec << "\n";

    dll_ = LoadLibraryW(L"nvEncodeAPI64.dll");
    nvRequire(dll_ != nullptr, "nvEncodeAPI64.dll missing: install/update NVIDIA driver");
    using MaxFn = NVENCSTATUS(NVENCAPI*)(uint32_t*);
    using CreateFn = NVENCSTATUS(NVENCAPI*)(NV_ENCODE_API_FUNCTION_LIST*);
    auto maxFn = reinterpret_cast<MaxFn>(GetProcAddress(dll_, "NvEncodeAPIGetMaxSupportedVersion"));
    auto create = reinterpret_cast<CreateFn>(GetProcAddress(dll_, "NvEncodeAPICreateInstance"));
    nvRequire(maxFn && create, "NVENC API exports missing");
    uint32_t maxVersion = 0;
    check(maxFn(&maxVersion), "NvEncodeAPIGetMaxSupportedVersion");
    nvRequire(maxVersion >= ((NVENCAPI_MAJOR_VERSION << 4) | NVENCAPI_MINOR_VERSION),
              "Driver NVENC API older than SDK header; update driver or use compatible SDK");
    api_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
    check(create(&api_), "NvEncodeAPICreateInstance");

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS session{};
    session.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    session.device = ctx;
    session.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    session.apiVersion = NVENCAPI_VERSION;
    check(api_.nvEncOpenEncodeSessionEx(&session, &enc_), "nvEncOpenEncodeSessionEx");

    std::string codec = cfg.compatibilityMode
                            ? "h264"
                            : (std::getenv("GEOCLOUD_WORKER_CODEC") ? std::getenv("GEOCLOUD_WORKER_CODEC") : "h265");
    nvRequire(codec == "h264" || codec == "h265", "Invalid video codec");
    hevc_ = (codec == "h265");
    const GUID codecGuid = hevc_ ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;

    uint32_t count = 0;
    check(api_.nvEncGetEncodeGUIDCount(enc_, &count), "nvEncGetEncodeGUIDCount");
    std::vector<GUID> codecs(count);
    check(api_.nvEncGetEncodeGUIDs(enc_, codecs.data(), count, &count), "nvEncGetEncodeGUIDs");
    nvRequire(std::any_of(codecs.begin(), codecs.begin() + count,
                          [&](const GUID& g) { return IsEqualGUID(g, codecGuid); }),
              "Requested NVENC codec unavailable");

    uint32_t formats = 0;
    check(api_.nvEncGetInputFormatCount(enc_, codecGuid, &formats), "nvEncGetInputFormatCount");
    std::vector<NV_ENC_BUFFER_FORMAT> fmts(formats);
    check(api_.nvEncGetInputFormats(enc_, codecGuid, fmts.data(), formats, &formats), "nvEncGetInputFormats");
    nvRequire(std::find(fmts.begin(), fmts.begin() + formats, NV_ENC_BUFFER_FORMAT_NV12) != fmts.begin() + formats,
              "NV12 unavailable");

    NV_ENC_CAPS_PARAM caps{};
    caps.version = NV_ENC_CAPS_PARAM_VER;
    caps.capsToQuery = NV_ENC_CAPS_ASYNC_ENCODE_SUPPORT;
    int asyncCap = 0;
    auto capStatus = api_.nvEncGetEncodeCaps(enc_, codecGuid, &caps, &asyncCap);
    const char* asyncMode = std::getenv("GEOCLOUD_NVENC_MODE");
    std::string requested = asyncMode ? asyncMode : "sync";
    nvRequire(requested == "sync" || requested == "auto" || requested == "async", "Invalid NVENC mode");
    nativeAsync_ = requested != "sync" && capStatus == NV_ENC_SUCCESS && asyncCap != 0;
    if (requested == "async") nvRequire(nativeAsync_, "NVENC native async unsupported");
    std::cout << "[INFO] NVENC native async capability="
              << (capStatus == NV_ENC_SUCCESS ? std::to_string(asyncCap) : "unknown")
              << " selected=" << (nativeAsync_ ? "event" : "sync") << "\n";

    std::string presetName = std::getenv("GEOCLOUD_NVENC_PRESET") ? std::getenv("GEOCLOUD_NVENC_PRESET") : "p3";
    std::string tuningName = std::getenv("GEOCLOUD_NVENC_TUNING") ? std::getenv("GEOCLOUD_NVENC_TUNING") : "ull";
    const GUID presets[] = {
        NV_ENC_PRESET_P1_GUID, NV_ENC_PRESET_P2_GUID, NV_ENC_PRESET_P3_GUID,
        NV_ENC_PRESET_P4_GUID, NV_ENC_PRESET_P5_GUID, NV_ENC_PRESET_P6_GUID,
        NV_ENC_PRESET_P7_GUID};
    nvRequire(presetName.size() == 2 && presetName[0] == 'p' && presetName[1] >= '1' && presetName[1] <= '7',
              "Invalid preset");
    nvRequire(tuningName == "ull" || tuningName == "ll", "Invalid tuning");
    const GUID selectedPreset = presets[presetName[1] - '1'];
    const auto selectedTuning =
        tuningName == "ull" ? NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY : NV_ENC_TUNING_INFO_LOW_LATENCY;
    std::cout << "[INFO] NVENC preset=" << presetName << " tuning=" << tuningName << "\n";

    NV_ENC_PRESET_CONFIG preset{};
    preset.version = NV_ENC_PRESET_CONFIG_VER;
    preset.presetCfg.version = NV_ENC_CONFIG_VER;
    check(api_.nvEncGetEncodePresetConfigEx(enc_, codecGuid, selectedPreset, selectedTuning, &preset),
          "nvEncGetEncodePresetConfigEx");
    auto encCfg = preset.presetCfg;
    std::string profileName = cfg.compatibilityMode
                                  ? "baseline"
                                  : (std::getenv("GEOCLOUD_H264_PROFILE") ? std::getenv("GEOCLOUD_H264_PROFILE") : "baseline");
    nvRequire(profileName == "baseline" || profileName == "main" || profileName == "high", "Invalid H264 profile");
    encCfg.profileGUID = hevc_ ? NV_ENC_HEVC_PROFILE_MAIN_GUID
                         : profileName == "high" ? NV_ENC_H264_PROFILE_HIGH_GUID
                         : profileName == "main" ? NV_ENC_H264_PROFILE_MAIN_GUID
                                                 : NV_ENC_H264_PROFILE_BASELINE_GUID;
    std::cout << "[HD CODEC REQUEST] " << codec << " profile=" << (hevc_ ? "main" : profileName) << std::endl;
    encCfg.gopLength = NVENC_INFINITE_GOPLENGTH;
    encCfg.frameIntervalP = 1;
    encCfg.frameFieldMode = NV_ENC_PARAMS_FRAME_FIELD_MODE_FRAME;
    encCfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
    encCfg.rcParams.averageBitRate = cfg.quality.kbps * 1000;
    encCfg.rcParams.maxBitRate = cfg.quality.kbps * 1000;
    encCfg.rcParams.vbvBufferSize = cfg.quality.kbps * 1000 / frameRate_;
    encCfg.rcParams.vbvInitialDelay = encCfg.rcParams.vbvBufferSize;
    encCfg.rcParams.enableLookahead = 0;
    encCfg.rcParams.lookaheadDepth = 0;
    encCfg.rcParams.zeroReorderDelay = 1;
    encCfg.rcParams.multiPass = NV_ENC_MULTI_PASS_DISABLED;
    encCfg.rcParams.enableAQ = 1;
    encCfg.rcParams.aqStrength = 7;

    if (hevc_) {
      auto& h = encCfg.encodeCodecConfig.hevcConfig;
      h.idrPeriod = NVENC_INFINITE_GOPLENGTH;
      h.repeatSPSPPS = 1;
      h.disableSPSPPS = 0;
      h.chromaFormatIDC = 1;
      h.tier = NV_ENC_TIER_HEVC_MAIN;
      h.level = cfg.levelCeiling;
      h.maxTemporalLayersMinus1 = 0;
      h.numTemporalLayers = 1;
      h.inputBitDepth = NV_ENC_BIT_DEPTH_8;
      h.outputBitDepth = NV_ENC_BIT_DEPTH_8;
      auto& vui = h.hevcVUIParameters;
      vui.videoSignalTypePresentFlag = 1;
      vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
      vui.videoFullRangeFlag = 0;
      vui.colourDescriptionPresentFlag = 1;
      vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
      vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
      vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    } else {
      auto& h = encCfg.encodeCodecConfig.h264Config;
      h.idrPeriod = NVENC_INFINITE_GOPLENGTH;
      h.repeatSPSPPS = 1;
      h.disableSPSPPS = 0;
      h.chromaFormatIDC = 1;
      h.entropyCodingMode =
          profileName == "baseline" ? NV_ENC_H264_ENTROPY_CODING_MODE_CAVLC : NV_ENC_H264_ENTROPY_CODING_MODE_CABAC;
      h.level = frameWidth_ == 1280
                    ? (frameRate_ == 30 ? NV_ENC_LEVEL_H264_31 : NV_ENC_LEVEL_H264_32)
                    : (frameRate_ == 30 ? NV_ENC_LEVEL_H264_4 : NV_ENC_LEVEL_H264_42);
      auto& vui = h.h264VUIParameters;
      vui.videoSignalTypePresentFlag = 1;
      vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
      vui.videoFullRangeFlag = 0;
      vui.colourDescriptionPresentFlag = 1;
      vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
      vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_BT709;
      vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_BT709;
    }

    NV_ENC_INITIALIZE_PARAMS initParams{};
    initParams.version = NV_ENC_INITIALIZE_PARAMS_VER;
    initParams.encodeGUID = codecGuid;
    initParams.presetGUID = selectedPreset;
    initParams.tuningInfo = selectedTuning;
    initParams.encodeWidth = frameWidth_;
    initParams.encodeHeight = frameHeight_;
    initParams.darWidth = frameWidth_;
    initParams.darHeight = frameHeight_;
    initParams.frameRateNum = frameRate_;
    initParams.frameRateDen = 1;
    initParams.enableEncodeAsync = nativeAsync_ ? 1 : 0;
    initParams.enablePTD = 1;
    initParams.encodeConfig = &encCfg;
    initParams.maxEncodeWidth = frameWidth_;
    initParams.maxEncodeHeight = frameHeight_;

    savedCfg_ = encCfg;
    savedInit_ = initParams;
    savedInit_.encodeConfig = &savedCfg_;
    check(api_.nvEncInitializeEncoder(enc_, &savedInit_), "nvEncInitializeEncoder");
    std::cout << "[OK] NVENC " << (hevc_ ? "H.265" : "H.264") << " initialized: "
              << frameWidth_ << "x" << frameHeight_ << " " << frameRate_
              << "fps, no B frames, " << (nativeAsync_ ? "native async event" : "synchronous") << "\n";

    if (cfg.sharedDevice) {
      vk_.sharedQueueMutex = cfg.queueMutex;
      vk_.initAdopted(*cfg.sharedDevice, uuid.bytes, &cfg.modelPath, cfg.prepared);
      std::cout << "[OK] Encoder adopted shared VkDevice preparedRoot=" << (cfg.prepared ? "yes" : "no") << "\n";
    } else {
      vk_.init(uuid.bytes, &cfg.modelPath);
    }

    pitch_ = vk_.pitch;
    for (auto& slot : vk_.slots) {
      NV_ENC_REGISTER_RESOURCE reg{};
      reg.version = NV_ENC_REGISTER_RESOURCE_VER;
      reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
      reg.width = frameWidth_;
      reg.height = frameHeight_;
      reg.pitch = static_cast<uint32_t>(pitch_);
      reg.resourceToRegister = slot.ptr;
      reg.bufferFormat = NV_ENC_BUFFER_FORMAT_NV12;
      reg.bufferUsage = NV_ENC_INPUT_IMAGE;
      check(api_.nvEncRegisterResource(enc_, &reg), "nvEncRegisterResource");
      registrations_.push_back(reg.registeredResource);
    }
    std::cout << "[OK] Registered Vulkan-exported CUDA device pointers: " << registrations_.size()
              << " pitch=" << pitch_ << " UV offset=" << pitch_ * frameHeight_
              << " bytes=" << vk_.bytes << "\n";

    for (int j = 0; j < (nativeAsync_ ? 4 : 1); ++j) {
      NV_ENC_CREATE_BITSTREAM_BUFFER bs{};
      bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
      check(api_.nvEncCreateBitstreamBuffer(enc_, &bs), "nvEncCreateBitstreamBuffer");
      outputs_.push_back(bs.bitstreamBuffer);
      if (nativeAsync_) {
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        nvRequire(ev != nullptr, "CreateEvent failed");
        NV_ENC_EVENT_PARAMS ep{};
        ep.version = NV_ENC_EVENT_PARAMS_VER;
        ep.completionEvent = ev;
        auto st = api_.nvEncRegisterAsyncEvent(enc_, &ep);
        if (st != NV_ENC_SUCCESS) {
          CloseHandle(ev);
          check(st, "nvEncRegisterAsyncEvent");
        }
        completionEvents_.push_back(ev);
      }
    }
    output_ = outputs_.front();
    NV_RTCHK(cudaEventCreate(&start_));
    NV_RTCHK(cudaEventCreate(&stop_));
  }

  const char* backendName() const override { return "NVENC"; }
  SceneRenderer& scene() override { return vk_.scene; }
  const SceneRenderer& scene() const override { return vk_.scene; }
  VkDevice vkDevice() const override { return vk_.dev; }
  uint32_t queueFamily() const override { return vk_.family; }
  std::mutex* sharedQueueMutex() const override { return vk_.sharedQueueMutex; }
  bool isHevc() const override { return hevc_; }
  bool isPipeline() const override { return vk_.pipeline; }
  size_t copyCount() const override { return vk_.copyCount; }
  int frameWidth() const override { return frameWidth_; }
  int frameHeight() const override { return frameHeight_; }
  int frameRate() const override { return frameRate_; }
  const HevcSps942& hevcSps() const override { return hevcSps_; }

  std::string profile() override {
    std::array<unsigned char, 4096> data{};
    uint32_t used = 0;
    NV_ENC_SEQUENCE_PARAM_PAYLOAD q{};
    q.version = NV_ENC_SEQUENCE_PARAM_PAYLOAD_VER;
    q.spsppsBuffer = data.data();
    q.inBufferSize = static_cast<uint32_t>(data.size());
    q.outSPSPPSPayloadSize = &used;
    check(api_.nvEncGetSequenceParams(enc_, &q), "nvEncGetSequenceParams");
    nvRequire(used <= data.size(), "Invalid sequence header length");
    if (hevc_) {
      hevcSps_ = readHevcSps942(data.data(), used);
      validateHevcSps942(hevcSps_, frameWidth_, frameHeight_, frameRate_);
      return describeHevc942(hevcSps_);
    }
    return spsProfile(data.data(), used);
  }

  bool reconfigureRate(const Quality95& target, const std::string& negotiated) override {
    nvRequire(hevc_ && target.w == frameWidth_ && target.h == frameHeight_, "Invalid in-place rate change");
    auto cfg = savedCfg_;
    auto initParams = savedInit_;
    cfg.rcParams.averageBitRate = target.kbps * 1000;
    cfg.rcParams.maxBitRate = target.kbps * 1000;
    cfg.rcParams.vbvBufferSize = target.kbps * 1000 / target.fps;
    cfg.rcParams.vbvInitialDelay = cfg.rcParams.vbvBufferSize;
    initParams.frameRateNum = target.fps;
    initParams.encodeConfig = &cfg;
    NV_ENC_RECONFIGURE_PARAMS r{};
    r.version = NV_ENC_RECONFIGURE_PARAMS_VER;
    r.reInitEncodeParams = initParams;
    r.resetEncoder = 1;
    r.forceIDR = 1;
    auto result = api_.nvEncReconfigureEncoder(enc_, &r);
    if (result != NV_ENC_SUCCESS) {
      std::cerr << "[QUALITY RECONFIGURE REJECTED] NVENC status=" << result << std::endl;
      r.reInitEncodeParams = savedInit_;
      check(api_.nvEncReconfigureEncoder(enc_, &r), "nvEncReconfigureEncoder");
      nvRequire(profile() == negotiated, "Restored SPS differs from negotiated envelope");
      return false;
    }
    savedCfg_ = cfg;
    savedInit_ = initParams;
    savedInit_.encodeConfig = &savedCfg_;
    frameRate_ = target.fps;
    nvRequire(profile() == negotiated, "Reconfigured SPS differs from negotiated envelope");
    return true;
  }

  void activateDeviceOnCurrentThread() override {
    NV_RTCHK(cudaSetDevice(deviceOrdinal_));
  }

  std::unique_ptr<EncoderThreadGuard> bindEncoderThread() override {
    return std::make_unique<CudaThreadGuard>(encoderContext_);
  }

  bool renderAndQueue(uint64_t frameIndex, int patternFrame, bool skipQueueLock,
                      geocloud::DesktopPreview* preview) override {
    auto& slot = vk_.slots[frameIndex % SLOTS];
    cudaEvent_t a = vk_.pipeline ? slot.start : start_;
    cudaEvent_t b = vk_.pipeline ? slot.stop : stop_;
    vk_.render(slot, patternFrame, skipQueueLock);
    vk_.wait(slot);
    bool previewQueued = false;
    if (preview) previewQueued = preview->queue(slot.mip, slot.stream);
    NV_RTCHK(cudaEventRecord(a, slot.stream));
    NV_RTCHK(convertNV12(slot.surface, slot.ptr, pitch_, frameWidth_, frameHeight_, slot.stream));
    NV_RTCHK(cudaEventRecord(b, slot.stream));
    if (vk_.pipeline) NV_RTCHK(cudaEventRecord(slot.readyEvent, slot.stream));
    return previewQueued;
  }

  void waitFrameReady(uint64_t frameIndex, bool doRender, bool previewQueued,
                      geocloud::DesktopPreview* preview) override {
    if (!doRender) return;
    auto& slot = vk_.slots[frameIndex % SLOTS];
    cudaEvent_t b = vk_.pipeline ? slot.stop : stop_;
    NV_RTCHK(cudaEventSynchronize(vk_.pipeline ? slot.readyEvent : b));
    if (previewQueued && preview) preview->publish();
  }

  rtc::binary encodeFrame(uint64_t frameIndex, uint64_t timestamp,
                          bool doRender, bool forceIdr) override {
    auto& slot = vk_.slots[frameIndex % SLOTS];
    output_ = outputs_[frameIndex % outputs_.size()];
    NV_ENC_MAP_INPUT_RESOURCE map{};
    map.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    map.registeredResource = registrations_[frameIndex % SLOTS];
    check(api_.nvEncMapInputResource(enc_, &map), "nvEncMapInputResource");
    mapped_ = map.mappedResource;

    NV_ENC_PIC_PARAMS pic{};
    pic.version = NV_ENC_PIC_PARAMS_VER;
    pic.inputWidth = frameWidth_;
    pic.inputHeight = frameHeight_;
    pic.inputPitch = static_cast<uint32_t>(pitch_);
    pic.inputBuffer = mapped_;
    pic.bufferFmt = map.mappedBufferFmt;
    pic.outputBitstream = output_;
    if (nativeAsync_) pic.completionEvent = completionEvents_[frameIndex % completionEvents_.size()];
    pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pic.inputTimeStamp = timestamp;
    pic.inputDuration = 1;
    if (forceIdr) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;

    auto status = api_.nvEncEncodePicture(enc_, &pic);
    nvRequire(status != NV_ENC_ERR_NEED_MORE_INPUT, "Unexpected encoder buffering");
    check(status, "nvEncEncodePicture");
    if (nativeAsync_) {
      nvRequire(WaitForSingleObject(completionEvents_[frameIndex % completionEvents_.size()], 10000) == WAIT_OBJECT_0,
                "NVENC completion event timeout");
    }

    NV_ENC_LOCK_BITSTREAM lock{};
    lock.version = NV_ENC_LOCK_BITSTREAM_VER;
    lock.outputBitstream = output_;
    lock.doNotWait = nativeAsync_ ? 1 : 0;
    check(api_.nvEncLockBitstream(enc_, &lock), "nvEncLockBitstream");
    locked_ = true;
    nvRequire(lock.bitstreamSizeInBytes > 0, "Empty encoded packet");
    nvRequire(lock.outputTimeStamp == timestamp, "Unexpected timestamp/reordering");
    rtc::binary packet(lock.bitstreamSizeInBytes);
    std::memcpy(packet.data(), lock.bitstreamBufferPtr, packet.size());
    check(api_.nvEncUnlockBitstream(enc_, output_), "nvEncUnlockBitstream");
    locked_ = false;
    check(api_.nvEncUnmapInputResource(enc_, mapped_), "nvEncUnmapInputResource");
    mapped_ = nullptr;
    if (doRender) vk_.finish(slot);
    return packet;
  }

  double queryPipelineGpuMs(uint64_t frameIndex) override {
    return vk_.pipelineGpuMs(vk_.slots[frameIndex % SLOTS]);
  }

  void renderStartupPreview(geocloud::DesktopPreview& preview) override {
    auto& slot = vk_.slots.front();
    vk_.render(slot, 0);
    vk_.wait(slot);
    const bool queued = preview.queue(slot.mip, slot.stream);
    vk_.finish(slot);
    NV_RTCHK(cudaStreamSynchronize(slot.stream));
    if (queued) preview.publish();
  }

  void drain() override {
    for (auto& slot : vk_.slots) {
      if (slot.stream) NV_RTCHK(cudaStreamSynchronize(slot.stream));
    }
  }

  void finishEos(bool hasFrames) override {
    if (!hasFrames) return;
    NV_ENC_PIC_PARAMS eos{};
    eos.version = NV_ENC_PIC_PARAMS_VER;
    eos.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
    if (nativeAsync_) eos.completionEvent = completionEvents_.front();
    check(api_.nvEncEncodePicture(enc_, &eos), "nvEncEncodePicture(EOS)");
    if (nativeAsync_) {
      nvRequire(WaitForSingleObject(completionEvents_.front(), 10000) == WAIT_OBJECT_0,
                "NVENC EOS timeout");
    }
  }

private:
  void check(NVENCSTATUS s, const char* op) {
    if (s != NV_ENC_SUCCESS) {
      const char* msg = (enc_ && api_.nvEncGetLastErrorString) ? api_.nvEncGetLastErrorString(enc_) : nullptr;
      throw std::runtime_error(std::string(op) + ": NVENC status=" + std::to_string(s) +
                               (msg ? std::string(" | ") + msg : ""));
    }
  }

  bool hevc_ = false;
  HevcSps942 hevcSps_{};
  int frameWidth_ = 0;
  int frameHeight_ = 0;
  int frameRate_ = 0;
  int deviceOrdinal_ = 0;
  NV_ENC_CONFIG savedCfg_{};
  NV_ENC_INITIALIZE_PARAMS savedInit_{};
  HMODULE dll_ = nullptr;
  NV_ENCODE_API_FUNCTION_LIST api_{};
  void* enc_ = nullptr;
  CUcontext encoderContext_ = nullptr;
  Interop vk_;
  size_t pitch_ = 0;
  std::vector<NV_ENC_REGISTERED_PTR> registrations_;
  NV_ENC_INPUT_PTR mapped_ = nullptr;
  NV_ENC_OUTPUT_PTR output_ = nullptr;
  bool nativeAsync_ = false;
  bool locked_ = false;
  std::vector<NV_ENC_OUTPUT_PTR> outputs_;
  std::vector<HANDLE> completionEvents_;
  cudaEvent_t start_ = nullptr;
  cudaEvent_t stop_ = nullptr;
};

} // namespace

std::unique_ptr<IVideoBackend> createNvencBackend() {
  return std::make_unique<NvencVideoBackend>();
}

#endif
