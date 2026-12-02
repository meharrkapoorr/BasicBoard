#pragma once

#include <atomic>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace board {
struct Message {
    std::string sender, preview, url;
    std::time_t timestamp = 0;
};

struct Inbox {
    std::string provider;
    std::optional<int> unread;
    std::vector<Message> messages;
};

class NotificationProvider {
public:
    virtual ~NotificationProvider() = default;
    virtual Inbox fetch(const std::atomic_bool& stop) = 0;
};

inline constexpr std::string_view instagram_direct = "https://www.instagram.com/direct/inbox/";

class Instagram final : public NotificationProvider {
public:
    Instagram(std::string device, bool previews);
    Inbox fetch(const std::atomic_bool& stop) override;
    static bool supported();

private:
    std::string device_;
    bool previews_;
};

bool valid_kde_path_component(std::string_view value);
std::string instagram_summary(std::size_t count);
}
