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

void my_prefetcher::record_link(const stream_entry& stream, uint64_t block, time_point now)
{
  const auto pc = stream.key;
  auto& link = touch(page_links, link_key(pc, stream.block), now);
  const auto page_lines = REGION_BYTES / BLOCK_SIZE;
  const auto delta = static_cast<int64_t>(block % page_lines) - static_cast<int64_t>(stream.block % page_lines);
  // A sub-line shift between traversals can move just one endpoint to a new line.
  const auto tolerance = stream.single_line ? 1 : 0;
  const bool repeat = link.pc == pc && link.next_page == region(block) && link.single_line == stream.single_line &&
                      delta >= link.offset_delta - tolerance && delta <= link.offset_delta + tolerance;
  link.confidence = repeat ? std::min(link.confidence + 1, 7u) : 1;
  link.pc = pc;
  link.next_page = region(block);
  link.offset_delta = delta;
  link.single_line = stream.single_line;
}

bool my_prefetcher::update_stream(uint64_t block, uint64_t pc, time_point now)
{
  if (pc == 0)
    return false;
  auto& stream = touch(streams, pc, now);
  if (stream.seen && stream.block == block)
    return false; // Ignore repeated byte/word loads within one line.
  if (stream.seen) {
    const bool changed_page = region(block) != region(stream.block);
    if (changed_page)
      record_link(stream, block, now);
    stream.single_line = changed_page;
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
  std::array<unsigned, DELTA_COUNT> crossings{};
  std::size_t count = 0;
  // Longer histories preserve timely triggers; only the nearest sixteen distinct
  // timely deltas participate, so one fill cannot churn an entire delta table.
  for (std::size_t i = history.size; i > 0 && count < trained.size(); --i) {
    const auto& trigger = history.history[i - 1];
    if (trigger.time > cutoff)
      continue;
    const auto delta = static_cast<int64_t>(block) - static_cast<int64_t>(trigger.block);
    if (delta == 0 || delta < -4096 || delta > 4095 || std::find(trained.begin(), trained.begin() + count, delta) != trained.begin() + count)
      continue;
    crossings[count] = region(trigger.block) != region(block) ? 1u : 0u;
    trained[count++] = delta;
  }
  if (count == 0) {
    ++empty_training;
    return false; // Missing timing evidence is not evidence against a delta.
  }
  if (entry.total >= 31) {
    entry.total /= 2;
    for (auto& delta : entry.deltas) {
      delta.count /= 2;
      delta.crossings /= 2;
    }
  }
  ++entry.total;
  std::array<bool, DELTA_COUNT> protected_slot{};
  std::array<bool, DELTA_COUNT> matched{};
  // Update existing matches first, protecting them from replacements in this batch.
  for (std::size_t i = 0; i < count; ++i)
    for (std::size_t j = 0; j < entry.deltas.size(); ++j)
      if (entry.deltas[j].count != 0 && entry.deltas[j].delta == trained[i]) {
        ++entry.deltas[j].count;
        entry.deltas[j].crossings += crossings[i];
        protected_slot[j] = true;
        matched[i] = true;
        break;
      }
  for (std::size_t i = 0; i < count; ++i) {
    if (matched[i])
      continue;
    std::size_t victim = DELTA_COUNT;
    for (std::size_t j = 0; j < DELTA_COUNT; ++j)
      if (!protected_slot[j] && (victim == DELTA_COUNT || entry.deltas[j].count < entry.deltas[victim].count))
        victim = j;
    if (victim != DELTA_COUNT) {
      entry.deltas[victim] = {trained[i], 1, crossings[i]};
      protected_slot[victim] = true;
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

void my_prefetcher::reward(source predictor, bool useful, bool late)
{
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
  const auto& stride = feedback[STRIDE];
  if (stride.useful + stride.useless >= 16) {
    // A useful but late prefetch still leaves demand waiting. Extend the
    // horizon only after repeated late outcomes, without raising issue budgets.
    if (stride.useful >= 8 && stride.late >= 4 && stride.late * 4 >= stride.useful && stride.useful >= 2 * stride.useless) {
      const auto next = std::min(stride_lookahead + 4, static_cast<unsigned>(MAX_STRIDE_LOOKAHEAD));
      lookahead_increases += next != stride_lookahead;
      stride_lookahead = next;
    } else if (stride.useless >= 8 && stride.useless > stride.useful && stride_lookahead > 8) {
      // Retract only the extra lookahead; retain the baseline's short horizon.
      stride_lookahead -= 4;
      ++lookahead_decreases;
    }
  }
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

bool my_prefetcher::issue(buffered_request target, time_point now)
{
  if (resident(target.block) != nullptr || pending(target.block, now) != nullptr)
    return true;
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
    old->fill_l1 = old->fill_l1 || target.fill_l1;
    if (target.confidence > old->confidence) {
      old->confidence = target.confidence;
      old->predictor = target.predictor;
    }
  } else {
    buffer.push_back(target);
  }
  std::stable_sort(buffer.begin(), buffer.end(), [](const auto& a, const auto& b) { return a.confidence > b.confidence; });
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
    return false;
  }), buffer.end());
  if (now < retry_time)
    return;
  for (unsigned issued = 0; !buffer.empty() && issued < 2; ++issued) {
    if (!issue(buffer.front(), now))
      break;
    buffer.pop_front();
  }
}

void my_prefetcher::predict(uint64_t block, uint64_t pc, time_point now, bool use_deltas, bool use_stream, bool hit_trigger)
{
  std::array<candidate, 2 * DELTA_COUNT + MAX_STRIDE_LOOKAHEAD + 2> candidates{};
  std::size_t count = 0;
  const auto pressure = intern_->get_mshr_occupancy_ratio();
  auto add = [&](int64_t delta, double confidence, source predictor, bool cross_page, uint64_t stream_distance = 0) {
    const auto target = static_cast<int64_t>(block) + delta;
    if (delta == 0 || target < 0 || static_cast<uint64_t>(target) > std::numeric_limits<uint64_t>::max() / BLOCK_SIZE)
      return;
    const auto key = static_cast<uint64_t>(target);
    if (!cross_page && region(key) != region(block))
      return;
    const auto distance = stream_distance != 0 ? stream_distance : (key > block ? key - block : block - key);
    auto old = std::find_if(candidates.begin(), candidates.begin() + count, [key](const auto& c) { return c.block == key; });
    const auto quality = confidence * (0.5 + 0.5 * feedback[predictor].accuracy);
    if (old != candidates.begin() + count) {
      const auto old_quality = old->confidence * (0.5 + 0.5 * feedback[old->predictor].accuracy);
      // A speculative page link must not demote an independently predicted line.
      if (old->predictor == PAGE_LINK || (predictor != PAGE_LINK && quality > old_quality))
        *old = {key, confidence, predictor, distance};
    } else if (count < candidates.size()) {
      candidates[count++] = {key, confidence, predictor, distance};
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
      // Ordinary hits provide extra lead time, but were not part of delta
      // training. Extend only strong PC patterns within the current page.
      if (delta.count >= 2 && confidence >= (hit_trigger ? 0.75 : 0.25)) {
        // A frequent in-page delta says nothing about physical page adjacency.
        // Learned page links can still reach nonadjacent successors independently.
        const bool cross_page = !hit_trigger && predictor == PC_DELTA && confidence >= 0.9 && delta.crossings >= 2;
        add(delta.delta, confidence, predictor, cross_page);
      }
    }
  };
  if (use_deltas) {
    if (pc != 0)
      collect(find(pc_deltas, pc), PC_DELTA);
    if (!hit_trigger)
      collect(find(page_deltas, region(block)), PAGE_DELTA);
  }
  if (use_stream) {
    auto* stream = pc == 0 ? nullptr : find(streams, pc);
    auto* link = stream == nullptr ? nullptr : find(page_links, link_key(pc, block));
    const bool confirmed = link != nullptr && link->pc == pc && link->confidence >= 2;
    const auto page_lines = static_cast<int64_t>(REGION_BYTES / BLOCK_SIZE);
    const auto offset = static_cast<int64_t>(block) % page_lines;
    auto add_link = [&](int64_t next_offset, int64_t steps) {
      if (next_offset < 0 || next_offset >= page_lines)
        return;
      const auto target = static_cast<int64_t>(link->next_page) * page_lines + next_offset;
      // Physical page numbers do not preserve stream order across a remapping.
      add(target - static_cast<int64_t>(block), link->confidence >= 3 ? 0.96 : 0.82, PAGE_LINK, true, static_cast<uint64_t>(steps));
    };
    if (confirmed && link->single_line && stream->single_line)
      add_link(offset + link->offset_delta, 1);
    if (stream != nullptr && stream->matching && stream->confidence >= 2) {
      const auto lead = (latency_cycles + std::max<int64_t>(stream->interval, 1) - 1) / std::max<int64_t>(stream->interval, 1);
      auto depth = std::clamp<int64_t>(lead + 2, 2, stream->confidence >= 4 ? 8 : 4);
      if (stream->confidence >= 6 && stride_lookahead > 8)
        depth = std::max(depth, static_cast<int64_t>(stride_lookahead));
      // Continue a dense stream only if its observed transition wraps this
      // stride exactly. The recorded successor may be physically nonadjacent.
      const auto wrap = stream->stride > 0 ? page_lines : -page_lines;
      const bool continue_stream = confirmed && !link->single_line && stream->confidence >= 4 && link->offset_delta == stream->stride - wrap;
      for (int64_t i = 1; i <= depth; ++i) {
        const auto delta = stream->stride * i;
        if (offset + delta >= 0 && offset + delta < page_lines)
          add(delta, stream->confidence >= 4 ? 0.97 : 0.85, STRIDE, false);
        else if (continue_stream)
          add_link(offset + delta - wrap, i);
      }
    }
    add(1, 0.6, NEXT_LINE, false);
  }
  std::sort(candidates.begin(), candidates.begin() + count, [&](const auto& a, const auto& b) {
    if ((a.predictor == PAGE_LINK) != (b.predictor == PAGE_LINK))
      return b.predictor == PAGE_LINK;
    const auto aq = a.confidence * (0.5 + 0.5 * feedback[a.predictor].accuracy);
    const auto bq = b.confidence * (0.5 + 0.5 * feedback[b.predictor].accuracy);
    if (aq != bq)
      return aq > bq;
    return a.distance == b.distance ? a.block < b.block : a.distance < b.distance;
  });
  const std::size_t budget = pressure >= 0.9 ? 4 : (pressure >= 0.75 ? 6 : 12);
  std::size_t links_left = pressure >= 0.75 ? 0 : (pressure >= 0.5 ? 1 : 2);
  std::size_t selected = 0;
  for (std::size_t i = 0; i < count && selected < budget; ++i) {
    const auto& c = candidates[i];
    if (resident(c.block) != nullptr || pending(c.block, now) != nullptr)
      continue;
    if (c.predictor == PAGE_LINK) {
      // Links sort last. Leave a quarter of the local PQ free and avoid
      // triggering shared backoff or queuing speculative retries.
      if (links_left == 0 || !buffer.empty() || now < retry_time)
        break;
      const auto reserved = std::max<std::size_t>(1, intern_->PQ_SIZE / 4);
      if (intern_->get_pq_occupancy().back() + reserved >= intern_->PQ_SIZE)
        break;
    }
    auto& state = feedback[c.predictor];
    const int64_t probe_interval = state.accuracy < 0.25 ? 8192 : 2048;
    const bool probe = (now - state.last_probe) / intern_->clock_period >= probe_interval;
    if (state.accuracy < 0.25 && !probe)
      continue;
    if (pressure >= 0.9 && c.confidence < 0.75)
      continue;
    const bool fill_l1 = c.confidence >= 0.5 && (state.accuracy >= 0.45 || probe);
    if (probe && fill_l1)
      state.last_probe = now;
    ++selected;
    buffered_request request{c.block, fill_l1, c.predictor, c.confidence, {}};
    if (c.predictor == PAGE_LINK) {
      --links_left;
      if (!issue(request, now))
        break;
      continue;
    }
    // Do not duplicate a buffered address; preserve its original deadline.
    auto buffered = std::find_if(buffer.begin(), buffer.end(), [&](const auto& b) { return b.block == c.block; });
    if (buffered != buffer.end())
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
        reward(line->predictor, true);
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
        reward(request->predictor, true, true);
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
  const bool hit_trigger = cache_hit != 0 && !potential_miss && new_stream_line;
  if (potential_miss || new_stream_line)
    predict(block, pc, now, potential_miss || hit_trigger, new_stream_line || potential_miss, hit_trigger);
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
  if (auto* request = pending(block, now); request != nullptr) {
    latency = now - request->last_used;
    demand_seen = request->demand_seen;
    predictor = request->predictor;
    own_prefetch = request->own_prefetch && request->fill_l1;
    if (demand_seen)
      learn(block, request->pc, request->demand_time, latency);
    request->valid = false;
  }
  if (set < 0 || way < 0 || set >= intern_->NUM_SET || way >= intern_->NUM_WAY)
    return metadata_in;
  auto& line = lines.at(static_cast<std::size_t>(set) * intern_->NUM_WAY + static_cast<std::size_t>(way));
  if (line.valid && line.unused_prefetch)
    reward(line.predictor, false);
  // Only our tracked L1 requests supply source-attributed feedback. Unknown
  // prefetch fills can still supply histories on the useful_prefetch callback.
  line = {true, block, latency, prefetch != 0 && !demand_seen && own_prefetch, predictor};
  return metadata_in;
}

void my_prefetcher::prefetcher_final_stats()
{
  constexpr std::array<const char*, SOURCE_COUNT> names{"pc_delta", "page_delta", "stride", "next_line", "page_link"};
  for (std::size_t i = 0; i < SOURCE_COUNT; ++i)
    fmt::print("Hyperion-T2 {} L1: {} L2: {} accuracy: {:.3f}\n", names[i], feedback[i].issued_l1, feedback[i].issued_l2, feedback[i].accuracy);
  fmt::print("Hyperion-T2 latency: {} empty_training: {} expired_buffer: {} stride_lookahead: {} lookahead_increases: {} lookahead_decreases: {}\n",
             latency_cycles, empty_training, expired_buffer, stride_lookahead, lookahead_increases, lookahead_decreases);
}
