#include "my_prefetcher.h"

#include <limits>

#include "cache.h"

void my_prefetcher::prefetcher_initialize()
{
  lines.resize(static_cast<std::size_t>(intern_->NUM_SET) * intern_->NUM_WAY);
  feedback_time = intern_->current_time;
}

uint64_t my_prefetcher::region(uint64_t block) { return block / (REGION_BYTES / BLOCK_SIZE); }

auto my_prefetcher::pending(uint64_t block, time_point now) -> request_entry*
{
  auto* entry = find(requests, block);
  // Queue acceptance can result in a hit/merge without a fill callback.
  if (entry != nullptr && (now - entry->last_used) / intern_->clock_period > REQUEST_LIFETIME) {
    entry->valid = false;
    return nullptr;
  }
  return entry;
}

auto my_prefetcher::resident(uint64_t block) -> line_entry*
{
  const auto first = static_cast<std::size_t>(block % intern_->NUM_SET) * intern_->NUM_WAY;
  for (std::size_t way = 0; way < intern_->NUM_WAY; ++way)
    if (auto& line = lines.at(first + way); line.valid && line.block == block)
      return &line;
  return nullptr;
}

void my_prefetcher::append(history_entry& entry, uint64_t block, time_point now, bool unique)
{
  if (unique) {
    auto end = entry.history.begin() + static_cast<std::ptrdiff_t>(entry.size);
    auto old = std::find_if(entry.history.begin(), end, [block](const auto& h) { return h.block == block; });
    if (old != end) {
      std::move(old + 1, end, old);
      --entry.size;
    }
  }
  if (entry.size == HISTORY_SIZE) {
    std::move(entry.history.begin() + 1, entry.history.end(), entry.history.begin());
    --entry.size;
  }
  entry.history[entry.size++] = {block, now};
}

void my_prefetcher::remember(uint64_t block, uint64_t pc, time_point now)
{
  if (pc != 0)
    append(touch(pc_history, pc, now), block, now, false);
  append(touch(page_history, region(block), now), block, now, true);
}

void my_prefetcher::train(delta_entry& entry, const history_entry& history, uint64_t block, time_point demand_time, duration latency)
{
  if (++entry.total == 15) {
    entry.total /= 2;
    for (auto& delta : entry.deltas)
      delta.count /= 2;
  }
  const auto cutoff = demand_time - latency;
  std::array<int64_t, HISTORY_SIZE> trained{};
  std::size_t count = 0;
  for (std::size_t i = history.size; i > 0; --i) {
    const auto& trigger = history.history[i - 1];
    if (trigger.time > cutoff)
      continue;
    const auto delta = static_cast<int64_t>(block) - static_cast<int64_t>(trigger.block);
    // Paper's signed 13-bit, cache-line delta. Never predict the trigger itself.
    if (delta == 0 || delta < -4096 || delta > 4095 || std::find(trained.begin(), trained.begin() + count, delta) != trained.begin() + count)
      continue;
    trained[count++] = delta;
    auto slot = std::find_if(entry.deltas.begin(), entry.deltas.end(), [delta](const auto& d) { return d.count != 0 && d.delta == delta; });
    if (slot == entry.deltas.end()) {
      slot = std::min_element(entry.deltas.begin(), entry.deltas.end(), [](const auto& a, const auto& b) { return a.count < b.count; });
      *slot = {delta, 0};
    }
    slot->count = std::min(slot->count + 1, 15u);
  }
}

void my_prefetcher::learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency)
{
  if (latency <= duration::zero())
    return;
  const auto now = intern_->current_time;
  // HT and DT have independent lifetimes. Do not restore evicted histories.
  if (pc != 0)
    if (auto* history = find(pc_history, pc); history != nullptr)
      train(touch(pc_deltas, pc, now), *history, block, demand_time, latency);
  if (auto* history = find(page_history, region(block)); history != nullptr)
    train(touch(page_deltas, region(block), now), *history, block, demand_time, latency);
}

void my_prefetcher::update_feedback(time_point now)
{
  if ((now - feedback_time) / intern_->clock_period < 10000)
    return;
  const auto samples = useful_count + useless_count;
  if (samples != 0)
    accuracy = static_cast<double>(useful_count) / static_cast<double>(samples);
  useful_count = 0;
  useless_count = 0;
  feedback_time = now;
}

bool my_prefetcher::issue(buffered_request target, time_point now)
{
  if (resident(target.block) != nullptr || pending(target.block, now) != nullptr)
    return true; // Already covered; no new request is claimed.
  if (!prefetch_line(champsim::address{champsim::block_number{target.block}}, target.fill_l1, 0))
    return false;
  auto& request = allocate(requests, target.block, now);
  request.fill_l1 = target.fill_l1;
  return true;
}

void my_prefetcher::defer(buffered_request target)
{
  auto old = std::find_if(buffer.begin(), buffer.end(), [target](const auto& b) { return b.block == target.block; });
  if (old != buffer.end()) {
    old->fill_l1 = old->fill_l1 || target.fill_l1;
    return;
  }
  if (buffer.size() == 32) {
    if (!target.fill_l1)
      return;
    buffer.pop_front();
  }
  buffer.push_back(target);
}

void my_prefetcher::drain(time_point now)
{
  while (!buffer.empty()) {
    if (!issue(buffer.front(), now))
      break;
    buffer.pop_front();
  }
}

void my_prefetcher::predict(uint64_t block, uint64_t pc, time_point now)
{
  std::array<candidate, 2 * DELTA_COUNT> candidates{};
  std::size_t count = 0;
  auto collect = [&](delta_entry* entry) {
    if (entry == nullptr)
      return;
    entry->last_used = now;
    if (entry->total < 8)
      return;
    for (const auto& delta : entry->deltas) {
      if (delta.count == 0 || 5 * delta.count < entry->total)
        continue;
      const auto target = static_cast<int64_t>(block) + delta.delta;
      if (delta.delta == 0 || target < 0 || static_cast<uint64_t>(target) > std::numeric_limits<uint64_t>::max() / BLOCK_SIZE)
        continue;
      const double confidence = static_cast<double>(delta.count) / entry->total;
      auto old = std::find_if(candidates.begin(), candidates.begin() + count, [target](const auto& c) { return c.block == static_cast<uint64_t>(target); });
      if (old != candidates.begin() + count)
        old->confidence = std::max(old->confidence, confidence);
      else
        candidates[count++] = {static_cast<uint64_t>(target), confidence};
    }
  };
  if (pc != 0)
    collect(find(pc_deltas, pc));
  collect(find(page_deltas, region(block)));
  std::sort(candidates.begin(), candidates.begin() + count, [](const auto& a, const auto& b) {
    return a.confidence == b.confidence ? a.block < b.block : a.confidence > b.confidence;
  });
  std::size_t selected = 0;
  for (std::size_t i = 0; i < count && selected < 12; ++i) {
    const auto target = candidates[i].block;
    if (resident(target) != nullptr || pending(target, now) != nullptr)
      continue;
    ++selected;
    buffered_request request{target, candidates[i].confidence >= 0.8 && accuracy >= 0.6};
    auto buffered = std::find_if(buffer.begin(), buffer.end(), [target](const auto& b) { return b.block == target; });
    if (buffered != buffer.end())
      buffered->fill_l1 = buffered->fill_l1 || request.fill_l1;
    else if (!issue(request, now))
      defer(request);
  }
}

uint32_t my_prefetcher::prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch, access_type type,
                                              uint32_t metadata_in)
{
  const auto now = intern_->current_time;
  update_feedback(now);
  if (type != access_type::LOAD)
    return metadata_in;
  const auto block = champsim::block_number{addr}.to<uint64_t>();
  const auto pc = ip.to<uint64_t>();
  buffer.erase(std::remove_if(buffer.begin(), buffer.end(), [block](const auto& b) { return b.block == block; }), buffer.end());
  if (cache_hit != 0) {
    auto* line = resident(block);
    const bool first_use = useful_prefetch && (line == nullptr || line->unused_prefetch);
    if (first_use) {
      ++useful_count;
      if (line != nullptr) {
        line->unused_prefetch = false;
        learn(block, pc, now, line->latency);
      }
    }
    if (auto* request = pending(block, now); request != nullptr)
      request->valid = false;
    if (!first_use) {
      drain(now);
      return metadata_in;
    }
  } else {
    auto* request = pending(block, now);
    if (request != nullptr && request->demand_seen)
      return metadata_in; // Preserve first demand timestamp and history.
    if (request != nullptr && !request->fill_l1) {
      request->valid = false; // A lower-only prefetch does not measure an L1D fetch.
      request = nullptr;
    }
    if (request == nullptr)
      request = &allocate(requests, block, now);
    request->demand_seen = true;
    request->demand_time = now;
    request->pc = pc;
  }
  remember(block, pc, now);
  predict(block, pc, now);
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
    if (demand_seen)
      learn(block, request->pc, request->demand_time, latency);
    request->valid = false;
  }
  if (set < 0 || way < 0 || set >= intern_->NUM_SET || way >= intern_->NUM_WAY)
    return metadata_in; // Bypass: no resident line or eviction.
  auto& line = lines.at(static_cast<std::size_t>(set) * intern_->NUM_WAY + static_cast<std::size_t>(way));
  if (line.valid && line.unused_prefetch)
    ++useless_count;
  line = {true, block, latency, prefetch != 0 && !demand_seen};
  return metadata_in;
}
