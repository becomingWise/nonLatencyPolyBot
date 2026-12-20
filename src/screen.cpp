#include "polyarb/screen.hpp"

#include <algorithm>
#include <limits>

namespace polyarb {

std::vector<SumSample> event_sums(const std::vector<OutcomeSeries>& outcomes, const GridParams& g) {
    std::vector<SumSample> out;
    if (outcomes.size() < 2 || g.bucket <= 0) return out;
    std::int64_t start = std::numeric_limits<std::int64_t>::min();
    std::int64_t end = std::numeric_limits<std::int64_t>::max();
    for (const auto& o : outcomes) {
        if (o.yes.empty()) return out;  // an outcome with no prices: the sum is meaningless
        start = std::max(start, o.yes.front().ts);
        end = std::min(end, o.yes.back().ts);
    }
    if (start > end) return out;

    std::vector<std::size_t> idx(outcomes.size(), 0);  // per outcome: last point with ts <= t
    for (std::int64_t t = start - start % g.bucket + (start % g.bucket ? g.bucket : 0); t <= end; t += g.bucket) {
        double sum = 0, fees = 0;
        bool fresh = true;
        for (std::size_t i = 0; i < outcomes.size(); ++i) {
            const auto& pts = outcomes[i].yes;
            while (idx[i] + 1 < pts.size() && pts[idx[i] + 1].ts <= t) ++idx[i];
            const PricePoint& p = pts[idx[i]];
            if (t - p.ts > g.max_stale) { fresh = false; break; }
            sum += p.price;
            fees += taker_fee(p.price, 1, outcomes[i].fee);
        }
        if (fresh) out.push_back({t, sum, 1.0 - sum - fees, sum - 1.0 - fees});
    }
    return out;
}

EventStats summarize(const std::vector<SumSample>& s, std::int64_t bucket, double min_edge) {
    EventStats st;
    if (s.empty()) return st;
    st.samples = s.size();
    st.hours = static_cast<double>(s.size() * bucket) / 3600.0;
    std::vector<double> sums;
    sums.reserve(s.size());
    st.min_sum = st.max_sum = s.front().sum;
    st.best_buy_yes = st.best_buy_no = -std::numeric_limits<double>::infinity();
    std::size_t yes = 0, no = 0, run = 0, best_run = 0;
    std::int64_t prev_ts = 0;
    for (const auto& x : s) {
        sums.push_back(x.sum);
        st.min_sum = std::min(st.min_sum, x.sum);
        st.max_sum = std::max(st.max_sum, x.sum);
        st.best_buy_yes = std::max(st.best_buy_yes, x.buy_yes_edge);
        st.best_buy_no = std::max(st.best_buy_no, x.buy_no_edge);
        const bool y = x.buy_yes_edge > min_edge, n = x.buy_no_edge > min_edge;
        yes += y;
        no += n;
        // A run breaks on a sample without edge or on a gap in the grid.
        run = (y || n) ? ((run && x.ts - prev_ts == bucket) ? run + 1 : 1) : 0;
        best_run = std::max(best_run, run);
        prev_ts = x.ts;
    }
    std::nth_element(sums.begin(), sums.begin() + sums.size() / 2, sums.end());
    st.median_sum = sums[sums.size() / 2];
    st.buy_yes_share = static_cast<double>(yes) / s.size();
    st.buy_no_share = static_cast<double>(no) / s.size();
    st.longest_edge_hours = static_cast<double>(best_run * bucket) / 3600.0;
    return st;
}

}  // namespace polyarb
