#pragma once
#include <windows.h>
#include <rtc/rtc.hpp>
#include <rtc/h264rtppacketizer.hpp>
#include <rtc/h265rtppacketizer.hpp>
#include <rtc/rtcpsrreporter.hpp>
#include <rtc/rtcpnackresponder.hpp>
#include <rtc/plihandler.hpp>
#include <nlohmann/json.hpp>
#include <atomic>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <string>
#include <random>
#include <regex>
#include <utility>
#include <cstdlib>
#include <cwchar>
#include <algorithm>
#include <deque>
#include <vector>
using Json=nlohmann::json;
#include "hevc_sdp.h"
#include "adaptive_bitrate.h"
inline bool serviceStopRequested(){
 // 停止文件与监督进程至多每 50ms 轮询一次。
 struct Control {
  HANDLE parent=nullptr;bool watchParent=false;std::wstring path;std::atomic<uint64_t> nextCheck{0};std::atomic<bool> stopped{false};
  Control(){
   const wchar_t* p=_wgetenv(L"GEOCLOUD_SUPERVISOR_PID");
   if(p&&*p){
    DWORD pid=DWORD(std::wcstoul(p,nullptr,10));
    // 本地 P0 冒烟会将当前进程当作监督者；切勿将自身视为已退出。
    if(pid && pid!=GetCurrentProcessId()){
     parent=OpenProcess(SYNCHRONIZE,FALSE,pid);
     watchParent=true; // OpenProcess 失败时，下方按失效处理
    }
   }
   const wchar_t* f=_wgetenv(L"GEOCLOUD_STOP_FILE");if(f)path=f;
  }
  ~Control(){if(parent)CloseHandle(parent);}
 };
 static Control control;
 if(control.stopped.load())return true;
 uint64_t now=GetTickCount64(),next=control.nextCheck.load();
 if(now>=next&&control.nextCheck.compare_exchange_strong(next,now+50)){
  const bool parentDead=control.watchParent&&(!control.parent||WaitForSingleObject(control.parent,0)!=WAIT_TIMEOUT);
  const bool stopFile=!control.path.empty()&&GetFileAttributesW(control.path.c_str())!=INVALID_FILE_ATTRIBUTES;
  if(parentDead||stopFile)control.stopped.store(true);
 }
 return control.stopped.load();
}
struct ServiceStopped : std::runtime_error { ServiceStopped():std::runtime_error("Service stop requested"){} };
struct WarmExpired : std::runtime_error { WarmExpired():std::runtime_error("Warm wait expired"){} };
struct WebRtcVideoFormat {
 std::string profile;
 int width=0,height=0,fps=0;
 bool hevc=false;
 HevcSps942 hevcSps{};
};
class WebRtcSession {
 using Clock=std::chrono::steady_clock;
 struct State {
  std::mutex mutex; std::shared_ptr<rtc::WebSocket> ws; std::string error,clientSdp;
  std::shared_ptr<rtc::DataChannel> clientControl;
  WebRtcVideoFormat video;
  std::atomic<bool> clientOfferReady{false},compliant{false};
  std::atomic<bool> negotiationFailed{false},levelOverride{false},authorized{false};
  std::atomic<bool> key{true},open{false},failed{false},done{false},offered{false};
  std::atomic<uint64_t> plis{0},sent{0},lastHeartbeat{0};
  std::array<double,5> camera{};uint64_t inputCount=0;
  std::deque<Json> geoInbox; uint64_t geoInboxCount=0;
  Json feedback; std::atomic<uint64_t> qualityRevision{0}; uint64_t feedbackAt=0;
  void fail(std::string e){std::lock_guard<std::mutex> l(mutex); if(!failed){error=std::move(e);failed=true;}}
 };
 std::shared_ptr<State> st=std::make_shared<State>();
 std::shared_ptr<rtc::PeerConnection> pc; std::shared_ptr<rtc::Track> track;
 std::shared_ptr<rtc::DataChannel> control;
 std::unique_ptr<rtc::WebSocketServer> server;
 RtpTimeline95 mediaClock;
 std::string profile; int w,h,fps; H264Policy policy; bool loopback; int waitSeconds; uint64_t generation;
 bool hevc=false;HevcSps942 hevcSps{};
 std::string sessionTokenOverride; std::wstring sessionStopPath, sessionControlPath;
 int udpBeginOverride=0, udpEndOverride=0;
 bool clientOffer=std::getenv("GEOCLOUD_OFFER_MODE")&&std::string(std::getenv("GEOCLOUD_OFFER_MODE"))=="client";
 bool sessionStopRequested() const {
  if(sessionStopPath.empty())return false;
  return GetFileAttributesW(sessionStopPath.c_str())!=INVALID_FILE_ATTRIBUTES;
 }
 template<class Pred> void wait(Pred pred,int seconds,const char* reason){auto until=Clock::now()+std::chrono::seconds(seconds);while(!pred()){if(serviceStopRequested()||sessionStopRequested())throw ServiceStopped();check();if(Clock::now()>=until)throw std::runtime_error(reason);std::this_thread::sleep_for(std::chrono::milliseconds(20));}if(serviceStopRequested()||sessionStopRequested())throw ServiceStopped();check();}
 void message(const Json& j){std::shared_ptr<rtc::WebSocket> ws;{std::lock_guard<std::mutex> l(st->mutex);ws=st->ws;}if(!ws||!ws->isOpen())throw std::runtime_error("Signaling socket closed");ws->send(j.dump());}
 void configureSessionIce(rtc::Configuration& cfg) const {
  const char* enabled=std::getenv("GEOCLOUD_SESSION_TURN");
  if(sessionControlPath.empty() || !enabled || std::string_view(enabled)!="1")return;
  std::ifstream input(std::filesystem::path(sessionControlPath + L".ice-config"));
  if(!input)return;
  try{
   const auto settings=Json::parse(input);
   if(settings.at("workerPid").get<DWORD>()!=GetCurrentProcessId() ||
      settings.at("expiresAt").get<std::int64_t>()<=static_cast<std::int64_t>(std::time(nullptr)))return;
   std::vector<rtc::IceServer> servers;
   for(const auto& entry:settings.at("iceServers")){
    for(const auto& url:entry.at("urls")){
     rtc::IceServer server(url.get<std::string>());
     if(server.type==rtc::IceServer::Type::Turn){
      // This build uses libjuice for native ICE. The browser can also use TURN over TCP/TLS.
      if(server.relayType!=rtc::IceServer::RelayType::TurnUdp)continue;
      server.username=entry.at("username").get<std::string>();
      server.password=entry.at("credential").get<std::string>();
      if(server.username.empty() || server.password.empty())continue;
     }
     servers.emplace_back(std::move(server));
    }
   }
   for(auto& server:servers)cfg.iceServers.emplace_back(std::move(server));
  }catch(const std::exception&){
   std::cerr<<"[TURN] Could not load session ICE configuration; continuing with direct ICE"<<std::endl;
  }
 }
public:
 WebRtcSession(uint16_t port,const std::string& bind,std::string p,int width,int height,int rate,int timeout,uint64_t gen,bool useHevc,HevcSps942 actual,std::string tokenOverride={},std::wstring stopPath={},int udpBegin=0,int udpEnd=0,std::wstring controlPath={}):profile(std::move(p)),w(width),h(height),fps(rate),policy(parseH264Policy(std::getenv("GEOCLOUD_H264_POLICY")?std::getenv("GEOCLOUD_H264_POLICY"):"strict")),loopback(bind=="127.0.0.1"),waitSeconds(timeout),generation(gen),hevc(useHevc),hevcSps(actual),sessionTokenOverride(std::move(tokenOverride)),sessionStopPath(std::move(stopPath)),sessionControlPath(std::move(controlPath)),udpBeginOverride(udpBegin),udpEndOverride(udpEnd){
  if(hevc&&!clientOffer)throw std::runtime_error("HEVC requires Client Offer");
  if(policy!=H264Policy::Strict)throw std::runtime_error("Strict codec negotiation is required");
  if(policy!=H264Policy::Strict&&!loopback)throw std::runtime_error("Experimental H264 policies require loopback binding");
  std::cout<<"[H264 POLICY] "<<h264PolicyName(policy)<<" codec="<<(hevc?"h265":"h264")<<std::endl;
  rtc::WebSocketServer::Configuration cfg;cfg.port=port;cfg.bindAddress=bind;cfg.maxMessageSize=65536;
  server=std::make_unique<rtc::WebSocketServer>(cfg);auto s=st;
  // 旧连接已关闭时允许替换；刷新页面后应能立刻再连，不能卡在 authorized=true。
  server->onClient([s](std::shared_ptr<rtc::WebSocket> ws){bool accepted=false;{std::lock_guard<std::mutex> l(s->mutex);if(!s->ws||s->ws->isClosed()){s->ws=ws;accepted=true;}}if(!accepted)ws->close();});
  std::cout<<(generation?"[WARM READY] ":"[READY] ")<<"WebSocket "<<bind<<":"<<port<<" generation="<<generation<<" timeout="<<waitSeconds<<std::endl;
 }
 ~WebRtcSession(){if(server)server->stop();if(pc)pc->close();std::shared_ptr<rtc::WebSocket> ws;{std::lock_guard<std::mutex> l(st->mutex);ws=st->ws;st->ws.reset();}if(ws)ws->close();}
 void check(){if(st->failed){std::lock_guard<std::mutex> l(st->mutex);if(st->negotiationFailed)throw NegotiationError(st->error);throw std::runtime_error(st->error);}if(track && st->open && track->isClosed())throw std::runtime_error("WebRTC track closed");}
 bool experimentalLevel() const {return st->levelOverride.load();}
 void connect(const std::function<WebRtcVideoFormat(const std::string&)>& selectVideo={}){
  st->video={profile,w,h,fps,hevc,hevcSps};
  std::shared_ptr<rtc::WebSocket> ws;
  const char* keepWarm=std::getenv("GEOCLOUD_KEEP_WARM");
  const bool persistent=keepWarm && std::string_view(keepWarm)=="1";
  auto until=Clock::now()+std::chrono::seconds(waitSeconds);
  while(true){if(serviceStopRequested())throw ServiceStopped();{std::lock_guard<std::mutex> l(st->mutex);ws=st->ws;if(ws&&ws->isOpen())break;}
   if(!persistent && Clock::now()>=until){if(generation)throw WarmExpired();throw std::runtime_error("No browser connected");}std::this_thread::sleep_for(std::chrono::milliseconds(20));}
  rtc::Configuration cfg;cfg.disableAutoNegotiation=true;const char* lo=std::getenv("GEOCLOUD_UDP_BEGIN");const char* hi=std::getenv("GEOCLOUD_UDP_END");
  int begin=udpBeginOverride?udpBeginOverride:(lo?std::stoi(lo):40000);
  int end=udpEndOverride?udpEndOverride:(hi?std::stoi(hi):40100);
  if(begin<1024||end>65535||begin>end)throw std::runtime_error("Invalid UDP range");
  cfg.portRangeBegin=static_cast<uint16_t>(begin);cfg.portRangeEnd=static_cast<uint16_t>(end);
  if(const char* ice=std::getenv("GEOCLOUD_NATIVE_ICE")){
   try{
    for(const auto& entry:Json::parse(ice)){
     rtc::IceServer server(entry.get<std::string>());
     if(server.type==rtc::IceServer::Type::Stun)cfg.iceServers.push_back(std::move(server));
    }
   }catch(const std::exception&){
    throw std::runtime_error("Invalid native STUN server configuration");
   }
  }
  configureSessionIce(cfg);
  const bool hasTurn=std::any_of(cfg.iceServers.begin(),cfg.iceServers.end(),[](const rtc::IceServer& srv){return srv.type==rtc::IceServer::Type::Turn;});
  pc=std::make_shared<rtc::PeerConnection>(cfg);auto s=st;std::weak_ptr<rtc::PeerConnection> weakPc=pc;std::weak_ptr<rtc::WebSocket> weakWs=ws;
  std::string token=sessionTokenOverride;
  if(token.empty()){const char* tokenEnv=std::getenv("GEOCLOUD_SESSION_TOKEN");if(!tokenEnv||!*tokenEnv)throw std::runtime_error("Missing service session ID");token=tokenEnv;}
  pc->onStateChange([s](rtc::PeerConnection::State v){if(v==rtc::PeerConnection::State::Failed||v==rtc::PeerConnection::State::Disconnected||v==rtc::PeerConnection::State::Closed){if(!s->done)s->fail("Peer connection failed/disconnected");}});
  ws->onClosed([s]{if(!s->done)s->fail("Browser signaling disconnected");});
  ws->onMessage([s,weakPc,weakWs,profile=profile,w=w,h=h,fps=fps,policy=policy,loopback=loopback,token,clientOffer=clientOffer,hevc=hevc](rtc::message_variant msg){try{if(!std::holds_alternative<std::string>(msg))return;auto j=Json::parse(std::get<std::string>(msg));auto type=j.at("type").get<std::string>();if(type=="hello"){if(j.value("token",std::string())!=token){s->fail("Invalid service session ID");return;}s->lastHeartbeat=GetTickCount64();s->authorized=true;return;}if(!s->authorized){s->fail("Service session handshake required");return;}if(type=="client-offer"){
    if(!clientOffer||s->clientOfferReady)throw std::runtime_error("Unexpected client offer");
    {std::lock_guard<std::mutex> lock(s->mutex);s->clientSdp=j.at("sdp").get<std::string>();}s->clientOfferReady=true;return;
   }if(type=="quality-feedback"){
    if(s->compliant&&j.dump().size()<2048){
      std::lock_guard<std::mutex> lock(s->mutex);
      if(s->video.hevc){s->feedback=std::move(j);s->feedbackAt=GetTickCount64();}
    }return;
   }if(type=="hd-report"){
    // 仅为客户端上报的诊断；日志中不记录不可信的 SDP、ICE 凭据或 token。
    if(s->compliant&&j.value("revision",uint64_t(-1))==s->qualityRevision.load()&&j.contains("report")&&j["report"].is_object()){
     Json o=Json::object();for(const char* k:{"seconds","width","height","decodeFps","presentedFps","decoded","presented","packetsLost","framesDropped","visible","codec"})if(j["report"].contains(k))o[k]=j["report"][k];
     if(o.dump().size()<1024){std::cout<<"[HD CLIENT REPORT] "<<o.dump()<<std::endl;
      // 客户端报告为诊断信息，非安全断言。HD 验收需真实编解码器与分辨率。
      bool highDefinition=false,videoHevc=false;
      {std::lock_guard<std::mutex> lock(s->mutex);const auto& video=s->video;
       highDefinition=video.width==1920&&video.height==1080&&video.fps==60;videoHevc=video.hevc;}
      if(highDefinition){bool pass=false;try{pass=o.at("visible").get<bool>()&&o.at("seconds").get<double>()>=60&&o.at("width").get<int>()==1920&&o.at("height").get<int>()==1080&&o.at("decodeFps").get<double>()>=59.4&&o.at("presentedFps").get<double>()>=59.4&&lowerAscii(o.at("codec").get<std::string>())==(videoHevc?"video/h265":"video/h264");}catch(...){}std::cout<<"[HD CLIENT ACCEPTANCE] "<<(pass?"PASS":"FAIL")<<" codec="<<(videoHevc?"h265":"h264")<<std::endl;}
     }
    }return;
   }if(type=="answer"){if(clientOffer)throw std::runtime_error("Unexpected browser answer");auto p=weakPc.lock();if(!p)throw std::runtime_error("Peer missing");auto sdp=j.at("sdp").get<std::string>();auto verdict=inspectH264Answer(sdp,profile,102,w,h,fps);std::cout<<"[H264 NEGOTIATION] "<<verdict.detail<<" | "<<verdict.reason<<std::endl;bool probe=false;auto cap=j.find("probe");if(cap!=j.end()&&cap->is_object()){
     auto isTrue=[&](const char* k){auto i=cap->find(k);return i!=cap->end()&&i->is_boolean()&&i->get<bool>();};
     probe=isTrue("supported")&&isTrue("smooth")&&cap->value("profile",std::string())==profile&&cap->value("width",0)==w&&cap->value("height",0)==h&&cap->value("fps",0)==fps&&cap->value("bitrate",0)==5000000;
    }
    bool exception=allowLevelException(verdict,policy,loopback,probe);
    std::cout<<"[H264 POLICY DECISION] policy="<<h264PolicyName(policy)<<" exactProbe="<<probe<<" levelOnly="<<verdict.levelOnly<<" override="<<exception<<std::endl;
    if(!verdict.ok&&!exception){s->negotiationFailed=true;if(auto ws=weakWs.lock())ws->send(Json{{"type","negotiation-failed"},{"reason",verdict.reason},{"detail",verdict.detail}}.dump());s->fail(verdict.reason);return;}
    if(exception){s->levelOverride=true;std::cout<<"[WARN] H264 EXPERIMENTAL LEVEL OVERRIDE: exceeds SDP receiver declaration; actual SPS and SDP unchanged; not standards-conformant"<<std::endl;if(auto ws=weakWs.lock())ws->send(Json{{"type","level-override"},{"policy",h264PolicyName(policy)},{"reason",verdict.reason}}.dump());}
    std::cout<<"[H264 SDP COMPLIANCE] "<<(exception?"EXPERIMENTAL OVERRIDE":"PASS")<<std::endl;
    p->setRemoteDescription(rtc::Description(sdp,"answer"));s->compliant=verdict.ok&&!exception;}else if(type=="sdp-error"){s->negotiationFailed=true;s->fail(j.value("message",std::string("Browser SDP API rejected offer")));}else if(type=="capabilities"){}else if(type=="error")s->fail(j.value("message",std::string("Browser error")));else if(type=="heartbeat")s->lastHeartbeat=GetTickCount64();else if(type=="keyframe")s->key=true;}catch(const std::exception& e){s->fail(e.what());}});
  message(Json{{"type","session-hello"},{"offerMode",clientOffer?"client":"server"},{"width",w},{"height",h},{"fps",fps},{"profile",profile},{"codec",hevc?"h265":"h264"},{"h264Policy",h264PolicyName(policy)}});
  wait([&]{return st->authorized.load();},10,"Service session handshake timeout");
  int pt=102;std::string mid="video",remoteSdp;bool asym=true;HevcChoice942 hevcChoice;
  if(clientOffer){
   wait([&]{return st->clientOfferReady.load();},65,"Browser offer timeout");
   {std::lock_guard<std::mutex> lock(s->mutex);remoteSdp=s->clientSdp;}
   if(selectVideo){
    try{
     const auto selected=selectVideo(remoteSdp);
     profile=selected.profile;w=selected.width;h=selected.height;fps=selected.fps;
     hevc=selected.hevc;hevcSps=selected.hevcSps;
     std::lock_guard<std::mutex> lock(s->mutex);s->video=selected;
    }catch(const NegotiationError& error){
     message(Json{{"type","negotiation-failed"},{"reason",error.what()}});
     throw;
    }
   }
   if(hevc){hevcChoice=chooseHevc942(remoteSdp,hevcSps,fps,std::cout);if(hevcChoice.pt<0){message(Json{{"type","negotiation-failed"},{"reason","No offered HEVC Main payload supports actual SPS in strict mode"}});throw NegotiationError("No offered HEVC Main payload supports actual SPS in strict mode");}pt=hevcChoice.pt;mid=hevcChoice.mid;}else{
   auto choice=choose941(remoteSdp,profile,w,h,fps);
   for(const auto& v:choice.diagnostics)std::cout<<"[HD OFFER PAYLOAD] pt="<<v.first<<" "<<v.second.detail<<" | "<<v.second.reason<<std::endl;
   if(choice.pt<0){message(Json{{"type","negotiation-failed"},{"reason","No offered H264 payload supports actual SPS in strict mode"}});throw NegotiationError("No offered H264 payload supports actual SPS in strict mode");}
   pt=choice.pt;mid=choice.mid;asym=choice.asym;}
  }
  std::cout<<"[HD NEGOTIATION MODE] "<<(clientOffer?"client":"server")<<" pt="<<pt<<" mid="<<mid<<std::endl;
  auto firstCandAtMs=std::make_shared<std::atomic<uint64_t>>(0);
  auto firstRelayAtMs=std::make_shared<std::atomic<uint64_t>>(0);
  auto sendLocalDescription=[s,weakPc,weakWs,w=w,h=h,fps=fps,profile=profile,policy=policy,clientOffer=clientOffer,pt,mid,hevc=hevc,hevcSps=hevcSps,hevcChoice](){
   if(s->offered.exchange(true))return;
   try{
    auto p=weakPc.lock();auto ws=weakWs.lock();
    if(!p||!ws)throw std::runtime_error("Signaling lost");
    auto d=p->localDescription();
    if(!d)throw std::runtime_error("Missing local SDP");
    std::string wire=std::string(*d);
    if(clientOffer){
     if(!(hevc?localHevc942(wire,hevcChoice,hevcSps):localAnswer941(wire,profile,pt,mid,w,h,fps))){
      s->negotiationFailed=true;
      ws->send(Json{{"type","negotiation-failed"},{"reason","Generated answer did not preserve selected payload/profile/level"}}.dump());
      s->fail("Generated answer did not preserve selected payload/profile/level");
      return;
     }
     s->compliant=true;
     std::cout<<(hevc?"[HEVC POLICY DECISION]":"[H264 POLICY DECISION]")<<" policy=strict override=0"<<std::endl;
     std::cout<<(hevc?"[HEVC SDP COMPLIANCE]":"[H264 SDP COMPLIANCE]")<<" PASS"<<std::endl;
    }
    ws->send(Json{{"type",clientOffer?"server-answer":"offer"},{"sdp",wire},{"width",w},{"height",h},{"fps",fps},{"profile",profile},{"codec",hevc?"h265":"h264"},{"h264Policy",h264PolicyName(policy)}}.dump());
   }catch(const std::exception& e){s->fail(e.what());}
  };
  pc->onLocalCandidate([firstCandAtMs,firstRelayAtMs](rtc::Candidate cand){
   const uint64_t now=GetTickCount64();
   uint64_t zero=0;
   firstCandAtMs->compare_exchange_strong(zero,now);
   if(cand.type()==rtc::Candidate::Type::Relayed){
    zero=0;
    firstRelayAtMs->compare_exchange_strong(zero,now);
   }
  });
  pc->onGatheringStateChange([sendLocalDescription](rtc::PeerConnection::GatheringState state){
   if(state==rtc::PeerConnection::GatheringState::Complete)sendLocalDescription();
  });
  std::random_device rd; uint32_t ssrc=rd();if(!ssrc)ssrc=1;
  rtc::Description::Video media(mid,rtc::Description::Direction::SendOnly);if(hevc){std::cout<<"[HEVC SDP] actual="<<profile<<" answer-fmtp="<<hevcChoice.fmtp<<std::endl;media.addH265Codec(pt,hevcChoice.fmtp);}else{auto advertised=constrainedBaseline(profile)?std::string("42e0")+profile.substr(4):profile;std::cout<<"[SDP] actual SPS="<<profile<<" advertised="<<advertised<<std::endl;media.addH264Codec(pt,"profile-level-id="+advertised+";packetization-mode=1;level-asymmetry-allowed="+(asym?"1":"0"));}media.addSSRC(ssrc,"geocloud","geocloud-stream","geocloud-video");
  if(auto m=media.rtpMap(pt)){auto hasFb=[&](const char* n){return std::any_of(m->rtcpFbs.begin(),m->rtcpFbs.end(),[&](const auto& fb){return fb==n;});};if(!hasFb("nack"))m->addFeedback("nack");if(!hasFb("nack pli"))m->addFeedback("nack pli");}
  track=pc->addTrack(media);
  auto rtp=std::make_shared<rtc::RtpPacketizationConfig>(ssrc,"geocloud",pt,rtc::H264RtpPacketizer::ClockRate);
  std::shared_ptr<rtc::MediaHandler> packetizer;if(hevc)packetizer=std::make_shared<rtc::H265RtpPacketizer>(rtc::NalUnit::Separator::Length,rtp,1200);else packetizer=std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::Length,rtp,1200);
  packetizer->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));packetizer->addToChain(std::make_shared<rtc::RtcpNackResponder>());packetizer->addToChain(std::make_shared<rtc::PliHandler>([s]{++s->plis;s->key=true;}));track->setMediaHandler(packetizer);
  track->onOpen([s]{s->key=true;s->open=true;});
  // 轨道增量（{type:camera}）与 geo-camera / geo-pick / geo-layer / geo-scene / geo-entity 控制消息。
  auto setupControl=[s](const std::shared_ptr<rtc::DataChannel>& dc){
    dc->onMessage([weak=std::weak_ptr<State>(s)](rtc::message_variant msg){
      try{
        auto s=weak.lock(); if(!s) return;
        std::string str;
        if(auto* t=std::get_if<std::string>(&msg)) str=*t;
        else         if(auto* b=std::get_if<rtc::binary>(&msg)){
          if(b->empty()||b->size()>262144) return;
          str.assign(reinterpret_cast<const char*>(b->data()), b->size());
        } else return;
        if(str.size()>262144) return;
        auto j=Json::parse(str);
        const auto type=j.value("type", std::string());
        if(type=="camera"){
          std::array<double,5> values{};
          const char* keys[]={"dx","dy","zoom","panx","pany"};
          for(size_t i=0;i<5;i++){
            values[i]=j.value(keys[i],0.0);
            if(!std::isfinite(values[i])) return;
            values[i]=std::clamp(values[i],-200.0,200.0);
          }
          std::lock_guard<std::mutex> lock(s->mutex);
          for(size_t i=0;i<5;i++) s->camera[i]=std::clamp(s->camera[i]+values[i],-500.0,500.0);
          ++s->inputCount;
          return;
        }
        if(type=="geo-camera" || type=="geo-pick" || type=="geo-layer" || type=="geo-scene" || type=="geo-entity"){
          std::lock_guard<std::mutex> lock(s->mutex);
          if(s->geoInbox.size()>=256){
            auto drop=std::find_if(s->geoInbox.begin(), s->geoInbox.end(), [](const Json& item){
              return item.value("type", "") != "geo-entity";
            });
            if(drop!=s->geoInbox.end()) s->geoInbox.erase(drop);
            else s->geoInbox.pop_front();
          }
          s->geoInbox.push_back(std::move(j));
          ++s->geoInboxCount;
          ++s->inputCount;
        }
      }catch(...){}
    });
  };
  if(clientOffer){pc->onDataChannel([s,setupControl](std::shared_ptr<rtc::DataChannel> dc){if(dc->label()!="camera"){dc->close();return;}setupControl(dc);std::lock_guard<std::mutex> lock(s->mutex);if(!s->clientControl)s->clientControl=dc;else dc->close();});}
  else {control=pc->createDataChannel("camera");setupControl(control);}
  if(clientOffer)pc->setRemoteDescription(rtc::Description(remoteSdp,"offer"));
  pc->setLocalDescription();
  const uint64_t gatherStartMs=GetTickCount64();
  wait([&]{
   if(!st->offered.load()&&hasTurn){
    const uint64_t now=GetTickCount64();
    const uint64_t relayAt=firstRelayAtMs->load();
    const uint64_t candAt=firstCandAtMs->load();
    if((relayAt&&now-relayAt>=600)||(candAt&&now-gatherStartMs>=4500)){
     sendLocalDescription();
    }
   }
   return st->compliant.load()&&st->open.load()&&track->isOpen();
  },90,"ICE/DTLS/track open timeout");
  std::cout<<"[OK] WebRTC video track open (ICE/DTLS/SRTP)"<<std::endl;
  wait([&]{if(clientOffer){std::lock_guard<std::mutex> lock(s->mutex);control=s->clientControl;}return control&&control->isOpen();},15,"Camera DataChannel open timeout");
  std::cout<<"[OK] Camera DataChannel open"<<std::endl;
  // 被动客户端合法；不强制初始相机输入。
  st->lastHeartbeat=GetTickCount64();
 }
 std::array<double,5> takeCamera(){std::lock_guard<std::mutex> l(st->mutex);auto a=st->camera;st->camera.fill(0);return a;}
 std::vector<Json> takeGeoInbox(){
  std::lock_guard<std::mutex> l(st->mutex);
  std::vector<Json> out;
  out.reserve(st->geoInbox.size());
  while(!st->geoInbox.empty()){ out.push_back(std::move(st->geoInbox.front())); st->geoInbox.pop_front(); }
  return out;
 }
 uint64_t cameraCount(){std::lock_guard<std::mutex> l(st->mutex);return st->inputCount;}
 uint64_t geoInboxCount(){std::lock_guard<std::mutex> l(st->mutex);return st->geoInboxCount;}
 bool sendControl(const Json& j, size_t maxBytes=4096){
  std::shared_ptr<rtc::DataChannel> dc;
  { std::lock_guard<std::mutex> l(st->mutex); dc=control ? control : st->clientControl; }
  if(!dc || !dc->isOpen()) return false;
  try{
    const auto s=j.dump();
    if(s.size()>maxBytes || s.size()>dc->maxMessageSize()) return false;
    dc->send(s);
    return true;
  }catch(...){ return false; }
 }
 bool takeKeyframe(){return st->key.exchange(false);}
 void send(rtc::binary data,Clock::time_point capture){
  check();if(!track->isOpen())throw std::runtime_error("Video track not open");
  // 将 Annex-B 起始码转为四字节大端 NAL 长度；每个 RTP 时间戳对应一个访问单元。
  auto packed=annexBToLength(data);
  auto ticks=mediaClock.tick(capture);
  track->sendFrame(std::move(packed),rtc::FrameInfo(std::chrono::duration<double>(double(ticks)/90000.0)));++st->sent;
 }
 bool transportLost() const {return st->failed.load()||(track&&track->isClosed());}
 bool stopping(){auto heartbeat=st->lastHeartbeat.load();if(st->authorized&&GetTickCount64()-heartbeat>45000)st->fail("Client heartbeat timeout");return serviceStopRequested()||sessionStopRequested()||transportLost();}
 void transportFailure(const std::string& reason){st->fail(reason);}
 uint64_t sentCount() const{return st->sent.load();}
 uint64_t pliCount() const{return st->plis.load();}
 std::string stopReason(){std::lock_guard<std::mutex> l(st->mutex);return st->error.empty()?"requested":st->error;}
 void serviceStats(const Json& j){message(j);}
 void qualityState(const Json& j){std::cout<<"[QUALITY STATE] "<<j.dump()<<std::endl;st->qualityRevision=j.at("revision").get<uint64_t>();try{message(j);}catch(const std::exception& e){transportFailure(e.what());}}
 std::optional<Feedback95> takeFeedback(uint64_t revision,int width,int height){
  Json j; uint64_t received=0; {std::lock_guard<std::mutex> l(st->mutex);j=std::move(st->feedback);st->feedback=nullptr;received=st->feedbackAt;}
  if(!j.is_object()||GetTickCount64()-received>3500)return {};
  try{if(j.at("revision").get<uint64_t>()!=revision||j.at("width").get<int>()!=width||j.at("height").get<int>()!=height)return {};
   auto val=[&](const char* k,double max){if(!j.contains(k)||j[k].is_null())return -1.0;if(!j[k].is_number())throw std::runtime_error("Bad feedback");auto v=j[k].get<double>();if(!std::isfinite(v)||v<0||v>max)throw std::runtime_error("Bad feedback");return v;};
   Feedback95 f;f.visible=j.at("visible").get<bool>();f.decodeFps=val("decodeFps",1000);f.lossPct=val("lossPct",100);f.rttMs=val("rttMs",60000);f.jitterMs=val("jitterMs",60000);f.availableKbps=val("availableKbps",1e7);f.simulatedKbps=val("simulatedKbps",50000);return f;
  }catch(...){return {};}
 }
 void markDone(){st->done=true;}
};
