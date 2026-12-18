#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>
#include <stdexcept>
// 专由 RTP 发送线程持有。时间为单调秒。
struct ServiceSample { double time, latency, encode, queue, cudaWait, renderSubmit; uint64_t bytes; };
struct ServiceStats { double fps=0, mbps=0, mean=0, p95=0, p99=0, encode=0, queue=0, cudaWait=0, renderSubmit=0; size_t samples=0; };
class ServiceWindow {
 std::deque<ServiceSample> samples;
public:
 void push(ServiceSample s){if(!samples.empty()&&s.time<samples.back().time)throw std::runtime_error("Nonmonotonic sample");samples.push_back(s);while(samples.size()>240||(samples.size()>1&&s.time-samples.front().time>2.0))samples.pop_front();}
 ServiceStats stats() const {
  ServiceStats r; r.samples=samples.size();if(samples.empty())return r;
  std::vector<double> latency; latency.reserve(samples.size());uint64_t bytes=0;
  for(const auto& s:samples){latency.push_back(s.latency);r.mean+=s.latency;r.encode+=s.encode;r.queue+=s.queue;r.cudaWait+=s.cudaWait;r.renderSubmit+=s.renderSubmit;bytes+=s.bytes;}
  const double n=double(samples.size());r.mean/=n;r.encode/=n;r.queue/=n;r.cudaWait/=n;r.renderSubmit/=n;
  std::sort(latency.begin(),latency.end());r.p95=latency[size_t(std::ceil(n*.95))-1];r.p99=latency[size_t(std::ceil(n*.99))-1];
  double dt=samples.back().time-samples.front().time;if(dt>0){r.fps=(n-1)/dt;r.mbps=(bytes-samples.front().bytes)*8.0/dt/1e6;}return r;
 }
};
