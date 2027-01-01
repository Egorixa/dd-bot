#include "bot.hpp"

#include <algorithm>
#include <charconv>
#include <iterator>

#include "format.hpp"
#include "msk_time.hpp"

using nlohmann::json;

namespace {

constexpr int kDefaultDigest = 8 * 60;
constexpr int kLatestDigest = 22 * 60;  // a missed digest is not sent after this
constexpr std::int64_t kPageSize = 10;
constexpr int kMonthsAhead = 12;
constexpr std::int64_t kPauseReminderDays = 14;
constexpr std::int64_t kMaxPauseDays = 400;
constexpr std::int64_t kNoteConnectionEvery = 600;
constexpr std::int64_t kLongBreak = 6 * 3600;
constexpr std::size_t kMaxSubject = 40;
constexpr std::size_t kMaxTitle = 150;
constexpr std::size_t kMaxName = 30;

constexpr const char* kStaleButton = "Эта кнопка уже не работает";

json button(const std::string& text, const std::string& data) {
    return json::object({{"text", text}, {"callback_data", data}});
}

json row(std::initializer_list<json> buttons) {
    json result = json::array();
    for (const auto& b : buttons) result.push_back(b);
    return result;
}

json main_keyboard() { return json::array({row({button("Список", "open"), button("Добавить", "add")})}); }

json digest_keyboard() {
    json keyboard = main_keyboard();
    keyboard.push_back(row({button("Настроить сводку", "settings")}));
    return keyboard;
}

std::vector<std::string> split(const std::string& data) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const auto colon = data.find(':', start);
        parts.push_back(data.substr(start, colon - start));
        if (colon == std::string::npos) return parts;
        start = colon + 1;
    }
}

std::optional<std::int64_t> number(const std::string& text) {
    std::int64_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
    return value;
}

// 9:05, 14.30
std::optional<int> parse_time(const std::string& text) {
    const auto separator = text.find_first_of(":.");
    if (separator == std::string::npos || text.size() - separator != 3) return std::nullopt;
    const auto hours = number(text.substr(0, separator));
    const auto minutes = number(text.substr(separator + 1));
    if (!hours || !minutes || *hours < 0 || *hours > 23 || *minutes < 0 || *minutes > 59) {
        return std::nullopt;
    }
    return static_cast<int>(*hours * 60 + *minutes);
}

std::int64_t due_from(const Draft& draft) {
    return draft.minute < 0 ? msk::to_utc(draft.day + 1, 0) - 1
                            : msk::to_utc(draft.day, draft.minute);
}

bool is_assigned(const Item& item, std::int64_t user) {
    return std::any_of(item.assignees.begin(), item.assignees.end(),
                       [&](const Assignee& a) { return a.user == user; });
}

bool is_done(const Item& item, std::int64_t user) {
    return std::any_of(item.assignees.begin(), item.assignees.end(),
                       [&](const Assignee& a) { return a.user == user && a.done; });
}

// Everybody the item concerns: the assignees and the creator.
std::vector<std::int64_t> involved(const Item& item) {
    std::vector<std::int64_t> users{item.creator};
    for (const auto& a : item.assignees) {
        if (a.user != item.creator) users.push_back(a.user);
    }
    return users;
}

bool same_content(const Item& a, const Item& b) {
    const auto users = [](const Item& item) {
        std::vector<std::int64_t> ids;
        for (const auto& assignee : item.assignees) ids.push_back(assignee.user);
        std::sort(ids.begin(), ids.end());
        return ids;
    };
    return a.kind == b.kind && a.subject == b.subject && a.title == b.title &&
           a.due_at == b.due_at && a.has_time == b.has_time && users(a) == users(b);
}

// Days before `from` cannot be chosen.
json calendar(const std::string& prefix, int month, std::int64_t today, std::int64_t from) {
    const auto day_button = [&](const std::string& text, std::int64_t day) {
        return button(text, prefix + "day:" + std::to_string(day));
    };
    const auto month_button = [&](const char* text, int target) {
        const int current = msk::month_of(today);
        if (target < current || target > current + kMonthsAhead) return button("·", "noop");
        return button(text, prefix + "month:" + std::to_string(target));
    };

    json keyboard = json::array();
    if (from <= today) {
        keyboard.push_back(row({day_button("Сегодня", today), day_button("Завтра", today + 1)}));
    }
    keyboard.push_back(row({month_button("‹", month - 1), button(msk::month_title(month), "noop"),
                            month_button("›", month + 1)}));
    json names = json::array();
    for (const char* name : {"пн", "вт", "ср", "чт", "пт", "сб", "вс"}) {
        names.push_back(button(name, "noop"));
    }
    keyboard.push_back(names);

    const std::int64_t first = msk::first_day(month);
    const std::int64_t end = msk::first_day(month + 1);
    for (std::int64_t monday = first - msk::weekday(first); monday < end; monday += 7) {
        json week = json::array();
        for (std::int64_t day = monday; day < monday + 7; ++day) {
            const bool available = day >= first && day < end && day >= from;
            week.push_back(available ? day_button(std::to_string(msk::day_of_month(day)), day)
                                     : button("·", "noop"));
        }
        keyboard.push_back(week);
    }
    return keyboard;
}

}  // namespace

Bot::Bot(Store& store, const std::vector<std::int64_t>& allowed_ids, std::int64_t now,
         std::string app_url)
    : store_(store), app_url_(std::move(app_url)) {
    for (const auto id : allowed_ids) {
        if (!is_allowed(id)) users_.push_back(id);
    }

    Store::Transaction transaction(store_);
    // Whoever is added after the digest time gets the first digest tomorrow.
    const std::int64_t today = msk::day_of(now);
    const std::int64_t last_day = msk::minute_of(now) >= kDefaultDigest ? today : today - 1;
    for (const auto id : users_) store_.ensure_user(id, last_day);

    const auto command = [](const char* name, const char* description) {
        return json::object({{"command", name}, {"description", description}});
    };
    store_.enqueue("setMyCommands",
                   {{"commands", json::array({command("add", "Добавить дедлайн"),
                                              command("list", "Список дедлайнов"),
                                              command("settings", "Сводка: время, выключить на срок")})}},
                   now, "commands");
    // Whoever has no button of the Mini App yet, or an old one, gets it at once.
    for (const auto id : users_) {
        if (store_.state("app_shown:" + std::to_string(id)) < kAppVersion) app_changed({id}, now);
    }
    transaction.commit();
}

bool Bot::is_allowed(std::int64_t user) const {
    return std::find(users_.begin(), users_.end(), user) != users_.end();
}

// ---------------------------------------------------------------- updates

Bot::Handled Bot::handle(const json& update, std::int64_t now) {
    const auto id = update.at("update_id").get<std::int64_t>();
    try {
        const bool is_message = update.contains("message");
        if (!is_message && !update.contains("callback_query")) return {};
        const json& event = update.at(is_message ? "message" : "callback_query");

        // Private chats only: the bot has nothing to say in groups.
        if (is_message &&
            (!event.contains("from") || event.at("chat").at("type").get<std::string>() != "private")) {
            return {};
        }
        Context c;
        c.now = now;
        c.user = event.at("from").at("id").get<std::int64_t>();
        if (!is_allowed(c.user)) return {.stranger = c.user, .malformed = false};

        Store::Transaction transaction(store_);
        if (!store_.mark_processed(id, now)) return {};

        User user = store_.user(c.user);
        const auto name = clean_text(event.at("from").value("first_name", ""), kMaxName);
        if (user.name != name) {
            user.name = name;
            store_.save_user(user);
        }

        if (is_message && event.contains("web_app_data")) {
            on_app_data(c, event.at("web_app_data").at("data").get<std::string>());
        } else if (is_message) {
            on_text(c, event.value("text", ""));
        } else {
            if (event.contains("message")) {
                c.message = event.at("message").at("message_id").get<std::int64_t>();
            }
            on_button(c, event.value("data", ""));
            json answer = {{"callback_query_id", event.at("id")}};
            if (!c.toast.empty()) answer["text"] = c.toast;
            store_.enqueue("answerCallbackQuery", answer, now);
        }
        transaction.commit();
        return {};
    } catch (const json::exception&) {
        return {.stranger = std::nullopt, .malformed = true};
    }
}

void Bot::on_text(Context& c, const std::string& text) {
    if (!text.empty() && text.front() == '/') {
        const auto command = text.substr(0, text.find_first_of(" @\n"));
        if (command == "/add") return start_add(c);
        if (command == "/list") return show_list(c, "mine", 0);
        if (command == "/settings") return show_settings(c);
        if (command == "/start") app_changed({c.user}, c.now);  // brings a lost button back
        return show_help(c);
    }
    if (auto draft = store_.draft(c.user)) return on_draft_text(c, *draft, text);
    show_help(c);
}

void Bot::on_button(Context& c, const std::string& data) {
    const Args args = split(data);
    const std::string& action = args[0];
    const auto value = args.size() > 1 ? number(args[1]) : std::nullopt;

    if (action == "noop") return;
    if (action == "add" || action == "open" || action == "settings") {
        c.message.reset();  // the message with this button stays in the chat
        if (action == "add") return start_add(c);
        return action == "open" ? show_list(c, "mine", 0) : show_settings(c);
    }
    if (action == "list" && args.size() == 3) return show_list(c, args[1], number(args[2]).value_or(0));
    if (action == "w" && args.size() >= 3) return on_draft_button(c, args);
    if (action == "digest" && value) return on_digest_time(c, static_cast<int>(*value));
    if (action == "pause" && value == 0) return switch_digest_on(c);
    if (action == "off" || action == "pause") return on_pause_button(c, args);
    if (args.size() == 4 && value) return on_item_button(c, args);
    c.toast = kStaleButton;
}

void Bot::send(std::int64_t user, const std::string& text, const json& keyboard, std::int64_t now,
               const std::string& key) {
    store_.enqueue("sendMessage",
                   {{"chat_id", user},
                    {"text", text},
                    {"reply_markup", json::object({{"inline_keyboard", keyboard}})}},
                   now, key);
}

void Bot::show(Context& c, const std::string& text, const json& keyboard) {
    if (!c.message) return send(c.user, text, keyboard, c.now);
    store_.enqueue("editMessageText",
                   {{"chat_id", c.user},
                    {"message_id", *c.message},
                    {"text", text},
                    {"reply_markup", json::object({{"inline_keyboard", keyboard}})}},
                   c.now);
}

void Bot::show_help(Context& c) {
    const User user = store_.user(c.user);
    show(c,
         "Я слежу за дедлайнами, контрольными и экзаменами.\n\n"
         "/add  добавить дедлайн\n"
         "/list  список, отметить готовое, изменить\n"
         "/settings  сводка: время или выключить на срок\n\n" +
             digest_status(user),
         digest_keyboard());
}

// ---------------------------------------------------------------- list and items

void Bot::show_list(Context& c, const std::string& view, std::int64_t page) {
    const bool given = view == "given";
    const auto items = given ? store_.given_items(c.user, c.now) : store_.active_items(c.user, c.now);
    const auto total = static_cast<std::int64_t>(items.size());
    const std::int64_t last_page = total == 0 ? 0 : (total - 1) / kPageSize;
    page = std::clamp<std::int64_t>(page, 0, last_page);
    const std::string name = given ? "given" : "mine";

    json keyboard = json::array();
    json numbers = json::array();
    for (std::int64_t i = page * kPageSize; i < std::min(total, (page + 1) * kPageSize); ++i) {
        numbers.push_back(button(std::to_string(i + 1), "item:" + std::to_string(items[i].id) + ":" +
                                                            name + ":" + std::to_string(page)));
        if (numbers.size() == 5) {
            keyboard.push_back(numbers);
            numbers = json::array();
        }
    }
    if (!numbers.empty()) keyboard.push_back(numbers);

    json pages = json::array();
    if (page > 0) pages.push_back(button("‹", "list:" + name + ":" + std::to_string(page - 1)));
    if (page < last_page) pages.push_back(button("›", "list:" + name + ":" + std::to_string(page + 1)));
    if (!pages.empty()) keyboard.push_back(pages);

    if (given) {
        keyboard.push_back(row({button("Мои дедлайны", "list:mine:0")}));
    } else if (!store_.given_items(c.user, c.now).empty()) {
        keyboard.push_back(row({button("Назначено другим", "list:given:0")}));
    }
    keyboard.push_back(row({button("Добавить", "add")}));

    if (total == 0) {
        return show(c, given ? "Всё назначенное уже сделано." : "Дедлайнов нет.", keyboard);
    }
    show(c,
         list_text(given ? "Назначено другим" : "Твои дедлайны", items,
                   static_cast<std::size_t>(page * kPageSize), kPageSize, c.now) +
             "\n\nНажми номер, чтобы отметить или изменить.",
         keyboard);
}

std::string Bot::assignees_text(const std::vector<Assignee>& assignees, std::int64_t viewer) {
    if (assignees.size() > 1 && assignees.size() == users_.size()) {
        return users_.size() == 2 ? "обоим" : "всем";
    }
    std::string text;
    for (const auto& a : assignees) {
        std::string name = "тебе";
        if (a.user != viewer) {
            name = store_.user(a.user).name;
            if (name.empty()) name = "другу";
        }
        text += (text.empty() ? "" : ", ") + name;
    }
    return text;
}

std::string Bot::card(const Item& item, std::int64_t viewer, std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    const std::int64_t day = msk::day_of(item.due_at);

    std::string text = kind_name(item.kind) + ": " + item.subject;
    if (!item.title.empty()) text += "\nЧто: " + item.title;
    text += "\nСрок: " + due_short(item, today);
    if (item.due_at < now) {
        text += item.kind == Kind::Homework ? " (просрочено)" : " (прошло)";
    } else if (day > today + 1) {
        text += " (через " + days_count(day - today) + ")";
    }
    if (users_.size() > 1) text += "\nКому: " + assignees_text(item.assignees, viewer);
    if (item.creator != viewer && is_allowed(item.creator)) {
        const auto name = store_.user(item.creator).name;
        if (!name.empty()) text += "\nОт кого: " + name;
    }
    std::vector<Assignee> done;
    std::copy_if(item.assignees.begin(), item.assignees.end(), std::back_inserter(done),
                 [](const Assignee& a) { return a.done; });
    if (!done.empty()) {
        std::string names;
        for (const auto& a : done) {
            const auto name = a.user == viewer ? std::string("ты") : store_.user(a.user).name;
            names += (names.empty() ? "" : ", ") + (name.empty() ? "друг" : name);
        }
        text += "\nГотово: " + names;
    }
    std::string reminders;
    for (const auto& ping : store_.pings(item.id)) {
        if (ping.user != viewer || ping.sent) continue;
        reminders += (reminders.empty() ? "" : ", ") + ping_name(ping.before);
    }
    if (!reminders.empty()) text += "\nНапомню: " + reminders;
    return text;
}

void Bot::show_item(Context& c, const Item& item, const std::string& view, std::int64_t page) {
    const auto action = [&](const char* text, const char* name) {
        return button(text, std::string(name) + ":" + std::to_string(item.id) + ":" + view + ":" +
                                std::to_string(page));
    };
    json keyboard = json::array();
    if (is_assigned(item, c.user)) {
        keyboard.push_back(
            row({is_done(item, c.user) ? action("Вернуть в список", "undo") : action("✅ Готово", "done")}));
    }
    if (is_assigned(item, c.user) && !is_done(item, c.user) && item.due_at > c.now) {
        keyboard.push_back(row({action("Напомнить отдельно", "ping")}));
    }
    keyboard.push_back(row({action("Изменить", "edit"), action("Удалить", "del")}));
    keyboard.push_back(row({button("‹ К списку", "list:" + view + ":" + std::to_string(page))}));
    show(c, card(item, c.user, c.now), keyboard);
}

void Bot::show_pings(Context& c, const Item& item, const std::string& view, std::int64_t page) {
    const std::string tail =
        ":" + std::to_string(item.id) + ":" + view + ":" + std::to_string(page);
    const auto pings = store_.pings(item.id);

    json keyboard = json::array();
    for (const int before : ping_choices(item.has_time)) {
        if (ping_time(item, before) <= c.now) continue;
        const bool on = std::any_of(pings.begin(), pings.end(), [&](const Ping& p) {
            return p.user == c.user && p.before == before && !p.sent;
        });
        keyboard.push_back(row({button((on ? "✅ " : "") + ping_name(before),
                                       "ping" + std::to_string(before) + tail)}));
    }
    const std::string question = keyboard.empty()
                                     ? "До срока осталось слишком мало, напомнить уже не успею."
                                     : "Когда напомнить? Можно выбрать несколько.";
    keyboard.push_back(row({button("‹ Назад", "item" + tail)}));
    show(c, card(item, c.user, c.now) + "\n\n" + question, keyboard);
}

void Bot::toggle_ping(Context& c, const Item& item, int before) {
    const auto choices = ping_choices(item.has_time);
    const std::int64_t at = ping_time(item, before);
    if (std::find(choices.begin(), choices.end(), before) == choices.end()) {
        c.toast = kStaleButton;
        return;
    }
    for (const auto& ping : store_.pings(item.id)) {
        if (ping.user != c.user || ping.before != before || ping.sent) continue;
        store_.drop_ping(item.id, c.user, before);
        app_changed({c.user}, c.now);
        c.toast = "Не напомню";
        return;
    }
    if (at <= c.now) {
        c.toast = "Это время уже прошло";
        return;
    }
    store_.save_ping({item.id, c.user, before, at, false});
    app_changed({c.user}, c.now);
    c.toast = "Напомню " + ping_name(before);
}

// Reminders follow the due time of the item.
void Bot::move_pings(const Item& before, const Item& after, std::int64_t now) {
    if (before.due_at == after.due_at && before.has_time == after.has_time) return;
    const auto pings = store_.pings(after.id);
    for (const auto& ping : pings) store_.drop_ping(ping.item, ping.user, ping.before);
    for (Ping ping : pings) {
        ping.before = convert_ping(ping.before, after.has_time);
        ping.at = ping_time(after, ping.before);
        ping.sent = ping.at <= now;
        store_.save_ping(ping);
    }
}

void Bot::on_item_button(Context& c, const Args& args) {
    const std::string& action = args[0];
    const std::string view = args[2] == "given" ? "given" : "mine";
    const auto page = number(args[3]).value_or(0);

    auto item = store_.item(number(args[1]).value_or(0));
    const auto users = item ? involved(*item) : std::vector<std::int64_t>{};
    if (std::find(users.begin(), users.end(), c.user) == users.end()) {
        c.toast = "Этого дедлайна больше нет";
        return show_list(c, view, page);
    }

    if (action == "item") return show_item(c, *item, view, page);
    if (action == "edit") return start_edit(c, *item);
    if (action.rfind("ping", 0) == 0 && is_assigned(*item, c.user)) {
        if (const auto before = number(action.substr(4))) {
            toggle_ping(c, *item, static_cast<int>(*before));
        }
        return show_pings(c, *item, view, page);
    }
    if (action == "done") {
        store_.set_done(item->id, c.user, true, c.now);
        app_changed(users, c.now);
        c.toast = "Готово";
        return show_list(c, view, page);
    }
    if (action == "undo") {
        store_.set_done(item->id, c.user, false, c.now);
        app_changed(users, c.now);
        return show_item(c, *store_.item(item->id), view, page);
    }
    const std::string tail = ":" + args[1] + ":" + view + ":" + std::to_string(page);
    if (action == "del") {
        const bool shared = users.size() > 1;
        return show(c,
                    card(*item, c.user, c.now) +
                        (shared ? "\n\nУдалить? Дедлайн пропадёт у обоих." : "\n\nУдалить?"),
                    json::array({row({button("Удалить", "delete" + tail),
                                      button("Оставить", "item" + tail)})}));
    }
    if (action == "delete") {
        delete_item(*item, c.user, c.now);
        c.toast = "Удалено";
        return show_list(c, view, page);
    }
    c.toast = kStaleButton;
}

void Bot::notify(std::int64_t user, const std::string& title, const Item& item, std::int64_t now,
                 bool with_button) {
    if (!is_allowed(user)) return;
    json keyboard = json::array();
    if (with_button) {
        keyboard.push_back(row({button("Открыть", "item:" + std::to_string(item.id) + ":mine:0")}));
    }
    send(user, title + "\n\n" + card(item, user, now), keyboard, now);
}

// ---------------------------------------------------------------- settings and digest

void Bot::show_settings(Context& c) {
    const User user = store_.user(c.user);
    if (user.paused) {
        return show(c, digest_status(user) + "\n\nОтдельные напоминания о дедлайнах приходят как обычно.",
                    json::array({row({button("Включить сводку", "pause:0")}),
                                 row({button("Изменить срок", "off:menu")})}));
    }
    json keyboard = json::array();
    json times = json::array();
    for (const int minute : {360, 420, 450, 480, 510, 540, 600, 720}) {
        const auto text = msk::clock(minute);
        times.push_back(button(minute == user.digest_minute ? "• " + text + " •" : text,
                               "digest:" + std::to_string(minute)));
        if (times.size() == 4) {
            keyboard.push_back(times);
            times = json::array();
        }
    }
    keyboard.push_back(row({button("Выключить сводку", "off:menu")}));
    show(c,
         digest_status(user) + "\n\nМожно выбрать другое время или выключить её на срок.",
         keyboard);
}

std::string Bot::digest_status(const User& user) const {
    if (!user.paused) {
        return "Сводка приходит каждый день в " + msk::clock(user.digest_minute) + " по Москве.";
    }
    if (user.pause_open) {
        return "Сводка выключена, пока не включишь. Раз в 2 недели буду об этом напоминать.";
    }
    return "Сводка выключена. Снова придёт: " + msk::day_short(user.pause_day) + " в " +
           msk::clock(user.digest_minute) + ".";
}

bool Bot::set_digest(std::int64_t id, std::int64_t minute, std::int64_t pause, std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    if (minute < 0 || minute >= kLatestDigest) return false;
    if (pause != kDigestOn && pause != kDigestOff && (pause <= today || pause > today + kMaxPauseDays)) {
        return false;
    }
    User user = store_.user(id);
    user.digest_minute = static_cast<int>(minute);
    if (pause == kDigestOn) {
        // Switching on in the afternoon must not bring the morning digest.
        if (user.paused && msk::minute_of(now) >= minute) user.digest_last_day = today;
        user.paused = false;
    } else if (pause != kDigestOff || !user.paused || !user.pause_open) {
        user.paused = true;
        user.pause_open = pause == kDigestOff;
        user.pause_day = user.pause_open ? today + kPauseReminderDays : pause;
    }
    store_.save_user(user);
    app_changed({id}, now);
    return true;
}

void Bot::on_digest_time(Context& c, int minute) {
    const User user = store_.user(c.user);
    const auto pause = !user.paused ? kDigestOn : user.pause_open ? kDigestOff : user.pause_day;
    if (!set_digest(c.user, minute, pause, c.now)) {
        c.toast = kStaleButton;
        return;
    }
    c.toast = "Сводка будет в " + msk::clock(minute);
    show_settings(c);
}

void Bot::switch_digest_on(Context& c) {
    set_digest(c.user, store_.user(c.user).digest_minute, kDigestOn, c.now);
    c.toast = "Сводка включена";
    show_settings(c);
}

void Bot::on_pause_button(Context& c, const Args& args) {
    const std::string action = args[0] == "off" && args.size() > 1 ? args[1] : "menu";
    const auto value = args.size() > 2 ? number(args[2]) : std::nullopt;
    const std::int64_t today = msk::day_of(c.now);
    const int month = msk::month_of(today);

    if (action == "menu") {
        return show(c, "На сколько выключить сводку? Потом она вернётся сама.",
                    json::array({row({button("3 дня", "off:for:3"), button("Неделя", "off:for:7")}),
                                 row({button("2 недели", "off:for:14"), button("Месяц", "off:for:30")}),
                                 row({button("Выбрать дату", "off:month:" + std::to_string(month))}),
                                 row({button("Пока не включу", "off:for:0")}),
                                 row({button("‹ Назад", "off:back")})}));
    }
    if (action == "back") return show_settings(c);
    std::int64_t pause = kDigestOn;
    if (action == "for" && value && *value >= 0) pause = *value == 0 ? kDigestOff : today + *value;
    if (action == "day" && value && *value > 0) pause = *value;
    if (pause != kDigestOn && set_digest(c.user, store_.user(c.user).digest_minute, pause, c.now)) {
        c.toast = "Сводка выключена";
        return show_settings(c);
    }
    if (action == "month" && value) {
        const auto chosen = std::clamp<std::int64_t>(*value, month, month + kMonthsAhead);
        json keyboard = calendar("off:", static_cast<int>(chosen), today, today + 1);
        keyboard.push_back(row({button("‹ Назад", "off:menu")}));
        return show(c, "С какого дня снова присылать сводку?", keyboard);
    }
    c.toast = kStaleButton;
}

void Bot::tick(std::int64_t now) {
    send_digests(now);
    send_pings(now);
    refresh_app_buttons(now);
}

void Bot::on_connection(std::int64_t now) {
    const auto last = store_.state("online_at");
    if (last != 0 && now - last < kNoteConnectionEvery) return;
    Store::Transaction transaction(store_);
    store_.set_state("online_at", now);
    if (last != 0 && now - last >= kLongBreak) {
        for (const auto id : users_) {
            send(id,
                 "Я был без связи с Telegram примерно с " + msk::day_short(msk::day_of(last)) + " " +
                     msk::clock(msk::minute_of(last)) +
                     " до этой минуты. Сводки и напоминания могли не прийти вовремя, а сообщения мне "
                     "могли потеряться. Проверь список.",
                 main_keyboard(), now, "break:" + std::to_string(id));
        }
    }
    transaction.commit();
}

void Bot::send_pings(std::int64_t now) {
    for (Ping ping : store_.due_pings(now)) {
        Store::Transaction transaction(store_);
        ping.sent = true;
        store_.save_ping(ping);
        const auto item = store_.item(ping.item);
        // After a long outage the due time may have passed as well: nothing to remind of.
        if (item && item->due_at > now && is_allowed(ping.user)) {
            const std::string tail = ":" + std::to_string(item->id) + ":mine:0";
            const std::string title =
                item->has_time ? "Напоминаю: до срока " + time_left(item->due_at - now)
                               : "Напоминаю о дедлайне";
            send(ping.user, title + "\n\n" + card(*item, ping.user, now),
                 json::array({row({button("✅ Готово", "done" + tail),
                                   button("Открыть", "item" + tail)})}),
                 now);
        }
        transaction.commit();
    }
}

void Bot::send_digests(std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    const int minute = msk::minute_of(now);
    for (const auto id : users_) {
        User user = store_.user(id);
        const std::int64_t day = user.paused ? user.pause_day : user.digest_last_day + 1;
        if (today < day || minute < user.digest_minute || minute >= kLatestDigest) continue;

        const auto items = store_.active_items(id, now);
        // An unsent message of the previous day is replaced.
        const std::string key = "digest:" + std::to_string(id);
        Store::Transaction transaction(store_);
        if (user.paused && user.pause_open) {
            const auto soon = std::count_if(items.begin(), items.end(), [&](const Item& item) {
                return item.due_at >= now && msk::day_of(item.due_at) <= today + kPauseReminderDays;
            });
            send(id,
                 "Напоминаю: утренняя сводка выключена.\nДедлайнов на ближайшие 2 недели: " +
                     std::to_string(soon) + ".",
                 json::array({row({button("Включить сводку", "pause:0")}),
                              row({button("Выключить на срок", "off:menu")}),
                              row({button("Список", "open")})}),
                 now, key);
            user.pause_day = today + kPauseReminderDays;
        } else {
            send(id, (user.paused ? "Сводка снова включена.\n\n" : "") + digest_text(items, now),
                 digest_keyboard(), now, key);
            user.paused = false;
            user.digest_last_day = today;
        }
        store_.save_user(user);
        transaction.commit();
    }
}

std::int64_t Bot::seconds_to_next_event(std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    std::int64_t result = 24 * 3600;
    if (const auto ping = store_.next_ping_time()) {
        result = std::clamp<std::int64_t>(*ping - now, 0, result);
    }
    for (const auto id : users_) {
        if (const auto refresh = store_.state("app_refresh:" + std::to_string(id))) {
            result = std::clamp<std::int64_t>(refresh - now, 0, result);
        }
    }
    for (const auto id : users_) {
        const User user = store_.user(id);
        const std::int64_t day = user.paused ? user.pause_day : user.digest_last_day + 1;
        std::int64_t next = msk::to_utc(std::max(day, today), user.digest_minute);
        if (next <= now) next = msk::to_utc(today + 1, user.digest_minute);
        result = std::min(result, next - now);
    }
    return result;
}

// ---------------------------------------------------------------- adding and editing

void Bot::start_add(Context& c) {
    Draft draft;
    draft.step = "kind";
    draft.id = store_.new_draft(c.user, draft);
    show_step(c, draft);
}

void Bot::start_edit(Context& c, const Item& item) {
    Draft draft;
    draft.step = "review";
    draft.kind = item.kind;
    draft.subject = item.subject;
    draft.title = item.title;
    draft.day = msk::day_of(item.due_at);
    draft.minute = item.has_time ? msk::minute_of(item.due_at) : -1;
    for (const auto& a : item.assignees) draft.assignees.push_back(a.user);
    draft.item_id = item.id;
    draft.reviewed = true;
    draft.id = store_.new_draft(c.user, draft);
    show_step(c, draft);
}

Item Bot::item_from(const Draft& draft, std::int64_t user) const {
    Item item;
    item.id = draft.item_id;
    item.kind = draft.kind;
    item.subject = draft.subject;
    item.title = draft.title;
    item.due_at = due_from(draft);
    item.has_time = draft.minute >= 0;
    item.creator = user;
    for (const auto id : draft.assignees) item.assignees.push_back({id, false});
    return item;
}

// Moves the draft on. After the summary was shown, any step leads back to it.
void Bot::go(Context& c, Draft& draft, const std::string& step) {
    draft.step = draft.reviewed && step != "time" ? "review" : step;
    if (draft.step == "who" && users_.size() == 1) {
        draft.assignees = {c.user};
        draft.step = "review";
    }
    if (draft.step == "review") draft.reviewed = true;
    store_.save_draft(c.user, draft);
    show_step(c, draft);
}

void Bot::show_step(Context& c, const Draft& draft) {
    const std::string prefix = "w:" + std::to_string(draft.id) + ":";
    const auto w = [&](const std::string& text, const std::string& action) {
        return button(text, prefix + action);
    };

    std::string text = draft.item_id ? "Изменение дедлайна" : "Новый дедлайн";
    if (draft.step != "kind" && draft.step != "review") {
        text += "\n" + kind_name(draft.kind) + (draft.subject.empty() ? "" : ": " + draft.subject);
    }
    text += "\n\n";
    json keyboard = json::array();

    if (draft.step == "kind") {
        text += "Что это?";
        keyboard.push_back(row({w("Домашка", "kind:0")}));
        keyboard.push_back(row({w("Контрольная", "kind:1"), w("Экзамен", "kind:2")}));
    } else if (draft.step == "subject") {
        json pair = json::array();
        for (const auto& [id, subject] : store_.recent_subjects(c.user, 8)) {
            pair.push_back(w(subject, "subject:" + std::to_string(id)));
            if (pair.size() == 2) {
                keyboard.push_back(pair);
                pair = json::array();
            }
        }
        if (!pair.empty()) keyboard.push_back(pair);
        text += keyboard.empty() ? "Какой предмет? Напиши сообщением."
                                 : "Какой предмет? Выбери или напиши новый сообщением.";
    } else if (draft.step == "title") {
        text += draft.kind == Kind::Homework ? "Что сделать? Напиши сообщением, например: дз 7."
                                             : "Какие темы? Напиши сообщением или пропусти.";
        keyboard.push_back(row({w("Пропустить", "skip")}));
    } else if (draft.step == "date") {
        text += "Какая дата?";
        keyboard = calendar(prefix, msk::month_of(msk::day_of(c.now)), msk::day_of(c.now), msk::day_of(c.now));
    } else if (draft.step == "time") {
        text += "Дата: " + msk::day_short(draft.day) +
                "\nВо сколько? Выбери или напиши, например: 14:30.";
        json times = json::array();
        for (const int minute : {540, 600, 720, 840, 960, 1080, 1200, 1439}) {
            times.push_back(w(msk::clock(minute), "time:" + std::to_string(minute)));
            if (times.size() == 4) {
                keyboard.push_back(times);
                times = json::array();
            }
        }
        keyboard.push_back(row({w("Без времени", "time:-1")}));
    } else if (draft.step == "who") {
        text += "Кому?";
        json people = json::array({w("Мне", "who:" + std::to_string(c.user))});
        for (const auto id : users_) {
            if (id == c.user) continue;
            const auto name = store_.user(id).name;
            people.push_back(w(name.empty() ? "Другу" : name, "who:" + std::to_string(id)));
        }
        keyboard.push_back(people);
        keyboard.push_back(row({w(users_.size() == 2 ? "Обоим" : "Всем", "who:0")}));
    } else {
        text += card(item_from(draft, c.user), c.user, c.now);
        keyboard.push_back(row({w("Сохранить", "save")}));
        keyboard.push_back(row({w("Тип", "change:kind"), w("Предмет", "change:subject"),
                                w("Что", "change:title")}));
        json second = row({w("Срок", "change:date")});
        if (users_.size() > 1) second.push_back(w("Кому", "change:who"));
        keyboard.push_back(second);
    }
    keyboard.push_back(row({w("Отмена", "cancel")}));
    show(c, text, keyboard);
}

void Bot::on_draft_button(Context& c, const Args& args) {
    auto found = store_.draft(c.user);
    if (!found || number(args[1]) != found->id) {
        c.toast = kStaleButton;
        return;
    }
    Draft& draft = *found;
    const std::string& action = args[2];
    const std::string argument = args.size() > 3 ? args[3] : "";
    const auto value = number(argument);
    const std::int64_t today = msk::day_of(c.now);

    if (action == "cancel") {
        store_.drop_draft(c.user);
        return show(c, draft.item_id ? "Ничего не изменил." : "Не добавил.", main_keyboard());
    }
    if (action == "kind" && draft.step == "kind" && value && *value >= 0 && *value <= 2) {
        draft.kind = static_cast<Kind>(*value);
        return go(c, draft, "subject");
    }
    if (action == "subject" && draft.step == "subject" && value) {
        for (const auto& [id, subject] : store_.recent_subjects(c.user, 100)) {
            if (id != *value) continue;
            draft.subject = subject;
            return go(c, draft, "title");
        }
    }
    if (action == "skip" && draft.step == "title") {
        draft.title.clear();
        return go(c, draft, "date");
    }
    if (action == "month" && draft.step == "date" && value) {
        const int current = msk::month_of(today);
        const int month = static_cast<int>(
            std::clamp<std::int64_t>(*value, current, current + kMonthsAhead));
        json keyboard = calendar("w:" + args[1] + ":", month, today, today);
        keyboard.push_back(row({button("Отмена", "w:" + args[1] + ":cancel")}));
        store_.enqueue("editMessageReplyMarkup",
                       {{"chat_id", c.user},
                        {"message_id", c.message.value_or(0)},
                        {"reply_markup", json::object({{"inline_keyboard", keyboard}})}},
                       c.now);
        return;
    }
    if (action == "day" && draft.step == "date" && value) {
        if (*value < today || msk::month_of(*value) > msk::month_of(today) + kMonthsAhead) {
            c.toast = "Этот день уже прошёл";
            return show_step(c, draft);
        }
        draft.day = *value;
        return go(c, draft, "time");
    }
    if (action == "time" && draft.step == "time" && value && *value >= -1 && *value < 24 * 60) {
        Draft next = draft;
        next.minute = static_cast<int>(*value);
        if (due_from(next) <= c.now) {
            c.toast = "Это время уже прошло";
            return;
        }
        return go(c, next, "who");
    }
    if (action == "who" && draft.step == "who" && value) {
        if (*value == 0) {
            draft.assignees = users_;
            return go(c, draft, "review");
        }
        if (is_allowed(*value)) {
            draft.assignees = {*value};
            return go(c, draft, "review");
        }
    }
    if (action == "change" && draft.step == "review") {
        for (const char* step : {"kind", "subject", "title", "date", "who"}) {
            if (argument != step) continue;
            draft.step = argument;
            store_.save_draft(c.user, draft);
            return show_step(c, draft);
        }
    }
    if (action == "save" && draft.step == "review") return save(c, draft);
    c.toast = kStaleButton;
}

void Bot::on_draft_text(Context& c, Draft& draft, const std::string& text) {
    if (draft.step == "subject") {
        const auto subject = clean_text(text, kMaxSubject);
        if (!subject.empty()) {
            draft.subject = subject;
            return go(c, draft, "title");
        }
    } else if (draft.step == "title") {
        const auto title = clean_text(text, kMaxTitle);
        if (!title.empty()) {
            draft.title = title;
            return go(c, draft, "date");
        }
    } else if (draft.step == "time") {
        if (const auto minute = parse_time(clean_text(text, 10))) {
            Draft next = draft;
            next.minute = *minute;
            if (due_from(next) > c.now) return go(c, next, "who");
            send(c.user, "Это время уже прошло.", json::array(), c.now);
        }
    }
    show_step(c, draft);
}

std::string Bot::save_item(Item& item, std::int64_t user, std::int64_t now, Saved& result) {
    std::vector<std::int64_t> before;  // who already knows about the item
    result = Saved::Added;
    if (item.id) {
        const auto old = store_.item(item.id);
        if (!old) return "Этот дедлайн уже удалили.";
        before = involved(*old);
        if (std::find(before.begin(), before.end(), user) == before.end()) {
            return "Этот дедлайн уже удалили.";
        }
        item.creator = old->creator;
        if (same_content(*old, item)) {
            result = Saved::Same;
            item = *old;
            return "";
        }
        if (item.due_at != old->due_at && item.due_at <= now) return "Этот срок уже прошёл.";
        store_.update_item(item, now);
        move_pings(*old, item, now);
        result = Saved::Changed;
    } else {
        if (item.due_at <= now) return "Этот срок уже прошёл.";
        item.creator = user;
        item.id = store_.add_item(item, now);
    }
    item = *store_.item(item.id);

    const auto after = involved(item);
    const auto contains = [](const std::vector<std::int64_t>& users, std::int64_t id) {
        return std::find(users.begin(), users.end(), id) != users.end();
    };
    for (const auto other : users_) {
        if (other == user) continue;
        if (contains(before, other) && contains(after, other)) {
            notify(other, "Дедлайн изменён", item, now, true);
        } else if (contains(after, other)) {
            notify(other, "Новый дедлайн", item, now, true);
        } else if (contains(before, other)) {
            notify(other, "Этот дедлайн больше не на тебе", item, now, false);
        }
    }
    app_changed(before, now);
    app_changed(after, now);
    return "";
}

void Bot::delete_item(const Item& item, std::int64_t user, std::int64_t now) {
    store_.delete_item(item.id, now);
    for (const auto other : involved(item)) {
        if (other != user) notify(other, "Дедлайн удалён", item, now, false);
    }
    app_changed(involved(item), now);
}

void Bot::save(Context& c, Draft& draft) {
    Item item = item_from(draft, c.user);
    Saved result{};
    const auto problem = save_item(item, c.user, c.now, result);
    if (!problem.empty() && !draft.item_id) {
        c.toast = problem;
        draft.step = "date";
        store_.save_draft(c.user, draft);
        return show_step(c, draft);
    }
    store_.drop_draft(c.user);
    if (!problem.empty()) return show(c, problem, main_keyboard());
    if (result == Saved::Same) return show(c, "Ничего не изменилось.", main_keyboard());

    std::string text =
        (result == Saved::Added ? "Добавил\n\n" : "Изменил\n\n") + card(item, c.user, c.now);
    const std::int64_t today = msk::day_of(c.now);
    if (is_assigned(item, c.user) && item.due_at > c.now && msk::day_of(item.due_at) == today &&
        store_.user(c.user).digest_last_day >= today) {
        text += "\n\nСрок сегодня, а сводка уже была. Чтобы не забыть, поставь отдельное напоминание.";
    }
    json keyboard = main_keyboard();
    if (is_assigned(item, c.user) && !is_done(item, c.user) && item.due_at > c.now) {
        keyboard.insert(keyboard.begin(),
                        row({button("Напомнить отдельно",
                                    "ping:" + std::to_string(item.id) + ":mine:0")}));
    }
    show(c, text, keyboard);
}
