#pragma once
#include "notifications.h"
#include "planner.h"
#include "web.h"
#include <map>

namespace board {
enum class GoogleService { calendar, gmail };
class Google {
public:
    Google(Config config, Paths paths);
    bool configured() const;
    bool connected(GoogleService service) const;
    void authorize(GoogleService service, const std::atomic_bool& stop);
    void forget(GoogleService service);
    std::vector<Event> calendar(Day first, Day end, const std::atomic_bool& stop);
    nlohmann::json get(GoogleService service, const std::string& url, const std::atomic_bool& stop);

private:
    struct Access {
        std::string value;
        std::chrono::steady_clock::time_point expires;
    };
    Config config_;
    Paths paths_;
    std::map<GoogleService, Access> access_;
    std::string secret_name(GoogleService service) const;
    std::string access_token(GoogleService service, const std::atomic_bool& stop);
};
class Gmail final : public NotificationProvider {
public:
    Gmail(Google& google, bool previews) : google_(google), previews_(previews) {}
    Inbox fetch(const std::atomic_bool& stop) override;

private:
    Google& google_;
    bool previews_;
};

std::vector<Event> parse_google_events(const nlohmann::json& data);
}
