#include "config.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>

namespace {

std::string_view trim(std::string_view s) {
    constexpr std::string_view spaces = " \t\r\n";
    const auto first = s.find_first_not_of(spaces);
    if (first == std::string_view::npos) return {};
    return s.substr(first, s.find_last_not_of(spaces) - first + 1);
}

std::string get(const GetEnv& get_env, const char* name) {
    const char* value = get_env(name);
    return value ? std::string(trim(value)) : std::string();
}

// The token becomes a part of the URL, so only its real alphabet is accepted.
bool looks_like_token(std::string_view s) {
    return s.find(':') != std::string_view::npos &&
           std::all_of(s.begin(), s.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                      (c >= 'A' && c <= 'Z') || c == ':' || c == '_' || c == '-';
           });
}

}  // namespace

std::vector<std::int64_t> parse_ids(std::string_view text) {
    std::vector<std::int64_t> ids;
    text = trim(text);
    while (!text.empty()) {
        const auto comma = text.find(',');
        const auto item = trim(text.substr(0, comma));
        std::int64_t id = 0;
        const auto [end, error] = std::from_chars(item.data(), item.data() + item.size(), id);
        if (error != std::errc() || end != item.data() + item.size() || id <= 0) {
            throw std::invalid_argument("DDBOT_ALLOWED_IDS must be a comma-separated list of ids");
        }
        ids.push_back(id);
        if (comma == std::string_view::npos) break;
        text.remove_prefix(comma + 1);
        if (trim(text).empty()) {
            throw std::invalid_argument("DDBOT_ALLOWED_IDS ends with a comma");
        }
    }
    return ids;
}

Config load_config(const GetEnv& get_env) {
    Config config;
    config.token = get(get_env, "DDBOT_TOKEN");
    if (config.token.empty()) throw std::invalid_argument("DDBOT_TOKEN is not set");
    if (!looks_like_token(config.token)) {
        throw std::invalid_argument("DDBOT_TOKEN does not look like a bot token");
    }
    config.api_base = get(get_env, "DDBOT_API_BASE");
    if (config.api_base.empty()) config.api_base = "https://api.telegram.org";
    config.proxy = get(get_env, "DDBOT_PROXY");
    config.db_path = get(get_env, "DDBOT_DB");
    if (config.db_path.empty()) {
        // Set by systemd, see StateDirectory in the service file.
        const auto directory = get(get_env, "STATE_DIRECTORY");
        config.db_path = directory.empty() ? "ddbot.db" : directory + "/ddbot.db";
    }
    config.app_url = get(get_env, "DDBOT_APP_URL");
    if (!config.app_url.empty() && !config.app_url.starts_with("https://")) {
        throw std::invalid_argument("DDBOT_APP_URL must start with https://");
    }
    config.allowed_ids = parse_ids(get(get_env, "DDBOT_ALLOWED_IDS"));
    return config;
}
