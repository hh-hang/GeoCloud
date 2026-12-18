#include "../src/render/pipeline_worker.h"
#include <vector>
#include <iostream>
#include <stdexcept>
int main(){std::vector<int> observed;std::vector<std::future<void>> jobs;{PipelineWorker w;for(int i=0;i<1000;i++)jobs.push_back(w.push([&,i]{observed.push_back(i);}));for(auto& j:jobs)j.get();auto e=w.push([]{throw std::runtime_error("expected");});bool caught=false;try{e.get();}catch(const std::runtime_error&){caught=true;}if(!caught)return 1;w.push([&]{observed.push_back(1000);});}if(observed.size()!=1001)return 2;for(int i=0;i<1001;i++)if(observed[i]!=i)return 3;std::cout<<"PIPELINE WORKER TEST: PASS\n";}
