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
  enum source : std::size_t { NEXT_LINE, STRIDE, SEQUENCE, SPATIAL, SOURCE_COUNT };
  struct tag {
    bool valid = false;
    uint64_t key = 0;
    time_point last_used{};
  };
  struct quality {
    unsigned useful = 4;
    unsigned useless = 1;
    unsigned late = 0;
    time_point probe{};
    double value() const { return static_cast<double>(useful) / (useful + useless); }
  };
  struct pc_entry : tag {
    time_point born{};
    bool seen = false;
    uint64_t block = 0;
    time_point access_time{};
    int64_t stride = 0;
    unsigned repeats = 0;
    uint32_t signature = 0;
    unsigned signature_length = 0;
    int64_t interval = 8;
    int64_t latency = 32;
    std::array<quality, SOURCE_COUNT> feedback{};
  };
  struct transition : tag {
    uint64_t pc = 0;
    uint32_t signature = 0;
    struct choice {
      int64_t delta = 0;
      unsigned count = 0;
    };
    std::array<choice, 4> choices{};
    unsigned total = 0;
  };
  struct region_entry : tag {
    uint64_t accessed = 0;
    std::array<time_point, 64> times{};
  };
  struct prediction {
    uint64_t block = 0;
    uint64_t pc = 0;
    time_point born{};
    source predictor = NEXT_LINE;
    double confidence = 1;
    time_point expires{};
  };
  struct request_entry : tag {
    time_point started{};
    time_point demand_time{};
    bool demand_seen = false;
    uint64_t demand_pc = 0;
    time_point demand_born{};
    bool own_prefetch = false;
    prediction origin{};
  };
  struct line_entry {
    bool valid = false;
    uint64_t block = 0;
    duration latency{};
    bool unused = false;
    prediction origin{};
  };
  struct counters {
    uint64_t issued = 0;
    uint64_t useful = 0;
    uint64_t late = 0;
    uint64_t useless = 0;
  };
  template <typename Entry, std::size_t Sets>
  using table = std::array<std::array<Entry, 4>, Sets>;
  table<pc_entry, 256> pcs{};
  table<transition, 2048> transitions{};
  table<region_entry, 128> regions{};
  table<request_entry, 512> requests{};
  std::vector<line_entry> lines{};
  std::deque<prediction> buffer{};
  std::array<counters, SOURCE_COUNT> stats{};
  time_point retry_time{};
  uint64_t expired = 0;

  static uint64_t hash(uint64_t key) { return key ^ (key >> 7) ^ (key >> 17) ^ (key >> 31); }
  template <typename Entry, std::size_t Sets>
  static Entry* find(table<Entry, Sets>& storage, uint64_t key)
  {
    auto& set = storage[hash(key) % Sets];
    auto it = std::find_if(set.begin(), set.end(), [key](const auto& entry) { return entry.valid && entry.key == key; });
    return it == set.end() ? nullptr : &*it;
  }
  template <typename Entry, std::size_t Sets>
  static Entry& allocate(table<Entry, Sets>& storage, uint64_t key, time_point now)
  {
    auto& set = storage[hash(key) % Sets];
    auto victim = std::min_element(set.begin(), set.end(), [](const auto& a, const auto& b) {
      return a.valid != b.valid ? !a.valid : a.last_used < b.last_used;
    });
    *victim = {};
    victim->valid = true;
    victim->key = key;
    victim->last_used = now;
    return *victim;
  }
  pc_entry* context(uint64_t pc, time_point now);
  request_entry* pending(uint64_t block, time_point now);
  line_entry* resident(uint64_t block);
  static uint64_t page(uint64_t block);
  static uint32_t advance(uint32_t signature, int64_t delta);
  static uint64_t transition_key(uint64_t pc, uint32_t signature);
  void train_transition(pc_entry& pc, int64_t delta, time_point now);
  bool observe(pc_entry& pc, uint64_t block, time_point now);
  void reward(const prediction& origin, bool useful, bool late = false);
  void measure(uint64_t pc, time_point born, duration latency);
  bool covered(uint64_t block, time_point now);
  bool issue(const prediction& target, time_point now);
  void enqueue(prediction target, time_point now);
  void drain(time_point now);
  void predict(pc_entry* pc, uint64_t block, time_point now);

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
