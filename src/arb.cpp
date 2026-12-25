#include "polyarb/arb.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace polyarb {

std::string_view to_string(Side side) {
    return side == Side::BuyBoth ? "BUY_BOTH" : "SELL_BOTH";
}

double taker_fee(double price, double shares, const FeeSchedule& fee) {
    if (fee.rate <= 0) return 0.0;
    const double q = price * (1.0 - price);
    return shares * fee.rate * (fee.exponent == 1.0 ? q : std::pow(q, fee.exponent));
}

double Opportunity::return_on_capital() const {
    const double capital = side == Side::BuyBoth ? gross + fees : shares;
    return capital > 0 ? profit / capital : 0.0;
}

namespace {

// Prices like 0.50 + 0.35 + 0.15 sum to 0.9999999999999999 in floating point.
// An edge this small is rounding, not money.
constexpr double kEdgeEps = 1e-9;

// Copy, drop empty levels, and order best price first.
std::vector<Level> best_first(std::span<const Level> levels, bool lowest_first) {
    std::vector<Level> out;
    out.reserve(levels.size());
    for (const Level& l : levels)
        if (l.size > 0) out.push_back(l);
    std::sort(out.begin(), out.end(), [lowest_first](const Level& a, const Level& b) {
        return lowest_first ? a.price < b.price : a.price > b.price;
    });
    return out;
}

}  // namespace

std::optional<Opportunity> walk_complete_set(std::span<const Level> yes_in,
                                             std::span<const Level> no_in,
                                             Side side,
                                             const WalkParams& p) {
    constexpr double kEps = 1e-12;
    const bool buying = side == Side::BuyBoth;
    std::vector<Level> yes = best_first(yes_in, buying);
    std::vector<Level> no = best_first(no_in, buying);

    Opportunity o{side, 0, 0, 0, 0, 0, 0};
    std::size_t i = 0, j = 0;
    while (i < yes.size() && j < no.size() && o.shares < p.max_shares) {
        Level& y = yes[i];
        Level& n = no[j];
        const double unit_fee = taker_fee(y.price, 1, p.fee) + taker_fee(n.price, 1, p.fee);
        const double pair = y.price + n.price;
        const double edge = buying ? 1.0 - pair - unit_fee : pair - 1.0 - unit_fee;
        if (edge <= p.min_edge + kEdgeEps) break;

        const double q = std::min({y.size, n.size, p.max_shares - o.shares});
        o.shares += q;
        o.gross += pair * q;
        o.fees += unit_fee * q;
        o.worst_yes = y.price;
        o.worst_no = n.price;
        y.size -= q;
        n.size -= q;
        if (y.size <= kEps) ++i;
        if (n.size <= kEps) ++j;
    }

    if (o.shares <= 0) return std::nullopt;
    o.profit = buying ? o.shares - o.gross - o.fees : o.gross - o.shares - o.fees;
    return o;
}

namespace {

// Shared engine for both baskets. Each leg's asks are walked cheapest first.
std::optional<BasketResult> walk_basket(std::span<const Leg> legs, const WalkParams& p, bool all_yes) {
    constexpr double kEps = 1e-12;
    const std::size_t n = legs.size();
    if (n < 2) return std::nullopt;
    std::vector<std::vector<Level>> books(n);
    for (std::size_t i = 0; i < n; ++i) books[i] = best_first(legs[i].asks, /*lowest_first=*/true);
    std::vector<std::size_t> at(n, 0);  // current level per leg

    BasketResult r;
    r.min_legs = n;
    std::vector<std::size_t> use;
    while (r.sets < p.max_shares) {
        use.clear();
        double edge = all_yes ? 1.0 : -1.0;  // all YES: 1 - sum(a + fee); NO set: sum(1 - a - fee) - 1
        for (std::size_t i = 0; i < n; ++i) {
            if (at[i] >= books[i].size()) {  // leg exhausted
                if (all_yes) { edge = -1; break; }
                continue;
            }
            const double a = books[i][at[i]].price;
            const double unit = a + taker_fee(a, 1, legs[i].fee);
            if (all_yes) {
                edge -= unit;
                use.push_back(i);
            } else if (1.0 - unit > 0) {
                edge += 1.0 - unit;
                use.push_back(i);
            }
        }
        if (use.size() < (all_yes ? n : 2) || edge <= p.min_edge + kEdgeEps) break;

        double q = p.max_shares - r.sets;
        for (std::size_t i : use) q = std::min(q, books[i][at[i]].size);
        for (std::size_t i : use) {
            Level& l = books[i][at[i]];
            r.cost += l.price * q;
            r.fees += taker_fee(l.price, q, legs[i].fee);
            l.size -= q;
            if (l.size <= kEps) ++at[i];
        }
        r.payout += (all_yes ? 1.0 : static_cast<double>(use.size() - 1)) * q;
        r.sets += q;
        r.min_legs = std::min(r.min_legs, use.size());
        r.max_legs = std::max(r.max_legs, use.size());
    }
    if (r.sets <= 0) return std::nullopt;
    r.profit = r.payout - r.cost - r.fees;
    return r;
}

}  // namespace

std::optional<BasketResult> walk_all_yes(std::span<const Leg> legs, const WalkParams& p) {
    return walk_basket(legs, p, true);
}

std::optional<BasketResult> walk_no_set(std::span<const Leg> legs, const WalkParams& p) {
    return walk_basket(legs, p, false);
}

}  // namespace polyarb
