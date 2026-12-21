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
  static constexpr std::size_t MAX_STRIDE_LOOKAHEAD = 24;
  static constexpr std::size_t WAYS = 4;
  static constexpr uint64_t REGION_BYTES = 4096;
  static constexpr int64_t REQUEST_LIFETIME = 8192;
  enum source : std::size_t { PC_DELTA, PAGE_DELTA, STRIDE, NEXT_LINE, PAGE_LINK, SOURCE_COUNT };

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
    unsigned crossings = 0;
  };
  struct delta_entry : tag_entry {
    std::array<delta_item, DELTA_COUNT> deltas{};
    unsigned total = 0;
  };
  struct stream_entry : tag_entry {
    bool seen = false;
    bool matching = false;
    bool single_line = true;
    uint64_t block = 0;
    time_point time{};
    int64_t stride = 0;
    unsigned confidence = 0;
    int64_t interval = 0;
  };
  struct page_link : tag_entry {
    uint64_t pc = 0;
    uint64_t next_page = 0;
    int64_t offset_delta = 0;
    unsigned confidence = 0;
    bool single_line = false;
  };
  struct request_entry : tag_entry {
    time_point demand_time{};
    uint64_t pc = 0;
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
  };
  struct buffered_request {
    uint64_t block = 0;
    bool fill_l1 = false;
    source predictor = PC_DELTA;
    double confidence = 0;
    time_point expires{};
  };
  struct candidate {
    uint64_t block = 0;
    double confidence = 0;
    source predictor = PC_DELTA;
    uint64_t distance = 0;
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
  template <typename Entry, std::size_t Sets>
  using table = std::array<std::array<Entry, WAYS>, Sets>;

  table<history_entry, 128> pc_history{};
  table<history_entry, 64> page_history{};
  table<delta_entry, 128> pc_deltas{};
  table<delta_entry, 128> page_deltas{};
  table<stream_entry, 128> streams{};
  table<page_link, 2048> page_links{};
  table<request_entry, 256> requests{};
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
  unsigned stride_lookahead = 8;
  uint64_t lookahead_increases = 0;
  uint64_t lookahead_decreases = 0;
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
  static uint64_t link_key(uint64_t pc, uint64_t block) { return (pc * 0x9e3779b97f4a7c15ULL) ^ region(block); }
  void record_link(const stream_entry& stream, uint64_t block, time_point now);
  request_entry* pending(uint64_t block, time_point now);
  line_entry* resident(uint64_t block);
  void remember(uint64_t block, uint64_t pc, time_point now);
  static void append(history_entry& entry, uint64_t block, time_point now, bool unique);
  bool update_stream(uint64_t block, uint64_t pc, time_point now);
  bool train(delta_entry& deltas, const history_entry& history, uint64_t block, time_point demand_time, duration latency);
  void learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency);
  void update_feedback(time_point now);
  void reward(source predictor, bool useful, bool late = false);
  void predict(uint64_t block, uint64_t pc, time_point now, bool use_deltas = true, bool use_stream = true, bool hit_trigger = false);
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
