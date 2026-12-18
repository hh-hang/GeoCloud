#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../src/render/h264_utils.h"
#include <cassert>
#include <iostream>
static std::string answer(const std::string& fmt,const std::string& port="9",const std::string& pt="102",const std::string& direction="recvonly",const std::string& codec="H264/90000"){
 return "v=0\r\nm=video "+port+" UDP/TLS/RTP/SAVPF "+pt+"\r\na="+direction+"\r\na=rtpmap:102 "+codec+"\r\na=fmtp:102 "+fmt+"\r\n";
}
int main(){
 unsigned char raw[]={0,0,0,1,0x67,0x42,0xc0,0x1f,0x80,0,0,1,0x68,0x80};
 assert(spsProfile(raw,sizeof(raw))=="42c01f");
 std::vector<std::byte> b;for(auto c:raw)b.push_back(std::byte(c));
 auto p=annexBToLength(b);assert(p.size()==15);assert(p[3]==std::byte{5}&&p[4]==std::byte{0x67}&&p[12]==std::byte{2}&&p[13]==std::byte{0x68});
 const auto low="profile-level-id=42e01f;packetization-mode=1;level-asymmetry-allowed=1";
 assert(answerCompatible(answer(low),"42c01f"));
 assert(!answerCompatible(answer(low),"42c02a"));
 assert(!answerCompatible(answer(low),"64001f"));
 assert(answerCompatible(answer("PROFILE-LEVEL-ID=42E02A; packetization-mode = 1; level-asymmetry-allowed=1"),"42c02a"));
 assert(answerCompatible(answer(std::string(low)+";max-recv-level=e02a"),"42c02a"));
 assert(!answerCompatible(answer("profile-level-id=42e01f;packetization-mode=1;max-recv-level=e02a"),"42c02a"));
 assert(!answerCompatible(answer("profile-level-id=42e02a;packetization-mode=1;level-asymmetry-allowed=0"),"42c01f"));
 assert(!answerCompatible(answer(std::string(low)+";max-fs=8160;max-mbps=489600"),"42c02a"));
 assert(!inspectH264Answer(answer("profile-level-id=42e02a;packetization-mode=1;max-fs=3600"),"42c02a",102,1920,1080,60).ok);
 assert(!inspectH264Answer(answer("profile-level-id=42e02a;packetization-mode=1;max-mbps=245760"),"42c02a",102,1920,1080,60).ok);
 assert(inspectH264Answer(answer("profile-level-id=42e02a;packetization-mode=1;max-fs=8704;max-mbps=522240"),"42c02a",102,1920,1080,60).ok);
 assert(!answerCompatible(answer(low,"0"),"42c01f"));
 assert(!answerCompatible(answer(low,"9","103"),"42c01f"));
 assert(!answerCompatible(answer(low,"9","102","inactive"),"42c01f"));
 assert(!answerCompatible(answer(low,"9","102","recvonly","VP8/90000"),"42c01f"));
 assert(!answerCompatible(answer("profile-level-id=42e01f;packetization-mode=0"),"42c01f"));
 assert(!answerCompatible(answer("profile-level-id=42e01f;packetization-mode=1;packetization-mode=0"),"42c01f"));
 assert(!answerCompatible(answer("profile-level-id=42e0zz;packetization-mode=1"),"42c01f"));
 assert(!answerCompatible(answer(std::string(low)+";max-recv-level=zzz"),"42c01f"));
 assert(!answerCompatible("v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 102\r\na=recvonly\r\na=rtpmap:102 H264/90000\r\nm=audio 9 UDP/TLS/RTP/SAVPF 102\r\na=fmtp:102 "+std::string(low)+"\r\n","42c01f"));
 assert(levelRank("42f00b")<levelRank("42e00b"));
 auto lowVerdict=inspectH264Answer(answer(low),"42c02a",102,1920,1080,60);
 assert(!lowVerdict.ok&&lowVerdict.levelOnly);
 assert(!allowLevelException(lowVerdict,H264Policy::Strict,true,true));
 assert(allowLevelException(lowVerdict,H264Policy::Compatible,true,true));
 assert(!allowLevelException(lowVerdict,H264Policy::Compatible,true,false));
 assert(!allowLevelException(lowVerdict,H264Policy::Compatible,false,true));
 assert(allowLevelException(lowVerdict,H264Policy::Force,true,false));
 assert(!allowLevelException(lowVerdict,H264Policy::Force,false,true));
 for(auto bad:{answer(low,"0"),answer(low,"9","103"),answer(low,"9","102","inactive"),answer(low,"9","102","recvonly","VP8/90000"),answer("profile-level-id=64001f;packetization-mode=1;level-asymmetry-allowed=1"),answer("profile-level-id=42e01f;packetization-mode=0;level-asymmetry-allowed=1"),answer(std::string(low)+";max-fs=3600"),answer(std::string(low)+";max-mbps=100000"),answer(std::string(low)+";max-br=1000"),answer("profile-level-id=42e01f;packetization-mode=1;level-asymmetry-allowed=0")}){
   auto v=inspectH264Answer(bad,"42c02a",102,1920,1080,60);assert(!allowLevelException(v,H264Policy::Force,true,true));
 }
 bool rejected=false;try{annexBToLength({std::byte{0x55}});}catch(...){rejected=true;}assert(rejected);
 std::cout<<"H264 SDP / ANNEX-B TEST: PASS\n";
}
