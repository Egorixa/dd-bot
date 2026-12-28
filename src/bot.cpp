#include "bot.hpp"

#include <algorithm>

Outcome handle_update(const nlohmann::json& update, const std::vector<std::int64_t>& allowed_ids) {
    const auto message = update.find("message");
    if (message == update.end() || !message->contains("from")) return {};

    // Private chats only: the bot has nothing to say in groups.
    const auto& chat = message->at("chat");
    if (chat.at("type").get<std::string>() != "private") return {};

    const auto sender = message->at("from").at("id").get<std::int64_t>();
    if (std::find(allowed_ids.begin(), allowed_ids.end(), sender) == allowed_ids.end()) {
        return {.reply = std::nullopt, .stranger = sender};
    }

    return {.reply = Reply{chat.at("id").get<std::int64_t>(),
                           "Я на связи. Дедлайны появятся в следующей версии."},
            .stranger = std::nullopt};
}
