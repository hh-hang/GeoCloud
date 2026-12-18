#pragma once
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <cmath>
#include <cstdlib>
// 单命令邮箱，作用域为监督进程生成的会话。仅 producer 访问渲染器；加载线程只构建 CPU 场景节点。
struct SceneJobs {
 using Path=std::filesystem::path;
 Path request, result;
 uint64_t generation;
 Json job;
 std::future<vsg::ref_ptr<vsg::Node>> loader;
 explicit SceneJobs(uint64_t g,std::wstring controlBase={}):generation(g){
  if(!controlBase.empty()){request=Path(controlBase);request+=L".scene-request";result=Path(controlBase);result+=L".scene-result";}
  else if(auto p=_wgetenv(L"GEOCLOUD_STOP_FILE")){request=Path(p);request+=L".scene-request";result=Path(p);result+=L".scene-result";}
 }
 bool active()const{return !job.is_null();}
 void publish(const char* state,const std::string& error={},const Json& extra=Json::object()){
  Json j=extra;j["jobId"]=job.at("jobId");j["state"]=state;j["operation"]=job.at("operation");if(!error.empty())j["error"]=error;
  auto tmp=result;tmp+=L".tmp";{std::ofstream out(tmp,std::ios::binary|std::ios::trunc);out<<j.dump(-1,' ',true,Json::error_handler_t::replace);if(!out)throw std::runtime_error("Cannot write scene result");}
  bool published=false;for(int i=0;i<20&&!published;++i){published=MoveFileExW(tmp.c_str(),result.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=0;if(!published)Sleep(5);}if(!published)throw std::runtime_error("Cannot publish scene result");
  std::cout<<"[SCENE JOB] "<<j.dump(-1,' ',true,Json::error_handler_t::replace)<<std::endl;
 }
 void poll(){
  if(active()||request.empty()||!std::filesystem::exists(request))return;
  {std::ifstream in(request,std::ios::binary);in>>job;}
  std::filesystem::remove(request);
  if(job.value("generation",uint64_t(-1))!=generation){finish("cancelled","Stale connection generation");return;}
  if(job.at("operation")=="load"){
   auto path=job.at("path").get<std::string>();publish("reading");
   if(!path.empty())loader=std::async(std::launch::async,[path]{auto options=vsg::Options::create();options->add(vsgXchange::all::create());auto node=vsg::read_cast<vsg::Node>(vsg::Path(path),options);if(!node)throw std::runtime_error("Model read failed");return node;});
  }
 }
 bool ready(){return active()&&(!loader.valid()||loader.wait_for(std::chrono::seconds(0))==std::future_status::ready);}
 void finish(const char* state,const std::string& error={},const Json& extra=Json::object()){publish(state,error,extra);job=nullptr;}
 void cancel(){if(!active()&&!request.empty()&&std::filesystem::exists(request)){std::ifstream in(request,std::ios::binary);in>>job;in.close();std::filesystem::remove(request);}if(active()){if(loader.valid()){try{loader.get();}catch(...){}}finish("cancelled","Connection ended before scene commit");}}
};
