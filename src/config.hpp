#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

struct Config {
    std::string token;
    std::string api_base;
    std::string proxy;  // optional, used only when the direct route fails
    std::string db_path;
    std::string app_url;  // page of the Mini App, empty if it is not used
    std::vector<std::int64_t> allowed_ids;
};

// Returns the value of an environment variable, or nullptr if it is not set.
using GetEnv = std::function<const char*(const char*)>;

// Throws std::invalid_argument. The message never contains the values.
Config load_config(const GetEnv& get_env);

// Parses "123, 456". An empty string gives an empty list.
std::vector<std::int64_t> parse_ids(std::string_view text);
