// Download Polymarket trade and price history into a local cache, the way
// Passivbot caches exchange candles. Safe to re-run: each run only fetches
// what is new and merges it in. Run it daily to keep 1-minute prices, which
// the API only keeps for about 7 days.
//
//   polyarb_download                               top 50 open markets
//   polyarb_download --event <slug> --event <slug> every market in these events
//   polyarb_download --markets 200 --trades-days 0 full trade history
//
// Layout under --out (default data/history):
//   markets.csv                 one row per market: event, condition, tokens, fee
//   trades/<condition_id>.csv   every fill, oldest first
//   prices/<token_id>.csv       price points; finest resolution kept per timestamp
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include "polyarb/client.hpp"
#include "polyarb/history.hpp"

using namespace polyarb;
namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kDay = 86'400;

constexpr const char* kUsage = R"(usage: polyarb_download [options]
  --markets N       top N open binary markets by 24h volume (default 50; 0 with --event)
  --event SLUG      every market in this Gamma event, open or closed (repeatable)
  --neg-risk-events N   every market in the top N multi-outcome events by volume
  --closed          with --neg-risk-events: resolved events instead of open ones
  --out DIR         cache directory (default data/history)
  --trades-days D   on a market's first download, fetch D days of trades
                    (default 90; 0 = everything the API has, about 3 years)
  --no-trades       skip trades
  --no-prices       skip prices
)";

struct Args {
    std::size_t markets = 50;
    bool markets_given = false;
    std::vector<std::string> events;
    std::size_t neg_risk_events = 0;
    bool closed = false;
    fs::path out = "data/history";
    int trades_days = 90;
    bool trades = true, prices = true;
};

int whole(const std::string& k, const std::string& v) {
    std::size_t used = 0;
    long x = -1;
    try { x = std::stol(v, &used); } catch (...) {}
    if (used != v.size() || x < 0 || x > 100'000)
        throw std::invalid_argument(k + " needs a non-negative whole number, got '" + v + "'");
    return static_cast<int>(x);
}

Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        if (k == "-h" || k == "--help") { std::cout << kUsage; std::exit(0); }
        if (k == "--no-trades") { a.trades = false; continue; }
        if (k == "--no-prices") { a.prices = false; continue; }
        if (k == "--closed") { a.closed = true; continue; }
        if (i + 1 >= argc) throw std::invalid_argument("missing value for " + k);
        const std::string v = argv[++i];
        if (k == "--markets") { a.markets = whole(k, v); a.markets_given = true; }
        else if (k == "--event") a.events.push_back(v);
        else if (k == "--neg-risk-events") a.neg_risk_events = whole(k, v);
        else if (k == "--out") a.out = v;
        else if (k == "--trades-days") a.trades_days = whole(k, v);
        else throw std::invalid_argument("unknown option " + k);
    }
    if ((!a.events.empty() || a.neg_risk_events) && !a.markets_given) a.markets = 0;
    return a;
}

std::int64_t now_s() {
    using namespace std::chrono;
    return duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

// Price tiers, finest first: bucket width, how far back the API keeps it, and
// the window per request (1-minute data is fetched a day at a time because a
// 15-day request silently stops near the 10,000-row page size).
struct Tier { int bucket; std::int64_t keep; std::int64_t window; };
constexpr Tier kTiers[] = {
    {60, 7 * kDay, 1 * kDay},
    {300, 60 * kDay, 15 * kDay},
    {1800, 90 * kDay, 15 * kDay},
};

// Newest timestamp already cached at this resolution or finer.
std::int64_t newest_at(const std::vector<PricePoint>& pts, int bucket) {
    std::int64_t t = 0;
    for (const auto& p : pts)
        if (p.resolution > 0 && p.resolution <= bucket) t = std::max(t, p.ts);
    return t;
}

std::size_t update_prices(PolymarketClient& c, const fs::path& file, const std::string& token) {
    auto pts = load_prices_csv(file);
    const std::int64_t now = now_s();
    std::size_t added = 0;
    // The permanent 3-hour series, once: later runs get that period from the finer tiers.
    if (pts.empty()) added += merge_prices(pts, c.fetch_full_price_history(token, 10'800));
    // The 3-hour series runs to the last trade, so a market that stopped trading
    // has no finer data after that: skip tiers that would start later.
    const std::int64_t last_seen = pts.empty() ? now : pts.back().ts;
    for (const Tier& t : kTiers) {
        std::int64_t from = std::max(now - t.keep, newest_at(pts, t.bucket) - t.bucket);
        if (from > last_seen + kDay) continue;
        for (std::int64_t s = from; s < now; s += t.window)
            added += merge_prices(pts, c.fetch_prices(token, s, std::min(s + t.window, now + 60), t.bucket));
    }
    save_prices_csv(file, pts);
    return added;
}

std::size_t update_trades(PolymarketClient& c, const fs::path& file, const std::string& condition, int days) {
    auto trades = load_trades_csv(file);
    std::int64_t since = days ? now_s() - days * kDay : 0;
    if (!trades.empty()) since = trades.back().ts - 60;  // small overlap; merge drops repeats
    const std::size_t added = merge_trades(trades, c.fetch_trades(condition, since));
    save_trades_csv(file, trades);
    return added;
}

// markets.csv keeps every market ever downloaded, keyed by condition id.
void save_market_index(const fs::path& file, const std::vector<BinaryMarket>& markets) {
    std::map<std::string, std::string> rows;
    {
        std::ifstream in(file);
        std::string line;
        std::getline(in, line);
        while (std::getline(in, line))
            if (auto comma = line.find(','); comma != std::string::npos)
                rows[line.substr(comma + 1, line.find(',', comma + 1) - comma - 1)] = line;
    }
    for (const auto& m : markets)
        rows[m.condition_id] = std::format("{},{},{},{},{},{},{}", m.event_slug, m.condition_id, m.slug,
                                           m.token_ids[0], m.token_ids[1], m.neg_risk ? 1 : 0, m.fee.rate);
    fs::create_directories(file.parent_path());
    std::ofstream out(file.string() + ".tmp", std::ios::trunc);
    out << "event_slug,condition_id,slug,token_yes,token_no,neg_risk,fee_rate\n";
    for (const auto& [_, line] : rows) out << line << "\n";
    out.close();
    fs::rename(file.string() + ".tmp", file);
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

    PolymarketClient client;
    std::vector<BinaryMarket> markets;
    try {
        if (args.markets) markets = client.fetch_binary_markets(args.markets);
        if (args.neg_risk_events) {
            auto slugs = client.fetch_neg_risk_events(args.neg_risk_events, args.closed);
            args.events.insert(args.events.end(), slugs.begin(), slugs.end());
        }
        for (const auto& ev : args.events) {
            auto ms = client.fetch_event_markets(ev);
            if (ms.empty()) std::cerr << "warning: event '" << ev << "' has no binary markets\n";
            markets.insert(markets.end(), ms.begin(), ms.end());
        }
    } catch (const std::exception& e) {
        std::cerr << "error: listing markets failed: " << e.what() << "\n";
        return 1;
    }
    std::ranges::sort(markets, {}, &BinaryMarket::condition_id);
    markets.erase(std::unique(markets.begin(), markets.end(),
                              [](auto& a, auto& b) { return a.condition_id == b.condition_id; }),
                  markets.end());
    save_market_index(args.out / "markets.csv", markets);
    std::cerr << std::format("{} markets -> {}\n", markets.size(), args.out.string());

    int failures = 0;
    for (std::size_t i = 0; i < markets.size(); ++i) {
        const BinaryMarket& m = markets[i];
        std::string line = std::format("[{}/{}] {}", i + 1, markets.size(), m.slug.substr(0, 60));
        try {
            if (args.trades)
                line += std::format(" | +{} trades",
                                    update_trades(client, args.out / "trades" / (m.condition_id + ".csv"),
                                                  m.condition_id, args.trades_days));
            if (args.prices) {
                std::size_t added = 0;
                for (const auto& tok : m.token_ids)
                    added += update_prices(client, args.out / "prices" / (tok + ".csv"), tok);
                line += std::format(" | +{} price points", added);
            }
        } catch (const std::exception& e) {
            ++failures;
            line += std::format(" | FAILED: {}", e.what());  // keep going; the next run retries
        }
        std::cerr << line << "\n";
    }
    return failures ? 1 : 0;
}
