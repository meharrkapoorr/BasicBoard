#pragma once
#include "config.h"
#include <nlohmann/json_fwd.hpp>
#include <atomic>
#include <vector>

namespace board {
struct SearchResult { std::string title, domain, description, url; };
struct HttpResponse { long status; std::string body; };
HttpResponse http(std::string_view url, const std::vector<std::string>& headers,
    const std::atomic_bool& stop, const std::string* post = nullptr, long timeout_seconds = 8);
nlohmann::json response_json(const HttpResponse& response, std::string_view service);
std::string url_encode(std::string_view input);
std::string url_decode(std::string_view input);
std::string google_search_url(std::string_view query);

class SearchProvider {
public:
    virtual ~SearchProvider() = default;
    virtual std::vector<SearchResult> search(std::string_view query, const std::atomic_bool& stop) const = 0;
};
std::vector<SearchResult> parse_search(std::string_view provider, const nlohmann::json& json);
std::vector<SearchResult> search_web(const Config& config, std::string_view query, const std::atomic_bool& stop);
}
