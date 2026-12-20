// Screen multi-outcome ("negRisk") events for price sums away from $1.
//
// In a negRisk event exactly one outcome resolves YES, so across N outcome
// markets:
//   buy every YES:  costs sum(p_i), pays $1          -> edge = 1 - sum - fees
//   buy every NO:   costs N - sum(p_i), pays N - 1   -> edge = sum - 1 - fees
// (with p_i the YES price; each leg pays the taker fee rate * p * (1 - p)).
//
// The input is downloaded price history, one price per bucket, not the ask
// you would actually pay, so this is a screen for where to look, not proof
// of tradeable profit. Confirm anything interesting against order books.
#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "polyarb/arb.hpp"
#include "polyarb/history.hpp"

namespace polyarb {

struct OutcomeSeries {
    std::vector<PricePoint> yes;  // YES token prices, oldest first
    FeeSchedule fee;
};

struct SumSample {
    std::int64_t ts;
    double sum;          // sum of YES prices
    double buy_yes_edge; // 1 - sum - fees, per set
    double buy_no_edge;  // sum - 1 - fees, per set
};

struct GridParams {
    std::int64_t bucket = 3600;      // grid step in seconds
    std::int64_t max_stale = 6 * 3600;  // skip a grid point if any outcome's last price is older
};

// Samples the event on a common grid from the first moment every outcome has a
// price to the last moment they all do. Each outcome carries its latest price
// forward; points where any outcome's price is staler than max_stale are skipped.
std::vector<SumSample> event_sums(const std::vector<OutcomeSeries>& outcomes, const GridParams& g = {});

struct EventStats {
    std::size_t samples = 0;
    double hours = 0;              // samples * bucket, in hours
    double median_sum = 0;
    double min_sum = 0, max_sum = 0;
    double buy_yes_share = 0;      // fraction of samples with buy_yes_edge > min_edge
    double buy_no_share = 0;
    double best_buy_yes = 0, best_buy_no = 0;  // best edge per set seen
    double longest_edge_hours = 0; // longest unbroken stretch with either edge > min_edge
};

EventStats summarize(const std::vector<SumSample>& s, std::int64_t bucket, double min_edge);

}  // namespace polyarb
