#include "google.h"
#include "platform.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace board {
using nlohmann::json;
namespace {
constexpr std::string_view token_url = "https://oauth2.googleapis.com/token";
constexpr std::string_view gmail_url = "https://gmail.googleapis.com/gmail/v1/users/me";
auto form(const std::vector<std::pair<std::string_view, std::string>>& values) {
    std::string output;
    for (const auto& [key, value] : values) {
        if (!output.empty()) output += '&';
        output += std::string(key) + '=' + url_encode(value);
    }
    return output;
}
auto service_name(GoogleService service) {
    return service == GoogleService::calendar ? "calendar" : "gmail";
}
auto scope(GoogleService service) {
    return service == GoogleService::calendar ? "https://www.googleapis.com/auth/calendar.events.readonly"
                                               : "https://www.googleapis.com/auth/gmail.metadata";
}
std::string base64url(const unsigned char* data, int size) {
    std::string encoded(static_cast<std::size_t>(4 * ((size + 2) / 3) + 1), '\0');
    const int n = EVP_EncodeBlock(reinterpret_cast<unsigned char*>(encoded.data()), data, size);
    encoded.resize(static_cast<std::size_t>(n));
    std::replace(encoded.begin(), encoded.end(), '+', '-');
    std::replace(encoded.begin(), encoded.end(), '/', '_');
    while (encoded.ends_with('=')) encoded.pop_back();
    return encoded;
}
std::string random_token() {
    std::array<unsigned char, 32> bytes{};
    if (RAND_bytes(bytes.data(), static_cast<int>(bytes.size())) != 1)
        throw std::runtime_error("could not generate OAuth security parameters");
    return base64url(bytes.data(), static_cast<int>(bytes.size()));
}
std::string digest(std::string_view text) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> hash{};
    if (!SHA256(reinterpret_cast<const unsigned char*>(text.data()), text.size(), hash.data()))
        throw std::runtime_error("could not calculate OAuth challenge");
    return base64url(hash.data(), static_cast<int>(hash.size()));
}

#ifdef _WIN32
using Socket = SOCKET;
using SocketLength = int;
constexpr Socket bad_socket = INVALID_SOCKET;
void close_socket(Socket fd) { closesocket(fd); }
struct Winsock {
    Winsock() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) throw std::runtime_error("could not initialize Winsock");
    }
    ~Winsock() { WSACleanup(); }
};
#else
using Socket = int;
using SocketLength = socklen_t;
constexpr Socket bad_socket = -1;
void close_socket(Socket fd) { close(fd); }
#endif

class LocalSocket {
public:
    explicit LocalSocket(Socket value) : fd(value) {
#ifndef _WIN32
        if (value != bad_socket) fcntl(value, F_SETFD, FD_CLOEXEC);
#endif
#ifdef SO_NOSIGPIPE
        int yes = 1;
        if (value != bad_socket) setsockopt(value, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
    }
    ~LocalSocket() { if (fd != bad_socket) close_socket(fd); }
    LocalSocket(const LocalSocket&) = delete;
    LocalSocket& operator=(const LocalSocket&) = delete;
    Socket fd;
};

bool readable(Socket fd, decltype(timeval{}.tv_usec) microseconds) {
#ifndef _WIN32
    if (fd < 0 || fd >= FD_SETSIZE) return false;
#endif
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    timeval timeout{0, microseconds};
#ifdef _WIN32
    const int maxfd = 0;
#else
    const int maxfd = fd + 1;
#endif
    return select(maxfd, &set, nullptr, nullptr, &timeout) > 0;
}

class Loopback {
public:
    Loopback() : listener_(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) {
        if (listener_.fd == bad_socket) throw std::runtime_error("could not create OAuth loopback socket");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        SocketLength size = sizeof address;
        if (bind(listener_.fd, reinterpret_cast<sockaddr*>(&address), size) ||
            listen(listener_.fd, 4) ||
            getsockname(listener_.fd, reinterpret_cast<sockaddr*>(&address), &size))
            throw std::runtime_error("could not listen for the local OAuth callback");
        uri = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
    }
    std::string uri;

    std::string code(std::string_view state, const std::atomic_bool& stop) const {
        using namespace std::chrono;
        const auto expires = steady_clock::now() + minutes(2);
        while (!stop.load() && steady_clock::now() < expires) {
            if (!readable(listener_.fd, 200000)) continue;
            const LocalSocket client(accept(listener_.fd, nullptr, nullptr));
            if (client.fd == bad_socket) continue;
            const auto line = request_line(client.fd, stop);
            constexpr std::string_view prefix = "GET /?";
            const auto space = line.find(' ', prefix.size());
            if (!line.starts_with(prefix) || space == line.npos) {
                reply(client.fd, false);
                continue;
            }
            std::map<std::string, std::string> fields;
            try {
                std::string_view args(line.data() + prefix.size(), space - prefix.size());
                while (!args.empty()) {
                    const auto next = args.find('&');
                    const auto item = args.substr(0, next);
                    const auto equal = item.find('=');
                    if (equal != item.npos)
                        fields.emplace(url_decode(item.substr(0, equal)), url_decode(item.substr(equal + 1)));
                    if (next == args.npos) break;
                    args.remove_prefix(next + 1);
                }
            } catch (const std::runtime_error&) {
                reply(client.fd, false);
                continue;
            }
            if (fields["state"] != state) {
                reply(client.fd, false);
                continue;
            }
            const auto& received = fields["code"];
            reply(client.fd, !received.empty());
            if (received.empty()) throw std::runtime_error("Google authorization was declined");
            return received;
        }
        throw std::runtime_error(stop.load() ? "authorization cancelled" : "authorization timed out");
    }

private:
#ifdef _WIN32
    Winsock winsock_;
#endif
    LocalSocket listener_;
    static std::string request_line(Socket client, const std::atomic_bool& stop) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        std::string request;
        while (!stop.load() && std::chrono::steady_clock::now() < until && request.size() < 8192) {
            if (!readable(client, 100000)) continue;
            std::array<char, 1024> bytes{};
            const auto n = recv(client, bytes.data(), static_cast<int>(bytes.size()), 0);
            if (n <= 0) break;
            request.append(bytes.data(), static_cast<std::size_t>(n));
            const auto end = request.find("\r\n");
            if (end != request.npos) return request.substr(0, end);
        }
        return {};
    }
    static void reply(Socket client, bool ok) {
        const std::string body = ok ? "Authorization received. Return to Basic Board to check the result."
                                    : "Authorization callback could not be accepted.";
        const auto response = std::string(ok ? "HTTP/1.1 200 OK" : "HTTP/1.1 400 Bad Request") +
            "\r\nContent-Type: text/plain; charset=utf-8\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
            std::to_string(body.size()) + "\r\n\r\n" + body;
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        send(client, response.data(), static_cast<int>(response.size()), flags);
    }
};
json token_request(const std::vector<std::pair<std::string_view, std::string>>& fields, const std::atomic_bool& stop) {
    const auto payload = form(fields);
    const auto response = http(token_url, {"Content-Type: application/x-www-form-urlencoded"}, stop, &payload);
    if (response.status == 400) {
        const auto error = json::parse(response.body, nullptr, false);
        if (error.is_object() && error.contains("error") && error["error"] == "invalid_grant")
            throw std::runtime_error("Google consent expired or was revoked. Run auth again");
    }
    return response_json(response, "Google OAuth");
}
const json& array_field(const json& data, const char* name) {
    static const auto empty = json::array();
    const auto it = data.find(name);
    if (it == data.end()) return empty;
    if (!it->is_array()) throw std::runtime_error("Google returned an invalid collection");
    return *it;
}
Stamp event_time(const json& data, bool all_day) {
    return all_day ? at(parse_day(data.at("date").get<std::string>()))
                   : parse_rfc3339(data.at("dateTime").get<std::string>());
}
std::string lower(std::string word) {
    for (auto& ch : word) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    return word;
}
}

Google::Google(Config config, Paths paths) : config_(std::move(config)), paths_(std::move(paths)) {}
bool Google::configured() const { return !config_.google_client.empty(); }
std::string Google::secret_name(GoogleService service) const {
    return std::string(service_name(service)) + "-refresh-" + digest(config_.google_client).substr(0, 20);
}
bool Google::connected(GoogleService service) const { return configured() && !secret_read(secret_name(service)).empty(); }

void Google::authorize(GoogleService service, const std::atomic_bool& stop) {
    if (!configured()) throw std::runtime_error("set google.client_id first");
    const auto client_secret = secret_read("google-client-secret");
    if (client_secret.empty()) throw std::runtime_error("store the desktop client secret with --set-secret google-client-secret");
    Loopback server;
    const auto state = random_token(), verifier = random_token();
    const auto url = "https://accounts.google.com/o/oauth2/v2/auth?" + form({
        {"client_id", config_.google_client}, {"redirect_uri", server.uri}, {"response_type", "code"},
        {"scope", scope(service)}, {"state", state}, {"code_challenge", digest(verifier)},
        {"code_challenge_method", "S256"}, {"access_type", "offline"}, {"prompt", "consent"}});
    if (!open_url(config_, paths_, url, false)) throw std::runtime_error("could not open a browser for Google consent");
    const auto code = server.code(state, stop);
    const auto token = token_request({{"client_id", config_.google_client}, {"client_secret", client_secret},
        {"redirect_uri", server.uri}, {"code_verifier", verifier}, {"code", code},
        {"grant_type", "authorization_code"}}, stop);
    const auto refresh = token.value("refresh_token", std::string{});
    if (refresh.empty()) throw std::runtime_error("Google did not issue an offline credential");
    secret_write(secret_name(service), refresh);
    access_.erase(service);
}

void Google::forget(GoogleService service) {
    if (!configured()) throw std::runtime_error("set google.client_id first");
    if (connected(service)) secret_delete(secret_name(service));
    access_.erase(service);
}

std::string Google::access_token(GoogleService service, const std::atomic_bool& stop) {
    const auto clock = std::chrono::steady_clock::now();
    if (const auto it = access_.find(service); it != access_.end() && it->second.expires > clock)
        return it->second.value;
    if (!configured()) throw std::runtime_error("set google.client_id first");
    const auto refresh = secret_read(secret_name(service));
    const auto client_secret = secret_read("google-client-secret");
    if (refresh.empty() || client_secret.empty())
        throw std::runtime_error(std::string("configure the Google client and run auth ") + service_name(service));
    const auto token = token_request({{"client_id", config_.google_client}, {"client_secret", client_secret},
        {"refresh_token", refresh}, {"grant_type", "refresh_token"}}, stop);
    const auto value = token.value("access_token", std::string{});
    if (value.empty()) throw std::runtime_error("Google did not issue an access token");
    const auto lifetime = std::clamp(token.value("expires_in", 0), 30, 3630) - 30;
    access_[service] = {value, clock + std::chrono::seconds(lifetime)};
    return value;
}

json Google::get(GoogleService service, const std::string& url, const std::atomic_bool& stop) {
    auto response = http(url, {"Authorization: Bearer " + access_token(service, stop)}, stop);
    if (response.status == 401) {
        access_.erase(service);
        response = http(url, {"Authorization: Bearer " + access_token(service, stop)}, stop);
    }
    return response_json(response, "Google");
}

std::vector<Event> parse_google_events(const json& data) {
    std::vector<Event> result;
    for (const auto& row : array_field(data, "items")) {
        if (row.value("status", std::string{}) == "cancelled") continue;
        const auto& start = row.at("start");
        const auto& end = row.at("end");
        Event e;
        e.all_day = start.contains("date");
        e.start = event_time(start, e.all_day);
        e.end = event_time(end, e.all_day);
        e.title = row.value("summary", std::string("(untitled)"));
        if (trim(e.title).empty()) e.title = "(untitled)";
        e.source = "google";
        e.uid = "google:" + row.at("id").get<std::string>();
        validate_event(e);
        result.push_back(std::move(e));
    }
    return result;
}
std::vector<Event> Google::calendar(Day first, Day end, const std::atomic_bool& stop) {
    const auto base = "https://www.googleapis.com/calendar/v3/calendars/primary/events?singleEvents=true&maxResults=250&timeMin=" +
        url_encode(utc_boundary(first)) + "&timeMax=" + url_encode(utc_boundary(end));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(40);
    std::vector<Event> result;
    std::string next;
    for (int page = 0; page < 12 && std::chrono::steady_clock::now() < deadline; ++page) {
        const auto data = get(GoogleService::calendar, base + (next.empty() ? "" : "&pageToken=" + url_encode(next)), stop);
        auto rows = parse_google_events(data);
        result.insert(result.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        next = data.value("nextPageToken", std::string{});
        if (next.empty()) return result;
    }
    throw std::runtime_error("Google Calendar exceeded the sync limit. The previous snapshot was kept");
}

Inbox Gmail::fetch(const std::atomic_bool& stop) {
    const auto base = std::string(gmail_url);
    const auto label = google_.get(GoogleService::gmail, base + "/labels/INBOX", stop);
    Inbox snapshot{"Gmail", label.at("threadsUnread").get<int>(), {}};
    if (*snapshot.unread == 0) return snapshot;
    if (*snapshot.unread < 0) throw std::runtime_error("Gmail returned an invalid unread count");
    const auto list = google_.get(GoogleService::gmail, base + "/threads?labelIds=INBOX&labelIds=UNREAD&maxResults=5", stop);
    for (const auto& entry : array_field(list, "threads")) {
        const auto id = url_encode(entry.at("id").get<std::string>());
        const auto thread = google_.get(GoogleService::gmail, base + "/threads/" + id +
            "?format=metadata&metadataHeaders=From" + (previews_ ? "&metadataHeaders=Subject" : ""), stop);
        Message message{"(unknown sender)", {}, "https://mail.google.com/mail/#inbox/" + id, 0};
        for (const auto& item : array_field(thread, "messages")) {
            const auto& labels = item.at("labelIds");
            if (std::find(labels.begin(), labels.end(), "UNREAD") == labels.end() ||
                std::find(labels.begin(), labels.end(), "INBOX") == labels.end()) continue;
            const auto stamp = item.at("internalDate").get<std::string>();
            std::int64_t milliseconds{};
            const auto [last, error] = std::from_chars(stamp.data(), stamp.data() + stamp.size(), milliseconds);
            if (error != std::errc{} || last != stamp.data() + stamp.size() ||
                !std::in_range<std::time_t>(milliseconds / 1000)) continue;
            const auto time = static_cast<std::time_t>(milliseconds / 1000);
            if (time < message.timestamp) continue;
            message.timestamp = time;
            message.sender = "(unknown sender)";
            message.preview.clear();
            for (const auto& heading : array_field(item.at("payload"), "headers")) {
                const auto key = lower(heading.value("name", std::string{}));
                if (key == "from") message.sender = display_text(heading.value("value", message.sender));
                if (key == "subject" && previews_) message.preview = display_text(heading.value("value", std::string{}));
            }
        }
        if (message.timestamp) snapshot.messages.push_back(std::move(message));
        if (snapshot.messages.size() >= 5) break;
    }
    std::sort(snapshot.messages.begin(), snapshot.messages.end(), [](const auto& a, const auto& b) {
        return a.timestamp > b.timestamp;
    });
    return snapshot;
}
}
