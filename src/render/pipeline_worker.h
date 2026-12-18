#pragma once
#include <condition_variable>
#include <deque>
#include <future>
#include <functional>
#include <mutex>
#include <thread>
#include <stdexcept>
class PipelineWorker {
 std::mutex mutex; std::condition_variable cv; std::deque<std::packaged_task<void()>> queue; bool closing=false; std::thread worker;
 void loop(){for(;;){std::packaged_task<void()> job;{std::unique_lock<std::mutex> lock(mutex);cv.wait(lock,[&]{return closing||!queue.empty();});if(queue.empty())return;job=std::move(queue.front());queue.pop_front();}job();}}
public:
 PipelineWorker():worker([this]{loop();}){} PipelineWorker(const PipelineWorker&)=delete;
 std::future<void> push(std::function<void()> fn){std::packaged_task<void()> job(std::move(fn));auto result=job.get_future();{std::lock_guard<std::mutex> lock(mutex);if(closing)throw std::runtime_error("Worker closed");queue.push_back(std::move(job));}cv.notify_one();return result;}
 ~PipelineWorker(){{std::lock_guard<std::mutex> lock(mutex);closing=true;}cv.notify_all();if(worker.joinable())worker.join();}
};
