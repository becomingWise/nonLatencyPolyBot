// Read-only access to Polymarket's public APIs (no keys needed).
//   Gamma API: market metadata (questions, token ids, fees, volume)
//   CLOB API:  live order books
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "polyarb/arb.hpp"
#include "polyarb/history.hpp"

namespace polyarb {

struct BinaryMarket {
    std::string slug;
    std::string condition_id;  // 0x... on-chain id, the key for /v2/trades
    std::string event_slug;    // parent event; markets of one negRisk event share it
    std::string question;
    std::array<std::string, 2> outcomes;
    std::array<std::string, 2> token_ids;
    FeeSchedule fee;  // rate 0 when the market charges no fees
    double volume_24h = 0;
    bool neg_risk = false;
    bool open = true;  // not closed and accepting orders
};

// A multi-outcome event with every binary market Gamma lists for it.
struct Event {
    std::string slug;
    std::string title;
    bool augmented = false;  // outcomes can be added later; usually has an "Other" market
    std::vector<BinaryMarket> markets;  // tradeable binary markets, open and closed
    // Outcomes still open but not tradeable yet (placeholders such as "Movie A"
    // or "Other" with no order book tokens). Any of them could still win, so
    // buying every tradeable YES is NOT a complete set while this is > 0.
    std::size_t untradeable_open = 0;
};

struct OrderBook {
    std::vector<Level> bids;
    std::vector<Level> asks;
    std::int64_t ts_ms = 0;
};

using BookMap = std::unordered_map<std::string, OrderBook>;

// --- parsing (pure, unit-tested) -------------------------------------------
struct PageInfo {
    std::size_t rows = 0;          // rows on the page, before filtering
    double lowest_volume_24h = 0;  // smallest 24h volume on the page
};

// Appends tradable two-outcome markets from one Gamma /markets page.
// The page info tells callers when to stop paging.
// (parse_event_markets below keeps closed markets too, for history downloads.)
PageInfo parse_markets_page(const std::string& body, double min_volume_24h,
                            std::vector<BinaryMarket>& out);
void parse_books(const std::string& body, BookMap& out);
// Every two-outcome market of the events in a Gamma /events response, open or closed.
std::vector<BinaryMarket> parse_event_markets(const std::string& body);
// Slugs of the negRisk (mutually exclusive, multi-outcome) events in a Gamma /events page.
// Returns how many events the page had, for paging.
std::size_t parse_neg_risk_event_slugs(const std::string& body, std::vector<std::string>& out);
// The negRisk events in a Gamma /events page, with their markets. Returns the
// page's event count, for paging.
std::size_t parse_neg_risk_events(const std::string& body, std::vector<Event>& out);

// --- HTTP ----------------------------------------------------------------
class HttpClient {
public:
    HttpClient();
    ~HttpClient();
    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    // Retries 429 and 5xx with exponential backoff; throws on other errors.
    std::string get(const std::string& url);
    std::string post_json(const std::string& url, const std::string& body);

private:
    std::string request(const std::string& url, const std::string* post_body);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class PolymarketClient {
public:
    std::vector<BinaryMarket> fetch_binary_markets(std::size_t limit, double min_volume_24h = 0);
    BookMap fetch_books(const std::vector<std::string>& token_ids, std::size_t batch = 50);
    std::vector<BinaryMarket> fetch_event_markets(const std::string& event_slug);
    // The top `limit` negRisk events by total volume, open (closed = false) or resolved.
    std::vector<std::string> fetch_neg_risk_events(std::size_t limit, bool closed);
    // The top `limit` open negRisk events by 24h volume, with their markets.
    std::vector<Event> fetch_open_neg_risk_events(std::size_t limit);

    // Trades for one market, newest first, paging back until trades older than
    // `since_ts` are reached (0 = the API's full ~3-year window).
    std::vector<Trade> fetch_trades(const std::string& condition_id, std::int64_t since_ts);
    // Price points for one token in [start, end) at `bucket_seconds`, following cursors.
    std::vector<PricePoint> fetch_prices(const std::string& token_id, std::int64_t start,
                                         std::int64_t end, int bucket_seconds);
    // The permanent full-history series at `bucket_seconds` (10800 or 43200).
    std::vector<PricePoint> fetch_full_price_history(const std::string& token_id, int bucket_seconds);

private:
    HttpClient http_;
};

}  // namespace polyarb
