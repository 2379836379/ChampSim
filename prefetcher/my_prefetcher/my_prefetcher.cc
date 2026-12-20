#include "my_prefetcher.h"

#include <algorithm>
#include <limits>

#include "cache.h"

void my_prefetcher::prefetcher_initialize()
{
  lines.resize(static_cast<std::size_t>(intern_->NUM_SET) * intern_->NUM_WAY);
  feedback_time = intern_->current_time;
}

auto my_prefetcher::pending(uint64_t block, time_point now) -> request_entry*
{
  auto* entry = find(requests, block);
  // Accepted requests can hit/merge and never produce their own fill callback.
  if (entry != nullptr && (now - entry->last_used) / intern_->clock_period > REQUEST_LIFETIME) {
    entry->valid = false;
    return nullptr;
  }
  return entry;
}

auto my_prefetcher::resident(uint64_t block) -> line_entry*
{
  // The shared L1D uses block-number indexing; retain the fill callback's way.
  const auto first = static_cast<std::size_t>(block % intern_->NUM_SET) * intern_->NUM_WAY;
  for (std::size_t way = 0; way < intern_->NUM_WAY; ++way)
    if (auto& line = lines.at(first + way); line.valid && line.block == block)
      return &line;
  return nullptr;
}

bool my_prefetcher::remember(context_entry& entry, uint64_t block, time_point now)
{
  entry.last_used = now;
  if (entry.size != 0) {
    const auto& last = entry.history[(entry.head + HISTORY_SIZE - 1) % HISTORY_SIZE];
    // Byte accesses to one cache line are not new stride/history observations.
    if (last.block == block)
      return false;

    const auto gap = std::clamp<int64_t>((now - last.time) / intern_->clock_period, 1, 4096);
    entry.interval_cycles = entry.interval_cycles == 0 ? gap : (3 * entry.interval_cycles + gap) / 4;
    const auto stride = static_cast<int64_t>(block) - static_cast<int64_t>(last.block);
    if (stride >= -MAX_DELTA && stride <= MAX_DELTA) {
      entry.stride_confidence = stride == entry.stride ? std::min(entry.stride_confidence + 1, 7u) : 1;
      entry.stride = stride;
    } else {
      entry.stride_confidence = 0;
    }
  }
  entry.history[entry.head] = {block, now};
  entry.head = (entry.head + 1) % HISTORY_SIZE;
  entry.size = std::min(entry.size + 1, HISTORY_SIZE);
  return true;
}

void my_prefetcher::train(context_entry& entry, uint64_t block, time_point demand_time, duration latency)
{
  if (latency <= duration::zero())
    return;

  if (entry.total >= 63) {
    entry.total /= 2;
    for (auto& delta : entry.deltas)
      delta.count /= 2;
  }
  ++entry.total;

  const auto cutoff = demand_time - latency;
  std::array<int64_t, DELTA_COUNT> trained{};
  std::size_t count = 0;
  // Prefer the most recent eligible triggers, counting each delta only once.
  for (std::size_t i = 0; i < entry.size && count < trained.size(); ++i) {
    const auto& history = entry.history[(entry.head + HISTORY_SIZE - 1 - i) % HISTORY_SIZE];
    if (history.time > cutoff)
      continue;
    const auto delta = static_cast<int64_t>(block) - static_cast<int64_t>(history.block);
    if (delta == 0 || delta < -MAX_DELTA || delta > MAX_DELTA || std::find(trained.begin(), trained.begin() + count, delta) != trained.begin() + count)
      continue;
    trained[count++] = delta;

    auto slot = std::find_if(entry.deltas.begin(), entry.deltas.end(), [delta](const auto& item) { return item.count != 0 && item.delta == delta; });
    if (slot == entry.deltas.end()) {
      slot = std::min_element(entry.deltas.begin(), entry.deltas.end(), [](const auto& lhs, const auto& rhs) { return lhs.count < rhs.count; });
      *slot = {delta, 0};
    }
    ++slot->count;
  }
}

void my_prefetcher::learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency)
{
  // Never recreate an evicted context merely to train a delayed fill.
  if (pc != 0)
    if (auto* entry = find(pc_table, pc); entry != nullptr)
      train(*entry, block, demand_time, latency);
  const auto page = champsim::page_number{champsim::address{champsim::block_number{block}}}.to<uint64_t>();
  if (auto* entry = find(page_table, page); entry != nullptr)
    train(*entry, block, demand_time, latency);
}

void my_prefetcher::update_feedback(time_point now)
{
  if ((now - feedback_time) / intern_->clock_period < 10000)
    return;
  const auto samples = useful_count + useless_count;
  if (samples >= 8)
    accuracy = 0.75 * accuracy + 0.25 * (static_cast<double>(useful_count) / static_cast<double>(samples));
  useful_count = 0;
  useless_count = 0;
  feedback_time = now;
}

void my_prefetcher::predict(uint64_t block, context_entry* pc, context_entry& page, time_point now)
{
  std::array<candidate, 24> candidates{};
  std::size_t count = 0;
  const champsim::address current{champsim::block_number{block}};
  auto add = [&](int64_t delta, unsigned confidence) {
    const auto target = static_cast<int64_t>(block) + delta;
    if (delta == 0 || target < 0 || static_cast<uint64_t>(target) > std::numeric_limits<uint64_t>::max() / BLOCK_SIZE)
      return;
    const champsim::address address{champsim::block_number{static_cast<uint64_t>(target)}};
    // Physical adjacency across pages says nothing about virtual adjacency.
    if (champsim::page_number{address} != champsim::page_number{current})
      return;
    auto duplicate = std::find_if(candidates.begin(), candidates.begin() + count, [target](const auto& item) {
      return item.block == static_cast<uint64_t>(target);
    });
    if (duplicate != candidates.begin() + count)
      duplicate->confidence = std::max(duplicate->confidence, confidence);
    else if (count < candidates.size())
      candidates[count++] = {static_cast<uint64_t>(target), confidence};
  };

  auto collect = [&](const context_entry& entry, unsigned threshold) {
    if (entry.total < 8)
      return;
    for (const auto& delta : entry.deltas) {
      const auto confidence = 100 * delta.count / entry.total;
      if (delta.count != 0 && confidence >= threshold)
        add(delta.delta, confidence);
    }
  };
  if (pc != nullptr)
    collect(*pc, 40);
  collect(page, 55);

  const auto pressure = intern_->get_mshr_occupancy_ratio();
  const unsigned budget = pressure >= 0.85 || accuracy < 0.45 ? 1 : (pressure >= 0.5 ? 2 : 4);
  if (pc != nullptr && pc->stride_confidence >= 2) {
    const auto distance = std::clamp<int64_t>(latency_cycles / std::max<int64_t>(pc->interval_cycles, 1), 1, 8);
    for (unsigned i = 0; i < budget; ++i)
      add(pc->stride * (distance + i), pc->stride_confidence >= 4 ? 90u : 75u);
  }

  std::sort(candidates.begin(), candidates.begin() + count, [](const auto& lhs, const auto& rhs) {
    if (lhs.confidence != rhs.confidence)
      return lhs.confidence > rhs.confidence;
    return lhs.block < rhs.block;
  });

  unsigned issued = 0;
  for (std::size_t i = 0; i < count && issued < budget; ++i) {
    const auto target = candidates[i].block;
    if (resident(target) != nullptr || pending(target, now) != nullptr)
      continue;
    if (const auto* seen = find(recent, target); seen != nullptr && now < seen->expires)
      continue;

    const bool fill_l1 = candidates[i].confidence >= 80 && accuracy >= 0.6 && pressure < 0.5;
    if (!prefetch_line(champsim::address{champsim::block_number{target}}, fill_l1, 0))
      break; // Drop rejected candidates; do not mark them issued or suppress retries.

    ++issued;
    auto& seen = allocate(recent, target, now);
    seen.expires = now + intern_->clock_period * std::clamp<int64_t>(2 * latency_cycles, 64, 1024);
    // Lower-level-only requests need not generate an L1D fill callback.
    if (fill_l1) {
      auto& request = allocate(requests, target, now);
      request.own_prefetch = true;
    }
  }
}

uint32_t my_prefetcher::prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch, access_type type,
                                              uint32_t metadata_in)
{
  const auto now = intern_->current_time;
  update_feedback(now);
  // Do not train on prefetch traffic (including requests originating elsewhere).
  if (type != access_type::LOAD)
    return metadata_in;

  const auto block = champsim::block_number{addr}.to<uint64_t>();
  const auto pc_key = ip.to<uint64_t>();
  const auto page_key = champsim::page_number{addr}.to<uint64_t>();
  auto* pc = pc_key == 0 ? nullptr : find(pc_table, pc_key);
  if (pc == nullptr && pc_key != 0)
    pc = &allocate(pc_table, pc_key, now);
  auto* page = find(page_table, page_key);
  if (page == nullptr)
    page = &allocate(page_table, page_key, now);

  if (cache_hit != 0) {
    if (auto* line = resident(block); line != nullptr) {
      if (line->unused_prefetch) {
        ++useful_count;
        line->unused_prefetch = false;
      }
      if (useful_prefetch)
        learn(block, pc_key, now, line->latency);
    }
    // A queued prefetch that hit an already resident line may never report a fill.
    if (auto* request = pending(block, now); request != nullptr)
      request->valid = false;
  } else {
    auto* request = pending(block, now);
    if (request == nullptr)
      request = &allocate(requests, block, now);
    if (!request->demand_seen) {
      request->demand_seen = true;
      request->demand_time = now;
      request->pc = pc_key;
    }
  }

  const bool new_pc_block = pc != nullptr && remember(*pc, block, now);
  const bool new_page_block = remember(*page, block, now);
  if (new_pc_block || new_page_block)
    predict(block, pc, *page, now);
  return metadata_in;
}

uint32_t my_prefetcher::prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, champsim::address /*evicted_addr*/,
                                           uint32_t metadata_in)
{
  const auto now = intern_->current_time;
  update_feedback(now);
  const auto block = champsim::block_number{addr}.to<uint64_t>();
  duration latency{};
  bool demand_seen = false;
  if (auto* request = pending(block, now); request != nullptr) {
    latency = now - request->last_used;
    demand_seen = request->demand_seen;
    if (latency > duration::zero()) {
      const auto measured = std::clamp<int64_t>(latency / intern_->clock_period, 1, 2048);
      latency_cycles = (7 * latency_cycles + measured) / 8;
      if (demand_seen)
        learn(block, request->pc, request->demand_time, latency);
    }
    if (request->own_prefetch && demand_seen)
      ++useful_count; // A demand merged with an in-flight prefetch.
    request->valid = false;
  }

  // A bypass has way == NUM_WAY and does not replace any L1D cache line.
  if (set < 0 || way < 0 || set >= intern_->NUM_SET || way >= intern_->NUM_WAY)
    return metadata_in;
  auto& line = lines.at(static_cast<std::size_t>(set) * intern_->NUM_WAY + static_cast<std::size_t>(way));
  if (line.valid && line.unused_prefetch)
    ++useless_count;
  line = {true, block, latency, prefetch != 0 && !demand_seen};
  return metadata_in;
}
