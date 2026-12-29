#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "store.hpp"

// All the behaviour of the bot. Reads and changes the store only: requests to Telegram
// are put into the outgoing queue there, and the caller sends them.
class Bot {
public:
    struct Handled {
        std::optional<std::int64_t> stranger;  // id of a sender who is not on the list
        bool malformed = false;
    };

    Bot(Store& store, const std::vector<std::int64_t>& allowed_ids, std::int64_t now);

    // Handles an update once, even if it is delivered again.
    Handled handle(const nlohmann::json& update, std::int64_t now);

    // Queues the digests and reminders that are due.
    void tick(std::int64_t now);
    // Time until tick() has something to do.
    std::int64_t seconds_to_next_event(std::int64_t now);

private:
    void send_digests(std::int64_t now);
    void send_pings(std::int64_t now);

    // Where the user's action came from.
    struct Context {
        std::int64_t user = 0;
        std::int64_t now = 0;
        std::optional<std::int64_t> message;  // the message whose button was pressed
        std::string toast;                    // short answer shown over the chat
    };
    using Args = std::vector<std::string>;

    bool is_allowed(std::int64_t user) const;
    void on_text(Context& c, const std::string& text);
    void on_button(Context& c, const std::string& data);

    void send(std::int64_t user, const std::string& text, const nlohmann::json& keyboard,
              std::int64_t now, const std::string& key = "");
    // Replaces the message with the pressed button, or sends a new one.
    void show(Context& c, const std::string& text, const nlohmann::json& keyboard);

    void show_help(Context& c);
    void show_list(Context& c, const std::string& view, std::int64_t page);
    void show_item(Context& c, const Item& item, const std::string& view, std::int64_t page);
    void show_settings(Context& c);
    void show_pings(Context& c, const Item& item, const std::string& view, std::int64_t page);
    void toggle_ping(Context& c, const Item& item, int before);
    void move_pings(const Item& before, const Item& after, std::int64_t now);
    void on_item_button(Context& c, const Args& args);
    void on_digest_time(Context& c, int minute);
    void on_pause(Context& c, bool paused);

    void start_add(Context& c);
    void start_edit(Context& c, const Item& item);
    void on_draft_button(Context& c, const Args& args);
    void on_draft_text(Context& c, Draft& draft, const std::string& text);
    void go(Context& c, Draft& draft, const std::string& step);
    void show_step(Context& c, const Draft& draft);
    void save(Context& c, Draft& draft);

    // "Item" as it would be saved from the draft.
    Item item_from(const Draft& draft, std::int64_t user) const;
    std::string card(const Item& item, std::int64_t viewer, std::int64_t now);
    std::string assignees_text(const std::vector<Assignee>& assignees, std::int64_t viewer);
    void notify(std::int64_t user, const std::string& title, const Item& item, std::int64_t now,
                bool with_button);

    Store& store_;
    std::vector<std::int64_t> users_;
};
