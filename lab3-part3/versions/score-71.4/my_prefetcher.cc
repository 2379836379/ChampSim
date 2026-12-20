#include "my_prefetcher.h"

#include <limits>
#include <fmt/core.h>
#include "cache.h"

void my_prefetcher::prefetcher_initialize()
{
  lines.resize(static_cast<std::size_t>(intern_->NUM_SET) * intern_->NUM_WAY);
}

uint64_t my_prefetcher::page(uint64_t block) { return block / (PAGE_SIZE / BLOCK_SIZE); }
uint32_t my_prefetcher::advance(uint32_t signature, int64_t delta)
{
  return ((signature << 9) | (static_cast<uint32_t>(delta) & 511u)) & 0x3ffffu;
}
uint64_t my_prefetcher::transition_key(uint64_t pc, uint32_t signature)
{
  return pc ^ (static_cast<uint64_t>(signature) * 0x9e3779b97f4a7c15ULL);
}

auto my_prefetcher::context(uint64_t pc, time_point now) -> pc_entry*
{
  if (pc == 0)
    return nullptr;
  auto* entry = find(pcs, pc);
  if (entry == nullptr) {
    entry = &allocate(pcs, pc, now);
    entry->born = now;
  }
  entry->last_used = now;
  return entry;
}

auto my_prefetcher::pending(uint64_t block, time_point now) -> request_entry*
{
  auto* entry = find(requests, block);
  // Queue acceptance can hit/merge without any later fill callback.
  if (entry != nullptr && (now - entry->started) / intern_->clock_period > 8192) {
    entry->valid = false;
    return nullptr;
  }
  return entry;
}

auto my_prefetcher::resident(uint64_t block) -> line_entry*
{
  const auto base = static_cast<std::size_t>(block % intern_->NUM_SET) * intern_->NUM_WAY;
  for (std::size_t way = 0; way < intern_->NUM_WAY; ++way)
    if (auto& line = lines.at(base + way); line.valid && line.block == block)
      return &line;
  return nullptr;
}

bool my_prefetcher::covered(uint64_t block, time_point now) { return resident(block) != nullptr || pending(block, now) != nullptr; }

void my_prefetcher::train_transition(pc_entry& pc, int64_t delta, time_point now)
{
  const auto key = transition_key(pc.key, pc.signature);
  auto* entry = find(transitions, key);
  // Check full PC/signature tags, including on a hash-key collision.
  if (entry == nullptr || entry->pc != pc.key || entry->signature != pc.signature) {
    if (entry != nullptr)
      entry->valid = false;
    entry = &allocate(transitions, key, now);
    entry->pc = pc.key;
    entry->signature = pc.signature;
  }
  entry->last_used = now;
  if (entry->total >= 31) {
    entry->total /= 2;
    for (auto& choice : entry->choices)
      choice.count /= 2;
  }
  ++entry->total;
  auto match = std::find_if(entry->choices.begin(), entry->choices.end(), [delta](const auto& c) { return c.count != 0 && c.delta == delta; });
  if (match == entry->choices.end()) {
    match = std::min_element(entry->choices.begin(), entry->choices.end(), [](const auto& a, const auto& b) { return a.count < b.count; });
    *match = {delta, 0};
  }
  ++match->count;
}

bool my_prefetcher::observe(pc_entry& pc, uint64_t block, time_point now)
{
  if (pc.seen && pc.block == block)
    return false;
  if (pc.seen) {
    const auto step = static_cast<int64_t>(block) - static_cast<int64_t>(pc.block);
    const auto gap = std::clamp<int64_t>((now - pc.access_time) / intern_->clock_period, 1, 2048);
    pc.interval = (3 * pc.interval + gap) / 4;
    if (page(pc.block) == page(block) && step != 0 && step >= -256 && step <= 255) {
      if (pc.signature_length >= 2)
        train_transition(pc, step, now);
      pc.signature = advance(pc.signature, step);
      pc.signature_length = std::min(pc.signature_length + 1, 2u);
      if (pc.stride == step)
        pc.repeats = std::min(pc.repeats + 1, 15u);
      else {
        pc.stride = step;
        pc.repeats = 1;
      }
    } else {
      pc.signature = 0;
      pc.signature_length = 0;
      pc.repeats = 0;
    }
  }
  pc.seen = true;
  pc.block = block;
  pc.access_time = now;
  return true;
}

void my_prefetcher::reward(const prediction& origin, bool useful, bool late)
{
  auto& counter = stats[origin.predictor];
  if (useful) {
    ++counter.useful;
    if (late)
      ++counter.late;
  } else {
    ++counter.useless;
  }
  // A delayed fill/eviction must not contaminate a replacement PC context.
  auto* pc = find(pcs, origin.pc);
  if (pc == nullptr || pc->born != origin.born)
    return;
  auto& feedback = pc->feedback[origin.predictor];
  if (feedback.useful + feedback.useless >= 32) {
    feedback.useful = std::max(feedback.useful / 2, 1u);
    feedback.useless = std::max(feedback.useless / 2, 1u);
    feedback.late /= 2;
  }
  if (useful) {
    ++feedback.useful;
    if (late)
      ++feedback.late;
  } else {
    ++feedback.useless;
  }
}

void my_prefetcher::measure(uint64_t pc_key, time_point born, duration latency)
{
  if (latency <= duration::zero())
    return;
  if (auto* pc = find(pcs, pc_key); pc != nullptr && pc->born == born) {
    const auto measured = std::clamp<int64_t>(latency / intern_->clock_period, 1, 1024);
    pc->latency = (7 * pc->latency + measured) / 8;
  }
}

bool my_prefetcher::issue(const prediction& target, time_point now)
{
  if (covered(target.block, now))
    return true;
  if (now < retry_time)
    return false;
  // Extra predictions leave room for next-line requests. Queue limits stay intact.
  if (target.predictor != NEXT_LINE) {
    const auto occupancy = intern_->get_pq_occupancy().back();
    const auto* pc = find(pcs, target.pc);
    const bool proven = pc != nullptr && pc->born == target.born && pc->feedback[target.predictor].useful >= 8
                        && pc->feedback[target.predictor].value() >= 0.8;
    if (occupancy + 2 >= intern_->PQ_SIZE || intern_->get_mshr_occupancy_ratio() >= (proven ? 0.9375 : 0.75))
      return false;
  }
  if (!prefetch_line(champsim::address{champsim::block_number{target.block}}, true, 0)) {
    retry_time = now + intern_->clock_period;
    return false;
  }
  auto& request = allocate(requests, target.block, now);
  request.started = now;
  request.own_prefetch = true;
  request.origin = target;
  ++stats[target.predictor].issued;
  return true;
}

void my_prefetcher::enqueue(prediction target, time_point now)
{
  if (covered(target.block, now))
    return;
  if (target.expires == time_point{}) {
    const auto* pc = find(pcs, target.pc);
    const auto lifetime = pc == nullptr ? 128 : std::clamp<int64_t>(pc->latency * 2, 64, 512);
    target.expires = now + intern_->clock_period * lifetime;
  }
  auto existing = std::find_if(buffer.begin(), buffer.end(), [&](const auto& b) { return b.block == target.block; });
  if (existing != buffer.end()) {
    if (target.predictor == NEXT_LINE && existing->predictor != NEXT_LINE) {
      const auto deadline = existing->expires;
      *existing = target;
      existing->expires = deadline;
    }
  } else {
    buffer.push_back(target);
  }
  std::stable_sort(buffer.begin(), buffer.end(), [](const auto& a, const auto& b) {
    if ((a.predictor == NEXT_LINE) != (b.predictor == NEXT_LINE))
      return a.predictor == NEXT_LINE;
    return a.confidence > b.confidence;
  });
  if (buffer.size() > 32)
    buffer.pop_back();
}

void my_prefetcher::drain(time_point now)
{
  buffer.erase(std::remove_if(buffer.begin(), buffer.end(), [&](const auto& p) {
    if (now >= p.expires) {
      ++expired;
      return true;
    }
    return covered(p.block, now);
  }), buffer.end());
  for (unsigned n = 0; n < 2 && !buffer.empty(); ++n) {
    if (!issue(buffer.front(), now))
      break;
    buffer.pop_front();
  }
}

void my_prefetcher::predict(pc_entry* pc, uint64_t block, time_point now)
{
  std::array<prediction, 48> candidates{};
  std::size_t count = 0;
  auto add = [&](int64_t offset, double confidence, source predictor) {
    const auto target = static_cast<int64_t>(block) + offset;
    if (target < 0 || offset == 0)
      return;
    const auto key = static_cast<uint64_t>(target);
    if (page(key) != page(block) || covered(key, now))
      return;
    if (pc == nullptr)
      return;
    const auto existing = std::find_if(candidates.begin(), candidates.begin() + count, [key](const auto& c) { return c.block == key; });
    prediction value{key, pc->key, pc->born, predictor, confidence, {}};
    if (existing != candidates.begin() + count) {
      if (confidence > existing->confidence)
        *existing = value;
    } else if (count < candidates.size()) {
      candidates[count++] = value;
    }
  };
  if (pc != nullptr && pc->repeats >= 3) {
    const auto& feedback = pc->feedback[STRIDE];
    const bool proven = feedback.useful >= 8 && feedback.value() >= 0.8;
    const auto limit = pc->repeats >= 6 ? (proven ? 12 : 6) : 3;
    const auto degree = std::clamp<int64_t>(pc->latency / std::max<int64_t>(pc->interval, 1) + 2, proven && pc->repeats >= 6 ? 8 : 2, limit);
    for (int64_t step = 1; step <= degree; ++step)
      add(pc->stride * step, 0.98, STRIDE);
  }
  if (pc != nullptr && pc->signature_length >= 2) {
    auto signature = pc->signature;
    int64_t offset = 0;
    double confidence = 1;
    const auto& feedback = pc->feedback[SEQUENCE];
    const unsigned depth_limit = feedback.useful >= 8 && feedback.value() >= 0.8 ? 12 : 6;
    for (unsigned depth = 0; depth < depth_limit; ++depth) {
      auto* entry = find(transitions, transition_key(pc->key, signature));
      if (entry == nullptr || entry->pc != pc->key || entry->signature != signature || entry->total < 4)
        break;
      entry->last_used = now;
      const auto best = std::max_element(entry->choices.begin(), entry->choices.end(), [](const auto& a, const auto& b) { return a.count < b.count; });
      confidence *= static_cast<double>(best->count) / entry->total;
      if (confidence < 0.8 || best->delta == 0)
        break;
      offset += best->delta;
      if (static_cast<int64_t>(block) + offset < 0 || page(static_cast<uint64_t>(static_cast<int64_t>(block) + offset)) != page(block))
        break;
      add(offset, confidence * 0.95, SEQUENCE);
      signature = advance(signature, best->delta);
    }
  }
  // Demand-only access map: recognize spatial streams spanning different PCs.
  const auto key = page(block);
  auto* region = find(regions, key);
  if (region == nullptr)
    region = &allocate(regions, key, now);
  if ((now - region->last_used) / intern_->clock_period > 2048)
    region->accessed = 0;
  region->last_used = now;
  const auto page_blocks = std::min<uint64_t>(PAGE_SIZE / BLOCK_SIZE, 64);
  const auto offset = static_cast<int64_t>(block % (PAGE_SIZE / BLOCK_SIZE));
  auto early = [&](int64_t x) {
    return x >= 0 && static_cast<uint64_t>(x) < page_blocks && (region->accessed & (uint64_t{1} << x)) != 0
           && (now - region->times[static_cast<std::size_t>(x)]) / intern_->clock_period <= 512;
  };
  if (static_cast<uint64_t>(offset) < page_blocks) {
    for (int64_t distance = 1; distance <= 8; ++distance)
      for (const int64_t direction : {int64_t{1}, int64_t{-1}}) {
        const auto step = direction * distance;
        const auto a = offset - step, b = offset - 2 * step, c = offset - 3 * step;
        if (early(a) && early(b) && early(c) && region->times[static_cast<std::size_t>(c)] < region->times[static_cast<std::size_t>(b)]
            && region->times[static_cast<std::size_t>(b)] < region->times[static_cast<std::size_t>(a)]
            && region->times[static_cast<std::size_t>(a)] < now) {
          const bool proven = pc != nullptr && pc->feedback[SPATIAL].useful >= 8 && pc->feedback[SPATIAL].value() >= 0.8;
          const int64_t depth = proven ? 6 : 2;
          for (int64_t n = 1; n <= depth; ++n)
            add(n * step, 0.87 - 0.01 * static_cast<double>(n), SPATIAL);
        }
      }
    region->accessed |= uint64_t{1} << offset;
    region->times[static_cast<std::size_t>(offset)] = now;
  }
  std::stable_sort(candidates.begin(), candidates.begin() + count, [](const auto& a, const auto& b) { return a.confidence > b.confidence; });
  unsigned selected = 0;
  for (std::size_t i = 0; i < count && selected < 6; ++i) {
    auto& feedback = pc->feedback[candidates[i].predictor];
    if (selected >= 4 && (feedback.useful < 8 || feedback.value() < 0.8))
      continue;
    if (feedback.value() < 0.5) {
      if ((now - feedback.probe) / intern_->clock_period < 4096)
        continue;
      feedback.probe = now;
    }
    ++selected;
    if (!issue(candidates[i], now))
      enqueue(candidates[i], now);
  }
}

uint32_t my_prefetcher::prefetcher_cache_operate(champsim::address addr, champsim::address ip, uint8_t cache_hit, bool useful_prefetch, access_type type,
                                              uint32_t metadata_in)
{
  if (type != access_type::LOAD)
    return metadata_in;
  const auto now = intern_->current_time;
  const auto block = champsim::block_number{addr}.to<uint64_t>();
  auto* pc = context(ip.to<uint64_t>(), now);
  buffer.erase(std::remove_if(buffer.begin(), buffer.end(), [block](const auto& p) { return p.block == block; }), buffer.end());
  if (cache_hit != 0) {
    if (auto* line = resident(block); line != nullptr && line->unused) {
      // A demand use resolves our bookkeeping even if an unobserved write
      // already consumed the simulator's prefetch bit.
      reward(line->origin, true);
      line->unused = false;
    }
    if (auto* request = pending(block, now); request != nullptr)
      request->valid = false;
  } else {
    auto* request = pending(block, now);
    if (request == nullptr) {
      request = &allocate(requests, block, now);
      request->started = now;
    }
    if (!request->demand_seen) {
      if (request->own_prefetch)
        reward(request->origin, true, true);
      request->demand_seen = true;
      request->demand_time = now;
      request->demand_pc = pc == nullptr ? 0 : pc->key;
      request->demand_born = pc == nullptr ? time_point{} : pc->born;
    }
  }
  // Baseline coverage has first priority, including repeated hits and page ends.
  // Only this PC's own, repeatedly useless next-line outcomes can veto it.
  bool next_line_allowed = true;
  if (pc != nullptr) {
    auto& feedback = pc->feedback[NEXT_LINE];
    if (feedback.useless >= 12 && feedback.value() < 0.2) {
      next_line_allowed = (now - feedback.probe) / intern_->clock_period >= 1024;
      if (next_line_allowed)
        feedback.probe = now;
    }
  }
  if (next_line_allowed && block < std::numeric_limits<uint64_t>::max() / BLOCK_SIZE) {
    prediction next{block + 1, pc == nullptr ? 0 : pc->key, pc == nullptr ? time_point{} : pc->born, NEXT_LINE, 1, {}};
    if (!issue(next, now))
      enqueue(next, now);
  }
  const bool changed = pc == nullptr || observe(*pc, block, now);
  if (changed)
    predict(pc, block, now);
  (void)useful_prefetch; // Module-owned first-use bit also covers merged requests.
  return metadata_in;
}

uint32_t my_prefetcher::prefetcher_cache_fill(champsim::address addr, long set, long way, uint8_t prefetch, champsim::address /*evicted_addr*/,
                                           uint32_t metadata_in)
{
  const auto now = intern_->current_time;
  const auto block = champsim::block_number{addr}.to<uint64_t>();
  duration latency{};
  prediction origin{};
  bool unused = false;
  if (auto* request = pending(block, now); request != nullptr) {
    latency = now - request->started;
    origin = request->origin;
    unused = request->own_prefetch && !request->demand_seen && prefetch != 0;
    if (request->own_prefetch)
      measure(origin.pc, origin.born, latency);
    else if (request->demand_seen)
      measure(request->demand_pc, request->demand_born, latency);
    request->valid = false;
  }
  if (set < 0 || way < 0 || set >= intern_->NUM_SET || way >= intern_->NUM_WAY)
    return metadata_in;
  auto& line = lines.at(static_cast<std::size_t>(set) * intern_->NUM_WAY + static_cast<std::size_t>(way));
  if (line.valid && line.unused)
    reward(line.origin, false);
  line = {true, block, latency, unused, origin};
  return metadata_in;
}

void my_prefetcher::prefetcher_cycle_operate()
{
  if (!buffer.empty())
    drain(intern_->current_time);
}

void my_prefetcher::prefetcher_final_stats()
{
  constexpr std::array<const char*, SOURCE_COUNT> names{"next_line", "stride", "sequence", "spatial"};
  for (std::size_t i = 0; i < SOURCE_COUNT; ++i)
    fmt::print("StreamFusion {} issued: {} useful: {} late: {} useless: {}\n", names[i], stats[i].issued, stats[i].useful, stats[i].late, stats[i].useless);
  fmt::print("StreamFusion expired_buffer: {}\n", expired);
}
