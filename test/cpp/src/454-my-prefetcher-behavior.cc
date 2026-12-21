#include <algorithm>
#include <memory>
#include <catch.hpp>

#include "../../../prefetcher/my_prefetcher/my_prefetcher.h"
#include "cache.h"
#include "defaults.hpp"

struct my_prefetcher_test_access {
  static auto request(my_prefetcher& p, uint64_t block) { return p.pending(block, p.intern_->current_time); }
  static auto line(my_prefetcher& p, uint64_t block) { return p.resident(block); }
  static auto stream(my_prefetcher& p, uint64_t pc) { return p.find(p.streams, pc); }
  static auto history(my_prefetcher& p, uint64_t pc) { return p.find(p.pc_history, pc); }
  static auto deltas(my_prefetcher& p, uint64_t pc) { return p.find(p.pc_deltas, pc); }
  static auto& buffer(my_prefetcher& p) { return p.buffer; }
  static auto feedback(my_prefetcher& p, std::size_t source) { return p.feedback[source]; }
  static auto empty_training(my_prefetcher& p) { return p.empty_training; }
  static void observe(my_prefetcher& p, uint64_t pc, uint64_t block) { p.update_stream(block, pc, p.intern_->current_time); }
  static void remember(my_prefetcher& p, uint64_t pc, uint64_t block) { p.remember(block, pc, p.intern_->current_time); }
  static void learn(my_prefetcher& p, uint64_t pc, uint64_t block, int64_t demand_cycle, int64_t latency) {
    p.learn(block, pc, champsim::chrono::clock::time_point{} + p.intern_->clock_period * demand_cycle, p.intern_->clock_period * latency);
  }
  static void predict(my_prefetcher& p, uint64_t pc, uint64_t block, bool delta = true, bool stride = true) {
    p.predict(block, pc, p.intern_->current_time, delta, stride);
  }
  static bool issue(my_prefetcher& p, uint64_t block, std::size_t source = 2, bool l1 = true, uint64_t pc = 0) {
    if (pc != 0)
      p.touch(p.pc_feedback, pc, p.intern_->current_time);
    return p.issue({block, l1, static_cast<my_prefetcher::source>(source), 0.9, {}, pc}, p.intern_->current_time);
  }
  static auto local_feedback(my_prefetcher& p, uint64_t pc, std::size_t source) {
    return p.find(p.pc_feedback, pc)->sources[source];
  }
  static void seed_feedback(my_prefetcher& p, uint64_t pc, std::size_t source, unsigned useful, unsigned useless) {
    auto& local = p.touch(p.pc_feedback, pc, p.intern_->current_time).sources[source];
    local.useful = useful;
    local.useless = useless;
  }
  static auto reliability(my_prefetcher& p, uint64_t pc, std::size_t source) {
    return p.reliability(pc, static_cast<my_prefetcher::source>(source));
  }
  static void defer(my_prefetcher& p, uint64_t block, double confidence = 0.9, bool l1 = true, uint64_t pc = 0,
                    std::size_t source = 0, bool probe = false, int64_t stride = 0) {
    p.defer({block, l1, static_cast<my_prefetcher::source>(source), confidence, {}, pc, probe, stride});
  }
  static auto issued_probes(my_prefetcher& p) { return p.issued_probes; }
  static auto fallback_issued(my_prefetcher& p) { return p.fallback_issued; }
  static auto withdrawn(my_prefetcher& p) { return p.withdrawn_candidates; }
  static void latency(my_prefetcher& p, int64_t cycles) { p.latency_cycles = cycles; }
  static void seed_delta(my_prefetcher& p, uint64_t key, int64_t delta, bool page = false, unsigned count = 10) {
    auto& table = page ? p.page_deltas : p.pc_deltas;
    auto& entry = p.touch(table, key, p.intern_->current_time);
    entry.total = 10;
    entry.deltas[0] = {delta, count};
  }
  static auto& delta_bank(my_prefetcher& p, uint64_t key, bool page = false) {
    return p.touch(page ? p.page_deltas : p.pc_deltas, key, p.intern_->current_time);
  }
  static void seed_delta_bank(my_prefetcher& p, uint64_t key, unsigned count, unsigned total, bool page = false) {
    auto& entry = delta_bank(p, key, page);
    entry.total = total;
    for (std::size_t i = 0; i < entry.deltas.size(); ++i)
      entry.deltas[i] = {static_cast<int64_t>(i + 1), count};
  }
  static bool train_batch(my_prefetcher& p, uint64_t key, const std::vector<int64_t>& deltas, bool page = false) {
    my_prefetcher::history_entry history;
    const auto now = p.intern_->current_time;
    for (auto delta : deltas)
      p.append(history, static_cast<uint64_t>(8192 - delta), now - p.intern_->clock_period * 2, false);
    return p.train(delta_bank(p, key, page), history, 8192, now, p.intern_->clock_period);
  }
};

namespace
{
using access = my_prefetcher_test_access;
constexpr uint64_t test_pc = 0x100;
constexpr uint32_t metadata = 0x12345678;
struct fixture {
  CACHE cache{champsim::cache_builder{champsim::defaults::default_l1d}.sets(64).ways(12).pq_size(32)};
  std::unique_ptr<my_prefetcher> owner = std::make_unique<my_prefetcher>(&cache);
  my_prefetcher& p = *owner;
  fixture() { p.prefetcher_initialize(); }
  void occupancy(unsigned entries) {
    cache.MSHR.clear();
    cache.MSHR_SIZE = 16;
    for (unsigned i = 0; i < entries; ++i)
      cache.MSHR.push_back({{champsim::channel::request_type{}, false, false}, cache.current_time});
  }
  void at(int64_t cycle) { cache.current_time = champsim::chrono::clock::time_point{} + cache.clock_period * cycle; }
  void demand(uint64_t block, bool hit = false, bool useful = false, uint64_t offset = 0) {
    REQUIRE(p.prefetcher_cache_operate(champsim::address{champsim::block_number{block}} + static_cast<int64_t>(offset), champsim::address{test_pc}, hit,
                                      useful, access_type::LOAD, metadata) == metadata);
  }
  void fill(uint64_t block, bool prefetch = false, long way = 0) {
    REQUIRE(p.prefetcher_cache_fill(champsim::address{champsim::block_number{block}}, static_cast<long>(block % 64), way, prefetch,
                                  champsim::address{}, metadata) == metadata);
  }
};
}

TEST_CASE("Hyperion records only accepted prefetches and respects rejection backoff", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 0;
  f.at(10);
  f.demand(4, true);
  REQUIRE(access::request(f.p, 5) == nullptr);
  REQUIRE(access::buffer(f.p).size() == 1);
  const auto attempts = f.cache.sim_stats.pf_requested;
  f.demand(4, true);
  REQUIRE(f.cache.sim_stats.pf_requested == attempts);
  f.cache.PQ_SIZE = 16;
  f.at(11);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 5) == nullptr);
  f.at(30);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 5) != nullptr);
  REQUIRE(access::request(f.p, 5)->last_used == f.cache.current_time);
  f.at(50);
  f.fill(5, true);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
}

TEST_CASE("First miss time survives byte offsets and repeated misses", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(20, false, false, 3);
  f.at(20);
  f.demand(20, false, false, 57);
  REQUIRE(access::request(f.p, 20)->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 10);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
  f.at(40);
  f.fill(20);
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::line(f.p, 20)->latency / f.cache.clock_period == 30);
}

TEST_CASE("Timely delta training uses demand time minus actual latency", "[my_prefetcher]")
{
  fixture f;
  for (int64_t t : {10, 30, 60, 80}) {
    f.at(t);
    access::remember(f.p, test_pc, static_cast<uint64_t>(t / 10));
  }
  f.at(140);
  access::learn(f.p, test_pc, 10, 100, 50);
  auto* learned = access::deltas(f.p, test_pc);
  REQUIRE(learned != nullptr);
  REQUIRE(learned->total == 1);
  auto has = [&](int64_t delta) {
    return std::any_of(learned->deltas.begin(), learned->deltas.end(), [delta](const auto& d) { return d.count != 0 && d.delta == delta; });
  };
  REQUIRE(has(9));
  REQUIRE(has(7));
  REQUIRE_FALSE(has(4));
  REQUIRE_FALSE(has(2));
  access::learn(f.p, test_pc, 10, 20, 50);
  REQUIRE(learned->total == 1);
  REQUIRE(access::empty_training(f.p) > 0);
}

TEST_CASE("PC histories retain timely triggers within the 64-entry window", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 1; block <= 100; ++block) {
    f.at(static_cast<int64_t>(block));
    access::remember(f.p, test_pc, block);
  }
  f.at(300);
  access::learn(f.p, test_pc, 101, 101, 60);
  auto* learned = access::deltas(f.p, test_pc);
  REQUIRE(learned != nullptr);
  REQUIRE(learned->total == 1);
  REQUIRE(std::any_of(learned->deltas.begin(), learned->deltas.end(), [](const auto& d) { return d.count != 0 && d.delta == 60; }));
}

TEST_CASE("Stride ignores same-line accesses and does not predict a mismatched step", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 10; block <= 24; block += 2) {
    f.at(static_cast<int64_t>(block));
    access::observe(f.p, test_pc, block);
  }
  const auto confidence = access::stream(f.p, test_pc)->confidence;
  access::observe(f.p, test_pc, 24);
  REQUIRE(access::stream(f.p, test_pc)->confidence == confidence);
  access::predict(f.p, test_pc, 24, false, true);
  REQUIRE(access::request(f.p, 26) != nullptr);
  access::observe(f.p, test_pc, 45);
  REQUIRE_FALSE(access::stream(f.p, test_pc)->matching);
  access::predict(f.p, test_pc, 45, false, true);
  REQUIRE(access::request(f.p, 47) == nullptr);
}

TEST_CASE("Mature streams retain the eight-line lookahead limit", "[my_prefetcher]")
{
  fixture f;
  access::latency(f.p, 200);
  for (uint64_t block = 1; block <= 12; ++block) {
    f.at(static_cast<int64_t>(block) * 2);
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 12, false, true);
  REQUIRE(access::request(f.p, 20) != nullptr);
  REQUIRE(access::request(f.p, 21) == nullptr);
  REQUIRE(f.cache.sim_stats.pf_issued == 8);
}

TEST_CASE("Physical page jumps preserve stride knowledge without predicting through mismatch", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 56; block <= 63; ++block) {
    f.at(static_cast<int64_t>(block));
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 63, false, true);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  access::observe(f.p, test_pc, 4096);
  REQUIRE_FALSE(access::stream(f.p, test_pc)->matching);
  REQUIRE(access::stream(f.p, test_pc)->stride == 1);
  access::observe(f.p, test_pc, 4097);
  access::predict(f.p, test_pc, 4097, false, true);
  REQUIRE(access::request(f.p, 4098) != nullptr);
}

TEST_CASE("Only high-confidence PC deltas may cross a physical page", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::seed_delta(f.p, test_pc, 2);
  access::seed_delta(f.p, 0, 3, true);
  access::predict(f.p, test_pc, 63, true, false);
  REQUIRE(access::request(f.p, 65) != nullptr);
  REQUIRE(access::request(f.p, 66) == nullptr);
  access::seed_delta(f.p, test_pc, 4, false, 8);
  access::predict(f.p, test_pc, 63, true, false);
  REQUIRE(access::request(f.p, 67) == nullptr);
}

TEST_CASE("Prefetch usefulness and latency are attributed once on first demand", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  REQUIRE(access::issue(f.p, 20));
  f.at(50);
  f.fill(20, true);
  f.at(80);
  f.demand(20, true, true);
  REQUIRE(access::feedback(f.p, 2).useful == 1);
  REQUIRE_FALSE(access::line(f.p, 20)->unused_prefetch);
  f.demand(20, true, true);
  REQUIRE(access::feedback(f.p, 2).useful == 1);
  f.fill(84, false);
  REQUIRE(access::feedback(f.p, 2).useless == 0);
}

TEST_CASE("Late demand merges count once and prevent unused-eviction feedback", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  REQUIRE(access::issue(f.p, 20));
  f.at(20);
  f.demand(20);
  f.at(25);
  f.demand(20);
  REQUIRE(access::feedback(f.p, 2).useful == 1);
  REQUIRE(access::feedback(f.p, 2).late == 1);
  REQUIRE(access::request(f.p, 20)->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 20);
  f.at(50);
  f.fill(20, true);
  REQUIRE_FALSE(access::line(f.p, 20)->unused_prefetch);
  f.fill(84);
  REQUIRE(access::feedback(f.p, 2).useless == 0);
}

TEST_CASE("Retry duplicates retain deadline while allowing confidence and fill promotion", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::defer(f.p, 20, 0.5, false);
  auto deadline = access::buffer(f.p).front().expires;
  f.at(20);
  access::defer(f.p, 20, 0.9, true);
  REQUIRE(access::buffer(f.p).size() == 1);
  REQUIRE(access::buffer(f.p).front().expires == deadline);
  REQUIRE(access::buffer(f.p).front().fill_l1);
  f.at(1000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::request(f.p, 20) == nullptr);
}

TEST_CASE("Unfilled accepted requests expire, including shorter lower-only suppression", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  REQUIRE(access::issue(f.p, 20));
  REQUIRE(access::issue(f.p, 30, 0, false));
  f.at(600);
  REQUIRE(access::request(f.p, 30) == nullptr);
  REQUIRE(access::request(f.p, 20) != nullptr);
  f.at(9000);
  REQUIRE(access::request(f.p, 20) == nullptr);
}

TEST_CASE("Demand arrival cancels buffered predictions and bypass fills stay in bounds", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::defer(f.p, 20);
  f.demand(20);
  REQUIRE(std::none_of(access::buffer(f.p).begin(), access::buffer(f.p).end(), [](const auto& b) { return b.block == 20; }));
  f.at(50);
  f.fill(20, false, static_cast<long>(f.cache.NUM_WAY));
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::line(f.p, 20) == nullptr);
}

TEST_CASE("External prefetch callbacks pass metadata without demand training", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  REQUIRE(f.p.prefetcher_cache_operate(champsim::address{0x1000}, champsim::address{test_pc}, 0, false, access_type::PREFETCH, metadata) == metadata);
  REQUIRE(access::history(f.p, test_pc) == nullptr);
  REQUIRE(access::stream(f.p, test_pc) == nullptr);
  REQUIRE(f.cache.sim_stats.pf_requested == 0);
}

TEST_CASE("PC feedback selects L1 or L2 placement without disabling lower-level coverage", "[my_prefetcher][pc_feedback]")
{
  fixture f;
  constexpr uint64_t other_pc = 0x200;
  f.at(10);
  access::seed_feedback(f.p, test_pc, 0, 28, 0);
  access::seed_feedback(f.p, other_pc, 0, 0, 28);
  REQUIRE(access::reliability(f.p, test_pc, 0) > 0.9);
  REQUIRE(access::reliability(f.p, other_pc, 0) < 0.2);
  access::seed_delta(f.p, test_pc, 2);
  access::seed_delta(f.p, other_pc, 2);
  access::predict(f.p, test_pc, 10, true, false);
  access::predict(f.p, other_pc, 20, true, false);
  REQUIRE(access::request(f.p, 12) != nullptr);
  REQUIRE(access::request(f.p, 12)->fill_l1);
  REQUIRE(access::request(f.p, 22) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 22)->fill_l1);
}

TEST_CASE("Uncertain candidates retain L2 coverage between observable L1 probes", "[my_prefetcher][pc_feedback]")
{
  fixture f;
  access::seed_feedback(f.p, test_pc, 0, 0, 4);
  access::seed_delta(f.p, test_pc, 2, false, 4);
  f.at(3000);
  access::predict(f.p, test_pc, 10, true, false);
  REQUIRE(access::request(f.p, 12) != nullptr);
  REQUIRE(access::request(f.p, 12)->fill_l1);
  REQUIRE(access::request(f.p, 12)->origin_pc == test_pc);
  access::predict(f.p, test_pc, 20, true, false);
  REQUIRE(access::request(f.p, 22) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 22)->fill_l1);
  f.at(6000);
  access::predict(f.p, test_pc, 30, true, false);
  REQUIRE(access::request(f.p, 32) != nullptr);
  REQUIRE(access::request(f.p, 32)->fill_l1);
}

TEST_CASE("Useful and unused fills update the issuing PC exactly once", "[my_prefetcher][pc_feedback]")
{
  fixture f;
  constexpr uint64_t origin_pc = 0x200;
  f.at(10);
  REQUIRE(access::issue(f.p, 20, 2, true, origin_pc));
  f.at(50);
  f.fill(20, true);
  f.at(80);
  f.demand(20, true, true);
  f.demand(20, true, true);
  REQUIRE(access::local_feedback(f.p, origin_pc, 2).useful == 1);
  REQUIRE(access::local_feedback(f.p, test_pc, 2).useful == 0);
  f.fill(84);
  REQUIRE(access::local_feedback(f.p, origin_pc, 2).useless == 0);
  REQUIRE(access::issue(f.p, 21, 2, true, origin_pc));
  f.at(120);
  f.fill(21, true);
  f.fill(85);
  REQUIRE(access::local_feedback(f.p, origin_pc, 2).useless == 1);
}

TEST_CASE("Late merges retain the issuing PC when demand comes from another PC", "[my_prefetcher][pc_feedback]")
{
  fixture f;
  constexpr uint64_t origin_pc = 0x200;
  f.at(10);
  REQUIRE(access::issue(f.p, 20, 2, true, origin_pc));
  f.at(20);
  f.demand(20);
  f.demand(20);
  REQUIRE(access::request(f.p, 20)->pc == test_pc);
  REQUIRE(access::request(f.p, 20)->origin_pc == origin_pc);
  REQUIRE(access::local_feedback(f.p, origin_pc, 2).useful == 1);
  f.at(50);
  f.fill(20, true);
  f.fill(84);
  REQUIRE(access::local_feedback(f.p, origin_pc, 2).useless == 0);
}

TEST_CASE("A batch of new deltas cannot flush established PC or page patterns", "[my_prefetcher][delta_admission]")
{
  fixture f;
  const bool page = GENERATE(false, true);
  f.at(100);
  access::seed_delta_bank(f.p, test_pc, 10, 10, page);
  std::vector<int64_t> noise;
  for (int64_t delta = 101; delta <= 116; ++delta)
    noise.push_back(delta);
  REQUIRE(access::train_batch(f.p, test_pc, noise, page));
  const auto& bank = access::delta_bank(f.p, test_pc, page);
  REQUIRE(bank.total == 11);
  for (std::size_t i = 0; i < bank.deltas.size(); ++i) {
    REQUIRE(bank.deltas[i].delta == static_cast<int64_t>(i + 1));
    REQUIRE(bank.deltas[i].count == 10);
  }
  REQUIRE(std::all_of(bank.probation.begin(), bank.probation.end(), [](const auto& d) { return d.count == 1; }));
}

TEST_CASE("Repeated evidence admits a new delta without inflating its frequency", "[my_prefetcher][delta_admission]")
{
  fixture f;
  f.at(100);
  access::seed_delta_bank(f.p, test_pc, 3, 10);
  for (unsigned repeat = 1; repeat <= 4; ++repeat) {
    REQUIRE(access::train_batch(f.p, test_pc, {100}));
    const auto& bank = access::delta_bank(f.p, test_pc);
    auto promoted = std::find_if(bank.deltas.begin(), bank.deltas.end(), [](const auto& d) { return d.delta == 100 && d.count != 0; });
    if (repeat <= 3) {
      REQUIRE(promoted == bank.deltas.end());
    } else {
      REQUIRE(promoted != bank.deltas.end());
      REQUIRE(promoted->count == repeat);
      REQUIRE(std::any_of(bank.probation.begin(), bank.probation.end(), [](const auto& d) { return d.delta == 1 && d.count == 3; }));
    }
  }
}

TEST_CASE("Delta admission eventually follows a complete change of access pattern", "[my_prefetcher][delta_admission]")
{
  fixture f;
  f.at(100);
  access::seed_delta_bank(f.p, test_pc, 30, 30);
  std::vector<int64_t> pattern;
  for (int64_t delta = 101; delta <= 116; ++delta)
    pattern.push_back(delta);
  for (unsigned repeat = 0; repeat < 32; ++repeat)
    REQUIRE(access::train_batch(f.p, test_pc, pattern));
  const auto& bank = access::delta_bank(f.p, test_pc);
  REQUIRE(std::all_of(bank.deltas.begin(), bank.deltas.end(), [&](const auto& d) {
    return d.delta >= 101 && d.delta <= 116 && d.count > 0 && d.count <= bank.total;
  }));
}

TEST_CASE("Current matches survive admission and repeated history lines count once", "[my_prefetcher][delta_admission]")
{
  fixture f;
  f.at(100);
  access::seed_delta_bank(f.p, test_pc, 3, 10);
  for (unsigned repeat = 0; repeat < 3; ++repeat)
    REQUIRE(access::train_batch(f.p, test_pc, {100}));
  REQUIRE(access::train_batch(f.p, test_pc, {1, 100, 100}));
  const auto& bank = access::delta_bank(f.p, test_pc);
  REQUIRE(bank.deltas[0].delta == 1);
  REQUIRE(bank.deltas[0].count == 4);
  auto promoted = std::find_if(bank.deltas.begin(), bank.deltas.end(), [](const auto& d) { return d.delta == 100; });
  REQUIRE(promoted != bank.deltas.end());
  REQUIRE(promoted->count == 4);
}

TEST_CASE("Both delta banks decay together and missing evidence changes neither", "[my_prefetcher][delta_admission]")
{
  fixture f;
  f.at(100);
  access::seed_delta_bank(f.p, test_pc, 20, 30);
  REQUIRE(access::train_batch(f.p, test_pc, {100}));
  auto& bank = access::delta_bank(f.p, test_pc);
  REQUIRE(bank.total == 31);
  REQUIRE_FALSE(access::train_batch(f.p, test_pc, {}));
  REQUIRE(bank.total == 31);
  REQUIRE(bank.probation[0].count == 1);
  REQUIRE(access::train_batch(f.p, test_pc, {101}));
  REQUIRE(bank.total == 16);
  REQUIRE(bank.deltas[0].count == 10);
  REQUIRE(std::none_of(bank.probation.begin(), bank.probation.end(), [](const auto& d) { return d.delta == 100 && d.count != 0; }));
}

TEST_CASE("Cold delta tables learn immediately without waiting for probation", "[my_prefetcher][delta_admission]")
{
  fixture f;
  f.at(100);
  REQUIRE(access::train_batch(f.p, test_pc, {7}));
  const auto& bank = access::delta_bank(f.p, test_pc);
  REQUIRE(bank.deltas[0].delta == 7);
  REQUIRE(bank.deltas[0].count == 1);
  REQUIRE(std::all_of(bank.probation.begin(), bank.probation.end(), [](const auto& d) { return d.count == 0; }));
}

TEST_CASE("Retry scheduling recomputes quality from current PC feedback", "[my_prefetcher][retry_quality]")
{
  fixture f;
  constexpr uint64_t other_pc = 0x200;
  f.at(10);
  access::defer(f.p, 20, 0.95, true, test_pc);
  access::defer(f.p, 21, 0.8, true, other_pc);
  REQUIRE(access::buffer(f.p).front().block == 20);
  access::seed_feedback(f.p, test_pc, 0, 0, 4);
  access::seed_feedback(f.p, other_pc, 0, 28, 0);
  f.cache.PQ_SIZE = 1;
  f.at(20);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 21) != nullptr);
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::buffer(f.p).size() == 1);
}

TEST_CASE("Buffered predictions are demoted to L2 when their PC becomes unreliable", "[my_prefetcher][retry_quality]")
{
  fixture f;
  f.at(10);
  access::defer(f.p, 20, 0.9, true, test_pc);
  access::seed_feedback(f.p, test_pc, 0, 0, 28);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::request(f.p, 20) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 20)->fill_l1);
  REQUIRE(access::fallback_issued(f.p) == 1);
  REQUIRE(access::withdrawn(f.p) == 0);
}

TEST_CASE("A stride mismatch invalidates queued predictions from the old stream", "[my_prefetcher][retry_quality]")
{
  fixture f;
  for (uint64_t block = 10; block <= 24; block += 2) {
    f.at(static_cast<int64_t>(block));
    access::observe(f.p, test_pc, block);
  }
  access::defer(f.p, 26, 0.97, true, test_pc, 2, false, 2);
  access::observe(f.p, test_pc, 45);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::request(f.p, 26) == nullptr);
  REQUIRE(access::withdrawn(f.p) == 1);
}

TEST_CASE("Rejected probes remain unique while fallback traffic retains coverage", "[my_prefetcher][retry_quality]")
{
  fixture f;
  access::seed_feedback(f.p, test_pc, 0, 0, 4);
  access::seed_delta(f.p, test_pc, 2, false, 4);
  f.at(3000);
  f.cache.PQ_SIZE = 0;
  access::predict(f.p, test_pc, 10, true, false);
  REQUIRE(access::buffer(f.p).size() == 1);
  REQUIRE(access::buffer(f.p).front().probe);
  REQUIRE(access::issued_probes(f.p) == 0);
  REQUIRE(access::local_feedback(f.p, test_pc, 0).last_probe == champsim::chrono::clock::time_point{});
  f.at(3001);
  access::predict(f.p, test_pc, 20, true, false);
  REQUIRE(access::buffer(f.p).size() == 2);
  REQUIRE(std::count_if(access::buffer(f.p).begin(), access::buffer(f.p).end(), [](const auto& b) { return b.probe; }) == 1);
  f.at(3010);
  f.cache.PQ_SIZE = 16;
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 12) != nullptr);
  REQUIRE(access::request(f.p, 22) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 22)->fill_l1);
  REQUIRE(access::issued_probes(f.p) == 1);
  REQUIRE(access::local_feedback(f.p, test_pc, 0).last_probe == f.cache.current_time);
  REQUIRE(access::buffer(f.p).empty());
}

TEST_CASE("An expired unsent probe does not delay the next observation opportunity", "[my_prefetcher][retry_quality]")
{
  fixture f;
  access::seed_feedback(f.p, test_pc, 0, 0, 4);
  access::seed_delta(f.p, test_pc, 2, false, 4);
  f.at(3000);
  f.cache.PQ_SIZE = 0;
  access::predict(f.p, test_pc, 10, true, false);
  f.at(4000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::issued_probes(f.p) == 0);
  f.cache.PQ_SIZE = 16;
  access::predict(f.p, test_pc, 20, true, false);
  REQUIRE(access::request(f.p, 22) != nullptr);
  REQUIRE(access::request(f.p, 22)->fill_l1);
  REQUIRE(access::issued_probes(f.p) == 1);
}

TEST_CASE("Buffered duplicates retain the better prediction's attribution and original deadline", "[my_prefetcher][retry_quality]")
{
  fixture f;
  constexpr uint64_t other_pc = 0x200;
  access::seed_feedback(f.p, test_pc, 0, 0, 4);
  access::seed_feedback(f.p, other_pc, 0, 28, 0);
  f.at(10);
  access::defer(f.p, 20, 0.95, false, test_pc);
  const auto expires = access::buffer(f.p).front().expires;
  f.at(20);
  access::defer(f.p, 20, 0.8, true, other_pc);
  REQUIRE(access::buffer(f.p).size() == 1);
  const auto& winner = access::buffer(f.p).front();
  REQUIRE(winner.origin_pc == other_pc);
  REQUIRE(winner.confidence == 0.8);
  REQUIRE(winner.fill_l1);
  REQUIRE(winner.expires == expires);
}

TEST_CASE("Fallback degree scales with MSHR pressure without changing the learned deltas", "[my_prefetcher][ipc_coverage]")
{
  fixture f;
  const auto occupied = GENERATE(0u, 8u, 12u);
  f.at(10);
  f.occupancy(occupied);
  access::seed_feedback(f.p, test_pc, 0, 0, 28);
  access::seed_delta_bank(f.p, test_pc, 10, 10);
  access::predict(f.p, test_pc, 100, true, false);
  const auto expected = occupied == 0 ? 4u : (occupied == 8 ? 2u : 0u);
  REQUIRE(f.cache.sim_stats.pf_issued == expected);
  REQUIRE(access::fallback_issued(f.p) == expected);
  REQUIRE(access::issued_probes(f.p) == 0);
  REQUIRE(access::feedback(f.p, 0).issued_l1 == 0);
  REQUIRE(access::feedback(f.p, 0).issued_l2 == expected);
  REQUIRE(access::delta_bank(f.p, test_pc).deltas[0].count == 10);
}

TEST_CASE("A congested fallback cannot block a reliable request and resumes when pressure falls", "[my_prefetcher][ipc_coverage]")
{
  fixture f;
  constexpr uint64_t other_pc = 0x200;
  f.at(10);
  access::seed_feedback(f.p, test_pc, 0, 0, 28);
  access::seed_feedback(f.p, other_pc, 0, 28, 0);
  // The fallback has the higher weighted priority, despite its poorer L1 feedback.
  access::defer(f.p, 20, 1.0, true, test_pc);
  access::defer(f.p, 21, 0.5, true, other_pc);
  REQUIRE(access::buffer(f.p).front().block == 20);
  f.occupancy(12);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::request(f.p, 21) != nullptr);
  REQUIRE(access::request(f.p, 21)->fill_l1);
  REQUIRE(access::buffer(f.p).size() == 1);
  f.occupancy(0);
  f.at(20);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 20) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 20)->fill_l1);
  REQUIRE(access::buffer(f.p).empty());
}

TEST_CASE("Lower-only fallback does not fabricate L1 usefulness feedback", "[my_prefetcher][ipc_coverage]")
{
  fixture f;
  f.at(10);
  access::seed_feedback(f.p, test_pc, 0, 0, 28);
  access::seed_delta(f.p, test_pc, 2);
  access::predict(f.p, test_pc, 10, true, false);
  REQUIRE(access::request(f.p, 12) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 12)->fill_l1);
  f.at(20);
  f.demand(12);
  REQUIRE(access::feedback(f.p, 0).useful == 0);
  REQUIRE(access::local_feedback(f.p, test_pc, 0).useful == 0);
  REQUIRE(access::request(f.p, 12)->demand_seen);
}
