// The Mini App side of the bot.
//
// The page has no server of its own. The bot puts the data into the link of a keyboard button,
// after "#", and the page sends back a list of changes as a message. A new link needs a new
// message, so after changes made in the chat the bot sends a short silent one and removes the
// previous.

#include "bot.hpp"

#include <algorithm>

#include "format.hpp"
#include "msk_time.hpp"

using nlohmann::json;

namespace {

constexpr int kFormat = 1;
// Telegram accepts at least 8000 characters.
constexpr std::size_t kMaxLink = 7000;
constexpr int kSubjects = 20;
// Several changes in a row lead to one message.
constexpr std::int64_t kRefreshDelay = 15;
constexpr std::size_t kMaxSubject = 40;
constexpr std::size_t kMaxTitle = 150;
constexpr std::int64_t kMaxDaysAhead = 400;

std::string refresh_key(std::int64_t user) { return "app_refresh:" + std::to_string(user); }
std::string message_key(std::int64_t user) { return "app_message:" + std::to_string(user); }
std::string shown_key(std::int64_t user) { return "app_shown:" + std::to_string(user); }

std::string refresh_text(std::int64_t shown_version, std::int64_t version) {
    if (shown_version == 0) {
        return "Появилась кнопка «Календарь» под полем ввода. Там весь месяц на одном экране, и можно "
               "сразу добавить или отметить несколько дедлайнов.";
    }
    if (shown_version < version) {
        return "В «Календаре» появилась кнопка «Сводка»: там можно поменять время или выключить "
               "сводку на срок.";
    }
    return "Календарь обновлён.";
}

// Numbers come from outside: everything of a wrong type is replaced.
std::int64_t integer(const json& object, const char* key, std::int64_t fallback) {
    const auto it = object.find(key);
    return it != object.end() && it->is_number_integer() ? it->get<std::int64_t>() : fallback;
}

std::string text(const json& object, const char* key, std::size_t limit) {
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? clean_text(it->get<std::string>(), limit) : "";
}

json list(const json& object, const char* key) {
    const auto it = object.find(key);
    return it != object.end() && it->is_array() ? *it : json::array();
}

// The user first, then the others in the order of the list: the bits of "who" in the page.
std::vector<std::int64_t> by_bits(const std::vector<std::int64_t>& users, std::int64_t user) {
    std::vector<std::int64_t> result{user};
    std::copy_if(users.begin(), users.end(), std::back_inserter(result),
                 [&](std::int64_t id) { return id != user; });
    return result;
}

}  // namespace

std::string Bot::app_link(std::int64_t user, std::int64_t now) {
    const auto people = by_bits(users_, user);
    json names = json::array();
    for (std::size_t i = 1; i < people.size(); ++i) names.push_back(store_.user(people[i]).name);
    json subjects = json::array();
    for (const auto& [id, subject] : store_.recent_subjects(user, kSubjects)) {
        subjects.push_back(subject);
    }

    auto items = store_.active_items(user, now);
    const auto given = store_.given_items(user, now);
    items.insert(items.end(), given.begin(), given.end());
    std::stable_sort(items.begin(), items.end(),
                     [](const Item& a, const Item& b) { return a.due_at < b.due_at; });

    json rows = json::array();
    std::size_t hidden = 0;
    // The rest of the data is small and has its own reserve.
    std::size_t size = app_url_.size() + 200 + subjects.dump().size() * 4 / 3;
    for (const auto& item : items) {
        int who = 0;
        for (std::size_t bit = 0; bit < people.size(); ++bit) {
            for (const auto& a : item.assignees) who |= (a.user == people[bit]) << bit;
        }
        json reminders = json::array();
        for (const auto& ping : store_.pings(item.id)) {
            if (ping.user == user && !ping.sent) reminders.push_back(ping.before);
        }
        const json row = json::array({item.id, static_cast<int>(item.kind), item.subject, item.title,
                                      msk::day_of(item.due_at),
                                      item.has_time ? msk::minute_of(item.due_at) : -1, who,
                                      reminders});
        size += (row.dump().size() + 1) * 4 / 3 + 1;
        if (hidden > 0 || size > kMaxLink) {
            ++hidden;
        } else {
            rows.push_back(row);
        }
    }
    const User own = store_.user(user);
    const auto pause = !own.paused ? kDigestOn : own.pause_open ? kDigestOff : own.pause_day;
    const json data = {{"v", kFormat},  {"t", now},  {"u", names},
                       {"s", subjects}, {"i", rows}, {"m", hidden},
                       {"g", {{"t", own.digest_minute}, {"p", pause}}}};
    return app_url_ + "#d=" + base64url(data.dump());
}

json Bot::app_keyboard(std::int64_t user, std::int64_t now) {
    const json button = {{"text", "Календарь"}, {"web_app", {{"url", app_link(user, now)}}}};
    return {{"keyboard", json::array({json::array({button})})},
            {"resize_keyboard", true},
            {"is_persistent", true}};
}

void Bot::app_changed(const std::vector<std::int64_t>& users, std::int64_t now) {
    if (app_url_.empty()) return;
    for (const auto user : users) {
        if (is_allowed(user)) store_.set_state(refresh_key(user), now + kRefreshDelay);
    }
}

void Bot::refresh_app_buttons(std::int64_t now) {
    for (const auto user : users_) {
        const auto time = store_.state(refresh_key(user));
        if (time == 0 || time > now) continue;
        Store::Transaction transaction(store_);
        store_.set_state(refresh_key(user), 0);
        if (!app_url_.empty()) {
            const auto message = refresh_text(store_.state(shown_key(user)), kAppVersion);
            store_.set_state(shown_key(user), kAppVersion);
            store_.enqueue("sendMessage",
                           {{"chat_id", user},
                            {"text", message},
                            {"disable_notification", true},
                            {"reply_markup", app_keyboard(user, now)}},
                           now, message_key(user));
        }
        transaction.commit();
    }
}

void Bot::on_sent(const Outgoing& request, const json& result, std::int64_t now) {
    Store::Transaction transaction(store_);
    store_.drop_outgoing(request.id);
    if (request.key.starts_with("app_message:") && result.is_object()) {
        const auto user = request.params.at("chat_id").get<std::int64_t>();
        forget_app_message(user, now);
        store_.set_state(message_key(user), integer(result, "message_id", 0));
    }
    transaction.commit();
}

// The short message has done its job as soon as there is a newer button.
void Bot::forget_app_message(std::int64_t user, std::int64_t now) {
    if (const auto message = store_.state(message_key(user))) {
        store_.enqueue("deleteMessage", {{"chat_id", user}, {"message_id", message}}, now);
        store_.set_state(message_key(user), 0);
    }
}

std::string Bot::save_from_app(Context& c, const json& change, bool is_new, Item& item) {
    if (!change.is_object()) return "Непонятный дедлайн.";
    const auto kind = integer(change, "k", -1);
    const auto day = integer(change, "d", 0);
    const auto minute = integer(change, "m", -1);
    const auto who = integer(change, "w", 0);
    const auto people = by_bits(users_, c.user);
    const std::int64_t today = msk::day_of(c.now);

    item.id = is_new ? 0 : integer(change, "id", -1);
    item.subject = text(change, "s", kMaxSubject);
    item.title = text(change, "n", kMaxTitle);
    if (item.subject.empty()) return "Не указан предмет.";
    if (kind < 0 || kind > 2 || minute < -1 || minute >= 24 * 60 || day < today - kMaxDaysAhead ||
        day > today + kMaxDaysAhead || who < 1 || who >= (std::int64_t{1} << people.size())) {
        return "Непонятный дедлайн.";
    }
    item.kind = static_cast<Kind>(kind);
    item.has_time = minute >= 0;
    item.due_at = item.has_time ? msk::to_utc(day, static_cast<int>(minute)) : msk::to_utc(day + 1, 0) - 1;
    for (std::size_t bit = 0; bit < people.size(); ++bit) {
        if (who >> bit & 1) item.assignees.push_back({people[bit], false});
    }

    Saved result{};
    const auto problem = save_item(item, c.user, c.now, result);
    if (!problem.empty()) return problem;

    // The page sends the full set of the user's own reminders.
    if ((who & 1) && change.contains("p")) {
        const json wanted = list(change, "p");
        for (const int before : ping_choices(item.has_time)) {
            const auto at = ping_time(item, before);
            if (at <= c.now) continue;
            if (std::find(wanted.begin(), wanted.end(), json(before)) != wanted.end()) {
                store_.save_ping({item.id, c.user, before, at, false});
            } else {
                store_.drop_ping(item.id, c.user, before);
            }
        }
    }
    return "";
}

void Bot::on_app_data(Context& c, const std::string& data) {
    const json changes = json::parse(data, nullptr, false);
    const std::int64_t today = msk::day_of(c.now);
    std::string added, changed, done, deleted, digest, failed;
    const auto line = [&](std::string& section, const Item& item) {
        section += "\n• " + due_short(item, today) + "  " + item_name(item);
    };

    if (!changes.is_object() || integer(changes, "v", 0) != kFormat) {
        failed = "\n• Страница устарела. Закрой её и открой снова.";
    } else {
        for (const bool is_new : {true, false}) {
            for (const auto& change : list(changes, is_new ? "add" : "edit")) {
                Item item;
                const auto problem = save_from_app(c, change, is_new, item);
                if (problem.empty()) {
                    line(is_new ? added : changed, item);
                } else {
                    failed += "\n• " + (item.subject.empty() ? "" : item.subject + ": ") + problem;
                }
            }
        }
        if (changes.contains("g")) {
            const json& settings = changes.at("g");
            const bool good = settings.is_object() &&
                              set_digest(c.user, integer(settings, "t", -1), integer(settings, "p", -2), c.now);
            if (good) {
                digest = "\n• " + digest_status(store_.user(c.user));
            } else {
                failed += "\n• Непонятные настройки сводки.";
            }
        }
        for (const char* action : {"done", "del"}) {
            const bool is_done = std::string_view(action) == "done";
            for (const auto& id : list(changes, action)) {
                const auto item = store_.item(id.is_number_integer() ? id.get<std::int64_t>() : 0);
                const auto has = [&](const Assignee& a) { return a.user == c.user; };
                const bool assigned =
                    item && std::any_of(item->assignees.begin(), item->assignees.end(), has);
                if (is_done ? !assigned : !(assigned || (item && item->creator == c.user))) {
                    failed += "\n• Одного из дедлайнов уже нет.";
                } else if (is_done) {
                    store_.set_done(item->id, c.user, true, c.now);
                    app_changed(users_, c.now);
                    line(done, *item);
                } else {
                    delete_item(*item, c.user, c.now);
                    line(deleted, *item);
                }
            }
        }
    }

    std::string message;
    const std::pair<const char*, const std::string*> sections[] = {{"Добавлено", &added},
                                                                   {"Изменено", &changed},
                                                                   {"Готово", &done},
                                                                   {"Удалено", &deleted},
                                                                   {"Настройки", &digest},
                                                                   {"Не получилось", &failed}};
    for (const auto& [title, lines] : sections) {
        if (lines->empty()) continue;
        message += (message.empty() ? "" : "\n\n") + std::string(title) + *lines;
    }
    if (message.empty()) message = "Изменений нет.";
    if (utf16_length(message) > kMaxMessage) {
        // clean_text would join the lines, so whole lines are dropped from the end.
        while (utf16_length(message) > kMaxMessage) message.erase(message.rfind('\n'));
        message += "\n…";
    }

    // This message brings the new button itself.
    store_.set_state(refresh_key(c.user), 0);
    store_.set_state(shown_key(c.user), kAppVersion);
    forget_app_message(c.user, c.now);
    json request = {{"chat_id", c.user}, {"text", message}};
    if (!app_url_.empty()) request["reply_markup"] = app_keyboard(c.user, c.now);
    store_.enqueue("sendMessage", request, c.now);
}
