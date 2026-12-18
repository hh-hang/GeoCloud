#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <sstream>
#include <iomanip>
#include <regex>
#include <map>
#include <cctype>
#include <vector>
#include <stdexcept>
inline std::string spsProfile(const unsigned char* p,size_t n){
 for(size_t i=0;i+6<n;++i){if(p[i]==0&&p[i+1]==0&&p[i+2]==1&&(p[i+3]&31)==7){std::ostringstream o; for(size_t k=i+4;k<i+7;++k)o<<std::hex<<std::setw(2)<<std::setfill('0')<<unsigned(p[k]);return o.str();}}
 throw std::runtime_error("NVENC sequence header has no Annex-B SPS");
}
inline bool constrainedBaseline(const std::string& s){if(s.size()!=6)return false;unsigned p=std::stoul(s.substr(0,2),nullptr,16), c=std::stoul(s.substr(2,2),nullptr,16);return (p==0x42&&(c&0x4f)==0x40)||(p==0x4d&&(c&0x8f)==0x80)||(p==0x58&&(c&0xcf)==0xc0);}
// 针对单一 offered H264 payload 的窄 RFC 6184 校验器。不重写 SDP。
struct NegotiationError : std::runtime_error {using std::runtime_error::runtime_error;};
struct H264Answer {bool ok=false;std::string reason,detail;bool levelOnly=false;bool asymmetry=false;bool explicitMaxBr=false;};
// 仅经验证的低 Level 拒绝可放宽；绝不绕过编解码/格式/方向检查。
enum class H264Policy { Strict, Compatible, Force };
inline H264Policy parseH264Policy(const std::string& s){if(s=="strict")return H264Policy::Strict;if(s=="compatible")return H264Policy::Compatible;if(s=="force")return H264Policy::Force;throw std::runtime_error("Invalid H264 policy");}
inline const char* h264PolicyName(H264Policy p){return p==H264Policy::Strict?"strict":p==H264Policy::Compatible?"compatible":"force";}
inline bool allowLevelException(const H264Answer& a,H264Policy p,bool loopback,bool exactProbe){return !a.ok&&a.levelOnly&&a.asymmetry&&!a.explicitMaxBr&&loopback&&(p==H264Policy::Force||(p==H264Policy::Compatible&&exactProbe));}
struct CompatibilityError : std::runtime_error {using std::runtime_error::runtime_error;};
inline std::string lowerAscii(std::string s){for(char& c:s)c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));return s;}
inline std::string trimSdp(std::string s){auto a=s.find_first_not_of(" \t\r\n");if(a==std::string::npos)return {};return s.substr(a,s.find_last_not_of(" \t\r\n")-a+1);}
inline bool hexString(const std::string& s,size_t n){return s.size()==n&&s.find_first_not_of("0123456789abcdefABCDEF")==std::string::npos;}
inline int levelRank(const std::string& s){if(!hexString(s,6))return -1;int level=std::stoi(s.substr(4),nullptr,16),flags=std::stoi(s.substr(2,2),nullptr,16);if(level==11&&(flags&16))return 105;if(level==9)return 105;switch(level){case 10:case 11:case 12:case 13:case 20:case 21:case 22:case 30:case 31:case 32:case 40:case 41:case 42:case 50:case 51:case 52:case 60:case 61:case 62:return level*10;default:return -1;}}
inline H264Answer inspectH264Answer(const std::string& sdp,const std::string& requested,int pt=102,int width=0,int height=0,int fps=0,bool remoteOffer=false){
 H264Answer r;auto reject=[&](std::string why){r.reason=std::move(why);return r;};
 if(!hexString(requested,6)||levelRank(requested)<0)return reject("invalid local SPS profile-level-id");
 std::istringstream in(sdp);std::string line,fmt,rtp,direction="sendrecv",sessionDirection="sendrecv";bool video=false,seen=false,active=false,payload=false;const auto p=std::to_string(pt);
 while(std::getline(in,line)){line=trimSdp(line);if(line.rfind("m=",0)==0){if(video)break;video=line.rfind("m=video ",0)==0;if(video){seen=true;direction=sessionDirection;std::istringstream m(line.substr(2));std::string kind,transport,port,t;m>>kind>>port>>transport;active=port!="0"&&!port.empty();while(m>>t)if(t==p)payload=true;}continue;}
  if(line=="a=recvonly"||line=="a=sendrecv"||line=="a=sendonly"||line=="a=inactive"){if(video)direction=line.substr(2);else if(!seen)sessionDirection=line.substr(2);}
  if(video){if(line.rfind("a=fmtp:"+p+" ",0)==0)fmt=line.substr(8+p.size());if(line.rfind("a=rtpmap:"+p+" ",0)==0)rtp=lowerAscii(trimSdp(line.substr(10+p.size())));}
 }
 if(!seen||!active)return reject("video m-line rejected or missing");if(!payload)return reject("offered H264 payload "+p+" absent from answer");if(direction!="recvonly"&&direction!="sendrecv")return reject("answer video direction cannot receive: "+direction);
 if(rtp!="h264/90000")return reject("payload "+p+" is not H264/90000: "+rtp);
 std::map<std::string,std::string> params;std::istringstream f(fmt);std::string part;while(std::getline(f,part,';')){auto eq=part.find('=');if(eq==std::string::npos)continue;auto k=lowerAscii(trimSdp(part.substr(0,eq)));auto v=lowerAscii(trimSdp(part.substr(eq+1)));if(!params.emplace(k,v).second)return reject("duplicate fmtp parameter: "+k);}
 auto a=params["profile-level-id"];r.detail="local="+requested+" answer="+a+" packetization="+params["packetization-mode"]+" asymmetry="+params["level-asymmetry-allowed"]+" max-recv-level="+params["max-recv-level"]+" max-fs="+params["max-fs"]+" max-mbps="+params["max-mbps"]+" max-br="+params["max-br"];
 if(params["packetization-mode"]!="1")return reject("packetization-mode 1 required");if(!hexString(a,6)||levelRank(a)<0)return reject("missing or invalid answer profile-level-id");
 if(!(constrainedBaseline(a)&&constrainedBaseline(requested))&&lowerAscii(a.substr(0,4))!=lowerAscii(requested.substr(0,4)))return reject("H264 sub-profile mismatch");
 auto asym=params["level-asymmetry-allowed"];if(!asym.empty()&&asym!="0"&&asym!="1")return reject("invalid level-asymmetry-allowed");
 int receiver=levelRank(a),required=levelRank(requested);auto maxRecv=params["max-recv-level"];
 if(!maxRecv.empty()){if(!hexString(maxRecv,4))return reject("invalid max-recv-level");int extended=levelRank(a.substr(0,2)+maxRecv);if(extended<=receiver)return reject("max-recv-level must exceed default level");if(asym=="1")receiver=extended;}
 if(!remoteOffer&&asym!="1"&&levelRank(a)>required)return reject("answer level upgrade without asymmetry");
 // 可选扩展为接收端能力声明，非允许重标 SPS。
 auto readLimit=[&](const std::string& k)->long long{const auto& v=params[k];if(v.empty())return 0;if(v.size()>12||v.find_first_not_of("0123456789")!=std::string::npos)return -1;auto n=std::stoll(v);return n>0?n:-1;};
 const auto maxFs=readLimit("max-fs"),maxMbps=readLimit("max-mbps"),maxBr=readLimit("max-br");
 if(maxBr&&maxBr<5000)return reject("receiver max-br below configured 5 Mbps (conservative)");
 if(maxFs<0||maxMbps<0||maxBr<0)return reject("invalid H264 receiver capability extension");
 if(width>0&&height>0&&fps>0){long long fs=((width+15)/16LL)*((height+15)/16LL),mbps=fs*fps;r.detail+=" required-fs="+std::to_string(fs)+" required-mbps="+std::to_string(mbps);if(maxFs&&maxFs<fs)return reject("receiver max-fs below requested frame size");if(maxMbps&&maxMbps<mbps)return reject("receiver max-mbps below requested frame rate");}
 // 仅凭 max-fs/max-mbps 不能证明完整 level 合规（DPB、CPB、BR 等）。
 if(receiver<required){r.levelOnly=true;r.asymmetry=asym=="1";r.explicitMaxBr=maxBr!=0;return reject("receiver level below actual SPS; no full higher-level capability declared; retry a lower resolution/FPS");}
 r.ok=true;r.reason="compatible";return r;
}
inline bool answerCompatible(const std::string& sdp,const std::string& profile){return inspectH264Answer(sdp,profile).ok;}
inline std::vector<std::byte> annexBToLength(const std::vector<std::byte>& data){
  std::vector<std::byte> packed;size_t start=0;bool have=false;
  auto append=[&](size_t a,size_t b){while(b>a&&data[b-1]==std::byte{0})--b;if(b<=a)return;uint32_t n=static_cast<uint32_t>(b-a);for(int k=24;k>=0;k-=8)packed.push_back(std::byte((n>>k)&255));packed.insert(packed.end(),data.begin()+a,data.begin()+b);};
  for(size_t i=0;i+2<data.size();){size_t code=0;if(i+3<data.size()&&data[i]==std::byte{0}&&data[i+1]==std::byte{0}&&data[i+2]==std::byte{0}&&data[i+3]==std::byte{1})code=4;else if(data[i]==std::byte{0}&&data[i+1]==std::byte{0}&&data[i+2]==std::byte{1})code=3;if(code){if(have)append(start,i);start=i+code;have=true;i=start;}else ++i;}if(have)append(start,data.size());if(packed.empty())throw std::runtime_error("Invalid Annex-B access unit");
  return packed;
}
