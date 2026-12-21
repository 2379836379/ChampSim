#ifndef PREFETCHER_MY_PREFETCHER_H
#define PREFETCHER_MY_PREFETCHER_H

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "chrono.h"
#include "modules.h"

class my_prefetcher : public champsim::modules::prefetcher
{
  friend struct my_prefetcher_test_access;
  using time_point = champsim::chrono::clock::time_point;
  using duration = champsim::chrono::clock::duration;
  static constexpr std::size_t HISTORY_SIZE = 64;
  static constexpr std::size_t DELTA_COUNT = 16;
  static constexpr std::size_t WAYS = 4;
  static constexpr uint64_t REGION_BYTES = 4096;
  static constexpr int64_t REQUEST_LIFETIME = 8192;
  enum source : std::size_t { PC_DELTA, PAGE_DELTA, STRIDE, NEXT_LINE, SOURCE_COUNT };

  struct tag_entry {
    bool valid = false;
    uint64_t key = 0;
    time_point last_used{};
  };
  struct history_item {
    uint64_t block = 0;
    time_point time{};
  };
  struct history_entry : tag_entry {
    std::array<history_item, HISTORY_SIZE> history{};
    std::size_t size = 0;
  };
  struct delta_item {
    int64_t delta = 0;
    unsigned count = 0;
  };
  struct delta_entry : tag_entry {
    std::array<delta_item, DELTA_COUNT> deltas{};
    std::array<delta_item, DELTA_COUNT> probation{};
    unsigned total = 0;
  };
  struct stream_entry : tag_entry {
    bool seen = false;
    bool matching = false;
    uint64_t block = 0;
    time_point time{};
    int64_t stride = 0;
    unsigned confidence = 0;
    int64_t interval = 0;
  };
  struct request_entry : tag_entry {
    time_point demand_time{};
    uint64_t pc = 0;
    uint64_t origin_pc = 0;
    bool demand_seen = false;
    bool fill_l1 = false;
    bool own_prefetch = false;
    source predictor = PC_DELTA;
  };
  struct line_entry {
    bool valid = false;
    uint64_t block = 0;
    duration latency{};
    bool unused_prefetch = false;
    source predictor = PC_DELTA;
    uint64_t origin_pc = 0;
  };
  struct buffered_request {
    uint64_t block = 0;
    bool fill_l1 = false;
    source predictor = PC_DELTA;
    double confidence = 0;
    time_point expires{};
    uint64_t origin_pc = 0;
    bool probe = false;
    int64_t stride = 0;
  };
  struct candidate {
    uint64_t block = 0;
    double confidence = 0;
    source predictor = PC_DELTA;
  };
  struct source_feedback {
    uint64_t useful = 0;
    uint64_t useless = 0;
    uint64_t late = 0;
    uint64_t issued_l1 = 0;
    uint64_t issued_l2 = 0;
    double accuracy = 0.75;
    time_point last_probe{};
  };
  struct context_feedback {
    unsigned useful = 0;
    unsigned useless = 0;
    time_point last_probe{};
  };
  struct feedback_entry : tag_entry {
    std::array<context_feedback, SOURCE_COUNT> sources{};
  };
  template <typename Entry, std::size_t Sets>
  using table = std::array<std::array<Entry, WAYS>, Sets>;

  table<history_entry, 128> pc_history{};
  table<history_entry, 64> page_history{};
  table<delta_entry, 128> pc_deltas{};
  table<delta_entry, 128> page_deltas{};
  table<stream_entry, 128> streams{};
  table<request_entry, 256> requests{};
  table<feedback_entry, 128> pc_feedback{};
  std::vector<line_entry> lines{};
  std::deque<buffered_request> buffer{};
  std::array<source_feedback, SOURCE_COUNT> feedback{};
  time_point feedback_time{};
  time_point retry_time{};
  uint64_t useful_count = 0;
  uint64_t useless_count = 0;
  uint64_t late_count = 0;
  uint64_t empty_training = 0;
  uint64_t expired_buffer = 0;
  uint64_t filtered_candidates = 0;
  uint64_t probe_candidates = 0;
  uint64_t delta_promotions = 0;
  uint64_t withdrawn_candidates = 0;
  uint64_t issued_probes = 0;
  uint64_t fallback_issued = 0;
  int64_t latency_cycles = 32;
  double accuracy = 0.75;

  static uint64_t index(uint64_t key) { return key ^ (key >> 7) ^ (key >> 17); }
  template <typename Entry, std::size_t Sets>
  static Entry* find(table<Entry, Sets>& storage, uint64_t key)
  {
    auto& set = storage[index(key) % Sets];
    auto it = std::find_if(set.begin(), set.end(), [key](const auto& entry) { return entry.valid && entry.key == key; });
    return it == set.end() ? nullptr : &*it;
  }
  template <typename Entry, std::size_t Sets>
  static Entry& allocate(table<Entry, Sets>& storage, uint64_t key, time_point now)
  {
    auto& set = storage[index(key) % Sets];
    auto victim = std::min_element(set.begin(), set.end(), [](const auto& a, const auto& b) {
      if (a.valid != b.valid)
        return !a.valid;
      return a.last_used < b.last_used;
    });
    *victim = {};
    victim->valid = true;
    victim->key = key;
    victim->last_used = now;
    return *victim;
  }
  template <typename Entry, std::size_t Sets>
  static Entry& touch(table<Entry, Sets>& storage, uint64_t key, time_point now)
  {
    auto* entry = find(storage, key);
    if (entry == nullptr)
      entry = &allocate(storage, key, now);
    entry->last_used = now;
    return *entry;
  }

  static uint64_t region(uint64_t block);
  request_entry* pending(uint64_t block, time_point now);
  line_entry* resident(uint64_t block);
  void remember(uint64_t block, uint64_t pc, time_point now);
  static void append(history_entry& entry, uint64_t block, time_point now, bool unique);
  bool update_stream(uint64_t block, uint64_t pc, time_point now);
  bool train(delta_entry& deltas, const history_entry& history, uint64_t block, time_point demand_time, duration latency);
  void learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency);
  void update_feedback(time_point now);
  double reliability(uint64_t pc, source predictor);
  static bool needs_l1_probe(double confidence, double measured_accuracy);
  static std::size_t fallback_budget(double pressure);
  bool probe_ready(const buffered_request& target, time_point now);
  time_point& probe_time(uint64_t pc, source predictor);
  bool viable(const buffered_request& target);
  double priority(const buffered_request& target);
  void rank_buffer();
  void reward(source predictor, bool useful, bool late = false, uint64_t origin_pc = 0);
  void predict(uint64_t block, uint64_t pc, time_point now, bool use_deltas = true, bool use_stream = true);
  bool issue(buffered_request target, time_point now);
  void defer(buffered_request target);
  void drain(time_point now);

public:
  using prefetcher::prefetcher;
  void prefetcher_initialize();
  void prefetcher_cycle_operate();
  void prefetcher_final_stats();
  uint32_t prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch, access_type type,
                                   uint32_t metadata_in);
  uint32_t prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, champsim::address evicted_addr, uint32_t metadata_in);
};
#endif
