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
  static auto lookahead(my_prefetcher& p) { return p.stride_lookahead; }
  static void feedback_window(my_prefetcher& p, uint64_t useful, uint64_t useless, uint64_t late, std::size_t source = 2) {
    auto& state = p.feedback[source];
    state.useful = useful;
    state.useless = useless;
    state.late = late;
  }
  static void observe(my_prefetcher& p, uint64_t pc, uint64_t block) { p.update_stream(block, pc, p.intern_->current_time); }
  static void remember(my_prefetcher& p, uint64_t pc, uint64_t block) { p.remember(block, pc, p.intern_->current_time); }
  static void learn(my_prefetcher& p, uint64_t pc, uint64_t block, int64_t demand_cycle, int64_t latency) {
    p.learn(block, pc, champsim::chrono::clock::time_point{} + p.intern_->clock_period * demand_cycle, p.intern_->clock_period * latency);
  }
  static void predict(my_prefetcher& p, uint64_t pc, uint64_t block, bool delta = true, bool stride = true) {
    p.predict(block, pc, p.intern_->current_time, delta, stride);
  }
  static bool issue(my_prefetcher& p, uint64_t block, std::size_t source = 2, bool l1 = true) {
    return p.issue({block, l1, static_cast<my_prefetcher::source>(source), 0.9, {}}, p.intern_->current_time);
  }
  static void defer(my_prefetcher& p, uint64_t block, double confidence = 0.9, bool l1 = true) {
    p.defer({block, l1, my_prefetcher::PC_DELTA, confidence, {}});
  }
  static void latency(my_prefetcher& p, int64_t cycles) { p.latency_cycles = cycles; }
  static void seed_delta(my_prefetcher& p, uint64_t key, int64_t delta, bool page = false, unsigned count = 10, unsigned crossings = 0) {
    auto& table = page ? p.page_deltas : p.pc_deltas;
    auto& entry = p.touch(table, key, p.intern_->current_time);
    entry.total = 10;
    entry.deltas[0] = {delta, count, crossings};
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

TEST_CASE("Sparse page links follow shifted offsets only after repeated transitions", "[my_prefetcher][page_link]")
{
  fixture f;
  for (auto block : {130u, 649u, 130u})
    access::observe(f.p, test_pc, block);
  access::predict(f.p, test_pc, 130, false, true);
  REQUIRE(access::request(f.p, 649) == nullptr);
  access::observe(f.p, test_pc, 649);
  access::observe(f.p, test_pc, 131);
  access::predict(f.p, test_pc, 131, false, true);
  REQUIRE(access::request(f.p, 650) != nullptr);
  REQUIRE(access::request(f.p, 649) == nullptr);

  SECTION("A different PC cannot inherit the link") {
    access::observe(f.p, test_pc + 1, 132);
    access::predict(f.p, test_pc + 1, 132, false, true);
    REQUIRE(access::request(f.p, 651) == nullptr);
  }
  SECTION("A changed successor invalidates the old prediction immediately") {
    access::observe(f.p, test_pc, 970);
    access::observe(f.p, test_pc, 132);
    access::predict(f.p, test_pc, 132, false, true);
    REQUIRE(access::request(f.p, 651) == nullptr);
    REQUIRE(access::request(f.p, 971) == nullptr);
  }
  SECTION("A shifted offset cannot spill into another page") {
    access::observe(f.p, test_pc, 650);
    access::observe(f.p, test_pc, 191);
    access::predict(f.p, test_pc, 191, false, true);
    REQUIRE(access::request(f.p, 710) == nullptr);
  }
}

TEST_CASE("A repeated dense stream continues into its learned physical page in either direction", "[my_prefetcher][page_link]")
{
  fixture f;
  const auto direction = GENERATE(1, -1);
  const auto edge = direction > 0 ? 127 : 64;
  const auto next = direction > 0 ? 640 : 703;
  for (int pass = 0; pass < 3; ++pass) {
    for (int i = 10; i >= 0; --i)
      access::observe(f.p, test_pc, static_cast<uint64_t>(edge - i * direction));
    if (pass != 2)
      access::observe(f.p, test_pc, static_cast<uint64_t>(next));
  }
  access::predict(f.p, test_pc, static_cast<uint64_t>(edge), false, true);
  REQUIRE(access::request(f.p, static_cast<uint64_t>(next)) != nullptr);
  REQUIRE(access::request(f.p, static_cast<uint64_t>(next + direction)) != nullptr);
  REQUIRE(access::request(f.p, static_cast<uint64_t>(edge + direction)) == nullptr);
}

TEST_CASE("A forward stream into a lower physical page prefers the first lines and leaves PQ space", "[my_prefetcher][page_link]")
{
  fixture f;
  f.cache.PQ_SIZE = 8;
  for (int pass = 0; pass < 3; ++pass) {
    for (uint64_t block = 690; block <= 703; ++block)
      access::observe(f.p, test_pc, block);
    if (pass != 2)
      access::observe(f.p, test_pc, 128);
  }
  SECTION("Only the nearest two stream steps are sent") {
    access::predict(f.p, test_pc, 703, false, true);
    REQUIRE(access::request(f.p, 128) != nullptr);
    REQUIRE(access::request(f.p, 129) != nullptr);
    REQUIRE(f.cache.sim_stats.pf_issued == 2);
  }
  SECTION("An independent delta takes the last unreserved slot") {
    for (uint64_t block = 20; block < 25; ++block)
      REQUIRE(access::issue(f.p, block));
    access::seed_delta(f.p, test_pc, -30, false, 6);
    access::predict(f.p, test_pc, 703);
    REQUIRE(access::request(f.p, 673) != nullptr);
    REQUIRE(f.cache.sim_stats.pf_requested == 6);
    REQUIRE(access::buffer(f.p).empty());
  }
  SECTION("A full queue cannot make a page link start shared backoff") {
    f.cache.PQ_SIZE = 0;
    access::predict(f.p, test_pc, 703, false, true);
    REQUIRE(f.cache.sim_stats.pf_requested == 0);
    REQUIRE(access::buffer(f.p).empty());
    f.cache.PQ_SIZE = 8;
    REQUIRE(access::issue(f.p, 20));
    REQUIRE(access::request(f.p, 20) != nullptr);
  }
}

TEST_CASE("An in-page PC delta needs repeated crossing evidence before leaving the page", "[my_prefetcher][page_link]")
{
  fixture f;
  const auto direction = GENERATE(1, -1);
  const uint64_t edge = direction > 0 ? 63 : 64;
  const uint64_t target = direction > 0 ? 65 : 62;
  const uint64_t local = direction > 0 ? 22 : 18;
  f.at(1);
  access::remember(f.p, test_pc, 20);
  for (int64_t i = 0; i < 8; ++i) {
    f.at(20 + i);
    access::learn(f.p, test_pc, local, 10 + i, 5);
  }
  access::predict(f.p, test_pc, 20, true, false);
  REQUIRE(access::request(f.p, local) != nullptr);
  access::predict(f.p, test_pc, edge, true, false);
  REQUIRE(access::request(f.p, target) == nullptr);

  f.at(30);
  access::remember(f.p, test_pc, edge);
  f.at(50);
  access::learn(f.p, test_pc, target, 40, 5);
  access::predict(f.p, test_pc, edge, true, false);
  REQUIRE(access::request(f.p, target) == nullptr);
  f.at(60);
  access::remember(f.p, test_pc, edge);
  f.at(80);
  access::learn(f.p, test_pc, target, 70, 5);
  access::predict(f.p, test_pc, edge, true, false);
  REQUIRE(access::request(f.p, target) != nullptr);
}

TEST_CASE("Only high-confidence PC deltas may cross a physical page", "[my_prefetcher]")
{
  fixture f;
  f.at(10);
  access::seed_delta(f.p, test_pc, 2, false, 10, 2);
  access::seed_delta(f.p, 0, 3, true, 10, 2);
  access::predict(f.p, test_pc, 63, true, false);
  REQUIRE(access::request(f.p, 65) != nullptr);
  REQUIRE(access::request(f.p, 66) == nullptr);
  access::seed_delta(f.p, test_pc, 4, false, 8, 2);
  access::predict(f.p, test_pc, 63, true, false);
  REQUIRE(access::request(f.p, 67) == nullptr);
}

TEST_CASE("Ordinary hits trigger strong PC deltas without training demand histories", "[my_prefetcher][hit_trigger]")
{
  fixture f;
  f.at(10);
  f.fill(20);
  access::seed_delta(f.p, test_pc, 8, false, 8);
  access::seed_delta(f.p, 0, 12, true);
  f.demand(20, true);
  auto* request = access::request(f.p, 28);
  REQUIRE(request != nullptr);
  REQUIRE(request->predictor == 0);
  REQUIRE(request->fill_l1);
  REQUIRE(access::request(f.p, 32) == nullptr);
  REQUIRE(access::history(f.p, test_pc) == nullptr);
  REQUIRE(access::deltas(f.p, test_pc)->total == 10);

  // A different target proves repeated same-line hits do not merely deduplicate.
  access::seed_delta(f.p, test_pc, 9);
  f.at(11);
  f.demand(20, true, false, 32);
  REQUIRE(access::request(f.p, 29) == nullptr);
  f.at(12);
  f.demand(21, true);
  REQUIRE(access::request(f.p, 30) != nullptr);
}

TEST_CASE("Extra hit-triggered deltas require mature strong same-page evidence", "[my_prefetcher][hit_trigger]")
{
  fixture f;
  f.at(10);
  access::seed_delta(f.p, test_pc, 8);
  SECTION("Weak PC evidence") {
    access::seed_delta(f.p, test_pc, 8, false, 7);
    f.demand(20, true);
    REQUIRE(access::request(f.p, 28) == nullptr);
  }
  SECTION("Immature PC evidence") {
    access::deltas(f.p, test_pc)->total = 7;
    access::deltas(f.p, test_pc)->deltas[0].count = 7;
    f.demand(20, true);
    REQUIRE(access::request(f.p, 28) == nullptr);
  }
  SECTION("Physical page boundary") {
    access::seed_delta(f.p, test_pc, 8, false, 10, 2);
    f.demand(60, true);
    REQUIRE(access::request(f.p, 68) == nullptr);
  }
}

TEST_CASE("Merged misses do not become ordinary-hit delta triggers", "[my_prefetcher][hit_trigger]")
{
  fixture f;
  f.at(10);
  f.demand(20);
  f.at(11);
  f.demand(30, true);
  access::seed_delta(f.p, test_pc, 8);
  f.at(12);
  f.demand(20);
  REQUIRE(access::request(f.p, 28) == nullptr);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
}

TEST_CASE("Miss and useful-prefetch triggers retain their original delta coverage", "[my_prefetcher][hit_trigger]")
{
  fixture f;
  f.at(10);
  access::seed_delta(f.p, test_pc, 3, false, 3);
  access::seed_delta(f.p, 0, 4, true, 3);
  SECTION("Demand miss") { f.demand(20); }
  SECTION("Useful prefetch hit") { f.demand(20, true, true); }
  REQUIRE(access::request(f.p, 23) != nullptr);
  REQUIRE(access::request(f.p, 24) != nullptr);
  REQUIRE(access::history(f.p, test_pc)->size == 1);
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

TEST_CASE("Stride lookahead changes only after a completed window with repeated late outcomes", "[my_prefetcher][timeliness]")
{
  fixture f;
  access::feedback_window(f.p, 32, 0, 16);
  f.at(9999);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::lookahead(f.p) == 8);
  f.at(10000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::lookahead(f.p) == 12);
  // A timely window retains the horizon that achieved timeliness.
  access::feedback_window(f.p, 32, 0, 0);
  f.at(20000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::lookahead(f.p) == 12);
  // Sparse samples and another predictor's lateness do not drive stride depth.
  access::feedback_window(f.p, 4, 0, 4);
  access::feedback_window(f.p, 32, 0, 16, 0);
  f.at(30000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::lookahead(f.p) == 12);
}

TEST_CASE("Adaptive stride lookahead is bounded and unused traffic retracts only the extension", "[my_prefetcher][timeliness]")
{
  fixture f;
  for (int64_t window = 1; window <= 6; ++window) {
    access::feedback_window(f.p, 32, 0, 16);
    f.at(window * 10000);
    f.p.prefetcher_cycle_operate();
  }
  REQUIRE(access::lookahead(f.p) == 24);
  for (int64_t window = 7; window <= 12; ++window) {
    access::feedback_window(f.p, 4, 28, 2);
    f.at(window * 10000);
    f.p.prefetcher_cycle_operate();
  }
  REQUIRE(access::lookahead(f.p) == 8);
}

TEST_CASE("Late stride feedback advances the mature stream horizon while preserving issue budget", "[my_prefetcher][timeliness]")
{
  fixture f;
  for (int64_t window = 1; window <= 4; ++window) {
    access::feedback_window(f.p, 32, 0, 16);
    f.at(window * 10000);
    f.p.prefetcher_cycle_operate();
  }
  for (uint64_t block = 1; block <= 12; ++block) {
    f.at(40000 + static_cast<int64_t>(block) * 2);
    access::observe(f.p, test_pc, block);
  }
  access::predict(f.p, test_pc, 12, false, true);
  REQUIRE(f.cache.sim_stats.pf_issued == 12);
  REQUIRE(access::request(f.p, 24) != nullptr);
  REQUIRE(access::request(f.p, 25) == nullptr);
  // Repeated prediction skips in-flight near targets and reaches the far end.
  access::predict(f.p, test_pc, 12, false, true);
  REQUIRE(f.cache.sim_stats.pf_issued == 24);
  REQUIRE(access::request(f.p, 36) != nullptr);
  REQUIRE(access::request(f.p, 37) == nullptr);
}

TEST_CASE("Lookahead extension does not affect immature streams or cross physical pages", "[my_prefetcher][timeliness]")
{
  fixture f;
  access::feedback_window(f.p, 32, 0, 16);
  f.at(10000);
  f.p.prefetcher_cycle_operate();
  REQUIRE(access::lookahead(f.p) == 12);
  SECTION("An immature stream retains its original depth") {
    for (uint64_t block = 1; block <= 4; ++block) {
      f.at(10000 + static_cast<int64_t>(block) * 2);
      access::observe(f.p, test_pc, block);
    }
    access::predict(f.p, test_pc, 4, false, true);
    REQUIRE(f.cache.sim_stats.pf_issued == 4);
    REQUIRE(access::request(f.p, 8) != nullptr);
    REQUIRE(access::request(f.p, 9) == nullptr);
  }
  SECTION("A mature stream remains inside the physical page") {
    for (uint64_t block = 49; block <= 60; ++block) {
      f.at(10000 + static_cast<int64_t>(block) * 2);
      access::observe(f.p, test_pc, block);
    }
    access::predict(f.p, test_pc, 60, false, true);
    REQUIRE(f.cache.sim_stats.pf_issued == 3);
    REQUIRE(access::request(f.p, 63) != nullptr);
    REQUIRE(access::request(f.p, 64) == nullptr);
  }
}
