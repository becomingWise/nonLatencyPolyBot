// Pure pricing math for the YES+NO complete-set arbitrage.
//
// One YES share plus one NO share (a "complete set") always pays exactly $1,
// and Polymarket lets you merge a set into $1 or split $1 into a set at any
// time. That gives two trades:
//
//   BuyBoth:  ask(YES) + ask(NO) + fees < 1  -> buy both, merge, keep the gap
//   SellBoth: bid(YES) + bid(NO) - fees > 1  -> split $1, sell both sides
//
// Nothing here touches the network, so it is easy to test.
#pragma once

#include <limits>
#include <optional>
#include <span>
#include <string_view>

namespace polyarb {

struct Level {
    double price;
    double size;  // shares
};

enum class Side { BuyBoth, SellBoth };

std::string_view to_string(Side side);

// A market's taker fee schedule, from Gamma's feesEnabled / feeSchedule.
// Polymarket: fee = shares * rate * (p * (1 - p))^exponent, paid by takers only
// (docs.polymarket.com/trading/fees). Rates are 0 to 0.05 by category; the
// exponent is 1 on every market seen so far. rate = 0 means fee-free.
struct FeeSchedule {
    double rate = 0.0;
    double exponent = 1.0;
};

// Fee in USDC for a taker fill of `shares` at `price`.
double taker_fee(double price, double shares, const FeeSchedule& fee);

struct Opportunity {
    Side side;
    double shares;     // complete sets traded
    double gross;      // USDC paid (BuyBoth) or received (SellBoth), before fees
    double fees;
    double profit;     // guaranteed USDC profit
    double worst_yes;  // deepest YES price touched
    double worst_no;   // deepest NO price touched

    double edge_per_set() const { return shares > 0 ? profit / shares : 0.0; }
    double return_on_capital() const;
};

struct WalkParams {
    FeeSchedule fee;
    double min_edge = 0.0;  // min USDC profit per extra set
    double max_shares = std::numeric_limits<double>::infinity();
};

// Walk both books together, taking sets while each extra set still makes more
// than `min_edge` after fees. Input levels may be in any order.
// BuyBoth takes the two ask books; SellBoth takes the two bid books.
std::optional<Opportunity> walk_complete_set(std::span<const Level> yes,
                                             std::span<const Level> no,
                                             Side side,
                                             const WalkParams& params = {});

// --- multi-outcome baskets ------------------------------------------------
// In a negRisk event exactly one listed outcome resolves YES (or none, if the
// winner is unlisted). Two baskets lock in a payout:
//
//   all YES: one YES of every outcome pays $1, but only if the list is complete
//            and every outcome can be bought.
//   NO set:  NO on any k outcomes pays at least k - 1 (exactly k - 1 if the
//            winner is among them, k if not). Adding a NO bought at price a
//            changes profit by 1 - a - fee, so the best basket holds exactly
//            the NOs where that is positive. Safe even if the list is incomplete.

struct Leg {
    std::span<const Level> asks;  // the token we buy: YES asks or NO asks
    FeeSchedule fee;
};

struct BasketResult {
    double sets = 0;      // baskets bought
    double cost = 0;      // USDC paid for all legs, before fees
    double fees = 0;
    double payout = 0;    // guaranteed USDC back at resolution
    double profit = 0;    // payout - cost - fees
    std::size_t min_legs = 0, max_legs = 0;  // legs per basket (NO sets can shrink as depth is used)

    double edge_per_set() const { return sets > 0 ? profit / sets : 0.0; }
};

// Buys every leg together, level by level, while each extra basket still pays
// more than `min_edge` after fees. Nullopt if any leg has no asks or no edge.
std::optional<BasketResult> walk_all_yes(std::span<const Leg> legs, const WalkParams& params = {});
// Buys NO baskets: at each step it uses only the legs whose next NO still adds
// value (1 - ask - fee > 0), and stops when the basket's edge falls to min_edge.
std::optional<BasketResult> walk_no_set(std::span<const Leg> legs, const WalkParams& params = {});

}  // namespace polyarb
