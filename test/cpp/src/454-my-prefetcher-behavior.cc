#include <algorithm>
#include <memory>
#include <catch.hpp>

#include "../../../prefetcher/my_prefetcher/my_prefetcher.h"
#include "cache.h"
#include "defaults.hpp"

struct my_prefetcher_test_access {
  static auto request(my_prefetcher& p, uint64_t block) { return p.pending(block, p.intern_->current_time); }
  static auto pc(my_prefetcher& p, uint64_t key) { return p.context(key, p.intern_->current_time); }
  static auto line(my_prefetcher& p, uint64_t block) { return p.resident(block); }
  static auto& buffer(my_prefetcher& p) { return p.buffer; }
  static auto stats(const my_prefetcher& p, std::size_t source) { return p.stats[source]; }
  static auto expired(const my_prefetcher& p) { return p.expired; }
  static void observe(my_prefetcher& p, uint64_t key, uint64_t block) { p.observe(*pc(p, key), block, p.intern_->current_time); }
  static void predict(my_prefetcher& p, uint64_t key, uint64_t block) { p.predict(pc(p, key), block, p.intern_->current_time); }
  static void issue(my_prefetcher& p, uint64_t key, uint64_t block, std::size_t source) {
    auto* entry = pc(p, key);
    p.issue({block, key, entry->born, static_cast<my_prefetcher::source>(source), 1, {}}, p.intern_->current_time);
  }
  static void enqueue(my_prefetcher& p, uint64_t key, uint64_t block, std::size_t source) {
    auto* entry = pc(p, key);
    p.enqueue({block, key, entry->born, static_cast<my_prefetcher::source>(source), 1, {}}, p.intern_->current_time);
  }
  static void clear_pc(my_prefetcher& p, uint64_t key) { pc(p, key)->valid = false; }
};

namespace
{
using access = my_prefetcher_test_access;
constexpr uint64_t test_pc = 0x100;
constexpr uint32_t metadata = 0x12345678;
struct fixture {
  CACHE cache{champsim::cache_builder{champsim::defaults::default_l1d}.sets(64).ways(12).pq_size(32)};
  // Predictor tables are deliberately larger than the paper's packed storage.
  std::unique_ptr<my_prefetcher> owner = std::make_unique<my_prefetcher>(&cache);
  my_prefetcher& p = *owner;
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

TEST_CASE("Next-line retains baseline coverage at page ends and for zero PC", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  auto* pc = access::pc(f.p, test_pc);
  for (std::size_t source = 1; source < pc->feedback.size(); ++source) {
    pc->feedback[source].useful = 1;
    pc->feedback[source].useless = 30;
  }
  f.demand(63, test_pc, true);
  REQUIRE(access::request(f.p, 64) != nullptr);
  REQUIRE(access::stats(f.p, 0).issued == 1);
  f.demand(127, 0, true);
  REQUIRE(access::request(f.p, 128) != nullptr);
  REQUIRE(access::pc(f.p, 0) == nullptr);
}

TEST_CASE("First demand timestamp survives byte accesses and repeated misses", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  f.demand(20, test_pc, false, false, 3);
  f.at(20);
  f.demand(20, test_pc, false, false, 57);
  REQUIRE(access::request(f.p, 20)->demand_time == champsim::chrono::clock::time_point{} + f.cache.clock_period * 10);
  REQUIRE(access::pc(f.p, test_pc)->repeats == 0);
  REQUIRE(access::pc(f.p, test_pc)->signature_length == 0);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
  f.at(40);
  f.fill(20);
  REQUIRE(access::request(f.p, 20) == nullptr);
  REQUIRE(access::line(f.p, 20)->latency / f.cache.clock_period == 30);
  f.demand(20, test_pc, true);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
}

TEST_CASE("PC stride trains on hits and stops immediately at a mismatch", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 10; block <= 22; block += 2) {
    f.at(static_cast<int64_t>(block) * 10);
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 22);
  REQUIRE(access::request(f.p, 24) != nullptr);
  REQUIRE(access::request(f.p, 26) != nullptr);
  REQUIRE(access::stats(f.p, 1).issued > 0);
  access::observe(f.p, test_pc, 40);
  REQUIRE(access::pc(f.p, test_pc)->repeats == 1);
  access::predict(f.p, test_pc, 40);
  REQUIRE(access::request(f.p, 42) == nullptr);
}

TEST_CASE("Sequence predictor learns alternating deltas and chains their order", "[my_prefetcher]")
{
  fixture f;
  uint64_t block = 0;
  f.at(10);
  access::observe(f.p, test_pc, block);
  for (unsigned i = 0; i < 20; ++i) {
    block += i % 2 == 0 ? 2 : 3;
    f.at(20 + 10 * i);
    access::observe(f.p, test_pc, block);
  }
  REQUIRE(block == 50);
  REQUIRE(access::pc(f.p, test_pc)->repeats == 1);
  access::predict(f.p, test_pc, block);
  REQUIRE(access::request(f.p, 52) != nullptr);
  REQUIRE(access::request(f.p, 55) != nullptr);
  REQUIRE(access::request(f.p, 57) != nullptr);
  REQUIRE(access::request(f.p, 53) == nullptr);
  REQUIRE(access::stats(f.p, 2).issued >= 3);
}

TEST_CASE("Spatial predictor combines ordered demand accesses from different PCs", "[my_prefetcher]")
{
  fixture f;
  for (unsigned i = 0; i < 4; ++i) {
    f.at(10 + 10 * i);
    access::predict(f.p, test_pc + i, 2 * i);
  }
  REQUIRE(access::request(f.p, 8) != nullptr);
  REQUIRE(access::request(f.p, 10) != nullptr);
  REQUIRE(access::stats(f.p, 3).issued == 2);
}

TEST_CASE("Spatial predictor rejects unordered or stale access-map evidence", "[my_prefetcher]")
{
  fixture f;
  const std::array<uint64_t, 4> blocks{4, 0, 2, 6};
  for (std::size_t i = 0; i < blocks.size(); ++i) {
    f.at(10 + 10 * static_cast<int64_t>(i));
    access::predict(f.p, test_pc + i, blocks[i]);
  }
  REQUIRE(access::request(f.p, 8) == nullptr);
  f.at(1000);
  access::predict(f.p, test_pc, 8);
  REQUIRE(access::request(f.p, 10) == nullptr);
}

TEST_CASE("Extra predictors stop at physical page boundaries", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 56; block <= 63; ++block) {
    f.at(static_cast<int64_t>(block) * 10);
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 63);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  f.demand(63, test_pc, true);
  REQUIRE(access::request(f.p, 64) != nullptr); // Next-line follows the baseline.
  REQUIRE(access::request(f.p, 65) == nullptr);
}

TEST_CASE("Rejected prefetches retry only after acceptance with fresh timestamps", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 0;
  f.at(10);
  f.demand(4, test_pc, true);
  REQUIRE(access::request(f.p, 5) == nullptr);
  REQUIRE(access::buffer(f.p).size() == 1);
  const auto requested = f.cache.sim_stats.pf_requested;
  f.demand(4, test_pc, true);
  REQUIRE(access::buffer(f.p).size() == 1);
  REQUIRE(f.cache.sim_stats.pf_requested == requested);
  f.cache.PQ_SIZE = 16;
  f.at(30);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 5)->started == f.cache.current_time);
  REQUIRE(access::buffer(f.p).empty());
  f.at(50);
  f.fill(5, true);
  REQUIRE(access::line(f.p, 5)->latency / f.cache.clock_period == 20);
}

TEST_CASE("Retry buffer promotes next-line and expires predictions without refreshing", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 0;
  f.at(10);
  access::enqueue(f.p, test_pc, 40, 1);
  access::enqueue(f.p, test_pc, 41, 2);
  const auto deadline = access::buffer(f.p).front().expires;
  f.at(20);
  access::enqueue(f.p, test_pc, 40, 0);
  REQUIRE(access::buffer(f.p).front().block == 40);
  REQUIRE(access::buffer(f.p).front().expires == deadline);
  REQUIRE(access::buffer(f.p).size() == 2);
  f.at(1000);
  f.cache.PQ_SIZE = 16;
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::buffer(f.p).empty());
  REQUIRE(access::expired(f.p) == 2);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
}

TEST_CASE("Extras reserve queue capacity for next-line", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 3;
  f.at(10);
  access::issue(f.p, test_pc, 10, 1);
  access::issue(f.p, test_pc, 20, 1);
  REQUIRE(access::request(f.p, 10) != nullptr);
  REQUIRE(access::request(f.p, 20) == nullptr);
  f.demand(30, test_pc, true);
  REQUIRE(access::request(f.p, 31) != nullptr);
  REQUIRE(f.cache.sim_stats.pf_issued == 2);
}

TEST_CASE("Filled prefetches and late merges resolve feedback once", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::issue(f.p, test_pc, 5, 1);
  f.at(30);
  f.fill(5, true);
  f.at(50);
  f.demand(5, test_pc, true, true);
  REQUIRE(access::stats(f.p, 1).useful == 1);
  REQUIRE_FALSE(access::line(f.p, 5)->unused);
  f.demand(5, test_pc, true, true);
  REQUIRE(access::stats(f.p, 1).useful == 1);
  f.fill(69);
  REQUIRE(access::stats(f.p, 1).useless == 0);

  f.at(100);
  access::issue(f.p, test_pc, 10, 2);
  f.at(110);
  f.demand(10);
  f.demand(10);
  REQUIRE(access::stats(f.p, 2).useful == 1);
  REQUIRE(access::stats(f.p, 2).late == 1);
  f.at(130);
  f.fill(10, true);
  REQUIRE_FALSE(access::line(f.p, 10)->unused);
  REQUIRE(access::line(f.p, 10)->latency / f.cache.clock_period == 30);
  f.demand(10, test_pc, true, true);
  f.fill(74);
  REQUIRE(access::stats(f.p, 2).useful == 1);
  REQUIRE(access::stats(f.p, 2).useless == 0);
}

TEST_CASE("Feedback is isolated by PC source and context lifetime", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::issue(f.p, test_pc, 11, 1);
  auto* other = access::pc(f.p, test_pc + 1);
  f.at(30);
  f.fill(11, true);
  f.fill(75);
  REQUIRE(access::pc(f.p, test_pc)->feedback[1].useless == 2);
  REQUIRE(other->feedback[1].useless == 1);
  REQUIRE(access::pc(f.p, test_pc)->feedback[2].useless == 1);

  f.at(100);
  access::issue(f.p, test_pc, 12, 1);
  access::clear_pc(f.p, test_pc);
  f.at(101);
  auto* replacement = access::pc(f.p, test_pc);
  f.at(120);
  f.fill(12, true);
  f.fill(76);
  REQUIRE(replacement->feedback[1].useless == 1);
  REQUIRE(access::stats(f.p, 1).useless == 2);
}

TEST_CASE("Poor supplemental sources retain sparse recovery probes", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 10; block <= 22; block += 2) {
    f.at(static_cast<int64_t>(block));
    access::observe(f.p, test_pc, block);
  }
  auto* pc = access::pc(f.p, test_pc);
  for (auto& quality : pc->feedback) {
    quality.useful = 1;
    quality.useless = 30;
  }
  access::predict(f.p, test_pc, 22);
  REQUIRE(f.cache.sim_stats.pf_issued == 0);
  f.at(5000);
  access::predict(f.p, test_pc, 22);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
  f.at(5100);
  access::predict(f.p, test_pc, 22);
  REQUIRE(f.cache.sim_stats.pf_issued == 1);
}

TEST_CASE("Bypass expiry external traffic and warmup boundaries preserve state", "[my_prefetcher]")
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
  const auto issued = f.cache.sim_stats.pf_issued;
  REQUIRE(f.p.prefetcher_cache_operate(champsim::address{99999}, champsim::address{0x200}, false, false, access_type::PREFETCH, metadata) == metadata);
  REQUIRE(f.cache.sim_stats.pf_issued == issued);
  const auto signature = access::pc(f.p, test_pc)->signature;
  f.cache.warmup = false;
  f.cache.begin_phase();
  REQUIRE(access::pc(f.p, test_pc)->signature == signature);
  REQUIRE(access::request(f.p, 8) != nullptr);
}

TEST_CASE("Descending stride predicts legal addresses without unsigned wrap", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 20; block >= 8; block -= 2) {
    f.at(100 - static_cast<int64_t>(block));
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 8);
  REQUIRE(access::request(f.p, 6) != nullptr);
  REQUIRE(access::request(f.p, 4) != nullptr);
  REQUIRE(access::pc(f.p, test_pc)->stride == -2);
  f.at(110);
  access::observe(f.p, test_pc, 0);
  access::predict(f.p, test_pc, 0);
  REQUIRE(access::request(f.p, UINT64_MAX) == nullptr);
}

TEST_CASE("Demand arrivals cancel deferred extras before retry", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 0;
  f.at(10);
  access::enqueue(f.p, test_pc, 20, 1);
  f.at(20);
  f.demand(20);
  REQUIRE(std::none_of(access::buffer(f.p).begin(), access::buffer(f.p).end(), [](auto p) { return p.block == 20; }));
  REQUIRE(access::request(f.p, 20)->demand_seen);
  REQUIRE_FALSE(access::request(f.p, 20)->own_prefetch);
  f.cache.PQ_SIZE = 16;
  f.at(30);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::stats(f.p, 1).issued == 0);
  REQUIRE(access::stats(f.p, 0).issued == 1);
}

TEST_CASE("A saturated retry buffer retains baseline requests over extras", "[my_prefetcher]")
{
  fixture f;
  f.cache.PQ_SIZE = 0;
  f.at(10);
  for (uint64_t block = 0; block < 40; ++block)
    access::enqueue(f.p, test_pc, block, 1);
  REQUIRE(access::buffer(f.p).size() == 32);
  access::enqueue(f.p, test_pc, 100, 0);
  REQUIRE(access::buffer(f.p).size() == 32);
  REQUIRE(access::buffer(f.p).front().block == 100);
  f.cache.PQ_SIZE = 3;
  f.at(11);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::request(f.p, 100) != nullptr);
  REQUIRE(access::stats(f.p, 0).issued == 1);
}

TEST_CASE("Successful PC streams extend lookahead while new streams stay conservative", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 4; block <= 20; block += 2) {
    f.at(static_cast<int64_t>(block) * 10);
    access::observe(f.p, test_pc, block);
  }
  auto* pc = access::pc(f.p, test_pc);
  pc->latency = 256;
  pc->interval = 8;
  pc->feedback[1].useful = 20;
  pc->feedback[1].useless = 1;
  access::predict(f.p, test_pc, 20);
  REQUIRE(access::stats(f.p, 1).issued == 6);
  access::predict(f.p, test_pc, 20);
  REQUIRE(access::request(f.p, 44) != nullptr);
  REQUIRE(access::stats(f.p, 1).issued == 12);
  REQUIRE(access::request(f.p, 46) == nullptr);
}

TEST_CASE("Only the initiating PC can veto repeatedly useless next-line requests", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  auto* pc = access::pc(f.p, test_pc);
  pc->feedback[0].useful = 1;
  pc->feedback[0].useless = 30;
  f.demand(100, test_pc, true);
  REQUIRE(access::request(f.p, 101) == nullptr);
  f.demand(200, test_pc + 1, true);
  REQUIRE(access::request(f.p, 201) != nullptr);
  f.at(1024);
  f.demand(300, test_pc, true);
  REQUIRE(access::request(f.p, 301) != nullptr);
  f.at(1030);
  f.demand(400, test_pc, true);
  REQUIRE(access::request(f.p, 401) == nullptr);
}

TEST_CASE("Successful spatial streams extend their horizon only after local feedback", "[my_prefetcher]")
{
  fixture f;
  for (unsigned i = 0; i < 3; ++i) {
    f.at(10 + 10 * i);
    access::predict(f.p, test_pc + i, 2 * i);
  }
  f.at(40);
  auto* pc = access::pc(f.p, test_pc + 3);
  pc->feedback[3].useful = 20;
  pc->feedback[3].useless = 1;
  access::predict(f.p, test_pc + 3, 6);
  REQUIRE(access::stats(f.p, 3).issued == 6);
  REQUIRE(access::request(f.p, 18) != nullptr);
  REQUIRE(access::request(f.p, 20) == nullptr);
}

TEST_CASE("A mature stream keeps lookahead when recently observed latency is small", "[my_prefetcher]")
{
  fixture f;
  for (uint64_t block = 4; block <= 20; block += 2) {
    f.at(static_cast<int64_t>(block) * 10);
    access::observe(f.p, test_pc, block);
  }
  auto* pc = access::pc(f.p, test_pc);
  pc->latency = 1;
  pc->interval = 32;
  pc->feedback[1].useful = 20;
  pc->feedback[1].useless = 1;
  access::predict(f.p, test_pc, 20);
  access::predict(f.p, test_pc, 20);
  REQUIRE(access::request(f.p, 36) != nullptr);
  REQUIRE(access::request(f.p, 38) == nullptr);
}
