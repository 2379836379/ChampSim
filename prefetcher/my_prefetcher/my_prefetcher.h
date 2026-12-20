#ifndef PREFETCHER_MY_PREFETCHER_H
#define PREFETCHER_MY_PREFETCHER_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "chrono.h"
#include "modules.h"

class my_prefetcher : public champsim::modules::prefetcher
{
  friend struct my_prefetcher_test_access;

  using time_point = champsim::chrono::clock::time_point;
  using duration = champsim::chrono::clock::duration;

  static constexpr std::size_t HISTORY_SIZE = 32;
  static constexpr std::size_t DELTA_COUNT = 8;
  static constexpr std::size_t WAYS = 4;
  static constexpr int64_t MAX_DELTA = 1024;
  static constexpr int64_t REQUEST_LIFETIME = 4096;

  struct history_entry {
    uint64_t block = 0;
    time_point time{};
  };

  struct delta_entry {
    int64_t delta = 0;
    unsigned count = 0;
  };

  struct context_entry {
    bool valid = false;
    uint64_t key = 0;
    time_point last_used{};
    std::array<history_entry, HISTORY_SIZE> history{};
    std::size_t head = 0;
    std::size_t size = 0;
    std::array<delta_entry, DELTA_COUNT> deltas{};
    unsigned total = 0;
    int64_t stride = 0;
    unsigned stride_confidence = 0;
    int64_t interval_cycles = 0;
  };

  struct request_entry {
    bool valid = false;
    uint64_t key = 0;
    time_point last_used{}; // Original request time, also used for replacement/expiry.
    time_point demand_time{};
    uint64_t pc = 0;
    bool demand_seen = false;
    bool own_prefetch = false;
  };

  struct recent_entry {
    bool valid = false;
    uint64_t key = 0;
    time_point last_used{};
    time_point expires{};
  };

  struct line_entry {
    bool valid = false;
    uint64_t block = 0;
    duration latency{};
    bool unused_prefetch = false;
  };

  struct candidate {
    uint64_t block = 0;
    unsigned confidence = 0;
  };

  template <typename Entry, std::size_t Sets>
  using table = std::array<std::array<Entry, WAYS>, Sets>;

  table<context_entry, 64> pc_table{};
  table<context_entry, 32> page_table{};
  table<request_entry, 64> requests{};
  table<recent_entry, 64> recent{};
  std::vector<line_entry> lines{};

  int64_t latency_cycles = 32;
  time_point feedback_time{};
  uint64_t useful_count = 0;
  uint64_t useless_count = 0;
  double accuracy = 0.8;

  template <typename Entry, std::size_t Sets>
  static Entry* find(table<Entry, Sets>& storage, uint64_t key)
  {
    auto& set = storage[(key ^ (key >> 6) ^ (key >> 12)) % Sets];
    for (auto& entry : set)
      if (entry.valid && entry.key == key)
        return &entry;
    return nullptr;
  }

  template <typename Entry, std::size_t Sets>
  static Entry& allocate(table<Entry, Sets>& storage, uint64_t key, time_point now)
  {
    auto& set = storage[(key ^ (key >> 6) ^ (key >> 12)) % Sets];
    auto* victim = &set.front();
    for (auto& entry : set) {
      if (!entry.valid) {
        victim = &entry;
        break;
      }
      if (entry.last_used < victim->last_used)
        victim = &entry;
    }
    *victim = {};
    victim->valid = true;
    victim->key = key;
    victim->last_used = now;
    return *victim;
  }

  request_entry* pending(uint64_t block, time_point now);
  line_entry* resident(uint64_t block);
  bool remember(context_entry& entry, uint64_t block, time_point now);
  void train(context_entry& entry, uint64_t block, time_point demand_time, duration latency);
  void learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency);
  void update_feedback(time_point now);
  void predict(uint64_t block, context_entry* pc, context_entry& page, time_point now);

public:
  using prefetcher::prefetcher;

  void prefetcher_initialize();
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch, access_type type,
                                   uint32_t metadata_in);
  uint32_t prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, champsim::address evicted_addr, uint32_t metadata_in);
};

#endif
