#include "notifications.h"

#include "config.h"
#include "platform.h"

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace board {
bool valid_kde_path_component(std::string_view value) {
    return !value.empty() && value.size() <= 128 &&
        value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == value.npos;
}

Instagram::Instagram(std::string device, bool previews) : device_(std::move(device)), previews_(previews) {}

std::string instagram_summary(std::size_t count) {
    return "Instagram · " + std::to_string(count) + (count == 1 ? " mirrored alert" : " mirrored alerts");
}

bool Instagram::supported() {
#ifdef __linux__
    return true;
#else
    return false;
#endif
}

#ifdef __linux__
namespace {
using nlohmann::json;
constexpr auto device_interface = "org.kde.kdeconnect.device";
constexpr auto notifications_interface = "org.kde.kdeconnect.device.notifications";
constexpr auto notification_interface = "org.kde.kdeconnect.device.notifications.notification";

std::optional<json> kde_data(std::vector<std::string> args) {
    // Each call uses the session bus of the desktop that paired the device.
    args.insert(args.begin(), {"--user", "--json=short", "--auto-start=no",
        "--allow-interactive-authorization=no", "--no-pager", "--timeout=1s"});
    const auto output = busctl_output(std::move(args));
    if (!output) return std::nullopt;
    auto json_reply = json::parse(*output, nullptr, false);
    if (!json_reply.is_object() || !json_reply.contains("data"))
        throw std::runtime_error("KDE Connect returned invalid notification data");
    return std::move(json_reply["data"]);
}

std::optional<json> get_property(const std::string& path, const char* interface, const char* property) {
    return kde_data({"get-property", "org.kde.kdeconnect", path, interface, property});
}

std::optional<json> get_properties(const std::string& path, const char* interface) {
    auto reply = kde_data({"call", "org.kde.kdeconnect", path,
        "org.freedesktop.DBus.Properties", "GetAll", "s", interface});
    if (!reply) return std::nullopt;
    if (!reply->is_array() || reply->size() != 1 || !reply->front().is_object())
        throw std::runtime_error("KDE Connect returned invalid properties");
    return std::move(reply->front());
}

const json& field(const json& properties, const char* name) {
    static const json empty;
    const auto it = properties.find(name);
    if (it == properties.end() || !it->is_object()) return empty;
    const auto data = it->find("data");
    return data != it->end() ? *data : empty;
}

bool instagram_package(const json& key) {
    if (!key.is_string()) return false;
    const auto& value = key.get_ref<const std::string&>();
    // Android notification keys include the package as the second component.
    const auto start = value.find('|');
    if (start == value.npos) return false;
    const auto end = value.find('|', start + 1);
    return end != value.npos &&
        std::string_view(value).substr(start + 1, end - start - 1) == "com.instagram.android";
}

std::string visible_property(const json& props, const char* name) {
    const auto& value = field(props, name);
    if (!value.is_string()) return {};
    const auto& str = value.get_ref<const std::string&>();
    return trim(display_text(std::string_view(str).substr(0, 1024)));
}

bool newest_first(const std::string& a, const std::string& b) {
    // KDE Connect assigns decimal IDs in posting order.
    return a.size() != b.size() ? a.size() > b.size() : a > b;
}
}
#endif

Inbox Instagram::fetch(const std::atomic_bool& stop) {
#ifdef __linux__
    if (!valid_kde_path_component(device_)) throw std::runtime_error("set instagram.device to a paired KDE Connect device ID");
    const auto device = "/modules/kdeconnect/devices/" + device_;
    const auto device_properties = get_properties(device, device_interface);
    if (!device_properties || device_properties->empty())
        throw std::runtime_error("KDE Connect device unavailable · check pairing and the desktop session");
    if (field(*device_properties, "isPaired") != true)
        throw std::runtime_error("KDE Connect device is not paired");
    if (field(*device_properties, "isReachable") != true)
        throw std::runtime_error("KDE Connect phone is offline");

    const auto path = device + "/notifications";
    const auto list = kde_data({"call", "org.kde.kdeconnect", path, notifications_interface, "activeNotifications"});
    if (!list) throw std::runtime_error("enable notification sync in KDE Connect");
    if (!list->is_array() || list->size() != 1 || !list->front().is_array())
        throw std::runtime_error("KDE Connect returned an invalid notification list");

    std::vector<std::string> ids;
    for (const auto& entry : list->front()) {
        if (entry.is_string()) {
            auto id = entry.get<std::string>();
            if (valid_kde_path_component(id)) ids.push_back(std::move(id));
        }
    }
    std::sort(ids.begin(), ids.end(), newest_first);
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    if (ids.size() > 32) ids.resize(32);

    Inbox result{"Instagram", std::nullopt, {}};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (const auto& id : ids) {
        if (stop.load()) break;
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("KDE Connect notification refresh timed out");
        const auto item = path + "/" + id;
        const auto key = get_property(item, notification_interface, "internalId");
        if (!key || !instagram_package(*key)) continue;
        const auto properties = get_properties(item, notification_interface);
        // The phone might withdraw the alert between calls.
        if (!properties || !instagram_package(field(*properties, "internalId"))) continue;
        auto title = visible_property(*properties, "title");
        if (title.empty()) title = "Instagram";
        // KDE Connect's conversation text can contain markup intended for its QML UI.
        const char* preview_field = field(*properties, "isConversation") == true ? "ticker" : "text";
        auto preview = previews_ ? visible_property(*properties, preview_field) : std::string{};
        if (const auto prefix = title + ": "; preview.starts_with(prefix)) preview.erase(0, prefix.size());
        result.messages.push_back({std::move(title), std::move(preview), std::string(instagram_direct)});
        if (result.messages.size() == 5) break;
    }
    return result;
#else
    (void)stop;
    throw std::runtime_error("KDE Connect mirroring is available in the Linux build");
#endif
}
}
