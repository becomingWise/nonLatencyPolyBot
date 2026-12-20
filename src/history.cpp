#include "polyarb/history.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

namespace polyarb {

namespace fs = std::filesystem;
using nlohmann::json;

namespace {

double dbl(const json& j, const char* k) {
    auto it = j.find(k);
    if (it == j.end() || it->is_null()) return 0;
    if (it->is_number()) return it->get<double>();
    if (it->is_string()) try { return std::stod(it->get<std::string>()); } catch (...) {}
    return 0;
}

std::string s(const json& j, const char* k) {
    auto it = j.find(k);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : std::string{};
}

// Returns the data array and the next cursor; throws if the body is an error.
std::pair<const json*, std::optional<std::string>> envelope(const json& body, const char* what) {
    if (!body.is_object()) throw std::runtime_error(std::string(what) + ": expected a JSON object");
    if (auto e = body.find("error"); e != body.end())
        throw std::runtime_error(std::string(what) + ": " + e->dump());
    auto d = body.find("data");
    if (d == body.end() || !d->is_array()) throw std::runtime_error(std::string(what) + ": no data array");
    std::optional<std::string> next;
    if (auto p = body.find("pagination"); p != body.end() && p->is_object()) {
        auto c = p->find("next_cursor");
        if (c != p->end() && c->is_string() && !c->get<std::string>().empty()) next = c->get<std::string>();
    }
    return {&*d, next};
}

std::vector<std::string> split(const std::string& line) {
    std::vector<std::string> out;
    std::stringstream ss(line);
    for (std::string f; std::getline(ss, f, ',');) out.push_back(f);
    if (!line.empty() && line.back() == ',') out.emplace_back();
    return out;
}

template <class T>
T parse_num(const std::string& f) {
    T v{};
    std::from_chars(f.data(), f.data() + f.size(), v);
    return v;
}

void write_atomically(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::trunc);
        if (!f) throw std::runtime_error("cannot write " + tmp.string());
        f << content;
    }
    fs::rename(tmp, p);  // a crash mid-write never leaves a half-written cache file
}

}  // namespace

std::string Trade::key() const {
    return std::format("{}|{}|{}|{}|{:.6f}|{:.6f}|{}", tx_hash, token_id, wallet, side, price, size, ts);
}

std::optional<std::string> parse_trades_page(const std::string& body, std::vector<Trade>& out) {
    const json j = json::parse(body);
    auto [data, next] = envelope(j, "trades");
    for (const auto& r : *data) {
        Trade t;
        t.ts = static_cast<std::int64_t>(dbl(r, "timestamp"));
        t.token_id = s(r, "token_id");
        t.side = s(r, "side") == "SELL" ? 'S' : 'B';
        t.price = dbl(r, "price");
        t.size = dbl(r, "size");
        t.outcome_index = static_cast<int>(dbl(r, "outcome_index"));
        t.tx_hash = s(r, "transaction_hash");
        t.wallet = s(r, "proxy_wallet");
        out.push_back(std::move(t));
    }
    return next;
}

std::optional<std::string> parse_prices_page(const std::string& body, std::vector<PricePoint>& out) {
    const json j = json::parse(body);
    auto [data, next] = envelope(j, "prices-history");
    for (const auto& r : *data)
        out.push_back({static_cast<std::int64_t>(dbl(r, "timestamp")), dbl(r, "price"),
                       static_cast<std::int32_t>(dbl(r, "resolution_seconds"))});
    return next;
}

std::size_t merge_trades(std::vector<Trade>& existing, std::vector<Trade> incoming) {
    std::unordered_set<std::string> seen;
    seen.reserve(existing.size() + incoming.size());
    for (const auto& t : existing) seen.insert(t.key());
    std::size_t added = 0;
    for (auto& t : incoming)
        if (seen.insert(t.key()).second) {
            existing.push_back(std::move(t));
            ++added;
        }
    std::stable_sort(existing.begin(), existing.end(),
                     [](const Trade& a, const Trade& b) { return a.ts < b.ts; });
    return added;
}

std::size_t merge_prices(std::vector<PricePoint>& existing, std::vector<PricePoint> incoming) {
    const std::size_t before = existing.size();
    existing.insert(existing.end(), incoming.begin(), incoming.end());
    // Finest resolution first within a timestamp (0 = unknown sorts last), then keep the first.
    auto fine = [](std::int32_t r) { return r > 0 ? r : INT32_MAX; };
    std::stable_sort(existing.begin(), existing.end(), [&](const PricePoint& a, const PricePoint& b) {
        return a.ts != b.ts ? a.ts < b.ts : fine(a.resolution) < fine(b.resolution);
    });
    existing.erase(std::unique(existing.begin(), existing.end(),
                               [](const PricePoint& a, const PricePoint& b) { return a.ts == b.ts; }),
                   existing.end());
    return existing.size() > before ? existing.size() - before : 0;
}

std::vector<Trade> load_trades_csv(const fs::path& p) {
    std::vector<Trade> out;
    std::ifstream f(p);
    std::string line;
    if (!f || !std::getline(f, line)) return out;  // header
    while (std::getline(f, line)) {
        auto c = split(line);
        if (c.size() < 8) continue;
        out.push_back({parse_num<std::int64_t>(c[0]), c[1], c[2].empty() ? 'B' : c[2][0],
                       std::stod(c[3]), std::stod(c[4]), parse_num<int>(c[5]), c[6], c[7]});
    }
    return out;
}

void save_trades_csv(const fs::path& p, const std::vector<Trade>& trades) {
    std::string out = "ts,token_id,side,price,size,outcome_index,tx_hash,wallet\n";
    for (const auto& t : trades)
        out += std::format("{},{},{},{},{},{},{},{}\n", t.ts, t.token_id, t.side, t.price, t.size,
                           t.outcome_index, t.tx_hash, t.wallet);
    write_atomically(p, out);
}

std::vector<PricePoint> load_prices_csv(const fs::path& p) {
    std::vector<PricePoint> out;
    std::ifstream f(p);
    std::string line;
    if (!f || !std::getline(f, line)) return out;
    while (std::getline(f, line)) {
        auto c = split(line);
        if (c.size() < 3) continue;
        out.push_back({parse_num<std::int64_t>(c[0]), std::stod(c[1]), parse_num<std::int32_t>(c[2])});
    }
    return out;
}

void save_prices_csv(const fs::path& p, const std::vector<PricePoint>& points) {
    std::string out = "ts,price,resolution_seconds\n";
    for (const auto& x : points) out += std::format("{},{},{}\n", x.ts, x.price, x.resolution);
    write_atomically(p, out);
}

}  // namespace polyarb
