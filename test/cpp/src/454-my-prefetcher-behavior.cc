#include <algorithm>
#include <catch.hpp>

#include "../../../prefetcher/my_prefetcher/my_prefetcher.h"
#include "cache.h"
#include "defaults.hpp"

struct my_prefetcher_test_access {
  static auto request(my_prefetcher& p, uint64_t block) { return p.pending(block, p.intern_->current_time); }
  static auto history(my_prefetcher& p, uint64_t pc) { return p.find(p.pc_history, pc); }
  static auto page_history(my_prefetcher& p, uint64_t block) { return p.find(p.page_history, p.region(block)); }
  static auto pc(my_prefetcher& p, uint64_t key) { return p.find(p.pc_deltas, key); }
  static auto page(my_prefetcher& p, uint64_t block) { return p.find(p.page_deltas, p.region(block)); }
  static auto line(my_prefetcher& p, uint64_t block) { return p.resident(block); }
  static auto stream(my_prefetcher& p, uint64_t key) { return p.find(p.streams, key); }
  static auto& buffer(my_prefetcher& p) { return p.buffer; }
  static auto useful(const my_prefetcher& p) { return p.useful_count; }
  static auto useless(const my_prefetcher& p) { return p.useless_count; }
  static auto late(const my_prefetcher& p) { return p.late_count; }
  static auto empty(const my_prefetcher& p) { return p.empty_training; }
  static auto expired(const my_prefetcher& p) { return p.expired_buffer; }
  static auto quality(const my_prefetcher& p) { return p.feedback[my_prefetcher::PC_DELTA].accuracy; }
  static auto predictor(const my_prefetcher& p, std::size_t source) { return p.feedback[source]; }
  static void quality(my_prefetcher& p, double value) { p.feedback[my_prefetcher::PC_DELTA].accuracy = value; }
  static void feedback(my_prefetcher& p, uint64_t useful, uint64_t useless) {
    p.feedback[my_prefetcher::PC_DELTA].useful = useful;
    p.feedback[my_prefetcher::PC_DELTA].useless = useless;
  }
  static void predict(my_prefetcher& p, uint64_t block, uint64_t pc) { p.predict(block, pc, p.intern_->current_time, true, false); }
  static void seed(my_prefetcher& p, uint64_t key, bool page, unsigned total, int64_t delta, unsigned local)
  {
    auto& entry = page ? p.touch(p.page_deltas, key, p.intern_->current_time) : p.touch(p.pc_deltas, key, p.intern_->current_time);
    entry.total = total;
    entry.deltas[0] = {delta, local};
  }
  static void many(my_prefetcher& p, uint64_t key, bool page, int64_t start)
  {
    auto& entry = page ? p.touch(p.page_deltas, key, p.intern_->current_time) : p.touch(p.pc_deltas, key, p.intern_->current_time);
    entry.total = 20;
    for (std::size_t i = 0; i < 8; ++i)
      entry.deltas[i] = {start + static_cast<int64_t>(i), static_cast<unsigned>(20 - i)};
  }
  static void remember(my_prefetcher& p, uint64_t block, uint64_t pc) { p.remember(block, pc, p.intern_->current_time); }
  static void learn(my_prefetcher& p, uint64_t block, uint64_t pc, int64_t demand, int64_t latency) {
    p.learn(block, pc, champsim::chrono::clock::time_point{} + p.intern_->clock_period * demand, p.intern_->clock_period * latency);
  }
  static void defer(my_prefetcher& p, uint64_t block, double confidence) { p.defer({block, true, my_prefetcher::PC_DELTA, confidence, {}}); }
  static void clear_histories(my_prefetcher& p) { p.pc_history = {}; p.page_history = {}; }
};

namespace
{
using access = my_prefetcher_test_access;
constexpr uint64_t test_pc = 0x100;
constexpr uint32_t metadata = 0x12345678;
struct fixture {
  CACHE cache{champsim::cache_builder{champsim::defaults::default_l1d}.sets(64).ways(12).pq_size(0)};
  my_prefetcher p{&cache};
  fixture() { p.prefetcher_initialize(); }
  void at(int64_t cycle) { cache.current_time = champsim::chrono::clock::time_point{} + cache.clock_period * cycle; }
  void demand(uint64_t block, uint64_t pc = test_pc, bool hit = false, bool useful = false, uint64_t offset = 0)
  {
    REQUIRE(p.prefetcher_cache_operate(champsim::address{champsim::block_number{block}} + static_cast<int64_t>(offset), champsim::address{pc}, hit,
                                      useful, access_type::LOAD, metadata) == metadata);
  }
  void fill(uint64_t block, bool prefetch = false, long way = 0)
  {
    REQUIRE(p.prefetcher_cache_fill(champsim::address{champsim::block_number{block}}, static_cast<long>(block % 64), way, prefetch,
                                  champsim::address{}, metadata) == metadata);
  }
};
}

TEST_CASE("Hybrid preserves byte normalization and first demand timing", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(20, test_pc, false, false, 3);
  f.at(20);
  f.demand(20, test_pc, false, false, 57);
  REQUIRE(access::request(f.p, 20)->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 10);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
  REQUIRE(access::stream(f.p, test_pc)->confidence == 0);
  f.at(40);
  f.fill(20);
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::line(f.p, 20)->latency / f.cache.clock_period == 30);
  const auto total = access::pc(f.p, test_pc)->total;
  for (uint64_t block = 1; block < 12; ++block)
    f.demand(block, test_pc, true);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
  REQUIRE(access::pc(f.p, test_pc)->total == total);
  REQUIRE(access::stream(f.p, test_pc)->confidence >= 4);
}

TEST_CASE("Hybrid trains independent PC and physical page contexts from early triggers", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(96);
  f.at(90);
  f.demand(99);
  f.at(100);
  f.demand(100);
  f.at(130);
  f.fill(100);
  for (auto* context : {access::pc(f.p, test_pc), access::page(f.p, 100)}) {
    REQUIRE(context != nullptr);
    REQUIRE(context->total == 1);
    REQUIRE(std::any_of(context->deltas.begin(), context->deltas.end(), [](auto d) { return d.delta == 4 && d.count == 1; }));
    REQUIRE(std::none_of(context->deltas.begin(), context->deltas.end(), [](auto d) { return d.delta == 1 && d.count != 0; }));
  }
  access::clear_histories(f.p);
  REQUIRE(access::pc(f.p, test_pc)->total == 1);
  REQUIRE(access::page(f.p, 100)->total == 1);
}

TEST_CASE("Hybrid keeps timely history across a dense burst and does not penalize absent evidence", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::remember(f.p, 1, test_pc);
  for (uint64_t i = 2; i < 42; ++i) {
    f.at(90 + static_cast<int64_t>(i));
    access::remember(f.p, i, test_pc);
  }
  f.at(150);
  access::learn(f.p, 50, test_pc, 100, 30);
  auto* entry = access::pc(f.p, test_pc);
  REQUIRE(entry->total == 1);
  REQUIRE(std::any_of(entry->deltas.begin(), entry->deltas.end(), [](auto d) { return d.delta == 49 && d.count == 1; }));
  access::learn(f.p, 51, test_pc, 20, 30);
  REQUIRE(entry->total == 1);
  REQUIRE(access::empty(f.p) > 0);
}

TEST_CASE("Hybrid aging bounds confidence and protects matched deltas in one training batch", "[my_prefetcher]")
{
  fixture f;
  f.at(1);
  access::remember(f.p, 1, test_pc);
  access::seed(f.p, test_pc, false, 31, 1, 31);
  f.at(200);
  access::learn(f.p, 2, test_pc, 100, 10);
  auto* entry = access::pc(f.p, test_pc);
  REQUIRE(entry->total == 16);
  REQUIRE(entry->deltas[0].count == 16);
  // More than sixteen historical candidates cannot overwrite a matching slot.
  for (uint64_t i = 2; i < 45; ++i) {
    f.at(200 + static_cast<int64_t>(i));
    access::remember(f.p, i, test_pc);
  }
  access::seed(f.p, test_pc, false, 20, 1, 20);
  access::learn(f.p, 45, test_pc, 400, 10);
  REQUIRE(entry->deltas[0].delta == 1);
  REQUIRE(entry->deltas[0].count == 21);
  for (auto d : entry->deltas)
    REQUIRE(d.count <= entry->total);
}

TEST_CASE("Hybrid physical boundary rules require strong PC evidence", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::seed(f.p, test_pc, false, 10, 1, 8);
  access::seed(f.p, 0, true, 10, 2, 10);
  access::predict(f.p, 63, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  access::seed(f.p, test_pc, false, 10, 1, 10);
  access::predict(f.p, 63, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
  REQUIRE(access::request(f.p, 64)->fill_l1);
  access::seed(f.p, test_pc, false, 10, 3, 3);
  access::predict(f.p, 70, test_pc);
  REQUIRE_FALSE(access::request(f.p, 73)->fill_l1);
  REQUIRE(access::page(f.p, 0) != access::page(f.p, 64));
}

TEST_CASE("Hybrid sorts limits and deduplicates delta candidates", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::many(f.p, test_pc, false, 1);
  access::many(f.p, 1, true, 9);
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 12);
  REQUIRE(access::request(f.p, 101) != nullptr);
  REQUIRE(access::request(f.p, 109) != nullptr);
  REQUIRE(access::request(f.p, 107) == nullptr);
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 16);
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 16);

  fixture duplicate;
  duplicate.cache.PQ_SIZE = 32;
  access::seed(duplicate.p, test_pc, false, 10, 1, 8);
  access::seed(duplicate.p, 0, true, 10, 1, 10);
  access::predict(duplicate.p, 10, test_pc);
  REQUIRE(duplicate.cache.sim_stats.pf_issued == 1);
}

TEST_CASE("Hybrid rejected predictions retry with acceptance timestamps", "[my_prefetcher]")
{
  fixture f;
  access::seed(f.p, test_pc, false, 10, 1, 10);
  f.at(10);
  access::predict(f.p, 4, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  REQUIRE(access::request(f.p, 5) == nullptr);
  REQUIRE(access::buffer(f.p).size() == 1);
  access::predict(f.p, 4, test_pc);
  REQUIRE(access::buffer(f.p).size() == 1);
  f.cache.PQ_SIZE = 16;
  f.at(30);
  f.p.prefetcher_cycle_operate();
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::request(f.p, 5)->last_used == f.cache.current_time);
  f.at(50);
  f.fill(5, true);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
}

TEST_CASE("Hybrid PB prioritizes confidence and expires stale predictions", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  for (uint64_t i = 0; i < 32; ++i)
    access::defer(f.p, i, 0.5);
  access::defer(f.p, 40, 0.4);
  REQUIRE(access::buffer(f.p).size() == 32);
  REQUIRE(access::buffer(f.p).front().block == 0);
  access::defer(f.p, 40, 0.9);
  REQUIRE(access::buffer(f.p).size() == 32);
  REQUIRE(access::buffer(f.p).front().block == 40);
  f.at(1000);
  f.cache.PQ_SIZE = 16;
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  REQUIRE(access::expired(f.p) == 32);
}

TEST_CASE("Hybrid trains first prefetch use once and credits late merges once", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  f.at(10);
  f.demand(1);
  access::seed(f.p, test_pc, false, 10, 1, 10);
  f.at(100);
  access::predict(f.p, 4, test_pc);
  f.at(120);
  f.fill(5, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 10);
  f.at(200);
  f.demand(5, test_pc, true, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 11);
  REQUIRE(access::useful(f.p) == 1);
  f.demand(5, test_pc, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 11);
  f.fill(69);
  REQUIRE(access::useless(f.p) == 0);

  f.at(300);
  access::predict(f.p, 9, test_pc);
  f.at(310);
  f.demand(10);
  f.at(315);
  f.demand(10);
  REQUIRE(access::useful(f.p) == 2);
  REQUIRE(access::late(f.p) == 1);
  f.at(330);
  f.fill(10, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 12);
  REQUIRE_FALSE(access::line(f.p, 10)->unused_prefetch);
  REQUIRE(access::line(f.p, 10)->latency / f.cache.clock_period == 30);
  f.demand(10, test_pc, true, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 12);
  REQUIRE(access::useful(f.p) == 2);
  f.fill(74);
  REQUIRE(access::useless(f.p) == 0);
}

TEST_CASE("Hybrid measures demand latency separately from lower only prefetch timing", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 16;
  access::seed(f.p, test_pc, false, 10, 1, 3);
  f.at(10);
  access::predict(f.p, 4, test_pc);
  REQUIRE_FALSE(access::request(f.p, 5)->fill_l1);
  f.at(100);
  f.demand(5);
  REQUIRE(access::request(f.p, 5)->demand_seen);
  f.at(120);
  f.fill(5);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
  REQUIRE(access::useful(f.p) == 0);
}

TEST_CASE("Hybrid feedback probes recover L1 and isolate predictor sources", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::seed(f.p, test_pc, false, 10, 1, 10);
  access::seed(f.p, 0, true, 10, 2, 10);
  access::quality(f.p, 0.2);
  f.at(10);
  access::predict(f.p, 10, test_pc);
  REQUIRE(access::request(f.p, 11) == nullptr);
  REQUIRE(access::request(f.p, 12)->fill_l1);
  f.at(9000);
  access::predict(f.p, 20, test_pc);
  REQUIRE(access::request(f.p, 21)->fill_l1);
  access::feedback(f.p, 32, 0);
  f.at(10000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::quality(f.p) > 0.45);
  access::predict(f.p, 30, test_pc);
  REQUIRE(access::request(f.p, 31)->fill_l1);
}

TEST_CASE("Hybrid all-hit streams get bounded stride lookahead without demand histories", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t i = 0; i < 6; ++i) {
    f.at(10 + static_cast<int64_t>(i) * 10);
    f.demand(10 + 2 * i, test_pc, true);
  }
  REQUIRE(access::history(f.p, test_pc) == nullptr);
  REQUIRE(access::stream(f.p, test_pc)->stride == 2);
  REQUIRE(access::stream(f.p, test_pc)->confidence >= 4);
  f.cache.PQ_SIZE = 32;
  f.at(80);
  f.demand(22, test_pc, true);
  REQUIRE(access::request(f.p, 24) != nullptr);
  REQUIRE(access::request(f.p, 26) != nullptr);
  const auto stream_time = access::stream(f.p, test_pc)->time;
  const auto stream_confidence = access::stream(f.p, test_pc)->confidence;
  f.demand(22, test_pc, true, false, 5);
  // An ordinary hit may drain older PB entries, but must not retrain the stream.
  REQUIRE(access::stream(f.p, test_pc)->time == stream_time);
  REQUIRE(access::stream(f.p, test_pc)->confidence == stream_confidence);
  REQUIRE(access::predictor(f.p, 2).issued_l1 > 0);
}

TEST_CASE("Hybrid bypass expiry external prefetch filtering and phase state are safe", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(7);
  f.at(20);
  f.fill(7, false, static_cast<long>(f.cache.NUM_WAY));
  REQUIRE(access::line(f.p, 7) == nullptr);
  REQUIRE(access::request(f.p, 7) == nullptr);
  f.demand(8);
  f.at(9000);
  REQUIRE(access::request(f.p, 8) == nullptr);
  f.demand(8);
  REQUIRE(access::request(f.p, 8) != nullptr);
  REQUIRE(f.p.prefetcher_cache_operate(champsim::address{99999}, champsim::address{0x200}, false, false, access_type::PREFETCH, metadata) == metadata);
  REQUIRE(access::history(f.p, 0x200) == nullptr);
  const auto size = access::history(f.p, test_pc)->size;
  f.cache.warmup = false;
  f.cache.begin_phase();
  f.at(9001);
  f.demand(8, test_pc, true);
  REQUIRE(access::history(f.p, test_pc)->size == size);
}

TEST_CASE("Hybrid queue backoff covers repeated demand-side predictions", "[my_prefetcher]")
{
  fixture f;
  access::seed(f.p, test_pc, false, 10, 1, 10);
  f.at(10);
  access::predict(f.p, 10, test_pc);
  const auto attempted = f.cache.sim_stats.pf_requested;
  REQUIRE(attempted == 1);
  access::predict(f.p, 20, test_pc);
  access::predict(f.p, 30, test_pc);
  REQUIRE(f.cache.sim_stats.pf_requested == attempted);
  REQUIRE(access::request(f.p, 11) == nullptr);
  REQUIRE(access::request(f.p, 21) == nullptr);
  REQUIRE(access::buffer(f.p).size() == 3);
  f.cache.PQ_SIZE = 16;
  f.at(12);
  f.p.prefetcher_cycle_operate();
  REQUIRE(f.cache.sim_stats.pf_issued == 2);
  REQUIRE(access::buffer(f.p).size() == 1);
  f.at(13);
  f.p.prefetcher_cycle_operate();
  REQUIRE(f.cache.sim_stats.pf_issued == 3);
  REQUIRE(access::buffer(f.p).empty());
}

TEST_CASE("Hybrid lower-only suppression expires without a fill callback", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 16;
  access::seed(f.p, test_pc, false, 10, 1, 3);
  f.at(10);
  access::predict(f.p, 10, test_pc);
  REQUIRE(access::request(f.p, 11) != nullptr);
  REQUIRE_FALSE(access::request(f.p, 11)->fill_l1);
  f.at(600);
  REQUIRE(access::request(f.p, 11) == nullptr);
  access::seed(f.p, test_pc, false, 10, 1, 10);
  access::predict(f.p, 10, test_pc);
  REQUIRE(access::request(f.p, 11)->fill_l1);
  REQUIRE(f.cache.sim_stats.pf_issued == 2);
}

TEST_CASE("Hybrid unused fill eviction is attributed only to its predictor", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 16;
  access::seed(f.p, test_pc, false, 10, 1, 10);
  f.at(10);
  access::predict(f.p, 10, test_pc);
  f.at(30);
  f.fill(11, true);
  REQUIRE(access::line(f.p, 11)->unused_prefetch);
  f.at(40);
  f.fill(75);
  REQUIRE(access::useless(f.p) == 1);
  REQUIRE(access::predictor(f.p, 0).useless == 1);
  REQUIRE(access::predictor(f.p, 1).useless == 0);
  REQUIRE(access::predictor(f.p, 2).useless == 0);
  f.fill(139);
  REQUIRE(access::useless(f.p) == 1);
}

TEST_CASE("Hybrid stride adapts after a sustained reversal", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 10; block < 20; ++block) {
    f.at(static_cast<int64_t>(block) * 10);
    f.demand(block, test_pc, true);
  }
  REQUIRE(access::stream(f.p, test_pc)->stride == 1);
  REQUIRE(access::stream(f.p, test_pc)->confidence == 7);
  for (uint64_t block = 18; block > 8; --block) {
    f.at(200 + static_cast<int64_t>(18 - block) * 10);
    f.demand(block, test_pc, true);
  }
  REQUIRE(access::stream(f.p, test_pc)->stride == -1);
  REQUIRE(access::stream(f.p, test_pc)->confidence >= 3);
}

TEST_CASE("Hybrid poor source probes are sparse and require fresh evidence", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::seed(f.p, test_pc, false, 10, 1, 10);
  access::quality(f.p, 0.1);
  f.at(8192);
  access::predict(f.p, 10, test_pc);
  REQUIRE(access::request(f.p, 11)->fill_l1);
  f.at(8500);
  access::predict(f.p, 20, test_pc);
  REQUIRE(access::request(f.p, 21) == nullptr);
  f.at(16384);
  access::predict(f.p, 30, test_pc);
  REQUIRE(access::request(f.p, 31)->fill_l1);
}

TEST_CASE("Hybrid stale stride is not used after a mismatch", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 10; block < 18; ++block) {
    f.at(static_cast<int64_t>(block) * 10);
    f.demand(block, test_pc, true);
  }
  f.cache.PQ_SIZE = 32;
  f.at(200);
  f.demand(40, test_pc, true);
  REQUIRE_FALSE(access::stream(f.p, test_pc)->matching);
  // Only the next-line fallback may target 41; the stale stride must not spray 42+.
  REQUIRE(access::request(f.p, 42) == nullptr);
  REQUIRE(access::request(f.p, 43) == nullptr);
}
