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

    // app_url is the page of the Mini App. Without it the bot works in the chat only.
    Bot(Store& store, const std::vector<std::int64_t>& allowed_ids, std::int64_t now,
        std::string app_url = "");

    // Handles an update once, even if it is delivered again.
    Handled handle(const nlohmann::json& update, std::int64_t now);

    // Must be called for every request that Telegram has accepted. Removes it from the queue.
    void on_sent(const Outgoing& request, const nlohmann::json& result, std::int64_t now);

    // Must be called whenever Telegram answers. After a long break tells the users about it:
    // nobody else can, and Telegram drops undelivered messages after a day.
    void on_connection(std::int64_t now);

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
    void switch_digest_on(Context& c);
    void on_pause_button(Context& c, const Args& args);
    // pause: kDigestOn, kDigestOff (no end date) or the day when the digest comes back.
    // Returns false and changes nothing if the values make no sense.
    static constexpr std::int64_t kDigestOn = -1;
    static constexpr std::int64_t kDigestOff = 0;
    bool set_digest(std::int64_t user, std::int64_t minute, std::int64_t pause, std::int64_t now);
    std::string digest_status(const User& user) const;

    void start_add(Context& c);
    void start_edit(Context& c, const Item& item);
    void on_draft_button(Context& c, const Args& args);
    void on_draft_text(Context& c, Draft& draft, const std::string& text);
    void go(Context& c, Draft& draft, const std::string& step);
    void show_step(Context& c, const Draft& draft);
    void save(Context& c, Draft& draft);

    // Adds or, if it has an id, changes the item and tells the others.
    // Returns what is wrong, or "" and the stored item.
    enum class Saved { Added, Changed, Same };
    std::string save_item(Item& item, std::int64_t user, std::int64_t now, Saved& result);
    void delete_item(const Item& item, std::int64_t user, std::int64_t now);

    // The Mini App (bot_app.cpp). It gets the data in its link and sends back a list of changes.
    std::string app_link(std::int64_t user, std::int64_t now);
    nlohmann::json app_keyboard(std::int64_t user, std::int64_t now);
    void on_app_data(Context& c, const std::string& data);
    std::string save_from_app(Context& c, const nlohmann::json& change, bool is_new, Item& item);
    // Increased when the page needs something new in the link: everybody gets a new button then.
    static constexpr std::int64_t kAppVersion = 2;
    // The link in the button is out of date for these users.
    void app_changed(const std::vector<std::int64_t>& users, std::int64_t now);
    void refresh_app_buttons(std::int64_t now);
    void forget_app_message(std::int64_t user, std::int64_t now);

    // "Item" as it would be saved from the draft.
    Item item_from(const Draft& draft, std::int64_t user) const;
    std::string card(const Item& item, std::int64_t viewer, std::int64_t now);
    std::string assignees_text(const std::vector<Assignee>& assignees, std::int64_t viewer);
    void notify(std::int64_t user, const std::string& title, const Item& item, std::int64_t now,
                bool with_button);

    Store& store_;
    std::vector<std::int64_t> users_;
    std::string app_url_;
};
