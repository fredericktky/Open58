#include "cuda_scheduler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>

namespace hdz::cuda {

bool Scheduler::init(Runtime *rt) {
  if (!rt) return false;
  rt_ = rt;
  if (!rt_->stream_create(sync_stream_)) return false;
  for (int i = 0; i < kStreams; i++) {
    if (!rt_->stream_create(streams_[i]) || !rt_->event_create(events_[i])) return false;
  }
  // Intentionally detached daemon thread matching Runtime's process-lifetime singleton (avoids WDDM static-dtor
  // teardown races on Windows process exit).
  std::thread([this] { worker_loop(); }).detach();
  return true;
}

Scheduler *Scheduler::get() {
  Runtime *rt = Runtime::get();
  if (!rt) return nullptr;
  static std::once_flag once;
  static Scheduler *sched = nullptr;
  std::call_once(once, [rt] {
    auto *s = new Scheduler();
    if (s->init(rt)) sched = s;
    else delete s;
  });
  return sched;
}

std::shared_ptr<Scheduler::Ticket> Scheduler::submit_async_3phase(EnqueueFn h2d, EnqueueFn compute, EnqueueFn d2h,
                                                                  uint64_t lane) {
  auto t = std::make_shared<Ticket>();
  {
    std::lock_guard<std::mutex> l(qm_);
    queue_.push_back(Job{std::move(h2d), std::move(compute), std::move(d2h), t, lane});
  }
  qcv_.notify_one();
  return t;
}

void Scheduler::worker_loop() {
  rt_->name_thread("cuda scheduler");
  rt_->ensure_ctx();
  std::vector<Job> batch;
  batch.reserve(64);
  std::vector<bool> ok;
  ok.reserve(64);

  // Each caller's lane has a stream of its own (up to 32 of them).
  using Clock = std::chrono::steady_clock;
  uint64_t slot_key[kStreams] = {};
  int next_slot = 0;
  auto stream_for = [&](uint64_t lane) -> int {
    if (!lane) return (next_slot++) & (kStreams - 1);
    for (int i = 0; i < kStreams; i++) {
      if (slot_key[i] == lane) return i;
    }
    const int s = (next_slot++) & (kStreams - 1);
    slot_key[s] = lane;
    return s;
  };

  static const bool stat_on = std::getenv("KEPYUR_SCHED_STAT") != nullptr;
  uint64_t stat_batches = 0, stat_jobs = 0;
  double stat_sync_ms = 0.0, stat_enq_ms = 0.0;

  for (;;) {
    batch.clear();
    {
      std::unique_lock<std::mutex> l(qm_);
      qcv_.wait(l, [&] { return !queue_.empty(); });
      batch.swap(queue_);
    }

    const auto t_enq0 = Clock::now();
    const size_t n = batch.size();
    ok.assign(n, true);
    bool used[kStreams] = {};
    int stream_of[64];
    std::vector<int> stream_of_big;
    int *s_idx = n <= 64 ? stream_of : (stream_of_big.resize(n), stream_of_big.data());

    for (size_t i = 0; i < n; i++) {
      const int si = stream_for(batch[i].lane);
      s_idx[i] = si;
      used[si] = true;
    }

    // Breadth-first 3-phase submission:
    // Phase 1: enqueue all H2D copies first so no feed's upload stalls behind another feed's D2H on GeForce's copy engine.
    for (size_t i = 0; i < n; i++) {
      if (batch[i].h2d) ok[i] = batch[i].h2d(rt_, streams_[s_idx[i]]);
    }
    // Phase 2: enqueue all GPU compute kernels concurrently across streams (all active feeds execute across all SMs).
    for (size_t i = 0; i < n; i++) {
      if (ok[i] && batch[i].compute) ok[i] = batch[i].compute(rt_, streams_[s_idx[i]]);
    }
    // Phase 3: enqueue all D2H copies after compute.
    for (size_t i = 0; i < n; i++) {
      if (ok[i] && batch[i].d2h) ok[i] = batch[i].d2h(rt_, streams_[s_idx[i]]);
    }

    // GPU-side barrier from every active stream into sync_stream_, then ONE single WDDM cuStreamSynchronize().
    bool sync_ok = true;
    for (int si = 0; si < kStreams; si++) {
      if (!used[si]) continue;
      if (!rt_->event_record(events_[si], streams_[si]) || !rt_->stream_wait_event(sync_stream_, events_[si])) {
        sync_ok = false;
      }
    }
    const auto t_sync0 = Clock::now();
    if (sync_ok) sync_ok = rt_->stream_sync(sync_stream_);
    const auto t_sync1 = Clock::now();

    if (stat_on) {
      stat_batches++;
      stat_jobs += n;
      stat_enq_ms += std::chrono::duration<double, std::milli>(t_sync0 - t_enq0).count();
      stat_sync_ms += std::chrono::duration<double, std::milli>(t_sync1 - t_sync0).count();
      if ((stat_batches & 255ull) == 0ull) {
        std::fprintf(stderr, "[SCHED] batches=%llu jobs=%llu avg_batch=%.2f avg_enq=%.3fms avg_sync=%.3fms\n",
                     (unsigned long long)stat_batches, (unsigned long long)stat_jobs,
                     double(stat_jobs) / double(stat_batches), stat_enq_ms / double(stat_batches),
                     stat_sync_ms / double(stat_batches));
      }
    }

    for (size_t i = 0; i < n; i++) {
      auto &t = batch[i].ticket;
      {
        std::lock_guard<std::mutex> l(t->m);
        t->ok = ok[i] && sync_ok;
        t->done = true;
      }
      t->cv.notify_one();
    }
  }
}

}  // namespace hdz::cuda
