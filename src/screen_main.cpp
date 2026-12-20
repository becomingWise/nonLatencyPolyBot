// Screen downloaded history for multi-outcome events whose YES prices sum
// away from $1. Run polyarb_download --neg-risk-events N first.
//
//   polyarb_screen                         every negRisk event in data/history
//   polyarb_screen --bucket 300 --days 50  5-minute grid over the last 50 days
//
// Prices are one value per bucket, not the bid or ask you could trade at. A
// live check of 12 open events (Dec 2026) found recorded prices summing up to
// about 4 cents above the bids in 30-outcome events, enough to turn every
// apparent "buy every NO" edge negative. So these columns measure how far the
// price sum strays from $1 net of fees, not profit; confirm with order books.
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "polyarb/history.hpp"
#include "polyarb/screen.hpp"

using namespace polyarb;
namespace fs = std::filesystem;

namespace {

constexpr const char* kUsage = R"(usage: polyarb_screen [options]
  --dir DIR        downloaded history (default data/history)
  --bucket S       grid step in seconds (default 3600)
  --max-stale S    ignore a moment if any outcome's last price is older (default: the bucket)
                   Old markets often only have 12-hour data: use --bucket 43200 for them.
  --min-edge X     edge per set, after fees, that counts as a hit (default 0.01)
  --days D         only the last D days (default 0 = all history)
  --event SLUG     only this event (repeatable)
)";

struct Args {
    fs::path dir = "data/history";
    std::int64_t bucket = 3600, max_stale = -1;  // -1: same as bucket
    double min_edge = 0.01;
    int days = 0;
    std::vector<std::string> events;
};

double number(const std::string& k, const std::string& v) {
    std::size_t used = 0;
    double x = -1;
    try { x = std::stod(v, &used); } catch (...) {}
    if (used != v.size() || !(x >= 0)) throw std::invalid_argument(k + " needs a non-negative number, got '" + v + "'");
    return x;
}

Args parse_args(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        if (k == "-h" || k == "--help") { std::cout << kUsage; std::exit(0); }
        if (i + 1 >= argc) throw std::invalid_argument("missing value for " + k);
        const std::string v = argv[++i];
        if (k == "--dir") a.dir = v;
        else if (k == "--bucket") a.bucket = std::max<std::int64_t>(60, static_cast<std::int64_t>(number(k, v)));
        else if (k == "--max-stale") a.max_stale = static_cast<std::int64_t>(number(k, v));
        else if (k == "--min-edge") a.min_edge = number(k, v);
        else if (k == "--days") a.days = static_cast<int>(number(k, v));
        else if (k == "--event") a.events.push_back(v);
        else throw std::invalid_argument("unknown option " + k);
    }
    if (a.max_stale < 0) a.max_stale = a.bucket;
    return a;
}

struct IndexRow { std::string event, condition, slug, token_yes; bool neg_risk; double fee_rate; };

std::vector<IndexRow> load_index(const fs::path& p) {
    std::ifstream f(p);
    if (!f) throw std::runtime_error("no " + p.string() + ": run polyarb_download --neg-risk-events N first");
    std::vector<IndexRow> out;
    std::string line;
    std::getline(f, line);
    while (std::getline(f, line)) {
        std::vector<std::string> c;
        std::stringstream ss(line);
        for (std::string x; std::getline(ss, x, ',');) c.push_back(x);
        if (c.size() < 7) continue;
        out.push_back({c[0], c[1], c[2], c[3], c[5] == "1", std::stod(c[6])});
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    Args args;
    std::vector<IndexRow> index;
    try {
        args = parse_args(argc, argv);
        index = load_index(args.dir / "markets.csv");
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n" << kUsage;
        return 2;
    }

    std::map<std::string, std::vector<const IndexRow*>> events;
    for (const auto& r : index)
        if (r.neg_risk && (args.events.empty() || std::ranges::count(args.events, r.event)))
            events[r.event].push_back(&r);

    using namespace std::chrono;
    const std::int64_t cutoff = args.days
        ? duration_cast<seconds>(system_clock::now().time_since_epoch()).count() - std::int64_t{args.days} * 86'400
        : 0;

    struct Result { std::string event; std::size_t n; EventStats st; std::string note; };
    std::vector<Result> results;
    for (const auto& [event, rows] : events) {
        if (rows.size() < 3) continue;  // two-outcome "events" are the YES/NO case already covered
        std::vector<OutcomeSeries> series;
        std::size_t never_traded = 0;
        for (const IndexRow* r : rows) {
            OutcomeSeries o{load_prices_csv(args.dir / "prices" / (r->token_yes + ".csv")), {r->fee_rate}};
            std::erase_if(o.yes, [&](const PricePoint& p) { return p.ts < cutoff; });
            // An outcome with no price history never traded: its YES is worth about 0,
            // so it adds nothing to the sum. Leave it out rather than drop the event.
            if (o.yes.empty()) ++never_traded;
            else series.push_back(std::move(o));
        }
        std::vector<std::string> notes;
        if (rows.size() == 128) notes.push_back("128 markets: list may be truncated");
        if (never_traded) notes.push_back(std::format("{} never traded, counted as 0", never_traded));
        std::string note;
        for (const auto& n : notes) note += (note.empty() ? "" : "; ") + n;
        const auto sums = event_sums(series, {args.bucket, args.max_stale});
        results.push_back({event, rows.size(), summarize(sums, args.bucket, args.min_edge),
                           sums.empty() ? "no common window" : note});
    }

    std::ranges::sort(results, [](const Result& a, const Result& b) {
        return a.st.buy_yes_share + a.st.buy_no_share > b.st.buy_yes_share + b.st.buy_no_share;
    });
    std::cout << std::format("grid {}s, hit = edge > {:.3f} per set after fees\n\n", args.bucket, args.min_edge);
    std::cout << std::format("{:<44} {:>4} {:>8} {:>7} {:>13} {:>8} {:>8} {:>8} {:>8} {:>7}  {}\n", "event", "n",
                             "hours", "median", "min..max sum", "<1-fees", ">1+fees", "best <1", "best >1",
                             "run h", "note");
    for (const auto& r : results) {
        const EventStats& s = r.st;
        if (!s.samples) {
            std::cout << std::format("{:<44} {:>4} {:>8}  {}\n", r.event.substr(0, 44), r.n, "-", r.note);
            continue;
        }
        std::cout << std::format("{:<44} {:>4} {:>8.0f} {:>7.3f} {:>6.3f}..{:<6.3f} {:>7.1f}% {:>7.1f}% {:>8.3f} {:>8.3f} {:>7.0f}  {}\n",
                                 r.event.substr(0, 44), r.n, s.hours, s.median_sum, s.min_sum, s.max_sum,
                                 100 * s.buy_yes_share, 100 * s.buy_no_share, s.best_buy_yes, s.best_buy_no,
                                 s.longest_edge_hours, r.note);
    }
    std::cout << "\n<1-fees / >1+fees: share of time the price sum was below 1 - fees (buy every YES)\n"
                 "or above 1 + fees (buy every NO) by more than --min-edge. These use recorded prices,\n"
                 "not bids and asks: long shots' prices sit above their bids, which inflates the sum.\n"
                 "Treat this as where to look, then check live order books before believing any edge.\n";
    return 0;
}
