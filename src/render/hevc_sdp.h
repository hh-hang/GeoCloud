#pragma once
#include <algorithm>
#include "hd_sdp.h"
#include <cstdint>
#include <limits>

// 刻意限制：HEVC Main、8-bit 4:2:0、单层、SRST、非交错 Annex-B 输入。RFC 7798 第 7.1、7.2.2 节。
struct HevcSps942 {
 int space=0,tier=0,profile=0,level=0,subLayers=0,chroma=0,bitDepth=0,width=0,height=0;
 uint32_t compatibility=0;uint64_t constraints=0;
};
struct HevcBits942 {
 std::vector<unsigned char> b;size_t pos=0;
 uint64_t get(unsigned n){if(n>64||pos+n>b.size()*8)throw std::runtime_error("Truncated HEVC SPS");uint64_t v=0;while(n--){v=(v<<1)|((b[pos/8]>>(7-pos%8))&1);++pos;}return v;}
 unsigned ue(){unsigned z=0;while(!get(1)){if(++z>30)throw std::runtime_error("HEVC SPS Golomb overflow");}return unsigned((uint64_t(1)<<z)-1+get(z));}
};
inline bool hevcLevel942(int n){switch(n){case 30:case 60:case 63:case 90:case 93:case 120:case 123:case 150:case 153:case 156:case 180:case 183:case 186:return true;default:return false;}}
inline int requiredHevc942(int w,int h,int fps){if(w==960&&h==540&&(fps==15||fps==30))return 90;if(w==1280&&h==720)return fps==30?93:120;if(w==1920&&h==1080)return fps==30?120:123;throw std::runtime_error("Unsupported HEVC dimensions");}
inline HevcSps942 readHevcSps942(const unsigned char* p,size_t n){
 // 将 Annex-B 转为 NAL 单元列表，再从 SPS RBSP 去除仿效预防字节。
 std::vector<std::byte> raw(n);for(size_t i=0;i<n;++i)raw[i]=std::byte(p[i]);auto data=annexBToLength(raw);
 for(size_t i=0;i+4<=data.size();){size_t len=0;for(int k=0;k<4;++k)len=(len<<8)|std::to_integer<unsigned>(data[i+k]);i+=4;if(len<2||len>data.size()-i)throw std::runtime_error("Invalid HEVC NAL length");auto first=std::to_integer<unsigned>(data[i]),second=std::to_integer<unsigned>(data[i+1]);if(((first>>1)&63)==33){
  if((first&0x81)||(second>>3)||(second&7)!=1)throw std::runtime_error("Unsupported HEVC SPS NAL header");
  HevcBits942 r;unsigned zeros=0;for(size_t k=i+2;k<i+len;++k){auto v=std::to_integer<unsigned>(data[k]);if(zeros>=2&&v==3){zeros=0;continue;}r.b.push_back(static_cast<unsigned char>(v));zeros=v==0?zeros+1:0;}
  HevcSps942 s;r.get(4);s.subLayers=int(r.get(3));r.get(1);s.space=int(r.get(2));s.tier=int(r.get(1));s.profile=int(r.get(5));s.compatibility=uint32_t(r.get(32));s.constraints=r.get(48);s.level=int(r.get(8));
  if(s.subLayers!=0)throw std::runtime_error("Only one HEVC temporal layer supported");r.ue();s.chroma=int(r.ue());if(s.chroma==3)r.get(1);auto w=r.ue(),h=r.ue();if(r.get(1)){auto l=r.ue(),rr=r.ue(),t=r.ue(),b=r.ue();unsigned x=s.chroma==1||s.chroma==2?2:1,y=s.chroma==1?2:1;if(uint64_t(l+rr)*x>=w||uint64_t(t+b)*y>=h)throw std::runtime_error("Invalid HEVC crop");w-=(l+rr)*x;h-=(t+b)*y;}
  auto ld=r.ue(),cd=r.ue();if(ld!=cd||ld!=0)throw std::runtime_error("Expected 8-bit HEVC");s.bitDepth=8;s.width=int(w);s.height=int(h);return s;
 }i+=len;}
 throw std::runtime_error("NVENC sequence header has no Annex-B HEVC SPS");
}
inline std::string hex942(uint64_t v,int digits){std::ostringstream o;o<<std::hex<<std::setw(digits)<<std::setfill('0')<<v;return o.str();}
inline std::string describeHevc942(const HevcSps942& s){return "profile-space="+std::to_string(s.space)+";profile-id="+std::to_string(s.profile)+";tier-flag="+std::to_string(s.tier)+";level-id="+std::to_string(s.level)+";profile-compatibility-indicator="+hex942(s.compatibility,8)+";interop-constraints="+hex942(s.constraints,12);}
inline void validateHevcSps942(const HevcSps942& s,int w,int h,int fps){if(s.space!=0||s.profile!=1||s.tier!=0||s.chroma!=1||s.bitDepth!=8||s.subLayers||s.width!=w||s.height!=h||!hevcLevel942(s.level)||s.level<requiredHevc942(w,h,fps))throw std::runtime_error("Unexpected NVENC HEVC Main SPS: "+describeHevc942(s));if((s.constraints&0xd00000000000ULL)!=0x900000000000ULL)throw std::runtime_error("HEVC SPS does not indicate progressive frame-only input");}
struct HevcFormat942 {std::string mid,direction="sendrecv",rtp;std::map<std::string,std::string> p;};
inline HevcFormat942 parseHevcFormat942(const std::string& sdp,int pt){
 auto m=videoOffer941(sdp);if(std::find(m.payloads.begin(),m.payloads.end(),pt)==m.payloads.end())throw NegotiationError("Payload absent");HevcFormat942 f;f.mid=m.mid;std::istringstream in(sdp);std::string l,fmt;bool video=false,seen=false,hasFmt=false;const auto key=std::to_string(pt)+" ";
 while(std::getline(in,l)){l=trimSdp(l);if(l.rfind("m=",0)==0){if(video)break;video=l.rfind("m=video ",0)==0;seen=true;continue;}if((video||!seen)&&(l=="a=recvonly"||l=="a=sendrecv"||l=="a=sendonly"||l=="a=inactive"))f.direction=l.substr(2);if(!video)continue;
 if(l.rfind("a=rtpmap:"+key,0)==0){if(!f.rtp.empty())throw NegotiationError("Duplicate RTP map");f.rtp=lowerAscii(trimSdp(l.substr(9+key.size())));}if(l.rfind("a=fmtp:"+key,0)==0){if(hasFmt)throw NegotiationError("Duplicate fmtp");hasFmt=true;fmt=l.substr(7+key.size());}}
 std::istringstream fs(fmt);while(std::getline(fs,l,';')){l=trimSdp(l);auto eq=l.find('=');if(l.empty())continue;if(eq==std::string::npos)throw NegotiationError("Malformed fmtp");auto k=lowerAscii(trimSdp(l.substr(0,eq))),v=trimSdp(l.substr(eq+1));if(k.empty()||v.empty()||!f.p.emplace(k,v).second)throw NegotiationError("Duplicate/empty fmtp parameter");}return f;
}
inline std::string get942(const HevcFormat942& f,const std::string& k,const std::string& d){auto it=f.p.find(k);return it==f.p.end()?d:it->second;}
inline uint64_t number942(const HevcFormat942& f,const std::string& k,uint64_t d){auto it=f.p.find(k);if(it==f.p.end())return d;const auto& v=it->second;if(v.empty()||v.size()>15||v.find_first_not_of("0123456789")!=std::string::npos)throw NegotiationError("Invalid HEVC "+k);return std::stoull(v);}
inline uint64_t hevcHex942(const HevcFormat942& f,const std::string& k,const std::string& d){auto v=get942(f,k,d);if(!hexString(v,d.size()))throw NegotiationError("Invalid HEVC "+k);return std::stoull(v,nullptr,16);}
struct HevcChoice942 {int pt=-1;std::string mid,fmtp;HevcFormat942 offered;};
inline int recvLevel942(const HevcFormat942& f){auto l=number942(f,"level-id",93),m=number942(f,"max-recv-level-id",l);if(l>255||m>255||!hevcLevel942(int(l))||!hevcLevel942(int(m))||(f.p.count("max-recv-level-id")&&m<=l))throw NegotiationError("Invalid HEVC level declaration");return int(m);}
inline std::string symmetric942(const HevcFormat942& f){return std::to_string(number942(f,"profile-space",0))+":"+std::to_string(number942(f,"profile-id",1))+":"+std::to_string(number942(f,"tier-flag",0))+":"+hex942(hevcHex942(f,"profile-compatibility-indicator","40000000"),8)+":"+hex942(hevcHex942(f,"interop-constraints","b00000000000"),12)+":"+lowerAscii(get942(f,"tx-mode","SRST"));}
inline std::string hevcFmtp942(const HevcFormat942& f,const HevcSps942& s,int fps){
 if(f.rtp!="h265/90000")throw NegotiationError("Not H265/90000");
 static const std::set<std::string> supported={"profile-space","profile-id","tier-flag","level-id","max-recv-level-id","profile-compatibility-indicator","interop-constraints","tx-mode","sprop-max-don-diff","recv-sub-layer-id","sprop-sub-layer-id","max-fps","max-lps","max-lsr","max-br"};
 for(const auto& kv:f.p)if(!supported.count(kv.first))throw NegotiationError("Unsupported HEVC fmtp parameter: "+kv.first);
 if(f.direction!="recvonly"&&f.direction!="sendrecv")throw NegotiationError("Offer cannot receive video");
 if(number942(f,"profile-space",0)!=0||number942(f,"profile-id",1)!=1||number942(f,"tier-flag",0)!=0||lowerAscii(get942(f,"tx-mode","SRST"))!="srst")throw NegotiationError("Only Main/Main tier/SRST supported");
 auto compat=hevcHex942(f,"profile-compatibility-indicator","40000000");if((compat&~uint64_t(s.compatibility|0x40000000u))!=0)throw NegotiationError("HEVC profile compatibility flags unsupported");
 auto constraints=hevcHex942(f,"interop-constraints","b00000000000");
 // Main NVENC 为逐行仅帧画面，无立体/帧打包 SEI。
 // SPS 中 non_packed 标志可未设置；编码器配置排除打包。
 if((constraints&~0xb00000000000ULL)!=0)throw NegotiationError("Unsupported HEVC interop constraints");
 auto level=recvLevel942(f);if(level<s.level)throw NegotiationError("Receiver level below actual HEVC SPS");
 if(number942(f,"sprop-max-don-diff",0)!=0||number942(f,"recv-sub-layer-id",6)>6||number942(f,"sprop-sub-layer-id",6)>6)throw NegotiationError("Unsupported HEVC DON or sublayer");
 if(number942(f,"max-fps",100ULL*fps)<100ULL*fps||number942(f,"max-lps",uint64_t(s.width)*s.height)<uint64_t(s.width)*s.height||number942(f,"max-lsr",uint64_t(s.width)*s.height*fps)<uint64_t(s.width)*s.height*fps||number942(f,"max-br",5000)<5000)throw NegotiationError("Receiver explicit rate limit too low");
 // 不编辑 SDP：根据匹配的 offer 与实际 SPS level 构造 answer fmtp。
 std::string fmt="profile-id=1;tier-flag=0;level-id="+std::to_string(s.level)+";tx-mode=SRST";
 for(const auto* k:{"profile-space","profile-compatibility-indicator","interop-constraints"})if(f.p.count(k))fmt+=";"+std::string(k)+"="+f.p.at(k);
 return fmt;
}
inline HevcChoice942 chooseHevc942(const std::string& sdp,const HevcSps942& s,int fps,std::ostream& log){
 auto m=videoOffer941(sdp);HevcChoice942 c;c.mid=m.mid;for(int pt:m.payloads){try{auto f=parseHevcFormat942(sdp,pt);if(f.rtp!="h265/90000")continue;log<<"[HEVC OFFER] pt="<<pt<<" fmtp=";for(auto& kv:f.p)log<<kv.first.substr(0,64)<<"="<<kv.second.substr(0,128)<<";";log<<std::endl;auto fmt=hevcFmtp942(f,s,fps);if(c.pt<0){c.pt=pt;c.fmtp=fmt;c.offered=f;}log<<"[HEVC MATCH] pt="<<pt<<" receiver-level="<<recvLevel942(f)<<std::endl;}catch(const std::exception& e){log<<"[HEVC REJECT] pt="<<pt<<" "<<e.what()<<std::endl;}}return c;
}
inline bool localHevc942(const std::string& sdp,const HevcChoice942& c,const HevcSps942& s){try{auto m=videoOffer941(sdp);if(m.mid!=c.mid||m.payloads.size()!=1||m.payloads[0]!=c.pt)return false;auto f=parseHevcFormat942(sdp,c.pt);auto l=number942(f,"level-id",93);return f.direction=="sendonly"&&f.rtp=="h265/90000"&&symmetric942(f)==symmetric942(c.offered)&&l>=uint64_t(s.level)&&l<=uint64_t(recvLevel942(c.offered))&&hevcLevel942(int(l))&&recvLevel942(f)<=recvLevel942(c.offered)&&number942(f,"sprop-max-don-diff",0)==0;}catch(...){return false;}}

inline bool hevcIdrHeaders942(const std::vector<std::byte>& data){
 auto p=annexBToLength(data);bool vps=false,sps=false,pps=false,idr=false;
 for(size_t i=0;i+4<=p.size();){size_t len=0;for(int k=0;k<4;++k)len=(len<<8)|std::to_integer<unsigned>(p[i+k]);i+=4;if(len<2||len>p.size()-i)return false;auto a=std::to_integer<unsigned>(p[i]),b=std::to_integer<unsigned>(p[i+1]);if((a&0x81)||(b>>3)||(b&7)!=1)return false;auto type=(a>>1)&63;if(type==32)vps=true;if(type==33)sps=true;if(type==34)pps=true;if(type==19||type==20){if(!vps||!sps||!pps)return false;idr=true;}i+=len;}
 return vps&&sps&&pps&&idr;
}
