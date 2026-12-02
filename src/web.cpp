#include "web.h"
#include "platform.h"

#include <charconv>
#include <curl/curl.h>
#include <memory>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace board {
using nlohmann::json;
namespace {
constexpr std::size_t response_limit = 4 * 1024 * 1024;
constexpr char hex[] = "0123456789ABCDEF";
struct CurlGlobal {
    CurlGlobal() {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) throw std::runtime_error("could not start libcurl");
    }
    ~CurlGlobal() { curl_global_cleanup(); }
};
std::size_t receive(char* data, std::size_t size, std::size_t count, void* user) {
    auto& output = *static_cast<std::string*>(user);
    if (size && count > (response_limit - output.size()) / size) return 0;
    const auto n = size * count;
    try { output.append(data, n); } catch (...) { return 0; }
    return n;
}
int check_stop(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic_bool*>(user)->load() ? 1 : 0;
}

std::string string_field(const json& item, std::string_view key) {
    if (!item.is_object()) return {};
    const auto it = item.find(std::string(key));
    return it != item.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
std::string domain_of(std::string_view url) {
    auto site = url.substr(url.find("://") + 3);
    return std::string(site.substr(0, site.find_first_of("/?#")));
}
class Brave final : public SearchProvider {
public:
    explicit Brave(std::string key) : key_(std::move(key)) {}
    std::vector<SearchResult> search(std::string_view query, const std::atomic_bool& stop) const override {
        const auto result = http("https://api.search.brave.com/res/v1/web/search?count=10&text_decorations=false&q=" +
            url_encode(query), {"Accept: application/json", "X-Subscription-Token: " + key_}, stop);
        return parse_search("brave", response_json(result, "Brave Search"));
    }
private:
    std::string key_;
};
class GoogleSearch final : public SearchProvider {
public:
    GoogleSearch(std::string key, std::string engine) : key_(std::move(key)), engine_(std::move(engine)) {}
    std::vector<SearchResult> search(std::string_view query, const std::atomic_bool& stop) const override {
        const auto result = http("https://customsearch.googleapis.com/customsearch/v1?key=" + url_encode(key_) +
            "&cx=" + url_encode(engine_) + "&q=" + url_encode(query), {}, stop);
        return parse_search("google", response_json(result, "Google Custom Search"));
    }
private:
    std::string key_, engine_;
};
}

HttpResponse http(std::string_view url, const std::vector<std::string>& fields, const std::atomic_bool& stop,
                  const std::string* post, long timeout_seconds) {
    static CurlGlobal global;
    if (!url.starts_with("https://")) throw std::runtime_error("HTTP client requires HTTPS");
    using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
    Curl curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) throw std::runtime_error("could not create HTTP request");
    std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(nullptr, curl_slist_free_all);
    for (const auto& field : fields) {
        if (field.find_first_of("\r\n") != field.npos) throw std::runtime_error("invalid HTTP header");
        auto* list = curl_slist_append(headers.get(), field.c_str());
        if (!list) throw std::runtime_error("could not add HTTP header");
        headers.release();
        headers.reset(list);
    }
    HttpResponse response{};
    const std::string address(url);
    curl_easy_setopt(curl.get(), CURLOPT_URL, address.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "BasicBoard/0.1");
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, timeout_seconds);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 4L);
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, &receive);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response.body);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, &check_stop);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &stop);
    if (post) {
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(post->size()));
        curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, post->data());
    }
    if (stop.load()) throw std::runtime_error("request cancelled");
    const auto rc = curl_easy_perform(curl.get());
    if (rc != CURLE_OK) throw std::runtime_error("network request failed: " + std::string(curl_easy_strerror(rc)));
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &response.status);
    return response;
}
json response_json(const HttpResponse& response, std::string_view service) {
    if (response.status < 200 || response.status >= 300)
        throw std::runtime_error(std::string(service) + " returned HTTP " + std::to_string(response.status));
    const auto data = json::parse(response.body, nullptr, false);
    if (!data.is_object()) throw std::runtime_error(std::string(service) + " returned invalid JSON");
    return data;
}

std::string url_encode(std::string_view input) {
    std::string out;
    for (const unsigned char ch : input) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') out += static_cast<char>(ch);
        else { out += '%'; out += hex[ch >> 4]; out += hex[ch & 15]; }
    }
    return out;
}
std::string url_decode(std::string_view input) {
    std::string out;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char ch = input[i];
        if (ch == '%') {
            if (i + 2 >= input.size()) throw std::runtime_error("bad URL encoding");
            unsigned int value = 0;
            const auto* first = input.data() + i + 1;
            const auto [end, error] = std::from_chars(first, first + 2, value, 16);
            if (error != std::errc{} || end != first + 2) throw std::runtime_error("bad URL encoding");
            out += static_cast<char>(value);
            i += 2;
        } else {
            out += ch == '+' ? ' ' : ch;
        }
    }
    return out;
}
std::string google_search_url(std::string_view query) {
    return "https://www.google.com/search?q=" + url_encode(query);
}
std::vector<SearchResult> parse_search(std::string_view provider, const json& data) {
    if (!data.is_object()) throw std::runtime_error("invalid search response");
    const json* items = nullptr;
    if (provider == "brave") {
        const auto web = data.find("web");
        if (web != data.end()) {
            if (!web->is_object() || !web->contains("results")) throw std::runtime_error("invalid Brave search response");
            items = &web->at("results");
        }
    } else if (provider == "google") {
        const auto found = data.find("items");
        if (found != data.end()) items = &*found;
    } else {
        throw std::runtime_error("unknown search provider");
    }
    if (!items) return {};
    if (!items->is_array()) throw std::runtime_error("invalid search results");
    std::vector<SearchResult> results;
    for (const auto& item : *items) {
        auto url = string_field(item, provider == "brave" ? "url" : "link");
        if (!valid_web_url(url)) continue;
        auto title = display_text(string_field(item, "title"));
        const auto domain = domain_of(url);
        if (trim(title).empty()) title = domain;
        results.push_back({std::move(title), domain,
            display_text(string_field(item, provider == "brave" ? "description" : "snippet")), std::move(url)});
        if (results.size() == 10) break;
    }
    return results;
}
std::vector<SearchResult> search_web(const Config& config, std::string_view query, const std::atomic_bool& stop) {
    if (config.search == "brave") {
        auto key = secret_read("brave");
        if (key.empty()) throw std::runtime_error("missing Brave key. Run basicboard --set-secret brave");
        return Brave(std::move(key)).search(query, stop);
    }
    if (config.search == "google") {
        auto key = secret_read("google-key");
        if (key.empty() || config.google_engine.empty()) throw std::runtime_error("Google search needs a key and engine ID");
        return GoogleSearch(std::move(key), config.google_engine).search(query, stop);
    }
    throw std::runtime_error("no terminal search provider configured");
}
}
