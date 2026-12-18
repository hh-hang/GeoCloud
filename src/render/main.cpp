#include "encoder_session.h"

static bool automaticCodecEnabled(){
  const char* configured=std::getenv("GEOCLOUD_AUTO_CODEC");
  return configured&&std::strcmp(configured,"1")==0;
}

static bool acceptsVideo(const std::string& offer,const WebRtcVideoFormat& format,std::ostream& diagnostics){
  if(format.hevc)return chooseHevc942(offer,format.hevcSps,format.fps,diagnostics).pt>=0;
  return choose941(offer,format.profile,format.width,format.height,format.fps).pt>=0;
}

static WebRtcVideoFormat selectDualVideo(
    const std::string& offer,const WebRtcVideoFormat& preferred,WebRtcVideoFormat& current,
    std::unique_ptr<Encoder>& encoder,Adaptive95& adaptive,int port,
    SceneRenderer& owner,const vsg::ref_ptr<vsg::Node>& prepared,std::mutex& queueMutex){
  struct VideoPreset {int width,height,fps;bool hevc;};
  // Prefer 60 fps for interactive navigation, then prefer HEVC within the same resolution and rate.
  constexpr VideoPreset presets[]={
    {1920,1080,60,true},
    {1280,720,60,true}, {1280,720,60,false},
    {1920,1080,30,true},
    {1280,720,30,true}, {1280,720,30,false}
  };
  auto matchesCurrent=[&](const WebRtcVideoFormat& format){
    return current.hevc==format.hevc&&current.width==format.width&&current.height==format.height&&
           current.fps==format.fps&&encoder->frameRate==format.fps;
  };
  std::ostringstream hevcDiagnostics;
  std::vector<WebRtcVideoFormat> candidates;
  for(const auto& preset:presets){
    if(preset.width>preferred.width||preset.height>preferred.height||preset.fps>preferred.fps)continue;
    WebRtcVideoFormat format;
    format.width=preset.width;
    format.height=preset.height;
    format.fps=preset.fps;
    format.hevc=preset.hevc;
    if(matchesCurrent(format)){
      format=current;
    }else if(preset.hevc){
      // Preflight with the expected stream level. Confirm against the actual NVENC SPS below.
      format.hevcSps=preferred.hevcSps;
      format.hevcSps.level=requiredHevc942(preset.width,preset.height,preset.fps);
      format.hevcSps.width=preset.width;
      format.hevcSps.height=preset.height;
    }else{
      format.profile=preset.fps==60?"42e020":"42e01f";
    }
    if(acceptsVideo(offer,format,hevcDiagnostics))candidates.push_back(std::move(format));
  }
  if(candidates.empty()){
    throw NegotiationError("Browser cannot receive any configured H.265 or H.264 video mode");
  }
  if(matchesCurrent(candidates.front()))return current;

  const auto previous=current;
  const auto previousQuality=adaptive.current;
  const auto ordinal=encoder->deviceOrdinal;
  const auto backendKind=encoder->backendKind;
  const auto sharedAmfCtx=encoder->sharedAmfContext;
  const auto model=encoder->modelPath;
  const auto camera=encoder->cameraState();
  const auto frameBase=encoder->frameBase;
  auto* const tiles=encoder->tiles;
  auto* const globe=encoder->globeScene;
  const auto* const scenePresets=encoder->scenePresets;
  const auto runtimeCatalogLink=encoder->runtimeCatalogLink;
  const int cesiumSlot=encoder->cesiumSlot;
  const bool previewOpen=encoder->desktopPreview&&encoder->desktopPreview->isOpen();
  auto geoDc=std::move(encoder->geoDc);

  std::lock_guard<std::mutex> lock(queueMutex);
  encoder->backend->activateDeviceOnCurrentThread();
  encoder.reset();
  auto create=[&](const Quality95& quality,const WebRtcVideoFormat& format){
    auto next=std::make_unique<Encoder>();
    next->init(ordinal,quality,format.hevcSps.level,model,&owner,prepared,&queueMutex,!format.hevc,backendKind,sharedAmfCtx);
    return next;
  };
  bool selected=false;
  for(const auto& candidate:candidates){
    try{
      Adaptive95 nextQuality(candidate.width,candidate.height,candidate.fps,false);
      nextQuality.current.kbps=5000;
      auto next=create(nextQuality.current,candidate);
      auto actual=next->videoFormat();
      if(!acceptsVideo(offer,actual,hevcDiagnostics)){
        throw NegotiationError("Actual encoder parameters exceed browser capabilities");
      }
      encoder=std::move(next);
      current=std::move(actual);
      adaptive=std::move(nextQuality);
      selected=true;
      break;
    }catch(const std::exception& failure){
      std::cerr<<"[AUTO CODEC] ws="<<port<<" codec="<<(candidate.hevc?"h265":"h264")
               <<" size="<<candidate.width<<"x"<<candidate.height<<" fps="<<candidate.fps
               <<" unavailable: "<<failure.what()<<std::endl;
    }
  }
  if(!selected){
    encoder=create(previousQuality,previous);
    current=encoder->videoFormat();
  }

  encoder->frameBase=frameBase;
  encoder->tiles=tiles;
  encoder->globeScene=globe;
  encoder->scenePresets=scenePresets;
  encoder->runtimeCatalogLink=runtimeCatalogLink;
  encoder->cesiumSlot=cesiumSlot;
  encoder->geoDc=std::move(geoDc);
  if(encoder->geoDc&&encoder->geoDc->globeControls){
    encoder->geoDc->globe.resize(current.width,current.height,45);
    encoder->geoDc->syncScene(encoder->scene());
    encoder->scene().setClipRange(1.0,2.5e8);
  }else{
    encoder->cameraJob({{"operation","camera-set"},{"camera",camera}});
  }
  if(previewOpen){
    try{
      encoder->desktopPreview=std::make_unique<geocloud::DesktopPreview>(current.width,current.height,port);
    }catch(const std::exception& previewError){
      std::cerr<<"[DESKTOP PREVIEW] unavailable: "<<previewError.what()<<std::endl;
    }
  }
  if(!selected)throw NegotiationError("Could not initialize a browser-compatible video mode");
  std::cout<<"[AUTO CODEC] ws="<<port<<" codec="<<(current.hevc?"h265":"h264")
           <<" size="<<current.width<<"x"<<current.height<<" fps="<<current.fps<<std::endl;
  return current;
}

static bool runDualSessions(GpuRenderEngine& engine,const SessionNetwork& network,
                            int portA,int portB,std::unique_ptr<Encoder>& encA,std::unique_ptr<Encoder>& encB,
                            const vsg::ref_ptr<vsg::Node>& preparedA,const vsg::ref_ptr<vsg::Node>& preparedB,
                            bool globeMode){
  const char* logPrefix=globeMode?"[GLOBE LIVE] ":"[P0 WEBRTC] ";
  auto& queueMutex=engine.scenes->queueMutex();
  const auto formatA=encA->videoFormat();
  const auto formatB=encB->videoFormat();
  const bool selectAutomatically=automaticCodecEnabled()&&formatA.hevc&&formatB.hevc;
  const char* tokenA=std::getenv("GEOCLOUD_TOKEN_A");
  if(!tokenA)tokenA=globeMode?"globe-token-A":"p0-token-A";
  const char* tokenB=std::getenv("GEOCLOUD_TOKEN_B");
  if(!tokenB)tokenB=globeMode?"globe-token-B":"p0-token-B";
  const int warm=std::getenv("GEOCLOUD_WARM_SECONDS")?std::stoi(std::getenv("GEOCLOUD_WARM_SECONDS")):120;

  rtc::InitLogger(rtc::LogLevel::Warning);
  std::atomic<int> failures{0};
  std::mutex sessionStartupMutex;
  auto runOne=[&](std::unique_ptr<Encoder>& encoder,const vsg::ref_ptr<vsg::Node>& prepared,
                  int port,int udpBegin,int udpEnd,const WebRtcVideoFormat& preferred,
                  const std::string& token,const char* label){
    auto format=preferred;
    // 协商包络内档位；P0 起始目标保持 5000 kbps。
    Adaptive95 adaptive(format.width,format.height,format.fps,false);
    std::wstring ctrl;
    if(label[0]=='A'){ if(const wchar_t* p=_wgetenv(L"GEOCLOUD_CTRL_A")) ctrl=p; }
    else if(const wchar_t* p=_wgetenv(L"GEOCLOUD_CTRL_B")) ctrl=p;
    encoder->runtimeCatalogLink = ctrl.empty() ? std::string() : std::filesystem::path(ctrl + L".runtime-catalog").u8string();
    uint64_t generation=0;
    auto* const bootstrapGlobe = encoder->globeScene;
    const int bootstrapSlot = encoder->cesiumSlot;
    // 浏览器刷新会关掉信令；排空后回到 waiting，不要直接结束这一路。
    while(!serviceStopRequested()){
      try{
        if (encoder && !encoder->sceneId.empty()) {
          encoder->backend->activateDeviceOnCurrentThread();
          encoder->replaceScene(bootstrapGlobe, bootstrapSlot, prepared, "");
          encoder->ownedGlobe.reset();
          encoder->sceneId.clear();
          encoder->sceneRevision.clear();
        }
        std::unique_lock startupLock(sessionStartupMutex);
        WebRtcSession session(static_cast<uint16_t>(port),network.address,format.profile,format.width,format.height,
                              format.fps,warm,generation,format.hevc,format.hevcSps,token,std::wstring(),udpBegin,udpEnd,ctrl);
        std::cout<<logPrefix<<label<<" waiting connect ws="<<network.address<<":"<<port;
        if(!globeMode)std::cout<<" udp="<<udpBegin<<"-"<<udpEnd;
        std::cout<<" generation="<<generation<<std::endl;
        startupLock.unlock();
        if(encoder){
          encoder->pendingTilesetAdds.clear();
          encoder->envSettings = {};
          encoder->scene().setAtmosphereSettings(encoder->envSettings);
          if(auto* vector=encoder->vectorView()) vector->set(true,true);
          if(auto* globe=encoder->liveGlobe()) globe->resetTilesets(encoder->cesiumSlot);
        }
        if(selectAutomatically){
          session.connect([&](const std::string& offer){
            return selectDualVideo(offer,preferred,format,encoder,adaptive,port,
                                   engine.deviceHolder,prepared,queueMutex);
          });
        }else session.connect();
        auto& e=*encoder;
        std::cout<<(std::string(logPrefix)+label+" streaming\n")<<std::flush;
        if(globeMode&&e.geoDc&&e.geoDc->globeControls){
          e.geoDc->globe.resetToOverview();
          e.geoDc->syncScene(e.scene());
        }
        SceneJobs jobs(generation,ctrl); LinkCounts95 link; auto origin=Clock::now();
        adaptive.resetSamples(seconds95());
        if(!globeMode){
          std::cout<<logPrefix<<label<<" streaming pid="<<engine.info.pid<<" deviceGeneration="<<engine.info.deviceGeneration
                   <<" ctrl="<<(ctrl.empty()?"(none)":"set")<<" generation="<<generation<<"\n";
        }
        // P0 共享 VkDevice：仅暴露同分辨率档位（码率/FPS）。
        auto emitQuality=[&](Adaptive95& a){return qualityJson95(a,e.hevc,true);};
        // 播种 quality-state，对端就绪即可启用 Web 控件。
        session.qualityState(emitQuality(adaptive));
        while(!session.stopping()){
          auto d=e.runService(session,jobs,adaptive,origin,link);
          if(!d) break;
          const bool samePixels=d->quality.w==e.frameWidth && d->quality.h==e.frameHeight;
          if(samePixels){
            if(e.reconfigureRate(d->quality,format.profile)){
              adaptive.commit(d->quality,seconds95());
              session.qualityState(emitQuality(adaptive));
              if(!globeMode)std::cout<<"[QUALITY APPLIED] "<<emitQuality(adaptive).dump()<<" session="<<label<<" reason="<<d->reason<<"\n";
              if(d->job) jobs.finish("succeeded",{},{{"qualityState",emitQuality(adaptive)}});
            }else{
              adaptive.mode(false,seconds95());
              session.qualityState(emitQuality(adaptive));
              if(d->job) jobs.finish("failed",std::string(e.backendName())+" rate reconfiguration rejected",{{"qualityState",emitQuality(adaptive)}});
            }
          }else{
            if(!globeMode)std::cout<<logPrefix<<label<<" rejected resolution change (shared-device P0)\n";
            adaptive.mode(false,seconds95());
            session.qualityState(emitQuality(adaptive));
            if(d->job) jobs.finish("failed","Resolution change not supported on shared-device P0",{{"qualityState",emitQuality(adaptive)}});
          }
        }
        e.finishService();
        std::cout<<logPrefix<<label<<" drained sent="<<session.sentCount()<<" generation="<<generation<<"\n";
      }catch(const WarmExpired&){
        std::cout<<logPrefix<<label<<" warm expired (no browser) — init path OK\n";
        break;
      }catch(const ServiceStopped&){
        break;
      }catch(const std::exception& ex){
        const std::string msg=ex.what();
        if(encoder)encoder->finishService();
        if(msg.find("No browser connected")!=std::string::npos){
          std::cout<<logPrefix<<label<<" no browser within warm window — init path OK\n";
          break;
        }
        if(dynamic_cast<const NegotiationError*>(&ex) ||
           msg.find("Browser signaling disconnected")!=std::string::npos ||
           msg.find("Peer connection failed")!=std::string::npos ||
           msg.find("Client heartbeat timeout")!=std::string::npos){
          std::cout<<logPrefix<<label<<" session end "<<msg<<" — will wait reconnect\n";
        }else{
          std::cerr<<logPrefix<<label<<" ERROR "<<ex.what()<<"\n";
          failures.fetch_add(1);
          break;
        }
      }
      if(serviceStopRequested()||warm==0) break;
      ++generation;
      std::cout<<logPrefix<<label<<" reconnect arm generation="<<generation<<"\n";
    }
  };

  std::thread tA([&]{ runOne(encA,preparedA,portA,network.udpBase,network.udpBase+99,formatA,tokenA,"A"); });
  std::thread tB([&]{ runOne(encB,preparedB,portB,network.udpBase+100,network.udpBase+199,formatB,tokenB,"B"); });
  tA.join(); tB.join();
  engine.detachSession("webrtc-A");
  engine.detachSession("webrtc-B");
  return failures.load()==0;
}

static void configureDualVideoSize() {
  W=1280;H=720;FPS=30;SLOTS=1;
  if(std::getenv("GEOCLOUD_WIDTH"))W=std::stoi(std::getenv("GEOCLOUD_WIDTH"));
  if(std::getenv("GEOCLOUD_HEIGHT"))H=std::stoi(std::getenv("GEOCLOUD_HEIGHT"));
  if(std::getenv("GEOCLOUD_WORKER_FPS"))FPS=std::stoi(std::getenv("GEOCLOUD_WORKER_FPS"));
  require((W==1280&&H==720)||(W==1920&&H==1080),"Unsupported resolution");
  require(FPS==30||FPS==60,"Unsupported FPS");
}

static std::pair<std::unique_ptr<Encoder>, std::unique_ptr<Encoder>> createDualEncoders(
    GpuRenderEngine& engine, int ordinal, const std::string& model,
    const vsg::ref_ptr<vsg::Node>& preparedA, const vsg::ref_ptr<vsg::Node>& preparedB) {
  const Quality95 quality{"fixed", W, H, FPS, 5000};
  const int levelCeiling = requiredHevc942(W, H, FPS);
  auto& queueMutex = engine.scenes->queueMutex();
  auto encA = std::make_unique<Encoder>();
  encA->init(ordinal, quality, levelCeiling, model, &engine.deviceHolder, preparedA, &queueMutex,
             false, engine.info.videoBackend, engine.amfContext);
  auto encB = std::make_unique<Encoder>();
  encB->init(ordinal, quality, levelCeiling, model, &engine.deviceHolder, preparedB, &queueMutex,
             false, engine.info.videoBackend, engine.amfContext);
  require(encA->vkDevice() == encB->vkDevice(), "Encoder sessions must share VkDevice");
  return {std::move(encA), std::move(encB)};
}

static int runP0DualWebrtc(int ordinal,int portA,int portB,const std::string& model,const char* tilesetPath=nullptr){
  const SessionNetwork network;
  std::cout<<"===== geocloud_server P0 dual-webrtc (shared VkDevice)"<<(tilesetPath?" + P1 tiles":"")<<" =====\n";
  if(tilesetPath)std::cout<<"[P1 TILESET] local tileset parser + Draco expand\n";
  configureDualVideoSize();
  // 自适应分辨率重建进程全局；双会话 P0 保持固定画质。
  SetEnvironmentVariableA("GEOCLOUD_ADAPTIVE_BITRATE","0");
  if(!std::getenv("GEOCLOUD_WORKER_CODEC"))SetEnvironmentVariableA("GEOCLOUD_WORKER_CODEC","h265");
  if(!std::getenv("GEOCLOUD_OFFER_MODE"))SetEnvironmentVariableA("GEOCLOUD_OFFER_MODE","client");
  if(!std::getenv("GEOCLOUD_H264_POLICY"))SetEnvironmentVariableA("GEOCLOUD_H264_POLICY","strict");
  if(!std::getenv("GEOCLOUD_INTEROP_MODE"))SetEnvironmentVariableA("GEOCLOUD_INTEROP_MODE","direct");
  if(!std::getenv("GEOCLOUD_EXECUTION"))SetEnvironmentVariableA("GEOCLOUD_EXECUTION","pipeline");
  if(!std::getenv("GEOCLOUD_MAX_INFLIGHT"))SetEnvironmentVariableA("GEOCLOUD_MAX_INFLIGHT","1");
  if(!std::getenv("GEOCLOUD_NVENC_MODE"))SetEnvironmentVariableA("GEOCLOUD_NVENC_MODE","sync");

  GpuRenderEngine engine;
  engine.start(model,ordinal);
  std::unique_ptr<cache::TileContentCache> tileCache;
  std::unique_ptr<demand::TileDemandHub> demandHub;
  std::unique_ptr<tileset::TilesetSession> tileA, tileB;
  vsg::ref_ptr<vsg::Node> preparedA, preparedB;
  if(tilesetPath){
    recordPerf98("scenario_start", {{"mode","dual-webrtc-tiles"},{"tileset",tilesetPath},{"width",W},{"height",H},{"targetFps",FPS}});
    tileCache=std::make_unique<cache::TileContentCache>(*engine.scenes, engine.info.deviceGeneration);
    demandHub=std::make_unique<demand::TileDemandHub>();
    std::cout<<"[DEMAND MERGE] "<<(demandHub->enabled()?"enabled":"disabled")<<" (GEOCLOUD_DEMAND_MERGE)\n";
    // 西南/东北眼点 + 视锥/距离门 → 共享缓存下独立需求。
    tileset::ViewParams viewA; viewA.eye={-250,-430,80}; viewA.forward={0.55,0.83,-0.08}; viewA.widthPx=W; viewA.heightPx=H; viewA.vfovDeg=45; viewA.sseThreshold=16; viewA.maxInterestDistance=320;
    tileset::ViewParams viewB=viewA; viewB.eye={220,410,80}; viewB.forward={-0.55,-0.83,-0.08};
    tileA=std::make_unique<tileset::TilesetSession>(tileset::TilesetSession::create(tilesetPath,*tileCache,"webrtc-A",viewA));
    tileB=std::make_unique<tileset::TilesetSession>(tileset::TilesetSession::create(tilesetPath,*tileCache,"webrtc-B",viewB));
    tileA->maxLoadsPerRefresh=6; tileB->maxLoadsPerRefresh=6;
    tileA->demandHub=demandHub.get(); tileB->demandHub=demandHub.get();
    tileA->refresh(); tileB->refresh();
    recordPerf98("tile_cache_stats", perf::tileCacheMetrics("dual-webrtc-initial", tileCache->stats()));
    require(tileA->root->children.size()>0,"session A mounted zero tiles");
    require(tileB->root->children.size()>0,"session B mounted zero tiles");
    preparedA=tileA->node(); preparedB=tileB->node();
    std::cout<<"[P1 TILE WEBRTC] A children="<<tileA->root->children.size()
    <<" B children="<<tileB->root->children.size()
    <<" cacheHits="<<tileCache->stats().hits<<" misses="<<tileCache->stats().misses<<"\n";
  }else{
    recordPerf98("scenario_start", {{"mode","dual-webrtc-glb"},{"model",model},{"width",W},{"height",H},{"targetFps",FPS}});
    auto hA=engine.attachSharedGlb("webrtc-A");
    auto hB=engine.attachSharedGlb("webrtc-B");
    require(hA.root.get()==hB.root.get(),"shared root mismatch");
    preparedA=hA.root; preparedB=hB.root;
  }
  auto [encA, encB] = createDualEncoders(engine, ordinal, tilesetPath ? std::string() : model, preparedA, preparedB);
  if(tileA) encA->tiles=tileA.get();
  if(tileB) encB->tiles=tileB.get();
  if(tileA&&tileB){
    // VSG 轨道架保持 tileset 空间（非重挂 bbox）。交叉漫游仅可选压测。
    const auto& va=tileA->view; const auto& vb=tileB->view;
    auto lookPt=[](const tileset::ViewParams& v){
      return vsg::dvec3{v.eye.x+v.forward.x*180.0, v.eye.y+v.forward.y*180.0, v.eye.z+v.forward.z*180.0};
    };
    const auto targetA=lookPt(va); const auto targetB=lookPt(vb);
    encA->scene().setEyeTarget({va.eye.x,va.eye.y,va.eye.z}, targetA);
    encB->scene().setEyeTarget({vb.eye.x,vb.eye.y,vb.eye.z}, targetB);
    const bool autoTravel=[&]{
      if(const char* v=std::getenv("GEOCLOUD_AUTO_TRAVEL"); v&&*v){
        std::string s(v); for(auto& c:s) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s=="1"||s=="true"||s=="yes"||s=="on";
      }
      return false;
    }();
    if(autoTravel){
      encA->scene().setTravelTarget(targetB);
      encB->scene().setTravelTarget(targetA);
      std::cout<<"[AUTO TRAVEL] enabled cross SW<->NE look targets (stress tool)\n";
    }else{
      std::cout<<"[AUTO TRAVEL] disabled (GEOCLOUD_AUTO_TRAVEL=0)\n";
    }
    std::cout<<"[LIVE TILE VIEW] seeded tileset-space cameras\n";
  }else{
    encA->scene().yaw=0.7; encA->scene().elevation=0.45; encA->scene().updateCamera();
    encB->scene().yaw=2.2; encB->scene().elevation=0.35; encB->scene().updateCamera();
  }
  std::cout<<"[P0 WEBRTC] deviceA="<<encA->vkDevice()<<" deviceB="<<encB->vkDevice()
  <<" eyeA=("<<encA->scene().look->eye.x<<","<<encA->scene().look->eye.y<<","<<encA->scene().look->eye.z<<")"
  <<" eyeB=("<<encB->scene().look->eye.x<<","<<encB->scene().look->eye.y<<","<<encB->scene().look->eye.z<<")\n";

  if(!runDualSessions(engine,network,portA,portB,encA,encB,preparedA,preparedB,false)) return 2;
  std::cout<<"[P0 WEBRTC] PASS dual independent "<<encA->backendName()<<"/WebRTC on one VkDevice\n";
  return 0;
}

// B5 杀开关：共享 VkDevice 双路 WebRTC + 离线 globe+DEM 网格（默认关）。
int runP0GlobeLive(int portA,int portB){
  const SessionNetwork network;
  const int ordinal=configuredGpuDevice();
  std::cout<<"===== geocloud_server P0 globe-live dual-webrtc (shared VkDevice + ellipsoid) =====\n";
  configureDualVideoSize();
  // CRT getenv 看不到 SetEnvironmentVariableA — offer/codec 默认用 _putenv_s。
  auto putEnv=[&](const char* k,const char* v){
    if(!std::getenv(k)||!*std::getenv(k)) _putenv_s(k,v);
  };
  _putenv_s("GEOCLOUD_ADAPTIVE_BITRATE","0");
  putEnv("GEOCLOUD_WORKER_CODEC","h265");
  putEnv("GEOCLOUD_OFFER_MODE","client");
  putEnv("GEOCLOUD_H264_POLICY","strict");
  putEnv("GEOCLOUD_INTEROP_MODE","direct");
  putEnv("GEOCLOUD_EXECUTION","pipeline");
  putEnv("GEOCLOUD_MAX_INFLIGHT","1");
  putEnv("GEOCLOUD_NVENC_MODE","sync");
  const char* rawPresets = std::getenv("GEOCLOUD_SCENE_PRESETS");
  const Json scenePresets = rawPresets ? Json::parse(rawPresets) : Json();
  if (!scenePresets.is_null()) std::cout << "[SCENE SHARING] independent" << std::endl;
  GlobeLiveScene scene;
  scene.origin.setFromLonLatHeight({scene.lonC, scene.latC, 0.0});
  auto options=liveGlobeOptions(scene.origin);
  scene.cesium=geocloud::CesiumGlobe::open(options);
  auto parentA=vsg::Group::create();
  auto parentB=vsg::Group::create();
  parentA->addChild(scene.cesium->root(0));
  parentB->addChild(scene.cesium->root(1));
  scene.dynamicVectors[0] = vsg::Group::create();
  scene.dynamicVectors[1] = vsg::Group::create();
  parentA->addChild(scene.dynamicVectors[0]);
  parentB->addChild(scene.dynamicVectors[1]);
  scene.root=parentA;
  scene.rootB=parentB;
  scene.imageryDraped=scene.cesium->hasImagery();
  scene.gpuImagery=scene.imageryDraped;
  scene.tilesetFused=!options.fusedTileset.empty();
  scene.tilesetPath=options.fusedTileset;
  std::cout<<"[GLOBE LIVE] cesium-native view groups on one tileset thread\n";
  std::cout<<"[GLOBE LIVE] tiles="<<scene.tileCount<<" tris="<<scene.triCount
  <<" dem="<<(scene.demDeformed?"yes":"no")
  <<" imagery="<<(scene.imageryDraped?"yes":"no")
  <<" gpu="<<(scene.gpuImagery?"yes":"no")
  <<" lon="<<scene.lonC<<" lat="<<scene.latC<<"\n";

  const char* bootstrap=std::getenv("GEOCLOUD_MODEL")?std::getenv("GEOCLOUD_MODEL"):"";
  GpuRenderEngine engine;
  engine.start(bootstrap,ordinal);
  // E6 可选：GEOCLOUD_VECTOR=1 挂载 GeoJSON/OGR 矢量（链 FreeType 时可标注）。
  {
    const char* vec=std::getenv("GEOCLOUD_VECTOR");
    const bool wantVec=vec&&(*vec=='1'||*vec=='y'||*vec=='Y'||*vec=='t'||*vec=='T');
    if(wantVec){
      const char* vp=std::getenv("GEOCLOUD_VECTOR_PATH");
      std::string vpath=vp&&*vp?vp:"";
      if(fuseVectorsIntoGlobeScene(scene, vpath)){
        std::cout<<"[GLOBE LIVE] fused vector features="<<scene.vectorFeatures
        <<" labels="<<scene.vectorLabels<<"\n";
      }else{
        std::cout<<"[GLOBE LIVE] vector fuse skipped/failed\n";
      }
    }
  }
  recordPerf98("scenario_start", {{"mode","globe-live"},{"dem",scene.demDeformed?1:0},{"imagery",scene.imageryDraped?1:0},{"fused",scene.tilesetFused?1:0},{"tiles",(int)scene.tileCount},{"tris",(int)scene.triCount},{"width",W},{"height",H},{"targetFps",FPS}});
  // 双保险 LIVE_TILES：独立 prepared root（共享 DEM/矢量；每会话 tileset Group）。
  auto preparedA=scene.root;
  auto preparedB=scene.rootB?scene.rootB:scene.root;
  auto [encA, encB] = createDualEncoders(engine, ordinal, {}, preparedA, preparedB);
  encA->globeScene=&scene;
  encB->globeScene=&scene;
  encA->cesiumSlot=scene.cesium?0:-1;
  encB->cesiumSlot=scene.cesium?1:-1;
  // D1：将 geo DataChannel 相机绑到 DEM/地球原点（相机相对 LookAt）。
  initGlobeView(*encA->geoDc, encA->scene(), scene, preparedA, W, H, scene.lonC, encA->cesiumSlot);
  initGlobeView(*encB->geoDc, encB->scene(), scene, preparedB, W, H, scene.lonC-15.0, encB->cesiumSlot);
  if (!scenePresets.is_null()) {
    encA->scenePresets = &scenePresets;
    encB->scenePresets = &scenePresets;
  }
  if(scene.cesium&&encA->geoDc)
    scene.cesium->setView(0, geocloud::cesiumPoseFromSnapshot(encA->geoDc->cameraFrame(0, W, H)));
  if(scene.cesium&&encB->geoDc)
    scene.cesium->setView(1, geocloud::cesiumPoseFromSnapshot(encB->geoDc->cameraFrame(0, W, H)));
  std::cout<<"[GLOBE LIVE] CesiumJS ScreenSpaceCameraController enabled origin=("<<scene.lonC<<","<<scene.latC<<")\n";
  const bool eyesDiffer=
  (encA->scene().look->eye.x!=encB->scene().look->eye.x)||
  (encA->scene().look->eye.y!=encB->scene().look->eye.y)||
  (encA->scene().look->eye.z!=encB->scene().look->eye.z);
  require(eyesDiffer,"globe-live sessions must have independent eyes");
  std::cout<<"[GLOBE LIVE] device shared; eyeA=("<<encA->scene().look->eye.x<<","<<encA->scene().look->eye.y<<","<<encA->scene().look->eye.z<<")"
  <<" eyeB=("<<encB->scene().look->eye.x<<","<<encB->scene().look->eye.y<<","<<encB->scene().look->eye.z<<")\n";

  if(const char* preview=std::getenv("GEOCLOUD_DESKTOP_PREVIEW"); preview&&std::strcmp(preview,"1")==0){
    try{
      encA->desktopPreview=std::make_unique<geocloud::DesktopPreview>(W,H,portA);
    }catch(const std::exception& e){
      std::cerr<<"[DESKTOP PREVIEW] unavailable: "<<e.what()<<'\n';
    }
    if(encA->desktopPreview){
      // Wait for the globe geometry so the preview can start independently of imagery.
      const auto until=Clock::now()+std::chrono::milliseconds(1200);
      while(Clock::now()<until&&!serviceStopRequested()){
        if(encA->desktopPreview->isOpen()&&scene.cesium->revision(0) > 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      if(encA->desktopPreview->isOpen()&&!serviceStopRequested()){
        const auto update=scene.cesium->syncSlot(0,*encA->scene().viewer);
        encA->cesiumRevision=update.revision;
        if(encA->geoDc) encA->geoDc->tilesetAabbs=scene.cesium->pickBounds(0);
        encA->backend->renderStartupPreview(*encA->desktopPreview);
      }
    }
  }

  const bool sessionsOk=runDualSessions(engine,network,portA,portB,encA,encB,preparedA,preparedB,true);
  if(scene.cesium) scene.cesium->stopCompile();
  if(!sessionsOk) return 2;
  std::cout<<"[GLOBE LIVE] PASS dual WebRTC on shared VkDevice tiles="<<scene.tileCount
  <<" tris="<<scene.triCount<<" dem="<<(scene.demDeformed?"yes":"no")
  <<" imagery="<<(scene.imageryDraped?"yes":"no")<<"\n";
  return 0;
}

static int runP1TilesSmoke(const char* tilesetPath){
  std::cout<<"===== geocloud_server P1 local tileset smoke =====\n";
  std::cout<<"[P1 TILESET] local tileset parser + Draco expand\n";
  const char* bootstrapEnv=std::getenv("GEOCLOUD_MODEL");
  std::string bootstrap=bootstrapEnv&&*bootstrapEnv?bootstrapEnv:"assets/demo/models/geo_demo.glb";
  GpuRenderEngine engine;
  engine.start(bootstrap);
  cache::TileContentCache cache(*engine.scenes, engine.info.deviceGeneration);

  // 夹具：共享近原点眼点。运营：西南/东北视锥 → 分化 LOD。
  const bool operatorTiles=std::string(tilesetPath).find("tileset_demo")==std::string::npos;
  tileset::ViewParams viewA; viewA.heightPx=720; viewA.widthPx=1280; viewA.vfovDeg=45; viewA.sseThreshold=16;
  tileset::ViewParams viewB=viewA;
  if(operatorTiles){
    viewA.eye={-250,-430,80}; viewA.forward={0.55,0.83,-0.08}; viewA.maxInterestDistance=320;
    viewB.eye={220,410,80}; viewB.forward={-0.55,-0.83,-0.08}; viewB.maxInterestDistance=320;
  }else{
    viewA.eye={0,-120,120}; viewA.forward={0,1,-0.35};
    viewB.eye={80,-80,110}; viewB.forward={-0.35,1,-0.25};
  }
  auto sessA=tileset::TilesetSession::create(tilesetPath, cache, "session-A", viewA);
  auto sessB=tileset::TilesetSession::create(tilesetPath, cache, "session-B", viewB);
  sessA.maxLoadsPerRefresh=6; sessB.maxLoadsPerRefresh=6;
  sessA.refresh(); sessB.refresh();
  auto st=cache.stats();
  recordPerf98("tile_cache_stats", perf::tileCacheMetrics("p1-tiles-smoke", st));
  std::cout<<"[P1 CACHE STATS] hits="<<st.hits<<" misses="<<st.misses<<" residents="<<st.residents<<"\n";
  require(sessA.root->children.size()>0, "session A mounted zero tiles");
  require(sessB.root->children.size()>0, "session B mounted zero tiles");

  auto boundsOf=[](vsg::ref_ptr<vsg::Node> n){
    vsg::ComputeBounds b; n->accept(b); return b.bounds;
  };
  auto ba=boundsOf(sessA.node()), bb=boundsOf(sessB.node());
  require(ba.valid()&&bb.valid(), "mounted tile bounds invalid");
  auto mid=[&](const vsg::dbox& b){return (b.min+b.max)*0.5;};
  auto ca=mid(ba), cb=mid(bb);
  std::cout<<"[P1 TILE BOUNDS] A children="<<sessA.root->children.size()
  <<" center=("<<ca.x<<","<<ca.y<<","<<ca.z<<")"
  <<" B children="<<sessB.root->children.size()
  <<" center=("<<cb.x<<","<<cb.y<<","<<cb.z<<")\n";

  // 独立 LOD 证据：眼点局部兴趣下挂载 URI 集应不同。
  if(operatorTiles){
    std::unordered_set<std::string> ua, ub;
    for(auto& kv:sessA.mounted)ua.insert(kv.first);
    for(auto& kv:sessB.mounted)ub.insert(kv.first);
    bool diverge=false;
    for(auto& u:ua)if(!ub.count(u)){diverge=true;break;}
    if(!diverge)for(auto& u:ub)if(!ua.count(u)){diverge=true;break;}
    std::cout<<"[P1 LOD DIVERGE] mountedKeysA="<<ua.size()<<" mountedKeysB="<<ub.size()
    <<" diverge="<<(diverge?"yes":"no")<<"\n";
    require(diverge, "operator dual sessions mounted identical URI sets (expected frustum diverge)");
  }

  std::cout<<"[P1 TILES] PASS select/load/mount smoke"
  <<" A="<<sessA.root->children.size()<<" B="<<sessB.root->children.size()
  <<" cacheHits="<<st.hits<<"\n";
  cache.releaseSession("session-A");
  cache.releaseSession("session-B");
  return 0;
}

int main(int argc,char** argv){try{
    if(argc>=2 && (std::string(argv[1])=="--dual-share-smoke" || std::string(argv[1])=="--p0-dual-share")){
      const char* model=argc>=3?argv[2]:(std::getenv("GEOCLOUD_MODEL")?std::getenv("GEOCLOUD_MODEL"):"assets/demo/models/geo_demo.glb");
      return runP0DualShareSmoke(model);
    }
    if(argc>=2 && (std::string(argv[1])=="--globe-smoke" || std::string(argv[1])=="--p0-globe-smoke")){
      return runP0GlobeSmoke();
    }
    if(argc>=2 && (std::string(argv[1])=="--globe-fuse-smoke" || std::string(argv[1])=="--p0-globe-fuse-smoke")){
      const char* tiles=argc>=3?argv[2]:nullptr;
      return runP0GlobeFuseSmoke(tiles);
    }
    if(argc>=2 && std::string(argv[1])=="--p1-tiles"){
      require(argc>=3,"Usage: geocloud_server --p1-tiles <tileset.json>");
      return runP1TilesSmoke(argv[2]);
    }
    auto ensureLocalSupervisor=[&]{
      if(!_wgetenv(L"GEOCLOUD_SUPERVISOR_PID")){
        wchar_t pidBuf[32]; _snwprintf_s(pidBuf,_TRUNCATE,L"%lu",GetCurrentProcessId());
        SetEnvironmentVariableW(L"GEOCLOUD_SUPERVISOR_PID",pidBuf);
      }
      if(!_wgetenv(L"GEOCLOUD_STOP_FILE")){
        wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH,tmp);
        std::wstring stop=std::wstring(tmp)+L"geocloud_server_globe_live.stop";
        DeleteFileW(stop.c_str());
        SetEnvironmentVariableW(L"GEOCLOUD_STOP_FILE",stop.c_str());
      }
    };
    if(argc>=2 && (std::string(argv[1])=="--globe-live" || std::string(argv[1])=="--p0-globe-live")){
      require(argc>=4,"Usage: geocloud_server --p0-globe-live <portA> <portB>");
      ensureLocalSupervisor();
      return runP0GlobeLive(std::stoi(argv[2]),std::stoi(argv[3]));
    }
    if(argc>=2 && std::string(argv[1])=="--p1-tiles-webrtc"){
      require(argc>=5,"Usage: geocloud_server --p1-tiles-webrtc <portA> <portB> <tileset.json>");
      ensureLocalSupervisor();
      const char* bootstrap=std::getenv("GEOCLOUD_MODEL")?std::getenv("GEOCLOUD_MODEL"):"assets/demo/models/geo_demo.glb";
      return runP0DualWebrtc(configuredGpuDevice(),std::stoi(argv[2]),std::stoi(argv[3]),bootstrap,argv[4]);
    }
    if(argc!=7)throw std::runtime_error("Usage: geocloud_server ... | --p0-globe-smoke | --p0-globe-fuse-smoke [tileset.json] | --p0-globe-live <portA> <portB> | --p1-tiles <tileset.json> | --p1-tiles-webrtc <portA> <portB> <tileset.json>");
    require(_wgetenv(L"GEOCLOUD_STOP_FILE")!=nullptr&&_wgetenv(L"GEOCLOUD_SUPERVISOR_PID")!=nullptr,"Start via service supervisor");if(serviceStopRequested())throw ServiceStopped();
    W=std::stoi(argv[2]);H=std::stoi(argv[3]);FPS=std::stoi(argv[4]);SLOTS=std::stoi(argv[5]);int port=std::stoi(argv[6]);
    require((W==1280&&H==720)||(W==1920&&H==1080),"Unsupported resolution");require(FPS==30||FPS==60,"Unsupported FPS");require(SLOTS==1||SLOTS==3,"Slots must be 1 or 3");require(port>0&&port<=65535,"Invalid WebSocket port");
    rtc::InitLogger(rtc::LogLevel::Warning);
    {
      const int maxW=W,maxH=H,maxFps=FPS,ordinal=std::stoi(argv[1]);
      const bool hevcRequested=!std::getenv("GEOCLOUD_WORKER_CODEC")||std::string(std::getenv("GEOCLOUD_WORKER_CODEC"))=="h265";
      Adaptive95 adaptive(W,H,FPS,hevcRequested&&std::getenv("GEOCLOUD_ADAPTIVE_BITRATE")&&std::string(std::getenv("GEOCLOUD_ADAPTIVE_BITRATE"))=="1");
      if(!hevcRequested)adaptive.current={"fixed",W,H,FPS,5000};
      const int levelCeiling=requiredHevc942(W,H,FPS);
      auto e=std::make_unique<Encoder>();e->init(ordinal,adaptive.current,levelCeiling,std::getenv("GEOCLOUD_MODEL")?std::getenv("GEOCLOUD_MODEL"):"");
      const auto profile=e->profile();const auto envelopeSps=e->hevcSps;
      std::cout<<"[OK] "<<e->backendName()<<(e->hevc?" HEVC SPS ":" SPS profile-level-id=")<<profile<<std::endl;
      const int warm=std::getenv("GEOCLOUD_WARM_SECONDS")?std::stoi(std::getenv("GEOCLOUD_WARM_SECONDS")):60;
      require(warm>=0&&warm<=120,"Invalid warm timeout");uint64_t generation=0;
      while(!serviceStopRequested()){
        try{
          // 初始实际 SPS 定义本 worker 生命周期上限。
          // 重连仍协商同一包络，即使当前画质更低。
          WebRtcSession session(static_cast<uint16_t>(port),"127.0.0.1",profile,maxW,maxH,maxFps,generation?warm:120,generation,e->hevc,envelopeSps);
          session.connect();SceneJobs jobs(generation);LinkCounts95 link;auto linkOrigin=Clock::now();adaptive.resetSamples(seconds95());
          while(!session.stopping()){
            auto d=e->runService(session,jobs,adaptive,linkOrigin,link);if(!d)break;
            const auto previous=adaptive.current,target=d->quality;bool success=false;std::string error;
            if(target.sameSize(previous)){
              success=e->reconfigureRate(target,profile);if(!success)error=std::string(e->backendName())+" rate reconfiguration rejected; previous rate restored";
            }else{
              // 分辨率变更需重建编码器会话。前一编码器未销毁时不得再开会话；
              // 须先 drain EOS 并销毁 live 编码器再建候选；失败则恢复先前画质以维持 WebRTC 推流。
              VKC(vkDeviceWaitIdle(e->vkDevice()));auto cam=e->cameraState();auto path=e->modelPath;auto retainedFrames=e->frameBase;
              e->finishService();e.reset();
              W=target.w;H=target.h;FPS=target.fps;std::unique_ptr<Encoder> candidate;
              try{
                candidate=std::make_unique<Encoder>();candidate->init(ordinal,target,levelCeiling,path);
                // profile() 从 NVENC 填充 hevcSps；此调用前勿读 hevcSps。
                candidate->profile();
                const auto& sps=candidate->hevcSps;
                require(sps.space==envelopeSps.space&&sps.profile==envelopeSps.profile&&sps.tier==envelopeSps.tier&&sps.compatibility==envelopeSps.compatibility&&(sps.constraints&0xd00000000000ULL)==(envelopeSps.constraints&0xd00000000000ULL)&&sps.level<=envelopeSps.level&&hevcLevel942(sps.level),"Candidate SPS exceeds or changes negotiated envelope");
                candidate->cameraJob(Json{{"operation","camera-set"},{"camera",cam}});success=true;
              }catch(const std::exception& ex){
                error=ex.what();candidate.reset();W=previous.w;H=previous.h;FPS=previous.fps;
                try{e=std::make_unique<Encoder>();e->init(ordinal,previous,levelCeiling,path);e->profile();e->frameBase=retainedFrames;e->cameraJob(Json{{"operation","camera-set"},{"camera",cam}});}
                catch(const std::exception& restore){throw std::runtime_error(std::string(error)+"; restore failed: "+restore.what());}
              }
              if(success){candidate->frameBase=retainedFrames;e=std::move(candidate);}
            }
            if(success){adaptive.commit(target,seconds95());std::cout<<"[QUALITY APPLIED] "<<qualityJson95(adaptive,true).dump()<<" reason="<<d->reason<<std::endl;}
            else{adaptive.mode(false,seconds95());std::cout<<"[QUALITY REJECTED] "<<error<<std::endl;}
            if(d->job)jobs.finish(success?"succeeded":"failed",error,{{"qualityState",qualityJson95(adaptive,true)}});
            if(session.stopping()){jobs.cancel();std::cout<<"[LINK DRAINING] "<<session.stopReason()<<std::endl;session.markDone();std::cout<<"[LINK DRAINED] submitted="<<link.submitted<<" encoded="<<link.completed<<" sent="<<session.sentCount()<<std::endl;break;}
          }
        }catch(const WarmExpired&){std::cout<<"[WARM EXPIRED]"<<std::endl;break;}
        catch(const ServiceStopped&){break;}
        if(serviceStopRequested()||warm==0)break;
        ++generation;std::cout<<"[WARM PAUSED] generation="<<generation<<" retainedFrames="<<e->frameBase<<std::endl;
      }
      e->finishService();}
    std::cout<<"[SERVICE STOPPED] GPU resources released"<<std::endl;return 0;
  }catch(const ServiceStopped&){std::cout<<"[SERVICE STOPPED] cancelled before streaming"<<std::endl;return 0;}
  catch(const NegotiationError& e){std::cerr<<"[SERVICE ERROR] negotiation: "<<e.what()<<std::endl;return 3;}
  catch(const std::exception& e){std::cerr<<"[SERVICE ERROR] "<<e.what()<<std::endl;return 1;}}
