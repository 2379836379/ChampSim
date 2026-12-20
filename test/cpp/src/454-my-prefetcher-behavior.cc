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
  static auto& buffer(my_prefetcher& p) { return p.buffer; }
  static uint64_t useful(const my_prefetcher& p) { return p.useful_count; }
  static uint64_t useless(const my_prefetcher& p) { return p.useless_count; }
  static double accuracy(const my_prefetcher& p) { return p.accuracy; }
  static void accuracy(my_prefetcher& p, double value) { p.accuracy = value; }
  static void feedback(my_prefetcher& p, uint64_t useful, uint64_t useless) { p.useful_count = useful; p.useless_count = useless; }
  static void predict(my_prefetcher& p, uint64_t block, uint64_t pc) { p.predict(block, pc, p.intern_->current_time); }
  static void seed(my_prefetcher& p, uint64_t key, bool page, unsigned total, int64_t delta, unsigned local)
  {
    auto& entry = page ? p.touch(p.page_deltas, key, p.intern_->current_time) : p.touch(p.pc_deltas, key, p.intern_->current_time);
    entry.total = total;
    entry.deltas[0] = {delta, local};
  }
  static void many(my_prefetcher& p, uint64_t key, bool page, int64_t start)
  {
    auto& entry = page ? p.touch(p.page_deltas, key, p.intern_->current_time) : p.touch(p.pc_deltas, key, p.intern_->current_time);
    entry.total = 10;
    for (std::size_t i = 0; i < 8; ++i)
      entry.deltas[i] = {start + static_cast<int64_t>(i), static_cast<unsigned>(10 - i)};
  }
  static void defer(my_prefetcher& p, uint64_t block, bool l1) { p.defer({block, l1}); }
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

TEST_CASE("Hyperion records only potential misses and keeps original demand times", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(100, test_pc, false, false, 3);
  f.at(20);
  f.demand(100, test_pc, false, false, 57);
  REQUIRE(access::request(f.p, 100)->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 10);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
  f.at(40);
  f.fill(100);
  REQUIRE(access::request(f.p, 100) == nullptr);
  REQUIRE(access::line(f.p, 100)->latency / f.cache.clock_period == 30);
  const auto total = access::pc(f.p, test_pc)->total;
  for (uint64_t block = 1; block < 12; ++block)
    f.demand(block, test_pc, true);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
  REQUIRE(access::pc(f.p, test_pc)->total == total);
  REQUIRE(f.cache.sim_stats.pf_requested == 0);
}

TEST_CASE("Hyperion trains both independent contexts using timely histories", "[my_prefetcher]")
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

TEST_CASE("Hyperion uses four bit aging and an eight observation gate", "[my_prefetcher]")
{
  fixture f;
  for (int64_t i = 0; i < 15; ++i) {
    f.at(100 * i + 1);
    f.demand(static_cast<uint64_t>(i));
    f.at(100 * i + 11);
    f.fill(static_cast<uint64_t>(i));
    if (i == 6) {
      REQUIRE(access::pc(f.p, test_pc)->total == 7);
      REQUIRE(f.cache.sim_stats.pf_requested == 0);
    }
  }
  REQUIRE(access::history(f.p, test_pc)->size == 8);
  REQUIRE(access::pc(f.p, test_pc)->total == 7);
  REQUIRE(access::page(f.p, 0)->total == 7);
  for (auto d : access::pc(f.p, test_pc)->deltas)
    REQUIRE(d.count <= 15);
  REQUIRE(f.cache.sim_stats.pf_requested > 0);
}

TEST_CASE("Hyperion confidence selects L1 or L2 without a 4KB boundary filter", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::seed(f.p, test_pc, false, 10, 1, 8);
  access::seed(f.p, 0, true, 10, 2, 2);
  access::predict(f.p, 63, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 2);
  REQUIRE(access::request(f.p, 64)->fill_l1);
  REQUIRE_FALSE(access::request(f.p, 65)->fill_l1);
  access::accuracy(f.p, 0.59);
  access::predict(f.p, 511, test_pc); // PC patterns can cross even the logical region boundary.
  REQUIRE_FALSE(access::request(f.p, 512)->fill_l1);
  access::seed(f.p, test_pc, false, 10, 3, 1);
  const auto before = f.cache.sim_stats.pf_issued;
  access::predict(f.p, 600, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == before);
}

TEST_CASE("Hyperion prioritizes at most twelve candidates and merges duplicate predictions", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 32;
  access::many(f.p, test_pc, false, 1);
  access::many(f.p, 0, true, 9);
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 12);
  REQUIRE(access::request(f.p, 101) != nullptr);
  REQUIRE(access::request(f.p, 109) != nullptr);
  REQUIRE(access::request(f.p, 107) == nullptr); // Lower confidence than the first twelve.
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 16); // The remaining four are now eligible.
  access::predict(f.p, 100, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 16);

  fixture duplicate;
  duplicate.cache.PQ_SIZE = 32;
  access::seed(duplicate.p, test_pc, false, 10, 1, 8);
  access::seed(duplicate.p, 0, true, 10, 1, 10);
  access::predict(duplicate.p, 10, test_pc);
  REQUIRE(duplicate.cache.sim_stats.pf_issued == 1);
}

TEST_CASE("Hyperion buffers rejected predictions and retries on an ordinary hit", "[my_prefetcher]")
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
  f.at(100);
  f.demand(4, test_pc, true);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::request(f.p, 5)->last_used == f.cache.current_time);
  f.at(120);
  f.fill(5, true);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
}

TEST_CASE("Hyperion PB replacement admits only L1 predictions when full", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t i = 0; i < 32; ++i)
    access::defer(f.p, i, false);
  access::defer(f.p, 40, false);
  REQUIRE(access::buffer(f.p).size() == 32);
  REQUIRE(access::buffer(f.p).front().block == 0);
  access::defer(f.p, 40, true);
  REQUIRE(access::buffer(f.p).size() == 32);
  REQUIRE(access::buffer(f.p).front().block == 1);
  REQUIRE(access::buffer(f.p).back().block == 40);
}

TEST_CASE("Hyperion trains prefetches once at demand use and handles in flight merging", "[my_prefetcher]")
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
  f.at(330);
  f.fill(10, true);
  REQUIRE(access::pc(f.p, test_pc)->total == 12);
  REQUIRE_FALSE(access::line(f.p, 10)->unused_prefetch);
  REQUIRE(access::line(f.p, 10)->latency / f.cache.clock_period == 30);
  f.demand(10, test_pc, true, true); // Merge already trained; cannot train/count twice.
  REQUIRE(access::pc(f.p, test_pc)->total == 12);
  REQUIRE(access::useful(f.p) == 1); // Paper feedback counts first hits, not late merges.
}

TEST_CASE("Hyperion replaces lower only timing when a real L1 demand arrives", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 16;
  access::seed(f.p, test_pc, false, 10, 1, 2);
  f.at(10);
  access::predict(f.p, 4, test_pc);
  f.at(100);
  f.demand(5);
  REQUIRE(access::request(f.p, 5)->demand_seen);
  f.at(120);
  f.fill(5);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
}

TEST_CASE("Hyperion learns 32KB page context across PCs and preserves phase state", "[my_prefetcher]")
{
  fixture f;
  for (int64_t i = 0; i < 12; ++i) {
    f.at(100 * i + 1);
    f.demand(static_cast<uint64_t>(i * 64), i % 2 == 0 ? 0 : test_pc + static_cast<uint64_t>(i));
    f.at(100 * i + 11);
    f.fill(static_cast<uint64_t>(i * 64));
  }
  REQUIRE(access::pc(f.p, 0) == nullptr);
  REQUIRE(access::page(f.p, 0)->total == 8);
  REQUIRE(access::page(f.p, 512)->total == 4);
  const auto size = access::page_history(f.p, 0)->size;
  f.cache.warmup = false;
  f.cache.begin_phase();
  f.at(1201);
  f.demand(1, 0, true);
  REQUIRE(access::page_history(f.p, 0)->size == size);
}

TEST_CASE("Hyperion feedback is a direct interval ratio and bypasses are safe", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(7);
  f.at(20);
  f.fill(7, false, static_cast<long>(f.cache.NUM_WAY));
  REQUIRE(access::line(f.p, 7) == nullptr);
  REQUIRE(access::request(f.p, 7) == nullptr);
  f.demand(8);
  f.at(5000);
  REQUIRE(access::request(f.p, 8) == nullptr);
  f.demand(8);
  REQUIRE(access::request(f.p, 8) != nullptr);
  REQUIRE(f.p.prefetcher_cache_operate(champsim::address{99999}, champsim::address{0x200}, false, false, access_type::PREFETCH, metadata) == metadata);
  REQUIRE(access::history(f.p, 0x200) == nullptr);
  access::feedback(f.p, 1, 3);
  f.at(10000);
  f.demand(8, test_pc, true);
  REQUIRE(access::accuracy(f.p) == 0.25);
  REQUIRE(access::useful(f.p) == 0);
  f.at(20000);
  f.demand(8, test_pc, true);
  REQUIRE(access::accuracy(f.p) == 0.25);
}
