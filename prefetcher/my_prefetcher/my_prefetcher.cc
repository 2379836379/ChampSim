#include "my_prefetcher.h"

#include <limits>
#include <fmt/core.h>

#include "cache.h"

void my_prefetcher::prefetcher_initialize()
{
  lines.resize(static_cast<std::size_t>(intern_->NUM_SET) * intern_->NUM_WAY);
  feedback_time = intern_->current_time;
  feedback[NEXT_LINE].accuracy = 0.6;
}

uint64_t my_prefetcher::region(uint64_t block) { return block / (REGION_BYTES / BLOCK_SIZE); }

auto my_prefetcher::pending(uint64_t block, time_point now) -> request_entry*
{
  auto* entry = find(requests, block);
  if (entry != nullptr) {
    // Lower-only requests have no guaranteed L1 fill callback. Suppress them
    // briefly, rather than hiding an address for thousands of cycles.
    const auto lifetime = !entry->fill_l1 && !entry->demand_seen ? std::clamp<int64_t>(2 * latency_cycles, 64, 512) : REQUEST_LIFETIME;
    if ((now - entry->last_used) / intern_->clock_period > lifetime) {
      entry->valid = false;
      return nullptr;
    }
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

bool my_prefetcher::update_stream(uint64_t block, uint64_t pc, time_point now)
{
  if (pc == 0)
    return false;
  auto& stream = touch(streams, pc, now);
  if (stream.seen && stream.block == block)
    return false; // Ignore repeated byte/word loads within one line.
  if (stream.seen) {
    const auto step = static_cast<int64_t>(block) - static_cast<int64_t>(stream.block);
    stream.matching = step == stream.stride;
    const auto interval = std::clamp<int64_t>((now - stream.time) / intern_->clock_period, 1, 1024);
    stream.interval = stream.interval == 0 ? interval : (3 * stream.interval + interval) / 4;
    if (step != 0 && step >= -256 && step <= 256) {
      if (step == stream.stride)
        stream.confidence = std::min(stream.confidence + 1, 7u);
      else if (stream.confidence > 1)
        --stream.confidence;
      else {
        stream.stride = step;
        stream.confidence = 1;
      }
    } else if (stream.confidence != 0) {
      --stream.confidence; // Physical-page remapping need not erase the pattern.
    }
  }
  stream.seen = true;
  stream.block = block;
  stream.time = now;
  return true;
}

bool my_prefetcher::train(delta_entry& entry, const history_entry& history, uint64_t block, time_point demand_time, duration latency)
{
  const auto cutoff = demand_time - latency;
  std::array<int64_t, DELTA_COUNT> trained{};
  std::size_t count = 0;
  // Longer histories preserve timely triggers. Train each of the nearest
  // sixteen distinct timely deltas at most once per observation.
  for (std::size_t i = history.size; i > 0 && count < trained.size(); --i) {
    const auto& trigger = history.history[i - 1];
    if (trigger.time > cutoff)
      continue;
    const auto delta = static_cast<int64_t>(block) - static_cast<int64_t>(trigger.block);
    if (delta == 0 || delta < -4096 || delta > 4095 || std::find(trained.begin(), trained.begin() + count, delta) != trained.begin() + count)
      continue;
    trained[count++] = delta;
  }
  if (count == 0) {
    ++empty_training;
    return false; // Missing timing evidence is not evidence against a delta.
  }
  if (entry.total >= 31) {
    entry.total /= 2;
    for (auto& delta : entry.deltas)
      delta.count /= 2;
    for (auto& delta : entry.probation)
      delta.count /= 2;
  }
  ++entry.total;
  std::array<bool, DELTA_COUNT> protected_slot{};
  std::array<bool, DELTA_COUNT> protected_probation{};
  std::array<bool, DELTA_COUNT> matched{};
  // Account for all matches before admitting anything. A late match in this
  // batch must not lose its accumulated evidence to an earlier new delta.
  for (std::size_t i = 0; i < count; ++i) {
    for (std::size_t j = 0; j < entry.deltas.size(); ++j)
      if (entry.deltas[j].count != 0 && entry.deltas[j].delta == trained[i]) {
        ++entry.deltas[j].count;
        protected_slot[j] = true;
        matched[i] = true;
        break;
      }
    if (!matched[i])
      for (std::size_t j = 0; j < entry.probation.size(); ++j)
        if (entry.probation[j].count != 0 && entry.probation[j].delta == trained[i]) {
          ++entry.probation[j].count;
          protected_probation[j] = true;
          matched[i] = true;
          break;
        }
  }

  // Only repeated, currently observed challengers may displace a resident.
  // Both banks age on the same clock, making their frequency counts comparable.
  for (std::size_t n = 0; n < DELTA_COUNT; ++n) {
    std::size_t challenger = DELTA_COUNT;
    std::size_t victim = DELTA_COUNT;
    for (std::size_t j = 0; j < DELTA_COUNT; ++j) {
      if (protected_probation[j] && entry.probation[j].count >= 2 &&
          (challenger == DELTA_COUNT || entry.probation[j].count > entry.probation[challenger].count))
        challenger = j;
      if (!protected_slot[j] && (victim == DELTA_COUNT || entry.deltas[j].count < entry.deltas[victim].count))
        victim = j;
    }
    if (challenger == DELTA_COUNT || victim == DELTA_COUNT || entry.probation[challenger].count <= entry.deltas[victim].count)
      break;
    // Keep the displaced resident's evidence in probation so it can recover.
    std::swap(entry.deltas[victim], entry.probation[challenger]);
    protected_slot[victim] = true;
    protected_probation[challenger] = false;
    ++delta_promotions;
  }

  for (std::size_t i = 0; i < count; ++i) {
    if (matched[i])
      continue;
    auto empty = std::find_if(entry.deltas.begin(), entry.deltas.end(), [](const auto& delta) { return delta.count == 0; });
    if (empty != entry.deltas.end()) {
      *empty = {trained[i], 1};
      continue;
    }
    // A one-off delta may occupy a free slot but cannot evict a live resident.
    std::size_t waiting = DELTA_COUNT;
    for (std::size_t j = 0; j < DELTA_COUNT; ++j)
      if (!protected_probation[j] && (waiting == DELTA_COUNT || entry.probation[j].count < entry.probation[waiting].count))
        waiting = j;
    if (waiting != DELTA_COUNT) {
      entry.probation[waiting] = {trained[i], 1};
      protected_probation[waiting] = true;
    }
  }
  return true;
}

void my_prefetcher::learn(uint64_t block, uint64_t pc, time_point demand_time, duration latency)
{
  if (latency <= duration::zero())
    return;
  const auto measured = std::clamp<int64_t>(latency / intern_->clock_period, 1, 2048);
  latency_cycles = (7 * latency_cycles + measured) / 8;
  const auto now = intern_->current_time;
  if (pc != 0)
    if (auto* history = find(pc_history, pc); history != nullptr)
      train(touch(pc_deltas, pc, now), *history, block, demand_time, latency);
  if (auto* history = find(page_history, region(block)); history != nullptr)
    train(touch(page_deltas, region(block), now), *history, block, demand_time, latency);
}

double my_prefetcher::reliability(uint64_t pc, source predictor)
{
  const auto prior = feedback[predictor].accuracy;
  if (auto* entry = pc == 0 ? nullptr : find(pc_feedback, pc); entry != nullptr) {
    const auto& local = entry->sources[predictor];
    // Eight prior observations stabilize cold PCs; measured outcomes gradually
    // take precedence over unrelated PCs using the same prediction source.
    return (local.useful + 8.0 * prior) / (local.useful + local.useless + 8.0);
  }
  return prior;
}

void my_prefetcher::reward(source predictor, bool useful, bool late, uint64_t origin_pc)
{
  // Attribute to the PC that issued the prediction, not the PC consuming it.
  // Do not resurrect contexts evicted while a request was in flight.
  if (auto* entry = origin_pc == 0 ? nullptr : find(pc_feedback, origin_pc); entry != nullptr) {
    auto& local = entry->sources[predictor];
    if (local.useful + local.useless >= 32) {
      local.useful /= 2;
      local.useless /= 2;
    }
    if (useful)
      ++local.useful;
    else
      ++local.useless;
  }
  auto& state = feedback[predictor];
  if (useful) {
    ++useful_count;
    ++state.useful;
    if (late) {
      ++late_count;
      ++state.late;
    }
  } else {
    ++useless_count;
    ++state.useless;
  }
}

void my_prefetcher::update_feedback(time_point now)
{
  if ((now - feedback_time) / intern_->clock_period < 10000)
    return;
  for (auto& state : feedback) {
    const auto samples = state.useful + state.useless;
    if (samples >= 16) {
      const auto estimate = static_cast<double>(state.useful + 4) / static_cast<double>(samples + 8);
      state.accuracy = 0.5 * state.accuracy + 0.5 * estimate;
      state.useful = state.useless = state.late = 0;
    }
  }
  const auto samples = useful_count + useless_count;
  if (samples >= 16) {
    accuracy = 0.5 * accuracy + 0.5 * static_cast<double>(useful_count + 4) / static_cast<double>(samples + 8);
    useful_count = useless_count = late_count = 0;
  }
  feedback_time = now;
}

bool my_prefetcher::needs_l1_probe(double confidence, double measured_accuracy)
{
  return measured_accuracy < 0.45 || (confidence < 0.5 && measured_accuracy < 0.65);
}

std::size_t my_prefetcher::fallback_budget(double pressure)
{
  return pressure < 0.5 ? 4 : (pressure < 0.75 ? 2 : 0);
}

bool my_prefetcher::probe_ready(const buffered_request& target, time_point now)
{
  if (!target.probe)
    return false;
  const auto measured_accuracy = reliability(target.origin_pc, target.predictor);
  const int64_t interval = measured_accuracy < 0.25 ? 8192 : 2048;
  return (now - probe_time(target.origin_pc, target.predictor)) / intern_->clock_period >= interval;
}

auto my_prefetcher::probe_time(uint64_t pc, source predictor) -> time_point&
{
  if (auto* entry = pc == 0 ? nullptr : find(pc_feedback, pc); entry != nullptr)
    return entry->sources[predictor].last_probe;
  return feedback[predictor].last_probe;
}

bool my_prefetcher::viable(const buffered_request& target)
{
  if (target.stride != 0) {
    auto* stream = find(streams, target.origin_pc);
    if (stream == nullptr || !stream->matching || stream->confidence < 2 || stream->stride != target.stride)
      return false;
  }
  return true; // Low L1 usefulness alone does not establish that an L2 prefetch is useless.
}

double my_prefetcher::priority(const buffered_request& target)
{
  return target.confidence * (0.5 + 0.5 * reliability(target.origin_pc, target.predictor));
}

void my_prefetcher::rank_buffer()
{
  std::stable_sort(buffer.begin(), buffer.end(), [&](const auto& a, const auto& b) { return priority(a) > priority(b); });
}

bool my_prefetcher::issue(buffered_request target, time_point now)
{
  if (resident(target.block) != nullptr || pending(target.block, now) != nullptr)
    return true;
  if (!viable(target)) {
    ++withdrawn_candidates;
    return true; // Retire stale work rather than retrying it indefinitely.
  }
  target.probe = probe_ready(target, now);
  const bool fallback = !target.probe && needs_l1_probe(target.confidence, reliability(target.origin_pc, target.predictor));
  if (fallback) {
    if (fallback_budget(intern_->get_mshr_occupancy_ratio()) == 0)
      return false; // Leave scarce resources for demand traffic and stronger candidates.
    target.fill_l1 = false;
  }
  if (now < retry_time)
    return false; // Respect backoff on demand callbacks as well as cycle retries.
  if (!prefetch_line(champsim::address{champsim::block_number{target.block}}, target.fill_l1, 0)) {
    retry_time = now + intern_->clock_period * 2;
    return false;
  }
  auto& request = allocate(requests, target.block, now);
  request.fill_l1 = target.fill_l1;
  request.own_prefetch = true;
  request.predictor = target.predictor;
  request.origin_pc = target.origin_pc;
  if (target.probe) {
    probe_time(target.origin_pc, target.predictor) = now;
    ++issued_probes;
  }
  if (fallback)
    ++fallback_issued;
  if (target.fill_l1)
    ++feedback[target.predictor].issued_l1;
  else
    ++feedback[target.predictor].issued_l2;
  return true;
}

void my_prefetcher::defer(buffered_request target)
{
  const auto now = intern_->current_time;
  if (target.expires == time_point{})
    target.expires = now + intern_->clock_period * std::clamp<int64_t>(2 * latency_cycles, 64, 512);
  auto old = std::find_if(buffer.begin(), buffer.end(), [target](const auto& b) { return b.block == target.block; });
  if (old != buffer.end()) {
    const auto old_priority = priority(*old);
    const auto new_priority = priority(target);
    if (!viable(*old) || new_priority > old_priority || (new_priority == old_priority && target.fill_l1 && !old->fill_l1)) {
      const auto expires = old->expires;
      *old = target; // Keep the winning prediction's source, fill policy and probe status together.
      old->expires = expires;
    }
  } else {
    buffer.push_back(target);
  }
  rank_buffer();
  if (buffer.size() > 32)
    buffer.pop_back();
}

void my_prefetcher::drain(time_point now)
{
  buffer.erase(std::remove_if(buffer.begin(), buffer.end(), [&](const auto& b) {
    if (now >= b.expires) {
      ++expired_buffer;
      return true;
    }
    if (resident(b.block) != nullptr || pending(b.block, now) != nullptr)
      return true;
    if (!viable(b)) {
      ++withdrawn_candidates;
      return true;
    }
    return false;
  }), buffer.end());
  if (now < retry_time)
    return;
  rank_buffer(); // Feedback may have changed since the candidate was queued.
  for (unsigned issued = 0; !buffer.empty() && issued < 2; ++issued) {
    const auto budget = fallback_budget(intern_->get_mshr_occupancy_ratio());
    auto next = std::find_if(buffer.begin(), buffer.end(), [&](const auto& b) {
      return budget != 0 || probe_ready(b, now) || !needs_l1_probe(b.confidence, reliability(b.origin_pc, b.predictor));
    });
    if (next == buffer.end() || !issue(*next, now))
      break;
    buffer.erase(next); // A pressure-blocked fallback must not hold up a stronger request.
  }
}

void my_prefetcher::predict(uint64_t block, uint64_t pc, time_point now, bool use_deltas, bool use_stream)
{
  std::array<candidate, 2 * DELTA_COUNT + 12> candidates{};
  std::size_t count = 0;
  const auto pressure = intern_->get_mshr_occupancy_ratio();
  if (pc != 0)
    touch(pc_feedback, pc, now);
  std::array<double, SOURCE_COUNT> source_accuracy{};
  for (std::size_t i = 0; i < SOURCE_COUNT; ++i)
    source_accuracy[i] = reliability(pc, static_cast<source>(i));
  auto add = [&](int64_t delta, double confidence, source predictor, bool cross_page) {
    const auto target = static_cast<int64_t>(block) + delta;
    if (delta == 0 || target < 0 || static_cast<uint64_t>(target) > std::numeric_limits<uint64_t>::max() / BLOCK_SIZE)
      return;
    const auto key = static_cast<uint64_t>(target);
    if (!cross_page && region(key) != region(block))
      return;
    auto old = std::find_if(candidates.begin(), candidates.begin() + count, [key](const auto& c) { return c.block == key; });
    const auto quality = confidence * (0.5 + 0.5 * source_accuracy[predictor]);
    if (old != candidates.begin() + count) {
      const auto old_quality = old->confidence * (0.5 + 0.5 * source_accuracy[old->predictor]);
      if (quality > old_quality)
        *old = {key, confidence, predictor};
    } else if (count < candidates.size()) {
      candidates[count++] = {key, confidence, predictor};
    }
  };
  auto collect = [&](delta_entry* entry, source predictor) {
    if (entry == nullptr)
      return;
    entry->last_used = now;
    if (entry->total < 8)
      return;
    for (const auto& delta : entry->deltas) {
      const auto confidence = static_cast<double>(delta.count) / entry->total;
      if (delta.count >= 2 && confidence >= 0.25)
        add(delta.delta, confidence, predictor, predictor == PC_DELTA && confidence >= 0.9);
    }
  };
  if (use_deltas) {
    if (pc != 0)
      collect(find(pc_deltas, pc), PC_DELTA);
    collect(find(page_deltas, region(block)), PAGE_DELTA);
  }
  if (use_stream) {
    if (auto* stream = pc == 0 ? nullptr : find(streams, pc); stream != nullptr && stream->matching && stream->confidence >= 2) {
      const auto lead = (latency_cycles + std::max<int64_t>(stream->interval, 1) - 1) / std::max<int64_t>(stream->interval, 1);
      const auto depth = std::clamp<int64_t>(lead + 2, 2, stream->confidence >= 4 ? 8 : 4);
      for (int64_t i = 1; i <= depth; ++i)
        add(stream->stride * i, stream->confidence >= 4 ? 0.97 : 0.85, STRIDE, false);
    }
    add(1, 0.6, NEXT_LINE, false);
  }
  std::sort(candidates.begin(), candidates.begin() + count, [&](const auto& a, const auto& b) {
    const auto aq = a.confidence * (0.5 + 0.5 * source_accuracy[a.predictor]);
    const auto bq = b.confidence * (0.5 + 0.5 * source_accuracy[b.predictor]);
    if (aq != bq)
      return aq > bq;
    const auto ad = a.block > block ? a.block - block : block - a.block;
    const auto bd = b.block > block ? b.block - block : block - b.block;
    return ad == bd ? a.block < b.block : ad < bd;
  });
  const std::size_t budget = pressure >= 0.9 ? 4 : (pressure >= 0.75 ? 6 : 12);
  std::size_t selected = 0;
  std::size_t fallback_selected = 0;
  for (std::size_t i = 0; i < count && selected < budget; ++i) {
    const auto& c = candidates[i];
    if (resident(c.block) != nullptr || pending(c.block, now) != nullptr)
      continue;
    const auto measured_accuracy = source_accuracy[c.predictor];
    const int64_t probe_interval = measured_accuracy < 0.25 ? 8192 : 2048;
    const bool probe_due = (now - probe_time(pc, c.predictor)) / intern_->clock_period >= probe_interval;
    // L1 feedback controls placement. Keep bounded L2 coverage between probes
    // instead of disabling a PC for thousands of cycles after a few bad outcomes.
    const bool needs_probe = needs_l1_probe(c.confidence, measured_accuracy);
    const bool queued_probe = needs_probe && std::any_of(buffer.begin(), buffer.end(), [&](const auto& b) {
      return b.probe && b.origin_pc == pc && b.predictor == c.predictor;
    });
    const bool probe = needs_probe && probe_due && !queued_probe;
    const bool fallback = needs_probe && !probe;
    if (fallback && fallback_selected >= fallback_budget(pressure)) {
      ++filtered_candidates;
      continue;
    }
    if (pressure >= 0.9 && c.confidence < 0.75)
      continue;
    const bool fill_l1 = probe || (c.confidence >= 0.5 && measured_accuracy >= 0.45);
    if (probe)
      ++probe_candidates;
    if (fallback)
      ++fallback_selected;
    ++selected;
    buffered_request request{c.block, fill_l1, c.predictor, c.confidence, {}, pc, probe};
    if (c.predictor == STRIDE)
      if (auto* stream = find(streams, pc); stream != nullptr)
        request.stride = stream->stride;
    // When work is queued, compare new and old candidates in the same ranking.
    if (!buffer.empty())
      defer(request);
    else if (!issue(request, now))
      defer(request);
  }
}

void my_prefetcher::prefetcher_cycle_operate()
{
  const auto now = intern_->current_time;
  update_feedback(now);
  if (!buffer.empty())
    drain(now);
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
  const bool new_stream_line = update_stream(block, pc, now);
  buffer.erase(std::remove_if(buffer.begin(), buffer.end(), [block](const auto& b) { return b.block == block; }), buffer.end());
  bool potential_miss = cache_hit == 0;
  if (cache_hit != 0) {
    auto* line = resident(block);
    potential_miss = useful_prefetch && (line == nullptr || line->unused_prefetch);
    if (potential_miss) {
      if (line != nullptr) {
        line->unused_prefetch = false;
        reward(line->predictor, true, false, line->origin_pc);
        learn(block, pc, now, line->latency);
      }
    }
    if (auto* request = pending(block, now); request != nullptr)
      request->valid = false;
  } else {
    auto* request = pending(block, now);
    if (request != nullptr && request->demand_seen) {
      potential_miss = false;
    } else {
      if (request != nullptr && request->own_prefetch && request->fill_l1)
        reward(request->predictor, true, true, request->origin_pc);
      if (request != nullptr && !request->fill_l1) {
        request->valid = false;
        request = nullptr;
      }
      if (request == nullptr)
        request = &allocate(requests, block, now);
      request->demand_seen = true;
      request->demand_time = now;
      request->pc = pc;
    }
  }
  if (potential_miss)
    remember(block, pc, now);
  if (potential_miss || new_stream_line)
    predict(block, pc, now, potential_miss, new_stream_line || potential_miss);
  if (!buffer.empty())
    drain(now);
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
  source predictor = PC_DELTA;
  bool own_prefetch = false;
  uint64_t origin_pc = 0;
  if (auto* request = pending(block, now); request != nullptr) {
    latency = now - request->last_used;
    demand_seen = request->demand_seen;
    predictor = request->predictor;
    origin_pc = request->origin_pc;
    own_prefetch = request->own_prefetch && request->fill_l1;
    if (demand_seen)
      learn(block, request->pc, request->demand_time, latency);
    request->valid = false;
  }
  if (set < 0 || way < 0 || set >= intern_->NUM_SET || way >= intern_->NUM_WAY)
    return metadata_in;
  auto& line = lines.at(static_cast<std::size_t>(set) * intern_->NUM_WAY + static_cast<std::size_t>(way));
  if (line.valid && line.unused_prefetch)
    reward(line.predictor, false, false, line.origin_pc);
  // Only our tracked L1 requests supply source-attributed feedback. Unknown
  // prefetch fills can still supply histories on the useful_prefetch callback.
  line = {true, block, latency, prefetch != 0 && !demand_seen && own_prefetch, predictor, origin_pc};
  return metadata_in;
}

void my_prefetcher::prefetcher_final_stats()
{
  constexpr std::array<const char*, SOURCE_COUNT> names{"pc_delta", "page_delta", "stride", "next_line"};
  for (std::size_t i = 0; i < SOURCE_COUNT; ++i)
    fmt::print("Hyperion-IPC1 {} L1: {} L2: {} accuracy: {:.3f}\n", names[i], feedback[i].issued_l1, feedback[i].issued_l2, feedback[i].accuracy);
  fmt::print("Hyperion-IPC1 latency: {} empty_training: {} expired_buffer: {} filtered_candidates: {} probe_candidates: {} delta_promotions: {} "
             "withdrawn_candidates: {} issued_probes: {} fallback_issued: {}\n",
             latency_cycles, empty_training, expired_buffer, filtered_candidates, probe_candidates, delta_promotions, withdrawn_candidates, issued_probes,
             fallback_issued);
}
