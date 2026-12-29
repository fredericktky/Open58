// Shared single-thread, multi-stream CUDA batch scheduler for multi-feed HDZero (up to 9+ feeds).
//
// On Windows WDDM, multiple threads calling cuStreamSynchronize() or cuEventSynchronize() concurrently contend on
// dxgkrnl's global lock and spin CPU cores. Routing all GPU submission AND waiting through one dedicated worker
// thread eliminates WDDM contention:
//   - Distinct caller lanes map deterministically onto 32 non-blocking CUDA streams (zero hash collisions across
//     9+ FrontEnds + 9+ BlockDecoders + 5+ Split80s).
//   - Whatever is queued when the last batch ends goes as ONE breadth-first 3-phase batch (all H2Ds -> all Computes ->
//     all D2Hs) -> ONE single cuStreamSynchronize() sleeping under CU_CTX_SCHED_BLOCKING_SYNC.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "cuda_runtime.h"

namespace hdz::cuda {

class Scheduler {
 public:
  using EnqueueFn = std::function<bool(const Runtime *, CUstream)>;

  struct Ticket {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    bool ok = false;

    bool wait() {
      std::unique_lock<std::mutex> l(m);
      cv.wait(l, [&] { return done; });
      return ok;
    }
  };

  // Returns the process-wide scheduler singleton (or nullptr if CUDA is unavailable).
  static Scheduler *get();

  // Submits a 3-phase GPU job (H2D -> Compute -> D2H) asynchronously.
  // The scheduler runs all queued jobs' H2D first, then all Compute concurrently across GPU SMs, then all D2H,
  // avoiding WDDM copy-engine false serialization across feeds.
  std::shared_ptr<Ticket> submit_async_3phase(EnqueueFn h2d, EnqueueFn compute, EnqueueFn d2h, uint64_t lane = 0);

  bool run_3phase(EnqueueFn h2d, EnqueueFn compute, EnqueueFn d2h, uint64_t lane = 0) {
    auto t = submit_async_3phase(std::move(h2d), std::move(compute), std::move(d2h), lane);
    return t ? t->wait() : false;
  }

  // Submits a single-phase GPU job asynchronously and returns a Ticket to wait on later.
  // Jobs with the same non-zero `lane` serialize onto the same CUDA stream; distinct lanes run concurrently.
  std::shared_ptr<Ticket> submit_async(EnqueueFn fn, uint64_t lane = 0) {
    return submit_async_3phase(nullptr, std::move(fn), nullptr, lane);
  }

  // Submits a GPU job and waits for completion.
  bool run(EnqueueFn fn, uint64_t lane = 0) {
    auto t = submit_async(std::move(fn), lane);
    return t ? t->wait() : false;
  }

 private:
  struct Job {
    EnqueueFn h2d;
    EnqueueFn compute;
    EnqueueFn d2h;
    std::shared_ptr<Ticket> ticket;
    uint64_t lane = 0;
  };

  static constexpr int kStreams = 32;

  Scheduler() = default;
  bool init(Runtime *rt);
  void worker_loop();

  Runtime *rt_ = nullptr;
  CUstream streams_[kStreams] = {};
  CUevent events_[kStreams] = {};
  CUstream sync_stream_ = nullptr;

  std::mutex qm_;
  std::condition_variable qcv_;
  std::vector<Job> queue_;
};

}  // namespace hdz::cuda
