#pragma once
#include "h264_utils.h"
#include <set>
struct VideoOffer941 {std::string mid; std::vector<int> payloads;};
inline VideoOffer941 videoOffer941(const std::string& sdp){
 VideoOffer941 out;std::istringstream in(sdp);std::string line;bool video=false;int count=0;std::set<int> seen;
 while(std::getline(in,line)){line=trimSdp(line);if(line.rfind("m=",0)==0){video=line.rfind("m=video ",0)==0;if(video){if(++count!=1)throw NegotiationError("Exactly one video m-line required");std::istringstream m(line.substr(2));std::string k,port,transport,pt;m>>k>>port>>transport;if(port=="0"||transport!="UDP/TLS/RTP/SAVPF")throw NegotiationError("Inactive or unsupported video transport");while(m>>pt){if(pt.empty()||pt.size()>3||pt.find_first_not_of("0123456789")!=std::string::npos)throw NegotiationError("Invalid payload");int n=std::stoi(pt);if(n>127||!seen.insert(n).second)throw NegotiationError("Invalid/duplicate payload");out.payloads.push_back(n);}}}else if(video&&line.rfind("a=mid:",0)==0){if(!out.mid.empty())throw NegotiationError("Duplicate video mid");out.mid=line.substr(6);}}
 if(count!=1||out.mid.empty()||out.mid.size()>64||out.mid.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.")!=std::string::npos)throw NegotiationError("Invalid video mid");return out;
}
struct Choice941 {int pt=-1;std::string mid;bool asym=false;std::vector<std::pair<int,H264Answer>> diagnostics;};
inline Choice941 choose941(const std::string& sdp,const std::string& actual,int w,int h,int fps){
 auto m=videoOffer941(sdp);Choice941 c;c.mid=m.mid;for(int pt:m.payloads){auto v=inspectH264Answer(sdp,actual,pt,w,h,fps,true);c.diagnostics.emplace_back(pt,v);if(v.ok&&c.pt<0){c.pt=pt;c.asym=v.detail.find(" asymmetry=1 ")!=std::string::npos;}}return c;
}
// 校验库生成的 answer 含所选 payload 且方向可发送。
// 仅解析时使用方向反转的副本；线上 SDP 不改。
inline bool localAnswer941(const std::string& sdp,const std::string& actual,int pt,const std::string& mid,int w,int h,int fps){
 try{auto m=videoOffer941(sdp);if(m.mid!=mid||m.payloads.size()!=1||m.payloads[0]!=pt)return false;std::istringstream in(sdp);std::string line,copy;bool video=false,send=false;while(std::getline(in,line)){line=trimSdp(line);if(line.rfind("m=",0)==0)video=line.rfind("m=video ",0)==0;if(video&&line=="a=sendonly"){send=true;line="a=recvonly";}copy+=line+"\r\n";}return send&&inspectH264Answer(copy,actual,pt,w,h,fps).ok;}catch(...){return false;}
}
