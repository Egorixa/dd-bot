#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

struct Reply {
    std::int64_t chat_id;
    std::string text;
};

struct Outcome {
    std::optional<Reply> reply;
    std::optional<std::int64_t> stranger;  // id of a sender who is not on the list
};

// Decides what to do with one update. Does no I/O.
Outcome handle_update(const nlohmann::json& update, const std::vector<std::int64_t>& allowed_ids);
