#include "telemetry.h"

namespace telemetry {
// Version 1b: version 1a plus direct final output; retain zeroed scratch buffers.
void analyze(const Input& input, Output& output)
{
  const std::size_t stride = input.devices * channels;
  std::vector<std::int32_t> a(input.times * stride), b(input.times * stride);
  const std::int32_t* source = input.data.data();
  std::int32_t* destination = a.data();
  for (std::size_t s = 0; s + 1 < stages; ++s) {
    // The input and intermediate arrays are laid out [time][device][channel].
    // Walk that layout contiguously so each stage streams through cache lines
    // instead of jumping between times for one channel.
    for (std::size_t t = (s + 1) * (history - 1); t < input.times; ++t) {
      for (std::size_t d = 0; d < input.devices; ++d) {
        for (std::size_t c = 0; c < channels; ++c) {
          const std::size_t index = t * stride + d * channels + c;
          destination[index] = condition(source[index], source[index - stride],
                                         source[index - 2 * stride], source[index - 3 * stride], s, c);
        }
      }
    }
    source = destination;
    destination = destination == a.data() ? b.data() : a.data();
  }

  // The final stage produces only valid output times, so write directly into
  // the compact output buffer instead of materializing a full-sized stage and
  // copying its valid suffix afterward.
  const std::size_t s = stages - 1;
  for (std::size_t t = first_output; t < input.times; ++t) {
    const std::size_t source_index = t * stride;
    const std::size_t output_index = (t - first_output) * stride;
    for (std::size_t d = 0; d < input.devices; ++d) {
      for (std::size_t c = 0; c < channels; ++c) {
        const std::size_t offset = d * channels + c;
        const std::size_t index = source_index + offset;
        output.filtered[output_index + offset] = condition(
            source[index], source[index - stride], source[index - 2 * stride],
            source[index - 3 * stride], s, c);
      }
    }
  }
  summarize(input, output);
}
} // namespace telemetry
