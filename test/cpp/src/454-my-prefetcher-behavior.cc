#include <algorithm>
#include <catch.hpp>

#include "../../../prefetcher/my_prefetcher/my_prefetcher.h"
#include "cache.h"
#include "defaults.hpp"

struct my_prefetcher_test_access {
  static auto request(my_prefetcher& p, uint64_t block) { return p.pending(block, p.intern_->current_time); }
  static auto pc(my_prefetcher& p, uint64_t key) { return p.find(p.pc_table, key); }
  static auto page(my_prefetcher& p, uint64_t key) { return p.find(p.page_table, key); }
  static uint64_t useful(const my_prefetcher& p) { return p.useful_count; }
  static uint64_t useless(const my_prefetcher& p) { return p.useless_count; }
  static auto line(my_prefetcher& p, uint64_t block) { return p.resident(block); }
  static void predict(my_prefetcher& p, uint64_t block, uint64_t key)
  {
    auto* context = pc(p, key);
    p.predict(block, context, *page(p, block / (PAGE_SIZE / BLOCK_SIZE)), p.intern_->current_time);
  }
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
} // namespace

TEST_CASE("My prefetcher normalizes bytes and preserves the first demand timestamp", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(100, test_pc, false, false, 3);
  f.at(20);
  f.demand(100, test_pc, false, false, 57);
  auto* request = access::request(f.p, 100);
  REQUIRE(request != nullptr);
  REQUIRE(request->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 10);
  REQUIRE(access::pc(f.p, test_pc)->size == 1);
  f.at(40);
  f.fill(100);
  REQUIRE(access::request(f.p, 100) == nullptr);
  REQUIRE(access::line(f.p, 100)->latency / f.cache.clock_period == 30);
}

TEST_CASE("My prefetcher learns deltas only from sufficiently early demand histories", "[my_prefetcher]")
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
  for (auto* context : {access::pc(f.p, test_pc), access::page(f.p, 1)}) {
    REQUIRE(context != nullptr);
    REQUIRE(std::any_of(context->deltas.begin(), context->deltas.end(), [](auto d) { return d.delta == 4 && d.count == 1; }));
    REQUIRE(std::none_of(context->deltas.begin(), context->deltas.end(), [](auto d) { return d.delta == 1 && d.count != 0; }));
  }
}

TEST_CASE("My prefetcher drops rejected predictions without suppressing later attempts", "[my_prefetcher]")
{
  fixture f;
  for (int64_t i = 0; i < 5; ++i) {
    f.at(100 * i);
    f.demand(static_cast<uint64_t>(i));
  }
  REQUIRE(f.cache.sim_stats.pf_requested > 0);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  REQUIRE(access::request(f.p, 5) == nullptr);
  f.cache.PQ_SIZE = 16;
  access::predict(f.p, 4, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued > 0);
  REQUIRE(access::request(f.p, 5) != nullptr);
  const auto issued = f.cache.sim_stats.pf_issued;
  access::predict(f.p, 4, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == issued);

  f.at(501);
  f.demand(5); // Demand merges with an accepted, outstanding prefetch.
  f.at(520);
  f.fill(5, true);
  REQUIRE(access::useful(f.p) == 1);
  REQUIRE_FALSE(access::line(f.p, 5)->unused_prefetch);
  f.fill(69); // Same set and way: a merged prefetch must not be counted useless.
  REQUIRE(access::useless(f.p) == 0);
}

TEST_CASE("My prefetcher waits for first demand use before training a prefetch fill", "[my_prefetcher]")
{
  fixture f;
  for (int64_t i = 0; i < 5; ++i) {
    f.at(100 * i);
    f.demand(static_cast<uint64_t>(i));
  }
  f.cache.PQ_SIZE = 16;
  access::predict(f.p, 4, test_pc);
  const auto before = access::pc(f.p, test_pc)->total;
  f.at(420);
  f.fill(5, true);
  REQUIRE(access::pc(f.p, test_pc)->total == before);
  f.at(500);
  f.demand(5, test_pc, true, true, 17);
  REQUIRE(access::pc(f.p, test_pc)->total == before + 1);
  REQUIRE(access::useful(f.p) == 1);
  f.demand(5, test_pc, true);
  REQUIRE(access::pc(f.p, test_pc)->total == before + 1);
  f.fill(69);
  REQUIRE(access::useless(f.p) == 0);
}

TEST_CASE("My prefetcher learns page patterns across distinct and absent PCs", "[my_prefetcher]")
{
  fixture f;
  for (int64_t i = 0; i < 12; ++i) {
    f.at(100 * i);
    f.demand(static_cast<uint64_t>(i), i % 2 == 0 ? 0 : test_pc + static_cast<uint64_t>(i));
    f.at(100 * i + 10);
    f.fill(static_cast<uint64_t>(i));
  }
  REQUIRE(access::pc(f.p, 0) == nullptr);
  REQUIRE(access::page(f.p, 0)->total == 12);
  f.cache.PQ_SIZE = 16;
  f.at(1200);
  f.demand(12, 0);
  REQUIRE(f.cache.sim_stats.pf_issued > 0);
}

TEST_CASE("My prefetcher handles bypass, request expiry, prefetch traffic and phase changes", "[my_prefetcher]")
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
  REQUIRE(access::pc(f.p, 0x200) == nullptr);
  const auto history_size = access::pc(f.p, test_pc)->size;
  f.cache.warmup = false;
  f.cache.begin_phase();
  f.at(5001);
  f.demand(8);
  REQUIRE(access::pc(f.p, test_pc)->size == history_size);
}

TEST_CASE("My prefetcher never generates a stride prediction across a physical page boundary", "[my_prefetcher]")
{
  fixture f;
  const auto last = PAGE_SIZE / BLOCK_SIZE - 1;
  for (unsigned i = 0; i < 5; ++i) {
    f.at(100 * i);
    f.demand(last - 4 + i);
  }
  f.cache.PQ_SIZE = 16;
  access::predict(f.p, last, test_pc);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
}
