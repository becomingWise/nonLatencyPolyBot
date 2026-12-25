// Scan Polymarket for YES+NO complete-set arbitrage.
//
//   polyarb_scan                                   one scan, top 200 markets
//   polyarb_scan --loop 60 --log data/snapshots.csv   collect data over time
//   polyarb_scan --events 30                       multi-outcome baskets in the top 30 events
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include "polyarb/arb.hpp"
#include "polyarb/client.hpp"

using namespace polyarb;

namespace {

std::atomic<bool> g_stop{false};

struct Args {
    std::size_t markets = 200;
    double min_volume = 0;
    std::optional<double> fee_rate;
    double min_edge = 0;
    double max_shares = std::numeric_limits<double>::infinity();
    int loop_seconds = 0;
    std::string log_path;
    std::size_t events = 0;  // > 0: scan multi-outcome events instead of YES/NO pairs
};

constexpr const char* kUsage = R"(usage: polyarb_scan [options]
  --markets N       how many markets to scan, by 24h volume (default 200)
  --min-volume X    skip markets below this 24h volume
  --fee-rate X      override each market's taker fee rate (e.g. 0.05; 0 = no fees)
  --min-edge X      min profit per set in USDC, e.g. 0.005
  --max-shares X    cap sets per market
  --loop N          rescan every N seconds (0 = once)
  --log PATH        append every market's (or event's) snapshot to this CSV
  --events N        scan the top N open multi-outcome events for basket arbitrage:
                    buy one YES of every outcome, or NO on every outcome worth it
)";

// Parse a non-negative number, rejecting junk like "-5", "10abc" or "".
template <class T>
T non_negative(const std::string& key, const std::string& v) {
    std::size_t used = 0;
    double x = 0;
    try { x = std::stod(v, &used); } catch (...) { used = 0; }
    if (used != v.size() || v.empty() || !(x >= 0))
        throw std::invalid_argument(key + " needs a non-negative number, got '" + v + "'");
    if constexpr (std::is_integral_v<T>) {
        if (x != static_cast<double>(static_cast<long long>(x)) || x > 1e9)
            throw std::invalid_argument(key + " needs a whole number, got '" + v + "'");
    }
    return static_cast<T>(x);
}

Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        if (k == "-h" || k == "--help") { std::cout << kUsage; std::exit(0); }
        if (i + 1 >= argc) throw std::invalid_argument("missing value for " + k);
        const std::string v = argv[++i];
        if (k == "--markets") a.markets = non_negative<std::size_t>(k, v);
        else if (k == "--min-volume") a.min_volume = non_negative<double>(k, v);
        else if (k == "--fee-rate") a.fee_rate = non_negative<double>(k, v);
        else if (k == "--min-edge") a.min_edge = non_negative<double>(k, v);
        else if (k == "--max-shares") a.max_shares = non_negative<double>(k, v);
        else if (k == "--loop") a.loop_seconds = non_negative<int>(k, v);
        else if (k == "--log") a.log_path = v;
        else if (k == "--events") a.events = non_negative<std::size_t>(k, v);
        else throw std::invalid_argument("unknown option " + k);
    }
    return a;
}

std::string utc_now() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::optional<double> best(const std::vector<Level>& lv, bool highest) {
    if (lv.empty()) return std::nullopt;
    auto cmp = [](const Level& x, const Level& y) { return x.price < y.price; };
    return (highest ? std::max_element(lv.begin(), lv.end(), cmp)
                    : std::min_element(lv.begin(), lv.end(), cmp))->price;
}

struct Row {
    const BinaryMarket* market;
    std::optional<double> yes_ask, no_ask, yes_bid, no_bid;
    double fee_rate;
    std::optional<Opportunity> opp;

    std::optional<double> ask_sum() const {
        if (yes_ask && no_ask) return *yes_ask + *no_ask;
        return std::nullopt;
    }
    std::optional<double> bid_sum() const {
        if (yes_bid && no_bid) return *yes_bid + *no_bid;
        return std::nullopt;
    }
};

std::vector<Row> scan_once(PolymarketClient& client, const Args& a,
                           std::vector<BinaryMarket>& markets) {
    markets = client.fetch_binary_markets(a.markets, a.min_volume);
    std::vector<std::string> tokens;
    for (const auto& m : markets) tokens.insert(tokens.end(), m.token_ids.begin(), m.token_ids.end());
    const BookMap books = client.fetch_books(tokens);

    std::vector<Row> rows;
    for (const auto& m : markets) {
        auto ya = books.find(m.token_ids[0]);
        auto na = books.find(m.token_ids[1]);
        if (ya == books.end() || na == books.end()) continue;
        const OrderBook& y = ya->second;
        const OrderBook& n = na->second;

        FeeSchedule fee = m.fee;
        if (a.fee_rate) fee.rate = *a.fee_rate;
        const WalkParams p{fee, a.min_edge, a.max_shares};
        std::optional<Opportunity> opp = walk_complete_set(y.asks, n.asks, Side::BuyBoth, p);
        if (auto s = walk_complete_set(y.bids, n.bids, Side::SellBoth, p); s && (!opp || s->profit > opp->profit))
            opp = s;
        rows.push_back({&m, best(y.asks, false), best(n.asks, false), best(y.bids, true),
                        best(n.bids, true), fee.rate, opp});
    }
    return rows;
}

void report(const std::vector<Row>& rows, const std::string& ts) {
    std::vector<const Row*> hits, priced;
    std::size_t tight = 0;
    for (const auto& r : rows) {
        if (r.opp) hits.push_back(&r);
        if (auto s = r.ask_sum()) {
            priced.push_back(&r);
            if (*s <= 1.001) ++tight;
        }
    }
    std::ranges::sort(hits, [](auto* x, auto* y) { return x->opp->profit > y->opp->profit; });
    std::cout << std::format("[{}] scanned {} markets | {} with YES+NO asks <= 1.001 | {} profitable after fees\n",
                             ts, rows.size(), tight, hits.size());
    auto q = [](const Row* r) { return r->market->question.substr(0, 70); };
    for (std::size_t i = 0; i < std::min<std::size_t>(hits.size(), 15); ++i) {
        const Opportunity& o = *hits[i]->opp;
        std::cout << std::format("  {:9} ${:8.2f} on {:9.1f} sets ({:5.2f}c/set, fee rate {:.2f})  {}\n",
                                 to_string(o.side), o.profit, o.shares, o.edge_per_set() * 100,
                                 hits[i]->fee_rate, q(hits[i]));
    }
    if (hits.empty()) {
        std::ranges::sort(priced, [](auto* x, auto* y) { return *x->ask_sum() < *y->ask_sum(); });
        std::cout << "  no edge after fees. tightest YES+NO ask sums:\n";
        for (std::size_t i = 0; i < std::min<std::size_t>(priced.size(), 5); ++i)
            std::cout << std::format("    {:.3f}  (fee rate {:.2f})  {}\n", *priced[i]->ask_sum(),
                                     priced[i]->fee_rate, q(priced[i]));
    }
    std::cout.flush();
}

std::string cell(const std::optional<double>& v) { return v ? std::format("{:.4f}", *v) : ""; }

void append_log(const std::string& path, const std::vector<Row>& rows, const std::string& ts) {
    namespace fs = std::filesystem;
    const fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    const bool fresh = !fs::exists(p);
    std::ofstream f(p, std::ios::app);
    if (!f) throw std::runtime_error("cannot open log " + path);
    if (fresh)
        f << "ts_utc,slug,yes_ask,no_ask,ask_sum,yes_bid,no_bid,bid_sum,fee_rate,side,shares,profit,volume_24h\n";
    for (const auto& r : rows) {
        // slugs are [a-z0-9-], so no CSV quoting is needed
        f << std::format("{},{},{},{},{},{},{},{},{:.2f},{},{:.2f},{:.4f},{:.0f}\n", ts, r.market->slug,
                         cell(r.yes_ask), cell(r.no_ask), cell(r.ask_sum()), cell(r.yes_bid),
                         cell(r.no_bid), cell(r.bid_sum()), r.fee_rate,
                         r.opp ? to_string(r.opp->side) : "", r.opp ? r.opp->shares : 0.0,
                         r.opp ? r.opp->profit : 0.0, r.market->volume_24h);
    }
}

// --- multi-outcome events -----------------------------------------------------

struct EventRow {
    const Event* event = nullptr;
    std::size_t open = 0;
    std::size_t yes_without_asks = 0;   // outcomes nobody is selling YES on
    std::size_t without_book = 0;       // open outcomes with no order book (placeholders)
    double yes_ask_sum = 0, yes_bid_sum = 0;
    std::optional<double> top_all_yes;  // 1 - sum(YES ask + fee) at the best prices
    double top_no_set = -1;             // sum(max(0, 1 - NO ask - fee)) - 1 at the best prices
    std::optional<BasketResult> all_yes, no_set;  // fillable size when the edge is positive
    std::string note;
};

std::vector<EventRow> scan_events(PolymarketClient& client, const Args& a, std::vector<Event>& events) {
    events = client.fetch_open_neg_risk_events(a.events);
    std::vector<std::string> tokens;
    for (const auto& e : events)
        for (const auto& m : e.markets)
            if (m.open) tokens.insert(tokens.end(), m.token_ids.begin(), m.token_ids.end());
    const BookMap books = client.fetch_books(tokens);

    std::vector<EventRow> rows;
    for (const auto& e : events) {
        EventRow r;
        r.event = &e;
        std::vector<Leg> yes_legs, no_legs;
        for (const auto& m : e.markets) {
            if (!m.open) continue;  // closed outcomes have resolved NO and can't be bought
            auto y = books.find(m.token_ids[0]);
            auto n = books.find(m.token_ids[1]);
            if (y == books.end() || n == books.end()) {
                ++r.without_book;  // e.g. "Movie A" or "Other" placeholders: can't buy, but could win
                continue;
            }
            ++r.open;
            FeeSchedule fee = m.fee;
            if (a.fee_rate) fee.rate = *a.fee_rate;
            yes_legs.push_back({y->second.asks, fee});
            no_legs.push_back({n->second.asks, fee});
            r.yes_bid_sum += best(y->second.bids, true).value_or(0.0);
            if (auto ya = best(y->second.asks, false)) {
                r.yes_ask_sum += *ya;
            } else {
                ++r.yes_without_asks;
            }
            if (auto na = best(n->second.asks, false))
                r.top_no_set += std::max(0.0, 1.0 - *na - taker_fee(*na, 1, fee));
        }
        if (r.open < 3) continue;

        // Buying every YES only locks in $1 if every outcome that could still win
        // is in the basket: no untradeable placeholders, no truncated list.
        const bool maybe_truncated = e.markets.size() + e.untradeable_open >= 128;
        const std::size_t untradeable = e.untradeable_open + r.without_book;
        if (!r.yes_without_asks && !maybe_truncated && !untradeable) {
            double cost = 0;
            for (const auto& l : yes_legs) {
                const double p = best(std::vector<Level>(l.asks.begin(), l.asks.end()), false).value();
                cost += p + taker_fee(p, 1, l.fee);
            }
            r.top_all_yes = 1.0 - cost;
            r.all_yes = walk_all_yes(yes_legs, {{}, a.min_edge, a.max_shares});
        }
        r.no_set = walk_no_set(no_legs, {{}, a.min_edge, a.max_shares});

        std::vector<std::string> notes;
        if (maybe_truncated) notes.push_back("128 listed: may be truncated, all-YES skipped");
        else if (untradeable)
            notes.push_back(std::format("{} open outcomes not tradeable (e.g. Other), all-YES skipped",
                                        untradeable));
        if (r.yes_without_asks) notes.push_back(std::format("{} with no YES sellers", r.yes_without_asks));
        for (const auto& n : notes) r.note += (r.note.empty() ? "" : "; ") + n;
        rows.push_back(std::move(r));
    }
    return rows;
}

void report_events(std::vector<EventRow> rows, const std::string& ts) {
    auto closest = [](const EventRow& r) { return std::max(r.top_all_yes.value_or(-9.0), r.top_no_set); };
    std::ranges::sort(rows, [&](const EventRow& x, const EventRow& y) { return closest(x) > closest(y); });
    std::size_t hits = 0;
    for (const auto& r : rows) hits += (r.all_yes || r.no_set) ? 1 : 0;
    std::cout << std::format("[{}] scanned {} multi-outcome events | {} with a profitable basket after fees\n",
                             ts, rows.size(), hits);
    std::cout << std::format("  {:<40} {:>4} {:>8} {:>8} {:>10} {:>10}  {}\n", "event", "open", "YES ask",
                             "YES bid", "all-YES", "NO set", "fillable / notes");
    for (const auto& r : rows) {
        std::string fill;
        if (r.all_yes) fill += std::format("all-YES ${:.2f} on {:.0f} sets; ", r.all_yes->profit, r.all_yes->sets);
        if (r.no_set)
            fill += std::format("NO set ${:.2f} on {:.0f} sets ({}-{} legs); ", r.no_set->profit, r.no_set->sets,
                                r.no_set->min_legs, r.no_set->max_legs);
        fill += r.note;
        std::cout << std::format("  {:<40} {:>4} {:>8.3f} {:>8.3f} {:>10} {:>+10.4f}  {}\n",
                                 r.event->slug.substr(0, 40), r.open, r.yes_ask_sum, r.yes_bid_sum,
                                 r.top_all_yes ? std::format("{:+.4f}", *r.top_all_yes) : std::string("-"),
                                 r.top_no_set, fill);
    }
    std::cout << "  all-YES / NO set: profit per basket at the best prices after fees (negative = no arb).\n";
    std::cout.flush();
}

void append_event_log(const std::string& path, const std::vector<EventRow>& rows, const std::string& ts) {
    namespace fs = std::filesystem;
    const fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    const bool fresh = !fs::exists(p);
    std::ofstream f(p, std::ios::app);
    if (!f) throw std::runtime_error("cannot open log " + path);
    if (fresh)
        f << "ts_utc,event,listed,open,yes_without_asks,yes_ask_sum,yes_bid_sum,top_all_yes,top_no_set,"
             "all_yes_profit,all_yes_sets,no_set_profit,no_set_sets\n";
    for (const auto& r : rows)
        f << std::format("{},{},{},{},{},{:.4f},{:.4f},{},{:.4f},{:.4f},{:.2f},{:.4f},{:.2f}\n", ts, r.event->slug,
                         r.event->markets.size(), r.open, r.yes_without_asks, r.yes_ask_sum, r.yes_bid_sum,
                         r.top_all_yes ? std::format("{:.4f}", *r.top_all_yes) : "", r.top_no_set,
                         r.all_yes ? r.all_yes->profit : 0.0, r.all_yes ? r.all_yes->sets : 0.0,
                         r.no_set ? r.no_set->profit : 0.0, r.no_set ? r.no_set->sets : 0.0);
}

}  // namespace

int main(int argc, char** argv) {
    Args args;
    try {
        args = parse_args(argc, argv);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n" << kUsage;
        return 2;
    }
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });

    PolymarketClient client;
    std::vector<BinaryMarket> markets;  // owns the data Rows point into
    std::vector<Event> events;          // owns the data EventRows point into
    do {
        try {
            const std::string ts = utc_now();
            if (args.events) {
                const auto rows = scan_events(client, args, events);
                report_events(rows, ts);
                if (!args.log_path.empty()) append_event_log(args.log_path, rows, ts);
            } else {
                const auto rows = scan_once(client, args, markets);
                report(rows, ts);
                if (!args.log_path.empty()) append_log(args.log_path, rows, ts);
            }
        } catch (const std::exception& e) {
            std::cerr << "scan failed: " << e.what() << "\n";
            if (!args.loop_seconds) return 1;  // in loop mode, keep going
        }
        for (int s = 0; s < args.loop_seconds && !g_stop; ++s)
            std::this_thread::sleep_for(std::chrono::seconds(1));
    } while (args.loop_seconds && !g_stop);
    return 0;
}
