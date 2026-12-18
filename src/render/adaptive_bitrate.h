#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>
#include <cstdint>
#include <chrono>

// 按像素吞吐与标称目标码率排序。码率单位为 kbps。
struct Quality95 {
 std::string id; int w,h,fps,kbps;
 bool same(const Quality95& b) const {return w==b.w&&h==b.h&&fps==b.fps&&kbps==b.kbps;}
 bool sameSize(const Quality95& b) const {return w==b.w&&h==b.h;}
};
inline const std::vector<Quality95>& ladder95(){static const std::vector<Quality95> q={
 {"ultra",1920,1080,60,5000},{"ultra-lite",1920,1080,60,3500},
 {"high",1920,1080,30,3000},{"balanced",1280,720,60,2500},
 // 同分辨率 720p30 档位，共享设备 P0 可切换层级而无需重建 framebuffer。
 {"medium-max",1280,720,30,5000},{"medium-high",1280,720,30,3500},
 {"medium",1280,720,30,2000},{"medium-low",1280,720,30,1000},
 {"low",960,540,30,1000},{"minimum",960,540,15,500}};return q;}
struct Feedback95 {
 bool visible=false; double decodeFps=-1,lossPct=-1,rttMs=-1,jitterMs=-1,availableKbps=-1,simulatedKbps=0;
};
struct Decision95 { Quality95 quality; std::string reason; bool job=false; };
class Adaptive95 {
 std::vector<Quality95> levels; size_t position=0; int bad=0,good=0;
 double lastSample=-1,lastChange=-1e9;
public:
 Quality95 current; bool automatic=false; uint64_t revision=0;
 Adaptive95(int w,int h,int fps,bool enabled):current{"fixed",w,h,fps,5000},automatic(enabled){
  for(const auto& q:ladder95())if(q.w<=w&&q.h<=h&&q.fps<=fps)levels.push_back(q);
  if(levels.empty()||levels.front().w!=w||levels.front().h!=h||levels.front().fps!=fps)throw std::runtime_error("Invalid adaptive ceiling");
  current=levels.front();
 }
 const std::vector<Quality95>& choices()const{return levels;}
 Quality95 select(const std::string& id)const{for(auto& q:levels)if(q.id==id)return q;throw std::runtime_error("Quality exceeds initial negotiated envelope or is unknown");}
 Quality95 bitrate(int kbps)const{if(kbps<500||kbps>5000)throw std::runtime_error("Bitrate must be 500..5000 kbps");auto q=current;q.kbps=kbps;return q;}
 void resetSamples(double now){bad=good=0;lastSample=-1;lastChange=now;}
 void mode(bool enabled,double now){automatic=enabled;resetSamples(now);}
 void commit(const Quality95& q,double now){current=q;for(size_t i=0;i<levels.size();++i)if(levels[i].id==q.id){position=i;break;}++revision;resetSamples(now);}
 // 无反馈或不可用测量不得误判为丢包或零带宽。
 // 仅新鲜、可见且尺寸匹配的客户端样本进入控制器；每条样本只消费一次。
 std::optional<Decision95> observe(const Feedback95& f,bool gpuBad,double now){
  if(!automatic)return {};
  if(!f.visible||!std::isfinite(f.decodeFps)||f.decodeFps<0){bad=good=0;lastSample=-1;return {};}
  if(lastSample>=0&&now-lastSample<.75)return {};
  if(lastSample<0||now-lastSample>3.5){bad=good=0;}
  lastSample=now;
  // 带宽预算：simulatedKbps 为 web95/web96 控制器测试旋钮。
  // 模拟关闭（0）时忽略 ICE availableIncomingBitrate：环回上常跟随吞吐，
  // 会在模拟中断后误阻恢复。
  // 字段省略（simulatedKbps<0）时，WAN 场景回退 availableKbps。
  double cap=-1;
  if(f.simulatedKbps>0)cap=f.simulatedKbps;
  else if(f.simulatedKbps<0&&f.availableKbps>0)cap=f.availableKbps;
  const bool bandwidthBad=cap>0&&cap<current.kbps*1.15;
  const bool decodeBad=f.decodeFps<current.fps*.93;
  const bool networkBad=bandwidthBad||f.lossPct>=2.0||f.rttMs>=180||f.jitterMs>=40;
  const bool unhealthy=gpuBad||decodeBad||networkBad;
  const bool healthy=!unhealthy&&f.decodeFps>=current.fps*.98&&
   (f.lossPct<0||f.lossPct<.5)&&(f.rttMs<0||f.rttMs<100)&&(f.jitterMs<0||f.jitterMs<20);
  if(unhealthy){++bad;good=0;}else if(healthy){++good;bad=0;}else{bad=good=0;}
  if(bad>=3&&now-lastChange>=5&&current.kbps>levels[position].kbps&&!gpuBad&&!decodeBad){return Decision95{levels[position],"reduce-custom-bitrate",false};}
  if(bad>=3&&now-lastChange>=5&&position+1<levels.size()){
   size_t next=position+1;
   // GPU/解码压力降像素吞吐；仅降码率适用于网络压力。
   if(gpuBad||decodeBad)while(next+1<levels.size()&&levels[next].sameSize(current)&&levels[next].fps==current.fps)++next;
   auto target=levels[next];target.kbps=std::min(target.kbps,current.kbps);return Decision95{target,gpuBad?"gpu-pressure":decodeBad?"decode-pressure":f.simulatedKbps>0&&bandwidthBad?"simulated-bandwidth":"network-pressure",false};
  }
  if(good>=10&&now-lastChange>=15&&current.kbps<levels[position].kbps&&(cap<0||cap>=levels[position].kbps*1.25))return Decision95{levels[position],"restore-nominal-bitrate",false};
  if(good>=10&&now-lastChange>=15&&position>0&&(cap<0||cap>=levels[position-1].kbps*1.25))return Decision95{levels[position-1],"stable-recovery",false};
  return {};
 }
};

// 媒体时钟属于 WebRTC 链路，而非某段渲染/编码。
class RtpTimeline95 {
 using Clock=std::chrono::steady_clock;
 std::optional<Clock::time_point> origin; int64_t last=-1;
public:
 int64_t tick(Clock::time_point capture){if(!origin)origin=capture;auto n=std::chrono::duration_cast<std::chrono::duration<int64_t,std::ratio<1,90000>>>(capture-*origin).count();last=std::max(n,last+1);return last;}
};
