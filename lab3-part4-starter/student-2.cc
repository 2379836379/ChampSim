#include "telemetry.h"

namespace telemetry {
namespace {
// Compute the same four contributions, division and clamp for one device row.
// Each call retains a separate stage boundary and its original arithmetic.
inline void filter_row(const std::int32_t* now, const std::int32_t* lag1,
                       const std::int32_t* lag2, const std::int32_t* lag3,
                       std::int32_t* destination, std::size_t stage)
{
  for (std::size_t c = 0; c < channels; ++c) {
    destination[c] = condition(now[c], lag1[c], lag2[c], lag3[c], stage, c);
  }
}
} // namespace

// Version 2: pipeline stages through four-row rings, one device at a time.
void analyze(const Input& input, Output& output)
{
  const std::size_t stride = input.devices * channels;
  // Three intermediate stages, four history rows, sixteen channels: 768 B.
  // No initialization is needed: at each stage's first valid time its input
  // rows have already been produced for the current device. A slot at t % 4
  // replaces t-4 only after that row's last consumer at t-1 has finished.
  std::int32_t ring[stages - 1][history][channels];
  for (std::size_t d = 0; d < input.devices; ++d) {
    for (std::size_t t = history - 1; t < input.times; ++t) {
      const std::size_t current = t % history;
      const std::size_t lag1 = (t + history - 1) % history;
      const std::size_t lag2 = (t + history - 2) % history;
      const std::size_t lag3 = (t + history - 3) % history;
      const std::int32_t* source = input.data.data() + t * stride + d * channels;

      filter_row(source, source - stride, source - 2 * stride,
                 source - 3 * stride, ring[0][current], 0);
      if (t < 2 * (history - 1))
        continue;

      filter_row(ring[0][current], ring[0][lag1], ring[0][lag2],
                 ring[0][lag3], ring[1][current], 1);
      if (t < 3 * (history - 1))
        continue;

      filter_row(ring[1][current], ring[1][lag1], ring[1][lag2],
                 ring[1][lag3], ring[2][current], 2);
      if (t < first_output)
        continue;

      std::int32_t* destination = output.filtered.data()
          + (t - first_output) * stride + d * channels;
      filter_row(ring[2][current], ring[2][lag1], ring[2][lag2],
                 ring[2][lag3], destination, 3);
    }
  }
  summarize(input, output);
}
} // namespace telemetry
