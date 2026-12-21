#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "concurrent_queue/vyukov_bounded_queue.h"

namespace concurrent_queue {

template <typename T, size_t ShardCount = 16>
class ShardedVyukovQueue {
 public:
  // Throughput-oriented wrapper around multiple Vyukov queues. It keeps FIFO
  // within each shard, but not a single global FIFO order across shards.
  explicit ShardedVyukovQueue(size_t buffer_size)
      : shard_mask_(ShardCount - 1),
        capacity_per_shard_(NormalizeCapacity(buffer_size)),
        instance_id_(next_instance_id_.fetch_add(1, std::memory_order_relaxed)),
        shards_(ShardCount) {
    static_assert((ShardCount >= 2) && ((ShardCount & (ShardCount - 1)) == 0),
                  "ShardCount must be a power of two and >= 2");
    for (size_t i = 0; i < ShardCount; ++i) {
      shards_[i] = std::make_unique<dvyukov::mpmc_bounded_queue<T>>(capacity_per_shard_);
    }
  }

  bool Enqueue(const T& data) {
    static thread_local uint64_t producer_owner_id = 0;
    static thread_local size_t producer_shard = 0;
    if (producer_owner_id != instance_id_) {
      producer_owner_id = instance_id_;
      producer_shard = next_producer_shard_.fetch_add(1, std::memory_order_relaxed) & shard_mask_;
    }
    for (size_t attempt = 0; attempt < ShardCount; ++attempt) {
      const size_t shard = (producer_shard + attempt) & shard_mask_;
      if (shards_[shard]->enqueue(data)) {
        producer_shard = shard;
        return true;
      }
    }
    return false;
  }

  bool Dequeue(T& data) {
    static thread_local uint64_t consumer_owner_id = 0;
    static thread_local size_t consumer_next_shard = 0;
    if (consumer_owner_id != instance_id_) {
      consumer_owner_id = instance_id_;
      consumer_next_shard =
          next_consumer_shard_.fetch_add(1, std::memory_order_relaxed) & shard_mask_;
    }
    for (size_t attempt = 0; attempt < ShardCount; ++attempt) {
      const size_t shard = (consumer_next_shard + attempt) & shard_mask_;
      if (shards_[shard]->dequeue(data)) {
        consumer_next_shard = (shard + 1) & shard_mask_;
        return true;
      }
    }
    return false;
  }

  size_t ShardCapacity() const { return capacity_per_shard_; }

 private:
  static size_t RoundUpPowerOfTwo(size_t value) {
    size_t power = 2;
    while (power < value) {
      power <<= 1U;
    }
    return power;
  }

  static size_t NormalizeCapacity(size_t total_capacity) {
    const size_t per_shard = std::max<size_t>(2, (total_capacity + ShardCount - 1) / ShardCount);
    return RoundUpPowerOfTwo(per_shard);
  }

  const size_t shard_mask_;
  const size_t capacity_per_shard_;
  const uint64_t instance_id_;
  static inline std::atomic<uint64_t> next_instance_id_{1};
  // Cold members: shard selection is cached in thread_local state, so these are
  // not per-operation hotspots and do not need cache-line padding.
  std::vector<std::unique_ptr<dvyukov::mpmc_bounded_queue<T>>> shards_;
  std::atomic<size_t> next_producer_shard_{0};
  mutable std::atomic<size_t> next_consumer_shard_{0};
};

}  // namespace concurrent_queue
