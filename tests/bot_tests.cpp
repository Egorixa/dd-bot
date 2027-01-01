#include <map>
#include <optional>
#include <string>
#include <vector>

#include "bot.hpp"
#include "check.hpp"
#include "format.hpp"
#include "msk_time.hpp"

using nlohmann::json;

namespace {

constexpr std::int64_t kEgor = 101, kSasha = 202, kStranger = 303;
// Monday, 11 January 2027 in Moscow.
const std::int64_t kMonday = msk::day_of(1799614800);

std::int64_t at(std::int64_t day, int hour, int minute = 0) {
    return msk::to_utc(day, hour * 60 + minute);
}

std::string decode_base64url(const std::string& text) {
    std::string result;
    unsigned buffer = 0;
    int bits = 0;
    for (const char c : text) {
        const auto value = std::string("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_").find(c);
        CHECK(value != std::string::npos);
        buffer = buffer << 6 | static_cast<unsigned>(value);
        if ((bits += 6) >= 8) result += static_cast<char>(buffer >> (bits -= 8) & 255);
    }
    return result;
}

bool contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

// What a person sees: messages with buttons that can be edited.
struct Screen {
    std::int64_t message_id = 0;
    std::string text;
    json keyboard = json::array();
};

class Chat {
public:
    explicit Chat(std::vector<std::int64_t> users = {kEgor, kSasha}, std::int64_t start = at(kMonday, 9),
                  const std::string& app_url = "")
        : now(start), store(":memory:"), bot(store, users, now, app_url) {
        deliver();
    }

    // The Mini App sends its changes.
    void send_app_data(std::int64_t user, const std::string& data) {
        handle({{"update_id", ++update_},
                {"message",
                 {{"from", {{"id", user}, {"first_name", user == kEgor ? "Егор" : "Саша"}}},
                  {"chat", {{"id", user}, {"type", "private"}}},
                  {"web_app_data", {{"data", data}, {"button_text", "Календарь"}}}}}});
    }

    // What the page sees in its link.
    json app_data(std::int64_t user) {
        const auto& link = links[user];
        CHECK(link.size() < 8000 && link.starts_with("https://app.test/#d="));
        return json::parse(decode_base64url(link.substr(link.find("#d=") + 3)));
    }

    void type(std::int64_t user, const std::string& text) {
        handle({{"update_id", ++update_},
                {"message",
                 {{"from", {{"id", user}, {"first_name", user == kEgor ? "Егор" : "Саша"}}},
                  {"chat", {{"id", user}, {"type", "private"}}},
                  {"text", text}}}});
    }

    // Presses the button with this text on the last message.
    void press(std::int64_t user, const std::string& text) {
        const auto data = find(screen(user), text);
        if (!data) {
            check(false, ("no button: " + text + " under: " + screen(user).text).c_str(), "chat", 0);
            return;
        }
        press_data(user, screen(user).message_id, *data);
    }

    void press_data(std::int64_t user, std::int64_t message_id, const std::string& data) {
        handle({{"update_id", ++update_},
                {"callback_query",
                 {{"id", "q"},
                  {"from", {{"id", user}, {"first_name", user == kEgor ? "Егор" : "Саша"}}},
                  {"message", {{"message_id", message_id}, {"chat", {{"id", user}, {"type", "private"}}}}},
                  {"data", data}}}});
    }

    void tick() {
        bot.tick(now);
        deliver();
    }

    void handle(const json& update) {
        last_update = update;
        toast.clear();
        last = bot.handle(update, now);
        deliver();
    }

    // The most recent message of the user's chat.
    Screen& screen(std::int64_t user) {
        auto& all = chats[user];
        if (all.empty()) all.emplace_back();
        return all.back();
    }
    std::size_t messages(std::int64_t user) { return chats[user].size(); }
    bool has_button(std::int64_t user, const std::string& text) {
        return find(screen(user), text).has_value();
    }

    static std::optional<std::string> find(const Screen& screen, const std::string& text) {
        for (const auto& line : screen.keyboard) {
            for (const auto& b : line) {
                if (b.at("text") == text) return b.at("callback_data").get<std::string>();
            }
        }
        return std::nullopt;
    }

    // Adds an item through the dialog. Every argument is a button or a text.
    void add(std::int64_t user, const std::string& kind, const std::string& subject,
             const std::string& title, std::int64_t day, const std::string& time,
             const std::string& who) {
        type(user, "/add");
        press(user, kind);
        type(user, subject);
        title.empty() ? press(user, "Пропустить") : type(user, title);
        const auto draft = store.draft(user);
        press_data(user, screen(user).message_id,
                   "w:" + std::to_string(draft->id) + ":day:" + std::to_string(day));
        time.empty() ? press(user, "Без времени") : type(user, time);
        if (!who.empty()) press(user, who);  // not asked if there is only one user
        press(user, "Сохранить");
    }

    std::int64_t now;
    Store store;
    Bot bot;
    std::map<std::int64_t, std::vector<Screen>> chats;
    std::map<std::int64_t, std::string> links;  // of the Mini App button
    std::string toast;
    Bot::Handled last;
    json last_update;

private:
    // Plays Telegram: applies the queued requests and checks its limits.
    void deliver() {
        while (const auto request = store.next_outgoing(now)) {
            const json& p = request->params;
            if (request->method == "sendMessage" || request->method == "editMessageText") {
                const auto text = p.at("text").get<std::string>();
                CHECK(!text.empty() && utf16_length(text) <= 4096);
                const auto user = p.at("chat_id").get<std::int64_t>();
                const json markup = p.value("reply_markup", json::object());
                if (markup.contains("keyboard")) {
                    links[user] = markup.at("keyboard").at(0).at(0).at("web_app").at("url");
                }
                const json keyboard = markup.value("inline_keyboard", json::array());
                check_keyboard(keyboard);
                auto& chat = chats[user];
                if (request->method == "sendMessage") {
                    chat.push_back({++message_id_, text, keyboard});
                } else {
                    bool found = false;
                    for (auto& screen : chat) {
                        if (screen.message_id != p.at("message_id")) continue;
                        screen.text = text;
                        screen.keyboard = keyboard;
                        found = true;
                    }
                    CHECK(found);
                }
            } else if (request->method == "editMessageReplyMarkup") {
                const json& keyboard = p.at("reply_markup").at("inline_keyboard");
                check_keyboard(keyboard);
                screen(p.at("chat_id").get<std::int64_t>()).keyboard = keyboard;
            } else if (request->method == "answerCallbackQuery") {
                toast = p.value("text", "");
            } else if (request->method == "deleteMessage") {
                auto& chat = chats[p.at("chat_id").get<std::int64_t>()];
                const auto size = chat.size();
                std::erase_if(chat, [&](const Screen& s) { return s.message_id == p.at("message_id"); });
                CHECK(chat.size() == size - 1);
            } else {
                CHECK(request->method == "setMyCommands");
                CHECK(p.at("commands").is_array() && p.at("commands").size() == 3);
            }
            bot.on_sent(*request, {{"message_id", message_id_}}, now);
        }
    }

    static void check_keyboard(const json& keyboard) {
        CHECK(keyboard.is_array());
        for (const auto& line : keyboard) {
            CHECK(line.is_array() && !line.empty() && line.size() <= 8);
            for (const auto& b : line) {
                CHECK(!b.at("text").get<std::string>().empty());
                const auto size = b.at("callback_data").get<std::string>().size();
                CHECK(size >= 1 && size <= 64);
            }
        }
    }

    std::int64_t update_ = 0;
    std::int64_t message_id_ = 0;
};

void test_add_for_both() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.type(kEgor, "/add");
    chat.press(kEgor, "Контрольная");
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Новый дедлайн\nКонтрольная\n\nКакой предмет? Напиши сообщением.");
    chat.type(kEgor, "  Матан ");
    chat.type(kEgor, "интегралы");
    CHECK(chat.has_button(kEgor, "Январь 2027"));
    chat.press(kEgor, "Завтра");
    chat.type(kEgor, "вечером");  // not a time: asks again
    CHECK(chat.has_button(kEgor, "Без времени"));
    chat.type(kEgor, "9:30");
    chat.press(kEgor, "Обоим");
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Новый дедлайн\n\nКонтрольная: Матан\nЧто: интегралы\nСрок: завтра 09:30\nКому: обоим");
    CHECK(chat.messages(kSasha) == 1);  // nothing is sent before saving
    chat.press(kEgor, "Сохранить");
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Добавил\n\nКонтрольная: Матан\nЧто: интегралы\nСрок: завтра 09:30\nКому: обоим");
    CHECK_EQUAL(chat.screen(kSasha).text,
                "Новый дедлайн\n\nКонтрольная: Матан\nЧто: интегралы\nСрок: завтра 09:30\n"
                "Кому: обоим\nОт кого: Егор");

    // "Done" is personal.
    chat.press(kSasha, "Открыть");
    chat.press(kSasha, "✅ Готово");
    CHECK(chat.toast == "Готово");
    CHECK_EQUAL(chat.screen(kSasha).text, "Дедлайнов нет.");
    chat.type(kEgor, "/list");
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Твои дедлайны\n\n1. завтра 09:30  Матан: контрольная, интегралы (общий)\n\n"
                "Нажми номер, чтобы отметить или изменить.");
    chat.press(kEgor, "1");
    CHECK(chat.screen(kEgor).text.find("Готово: Саша") != std::string::npos);
}

void test_assign_to_friend() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Домашка", "Алгосы", "дз 7", kMonday + 2, "23:59", "Саша");
    CHECK(chat.screen(kSasha).text.find("Кому: тебе\nОт кого: Егор") != std::string::npos);

    chat.type(kEgor, "/list");
    CHECK_EQUAL(chat.screen(kEgor).text, "Дедлайнов нет.");
    chat.press(kEgor, "Назначено другим");
    CHECK(chat.screen(kEgor).text.find("Алгосы: дз 7") != std::string::npos);
    chat.press(kEgor, "1");
    CHECK(!chat.has_button(kEgor, "✅ Готово"));  // not his to do
    chat.press(kEgor, "Удалить");
    chat.press(kEgor, "Удалить");
    CHECK(chat.screen(kSasha).text.rfind("Дедлайн удалён", 0) == 0);
    chat.type(kSasha, "/list");
    CHECK_EQUAL(chat.screen(kSasha).text, "Дедлайнов нет.");
}

void test_private_items_are_private() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Домашка", "Секретный предмет", "", kMonday + 2, "", "Мне");
    const auto item = chat.store.active_items(kEgor, chat.now).at(0).id;
    CHECK(chat.messages(kSasha) == 1);
    for (const char* action : {"item", "edit", "done", "undo", "del", "delete"}) {
        chat.press_data(kSasha, 1, std::string(action) + ":" + std::to_string(item) + ":mine:0");
        CHECK(chat.toast == "Этого дедлайна больше нет");
        CHECK(chat.screen(kSasha).text.find("Секретный") == std::string::npos);
        chat.type(kSasha, "/start");
    }
    CHECK(chat.store.active_items(kEgor, chat.now).size() == 1);
    chat.type(kSasha, "/add");
    chat.press(kSasha, "Домашка");
    CHECK(!chat.has_button(kSasha, "Секретный предмет"));
}

void test_edit() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Домашка", "Алгосы", "дз 7", kMonday + 2, "18:00", "Обоим");
    const auto id = chat.store.active_items(kSasha, chat.now).at(0).id;
    chat.store.set_done(id, kSasha, true, chat.now);

    chat.type(kEgor, "/list");
    chat.press(kEgor, "1");
    chat.press(kEgor, "Изменить");
    chat.press(kEgor, "Срок");
    chat.press(kEgor, "Завтра");
    chat.press(kEgor, "20:00");  // returns to the summary, does not ask the rest
    CHECK(chat.has_button(kEgor, "Сохранить"));
    chat.press(kEgor, "Что");
    chat.type(kEgor, "дз 8");
    chat.press(kEgor, "Сохранить");
    CHECK(chat.screen(kEgor).text.rfind("Изменил", 0) == 0);
    CHECK(chat.screen(kSasha).text.rfind("Дедлайн изменён", 0) == 0);
    const auto item = *chat.store.item(id);
    CHECK(item.title == "дз 8" && item.due_at == at(kMonday + 1, 20));
    CHECK(item.assignees.size() == 2 && item.assignees[1].done);  // Sasha's mark is kept

    // Taking the item away from Sasha.
    const auto before = chat.messages(kSasha);
    chat.type(kEgor, "/list");
    chat.press(kEgor, "1");
    chat.press(kEgor, "Изменить");
    chat.press(kEgor, "Кому");
    chat.press(kEgor, "Мне");
    chat.press(kEgor, "Сохранить");
    CHECK(chat.messages(kSasha) == before + 1);
    CHECK(chat.screen(kSasha).text.rfind("Этот дедлайн больше не на тебе", 0) == 0);

    // Saving without changes bothers nobody.
    chat.type(kEgor, "/list");
    chat.press(kEgor, "1");
    chat.press(kEgor, "Изменить");
    chat.press(kEgor, "Сохранить");
    CHECK_EQUAL(chat.screen(kEgor).text, "Ничего не изменилось.");
    CHECK(chat.messages(kSasha) == before + 1);
}

void test_edit_of_deleted_item() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Домашка", "Алгосы", "", kMonday + 2, "", "Обоим");
    chat.type(kSasha, "/list");
    chat.press(kSasha, "1");
    chat.press(kSasha, "Изменить");
    chat.store.delete_item(1, chat.now);
    chat.press(kSasha, "Сохранить");
    CHECK_EQUAL(chat.screen(kSasha).text, "Этот дедлайн уже удалили.");
}

void test_old_buttons() {
    Chat chat;
    chat.type(kEgor, "/add");
    const auto old = *Chat::find(chat.screen(kEgor), "Домашка");
    const auto message = chat.screen(kEgor).message_id;
    chat.type(kEgor, "/add");
    chat.press_data(kEgor, message, old);  // from the abandoned dialog
    CHECK(chat.toast == "Эта кнопка уже не работает");
    CHECK(chat.store.draft(kEgor)->step == "kind");

    const auto kind = *Chat::find(chat.screen(kEgor), "Домашка");
    chat.press(kEgor, "Домашка");
    chat.press_data(kEgor, chat.screen(kEgor).message_id, kind);  // a step that has passed
    CHECK(chat.toast == "Эта кнопка уже не работает");
    CHECK(chat.store.draft(kEgor)->step == "subject");

    chat.press(kEgor, "Отмена");
    CHECK(!chat.store.draft(kEgor));
    for (const char* junk : {"", ":", "w:", "w:1", "w:x:y", "item:1", "item:a:b:c", "list:mine",
                             "list:x:99999", "digest:-5", "digest:99999", "what:1:mine:0"}) {
        chat.press_data(kEgor, chat.screen(kEgor).message_id, junk);
        CHECK(!chat.last.malformed);
    }
}

void test_past_time() {
    Chat chat({kEgor}, at(kMonday, 15));
    chat.type(kEgor, "/add");
    chat.press(kEgor, "Домашка");
    chat.type(kEgor, "Алгосы");
    chat.press(kEgor, "Пропустить");
    CHECK(!chat.has_button(kEgor, "10"));  // yesterday
    CHECK(chat.has_button(kEgor, "11"));
    chat.press(kEgor, "Сегодня");
    chat.press(kEgor, "12:00");
    CHECK(chat.toast == "Это время уже прошло");
    chat.type(kEgor, "14:59");
    CHECK(chat.store.draft(kEgor)->step == "time");
    chat.press(kEgor, "23:59");
    // One user on the list: no question about whom to assign.
    CHECK_EQUAL(chat.screen(kEgor).text, "Новый дедлайн\n\nДомашка: Алгосы\nСрок: сегодня 23:59");
    chat.press(kEgor, "Сохранить");
    CHECK(chat.screen(kEgor).text.find("поставь отдельное напоминание") != std::string::npos);
    CHECK(chat.has_button(kEgor, "Напомнить отдельно"));

    // The dialog was left open and the time has passed.
    chat.type(kEgor, "/add");
    chat.press(kEgor, "Экзамен");
    chat.press(kEgor, "Алгосы");
    chat.press(kEgor, "Пропустить");
    chat.press(kEgor, "Сегодня");
    chat.press(kEgor, "18:00");
    chat.now = at(kMonday, 19);
    chat.press(kEgor, "Сохранить");
    CHECK(chat.toast == "Этот срок уже прошёл.");
    CHECK(chat.store.active_items(kEgor, chat.now).size() == 1);
}

void test_calendar() {
    Chat chat;
    chat.type(kEgor, "/add");
    chat.press(kEgor, "Экзамен");
    chat.type(kEgor, "Матан");
    chat.press(kEgor, "Пропустить");
    CHECK(!chat.has_button(kEgor, "‹"));  // no way back to the past
    chat.press(kEgor, "›");
    CHECK(chat.has_button(kEgor, "Февраль 2027") && chat.has_button(kEgor, "28"));
    CHECK(!chat.has_button(kEgor, "29"));
    for (int i = 0; i < 11; ++i) chat.press(kEgor, "›");
    CHECK(chat.has_button(kEgor, "Январь 2028") && !chat.has_button(kEgor, "›"));
    chat.press(kEgor, "31");
    CHECK(chat.screen(kEgor).text.find("Дата: пн 31.01") != std::string::npos);
}

Item make(Kind kind, const std::string& subject, const std::string& title, std::int64_t day,
          int minute, std::vector<std::int64_t> users) {
    Item item;
    item.kind = kind;
    item.subject = subject;
    item.title = title;
    item.has_time = minute >= 0;
    item.due_at = minute >= 0 ? msk::to_utc(day, minute) : msk::to_utc(day + 1, 0) - 1;
    item.creator = users.front();
    for (const auto user : users) item.assignees.push_back({user, false});
    return item;
}

void test_digest() {
    Chat chat({kEgor, kSasha}, at(kMonday - 1, 12));
    const auto add = [&](const Item& item) { chat.store.add_item(item, chat.now); };
    add(make(Kind::Homework, "Физра", "справка", kMonday - 2, 1080, {kEgor}));
    add(make(Kind::Test, "История", "", kMonday - 2, 600, {kEgor}));  // past test: not shown
    add(make(Kind::Homework, "Алгосы", "дз 7", kMonday, 1439, {kEgor}));
    add(make(Kind::Homework, "Английский", "", kMonday, -1, {kEgor}));
    add(make(Kind::Test, "Матан", "", kMonday + 1, 600, {kEgor, kSasha}));
    add(make(Kind::Homework, "Линал", "дз 3", kMonday + 4, -1, {kEgor}));
    add(make(Kind::Homework, "Линал", "дз 4", kMonday + 14, -1, {kEgor}));
    add(make(Kind::Homework, "Линал", "дз 5", kMonday + 15, -1, {kEgor}));
    add(make(Kind::Exam, "Матан", "", kMonday + 30, 600, {kEgor}));
    add(make(Kind::Exam, "Линал", "", kMonday + 31, 600, {kEgor}));

    chat.now = at(kMonday, 7, 59) + 59;
    chat.tick();
    CHECK(chat.messages(kEgor) == 0);
    CHECK(chat.bot.seconds_to_next_event(chat.now) == 1);

    chat.now = at(kMonday, 8);
    chat.tick();
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Доброе утро! Понедельник, 11 января\n\n"
                "ПРОСРОЧЕНО\n• сб 09.01 18:00  Физра: справка\n\n"
                "СЕГОДНЯ\n• 23:59  Алгосы: дз 7\n• Английский: домашка\n\n"
                "ЗАВТРА\n• 10:00  Матан: контрольная (общий)\n\n"
                "ДАЛЬШЕ\n• пт 15.01  Линал: дз 3\n• пн 25.01  Линал: дз 4\n"
                "• ср 10.02 10:00  Матан: ЭКЗАМЕН, через 30 дней\n\n"
                "ПОЗЖЕ\n• вт 26.01  Линал: дз 5, через 15 дней\n"
                "• чт 11.02 10:00  Линал: ЭКЗАМЕН, через 31 день");
    CHECK_EQUAL(chat.screen(kSasha).text,
                "Доброе утро! Понедельник, 11 января\n\nЗАВТРА\n• 10:00  Матан: контрольная (общий)");
    CHECK(chat.bot.seconds_to_next_event(chat.now) == 24 * 3600);

    for (int minutes = 1; minutes < 24 * 60; ++minutes) {
        chat.now += 60;
        chat.tick();
    }
    CHECK(chat.messages(kEgor) == 1 && chat.messages(kSasha) == 1);
    chat.now += 60;
    chat.tick();
    CHECK(chat.messages(kEgor) == 2 && chat.messages(kSasha) == 2);
}

void test_digest_shows_distant_items() {
    Chat chat({kEgor}, at(kMonday, 7));
    chat.store.add_item(make(Kind::Homework, "Проект", "кт2", kMonday + 35, 1439, {kEgor}), chat.now);
    chat.now = at(kMonday, 8);
    chat.tick();
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Доброе утро! Понедельник, 11 января\n\nНа ближайшие 2 недели ничего нет.\n\n"
                "ПОЗЖЕ\n• пн 15.02 23:59  Проект: кт2, через 35 дней");

    for (int i = 1; i <= 7; ++i) {
        chat.store.add_item(make(Kind::Exam, "Предмет", "", kMonday + 35 + i, 600, {kEgor}), chat.now);
    }
    chat.now = at(kMonday + 1, 8);
    chat.tick();
    const auto& text = chat.screen(kEgor).text;
    CHECK(contains(text, "сб 20.02") == false && contains(text, "пт 19.02 10:00"));
    CHECK(text.ends_with("\n\nИ ещё 3, все в /list"));
}

void test_long_break() {
    Chat chat({kEgor, kSasha}, at(kMonday, 12));
    chat.bot.on_connection(chat.now);  // the first time there is nothing to compare with
    for (int i = 0; i < 36; ++i) {
        chat.now += 600;
        chat.bot.on_connection(chat.now);
    }
    chat.now += 5 * 3600;  // a short one is not worth a message
    chat.bot.on_connection(chat.now);
    chat.tick();
    CHECK(chat.messages(kEgor) == 0);

    chat.now = at(kMonday + 2, 6);
    chat.bot.on_connection(chat.now);
    chat.bot.on_connection(chat.now + 1);
    chat.tick();
    CHECK(chat.messages(kEgor) == 1 && chat.messages(kSasha) == 1);
    CHECK(contains(chat.screen(kEgor).text, "без связи с Telegram примерно с пн 11.01 23:00"));
}

void test_missed_digest() {
    Chat chat({kEgor}, at(kMonday - 1, 12));
    chat.now = at(kMonday, 21, 59);  // the bot was down all day
    chat.tick();
    CHECK_EQUAL(chat.screen(kEgor).text, "Понедельник, 11 января\n\nДедлайнов нет.");
    CHECK(chat.messages(kEgor) == 1);

    chat.now = at(kMonday + 1, 22);  // too late, waits for the morning
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
    CHECK(chat.bot.seconds_to_next_event(chat.now) == 10 * 3600);
    chat.now = at(kMonday + 2, 8);
    chat.tick();
    CHECK(chat.messages(kEgor) == 2);
}

void test_unsent_digest_is_replaced() {
    Store store(":memory:");
    Bot bot(store, {kEgor}, at(kMonday - 1, 12));
    store.drop_outgoing(store.next_outgoing(at(kMonday, 8))->id);  // commands
    bot.tick(at(kMonday, 21));
    bot.tick(at(kMonday + 1, 8));
    const auto digest = store.next_outgoing(at(kMonday + 1, 8));
    CHECK(digest && digest->params.at("text").get<std::string>().find("Вторник") != std::string::npos);
    store.drop_outgoing(digest->id);
    CHECK(!store.next_outgoing(at(kMonday + 1, 8)));

    // Nobody needs an answer from the day before.
    store.enqueue("sendMessage", {{"text", "old"}}, at(kMonday, 8));
    store.enqueue("sendMessage", {{"text", "new"}}, at(kMonday + 1, 8));
    CHECK(store.next_outgoing(at(kMonday + 1, 9))->params.at("text") == "new");
}

void test_settings() {
    Chat chat({kEgor}, at(kMonday, 7));
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "09:00");
    CHECK(chat.toast == "Сводка будет в 09:00");
    CHECK(chat.has_button(kEgor, "• 09:00 •"));
    chat.now = at(kMonday, 8);
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
    chat.press(kEgor, "Выключить сводку");
    chat.press(kEgor, "Пока не включу");
    chat.now = at(kMonday, 9);
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
    chat.now = at(kMonday, 15);
    chat.press(kEgor, "Включить сводку");
    chat.tick();  // not in the middle of the day
    CHECK(chat.messages(kEgor) == 1);
    chat.now = at(kMonday + 1, 9);
    chat.tick();
    CHECK(chat.messages(kEgor) == 2);
}

void test_pings() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Контрольная", "Матан", "", kMonday + 3, "18:00", "Обоим");
    const auto sasha_messages = chat.messages(kSasha);
    chat.press(kEgor, "Напомнить отдельно");
    chat.press(kEgor, "за день");
    CHECK(chat.toast == "Напомню за день");
    chat.press(kEgor, "за 3 часа");
    chat.press(kEgor, "за час");
    chat.press(kEgor, "✅ за час");
    CHECK(chat.toast == "Не напомню");
    CHECK(contains(chat.screen(kEgor).text, "Напомню: за день, за 3 часа\n"));
    chat.press(kEgor, "‹ Назад");
    CHECK(contains(chat.screen(kEgor).text, "Напомню: за день, за 3 часа"));

    // Every minute until the due time, without digests.
    for (const auto user : {kEgor, kSasha}) {
        User settings = chat.store.user(user);
        settings.paused = true;
        settings.pause_day = kMonday + 100;
        chat.store.save_user(settings);
    }
    const auto start = chat.messages(kEgor);
    std::vector<std::int64_t> times;
    std::vector<std::string> texts;
    while (chat.now < at(kMonday + 3, 19)) {
        const auto before = chat.messages(kEgor);
        const auto wait = chat.bot.seconds_to_next_event(chat.now);
        chat.tick();
        if (chat.messages(kEgor) > before) {
            CHECK(wait == 0);
            times.push_back(chat.now);
            texts.push_back(chat.screen(kEgor).text);
        }
        chat.now += 60;
    }
    CHECK(chat.messages(kEgor) == start + 2);
    CHECK((times == std::vector<std::int64_t>{at(kMonday + 2, 18), at(kMonday + 3, 15)}));
    CHECK_EQUAL(texts.at(0),
                "Напоминаю: до срока 1 день\n\nКонтрольная: Матан\nСрок: завтра 18:00\n"
                "Кому: обоим\nНапомню: за 3 часа");
    CHECK_EQUAL(texts.at(1),
                "Напоминаю: до срока 3 ч\n\nКонтрольная: Матан\nСрок: сегодня 18:00\nКому: обоим");
    CHECK(chat.messages(kSasha) == sasha_messages);  // reminders are personal
}

void test_pings_of_finished_items() {
    Chat chat({kEgor});
    const auto with_ping = [&](const char* subject) {
        const auto id =
            chat.store.add_item(make(Kind::Homework, subject, "", kMonday, 1080, {kEgor}), chat.now);
        chat.store.save_ping({id, kEgor, 180, at(kMonday, 15), false});
        return id;
    };
    chat.store.set_done(with_ping("Сделано"), kEgor, true, chat.now);
    chat.store.delete_item(with_ping("Удалено"), chat.now);
    CHECK(!chat.store.next_ping_time());
    with_ping("Осталось");

    chat.now = at(kMonday, 15, 50);  // the bot was down at the right moment
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
    CHECK(contains(chat.screen(kEgor).text, "Напоминаю: до срока 2 ч 10 мин\n\nДомашка: Осталось"));
    chat.press(kEgor, "✅ Готово");
    CHECK_EQUAL(chat.screen(kEgor).text, "Дедлайнов нет.");

    with_ping("Опоздал");
    chat.now = at(kMonday, 18, 5);  // the due time has passed as well
    chat.tick();
    CHECK(chat.messages(kEgor) == 1 && !chat.store.next_ping_time());
}

void test_pings_follow_the_due_time() {
    Chat chat;
    chat.type(kSasha, "/start");
    chat.add(kEgor, "Домашка", "Алгосы", "", kMonday + 5, "18:00", "Обоим");
    const auto id = chat.store.active_items(kEgor, chat.now).at(0).id;
    chat.press(kEgor, "Напомнить отдельно");
    chat.press(kEgor, "за день");
    chat.press(kEgor, "за час");
    chat.press(kSasha, "Открыть");
    chat.press(kSasha, "Напомнить отдельно");
    chat.press(kSasha, "за 3 часа");

    // Sasha moves the item to tomorrow, 08:30: a day before that has already passed.
    chat.press(kSasha, "‹ Назад");
    chat.press(kSasha, "Изменить");
    chat.press(kSasha, "Срок");
    chat.press(kSasha, "Завтра");
    chat.type(kSasha, "8:30");
    chat.press(kSasha, "Сохранить");
    CHECK(contains(chat.screen(kEgor).text, "Напомню: за час"));
    CHECK(!contains(chat.screen(kEgor).text, "за день"));
    CHECK(contains(chat.screen(kSasha).text, "Напомню: за 3 часа"));
    CHECK(chat.store.next_ping_time() == at(kMonday + 1, 5, 30));

    // Without time the reminder is moved to the closest suitable moment.
    chat.type(kEgor, "/list");
    chat.press(kEgor, "1");
    chat.press(kEgor, "Изменить");
    chat.press(kEgor, "Срок");
    chat.press(kEgor, "Завтра");
    chat.press(kEgor, "Без времени");
    chat.press(kEgor, "Кому");
    chat.press(kEgor, "Мне");
    chat.press(kEgor, "Сохранить");
    CHECK(contains(chat.screen(kEgor).text, "Напомню: накануне в 20:00, в тот же день в 18:00"));
    CHECK(chat.store.next_ping_time() == at(kMonday, 20));
    CHECK(chat.store.pings(id).size() == 2);  // Sasha has nothing to be reminded of
}

void test_ping_choices() {
    Chat chat({kEgor}, at(kMonday, 16));
    const auto open = [&](int minute) {
        const auto id =
            chat.store.add_item(make(Kind::Homework, "Алгосы", "", kMonday, minute, {kEgor}), chat.now);
        chat.type(kEgor, "/list");
        chat.press_data(kEgor, chat.screen(kEgor).message_id, "ping:" + std::to_string(id) + ":mine:0");
        return ":" + std::to_string(id) + ":mine:0";
    };
    const auto tail = open(1080);
    CHECK(chat.has_button(kEgor, "за час") && !chat.has_button(kEgor, "за 3 часа"));
    chat.press_data(kEgor, chat.screen(kEgor).message_id, "ping180" + tail);
    CHECK(chat.toast == "Это время уже прошло");
    chat.press_data(kEgor, chat.screen(kEgor).message_id, "ping7" + tail);
    CHECK(chat.toast == "Эта кнопка уже не работает");
    open(990);
    CHECK(contains(chat.screen(kEgor).text, "напомнить уже не успею"));
    open(-1);
    CHECK(chat.has_button(kEgor, "в тот же день в 18:00") && !chat.has_button(kEgor, "накануне в 20:00"));
}

constexpr const char* kApp = "https://app.test/";

void test_app_round_trip() {
    Chat chat({kEgor, kSasha}, at(kMonday, 9), kApp);
    chat.type(kSasha, "/start");
    CHECK(chat.links.empty());
    chat.now += 15;
    chat.tick();
    CHECK(contains(chat.screen(kEgor).text, "Появилась кнопка «Календарь»"));

    const auto change = [&](const json& data) { chat.send_app_data(kEgor, data.dump()); };
    change({{"v", 1},
            {"add",
             {{{"k", 0}, {"s", "Алгосы"}, {"n", "дз 7"}, {"d", kMonday + 1}, {"m", 1080}, {"w", 1}, {"p", {180, 60}}},
              {{"k", 2}, {"s", "Матан"}, {"n", ""}, {"d", kMonday + 9}, {"m", -1}, {"w", 3}, {"p", {1680}}},
              {{"k", 1}, {"s", "Линал"}, {"n", ""}, {"d", kMonday + 2}, {"m", 600}, {"w", 2}, {"p", {180}}}}}});
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Добавлено\n• завтра 18:00  Алгосы: дз 7\n• ср 20.01  Матан: ЭКЗАМЕН (общий)\n"
                "• ср 13.01 10:00  Линал: контрольная");
    CHECK(contains(chat.screen(kSasha).text, "Новый дедлайн\n\nКонтрольная: Линал"));
    CHECK(chat.store.next_ping_time() == at(kMonday + 1, 15));
    CHECK(chat.store.pings(3).empty());  // no reminders about somebody else's item

    // The answer brings the new data.
    auto data = chat.app_data(kEgor);
    CHECK(data.at("v") == 1 && data.at("t") == chat.now && data.at("m") == 0);
    CHECK(data.at("u") == json({"Саша"}));
    CHECK(data.at("s").size() == 3);
    CHECK(data.at("i") ==
          json::array({json::array({1, 0, "Алгосы", "дз 7", kMonday + 1, 1080, 1, {180, 60}}),
                       json::array({3, 1, "Линал", "", kMonday + 2, 600, 2, json::array()}),
                       json::array({2, 2, "Матан", "", kMonday + 9, -1, 3, json::array({1680})})}));

    change({{"v", 1},
            {"edit", {{{"id", 1}, {"k", 0}, {"s", "Алгосы"}, {"n", "дз 8"}, {"d", kMonday + 1}, {"m", 1080}, {"w", 1}, {"p", {60}}}}},
            {"done", {2}},
            {"del", {3, 77}}});
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Изменено\n• завтра 18:00  Алгосы: дз 8\n\nГотово\n• ср 20.01  Матан: ЭКЗАМЕН (общий)\n\n"
                "Удалено\n• ср 13.01 10:00  Линал: контрольная\n\nНе получилось\n• Одного из дедлайнов уже нет.");
    CHECK(contains(chat.screen(kSasha).text, "Дедлайн удалён"));
    CHECK(chat.app_data(kEgor).at("i").size() == 1);
    CHECK(chat.store.next_ping_time() == at(kMonday + 1, 17));

    // Sasha has not done the exam; the button of his is refreshed a bit later.
    chat.now += 15;
    chat.tick();
    CHECK_EQUAL(chat.screen(kSasha).text, "Календарь обновлён.");
    data = chat.app_data(kSasha);
    CHECK(data.at("i").size() == 1 && data.at("i").at(0).at(2) == "Матан" && data.at("i").at(0).at(6) == 3);
}

void test_app_digest_settings() {
    Chat chat({kEgor, kSasha}, at(kMonday, 12), kApp);
    const auto change = [&](const json& settings) {
        chat.send_app_data(kEgor, json{{"v", 1}, {"g", settings}}.dump());
        return chat.screen(kEgor).text;
    };
    CHECK_EQUAL(change({{"t", 555}, {"p", -1}}), "Настройки\n• Сводка приходит каждый день в 09:15 по Москве.");
    CHECK(chat.app_data(kEgor).at("g") == json({{"t", 555}, {"p", -1}}));
    CHECK_EQUAL(change({{"t", 555}, {"p", kMonday + 5}}), "Настройки\n• Сводка выключена. Снова придёт: сб 16.01 в 09:15.");
    CHECK(chat.app_data(kEgor).at("g") == json({{"t", 555}, {"p", kMonday + 5}}));
    CHECK(contains(change({{"t", 480}, {"p", 0}}), "Раз в 2 недели"));
    CHECK(chat.app_data(kEgor).at("g").at("p") == 0);
    CHECK(chat.store.user(kEgor).pause_day == kMonday + 14);
    chat.now += 5 * 86400;
    change({{"t", 540}, {"p", 0}});  // a new time does not move the reminder
    CHECK(chat.store.user(kEgor).pause_day == kMonday + 14);

    const auto before = chat.store.user(kEgor);
    for (const json& bad : std::vector<json>{{{"t", 1320}, {"p", -1}}, {{"t", -1}, {"p", -1}}, {{"t", 480}},
                                             {{"t", 480}, {"p", -2}}, {{"t", 480}, {"p", 5}},
                                             {{"t", 480}, {"p", INT64_MAX}}, {{"p", -1}}, {{"t", "8"}, {"p", -1}},
                                             json(nullptr), json(5), json::array({480, -1})}) {
        CHECK(contains(change(bad), "Непонятные настройки сводки"));
    }
    const auto after = chat.store.user(kEgor);
    CHECK(after.paused == before.paused && after.digest_minute == before.digest_minute);
    CHECK(!chat.store.user(kSasha).paused);

    // Settings changed in the chat reach the button too.
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "Включить сводку");
    chat.now += 15;
    chat.tick();
    CHECK(chat.app_data(kEgor).at("g").at("p") == -1);
    chat.type(kEgor, "/start");
    chat.press(kEgor, "Настроить сводку");
    CHECK(chat.has_button(kEgor, "Выключить сводку"));
}

void test_app_button_is_refreshed() {
    Chat chat({kEgor}, at(kMonday, 9), kApp);
    chat.now += 15;
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
    chat.now += 3600;
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);  // nothing has changed

    chat.store.add_item(make(Kind::Homework, "Алгосы", "", kMonday + 1, -1, {kEgor}), chat.now);
    chat.type(kEgor, "/list");
    chat.press(kEgor, "1");
    chat.press(kEgor, "✅ Готово");
    CHECK(chat.bot.seconds_to_next_event(chat.now) == 15);
    chat.now += 10;
    chat.press_data(kEgor, chat.screen(kEgor).message_id, "undo:1:mine:0");
    chat.now += 10;
    chat.tick();
    CHECK(chat.messages(kEgor) == 2);  // several changes in a row are one message
    chat.now += 5;
    chat.tick();
    CHECK_EQUAL(chat.screen(kEgor).text, "Календарь обновлён.");
    CHECK(chat.messages(kEgor) == 2);  // the previous one is removed
    CHECK(chat.app_data(kEgor).at("i").size() == 1);

    // Without the page nothing of this happens.
    Chat plain({kEgor});
    plain.add(kEgor, "Домашка", "Алгосы", "", kMonday + 1, "", "");
    plain.now += 60;
    plain.tick();
    CHECK(plain.links.empty());
}

// After an upgrade the old button is replaced once.
void test_app_upgrade() {
    Store store(":memory:");
    store.set_state("app_shown:" + std::to_string(kEgor), 1);
    const auto start = [&](std::int64_t now) {
        Bot bot(store, {kEgor}, now, kApp);
        bot.tick(now + 15);
        std::vector<std::string> texts;
        while (const auto request = store.next_outgoing(now)) {
            if (request->method == "sendMessage") texts.push_back(request->params.at("text"));
            bot.on_sent(*request, {{"message_id", 1}}, now);
        }
        return texts;
    };
    const auto texts = start(at(kMonday, 9));
    CHECK(texts.size() == 1 && contains(texts.at(0), "появилась кнопка «Сводка»"));
    CHECK(start(at(kMonday, 10)).empty());
}

void test_app_rejects_bad_data() {
    Chat chat({kEgor, kSasha}, at(kMonday, 9), kApp);
    chat.type(kSasha, "/start");
    const auto secret =
        chat.store.add_item(make(Kind::Homework, "Секрет", "", kMonday + 1, -1, {kSasha}), chat.now);
    for (const char* text : {"", "null", "[]", "{", "42", "{\"v\":2}", "{\"v\":\"1\"}"}) {
        chat.send_app_data(kEgor, text);
        CHECK(contains(chat.screen(kEgor).text, "Страница устарела"));
    }
    chat.send_app_data(kEgor, "{\"v\":1}");
    CHECK_EQUAL(chat.screen(kEgor).text, "Изменений нет.");

    const json good = {{"k", 0}, {"s", "Алгосы"}, {"n", ""}, {"d", kMonday + 1}, {"m", 600}, {"w", 1}, {"p", {60}}};
    const std::vector<std::pair<const char*, json>> spoiled = {
        {"k", 3}, {"k", "0"}, {"k", nullptr}, {"s", ""}, {"s", 5}, {"s", " \n"}, {"d", kMonday - 1},
        {"d", "x"}, {"d", 1e300}, {"d", kMonday + 100000}, {"d", INT64_MAX}, {"m", 1440}, {"m", -2},
        {"w", 0}, {"w", 4}, {"w", -1}};
    for (const auto& [key, value] : spoiled) {
        json item = good;
        item[key] = value;
        chat.send_app_data(kEgor, json{{"v", 1}, {"add", json::array({item})}}.dump());
        CHECK(chat.screen(kEgor).text.starts_with("Не получилось\n"));
        CHECK(chat.store.active_items(kEgor, chat.now).empty());
    }
    for (const json& value : {json(5), json("x"), json::object(), json::array({1, "2", nullptr, 1.5})}) {
        chat.send_app_data(kEgor, json{{"v", 1}, {"add", value}, {"edit", value}, {"done", value}, {"del", value}}.dump());
        CHECK(!chat.last.malformed);
    }

    // Somebody else's item cannot be touched, and its name is not shown.
    json stolen = good;
    stolen["id"] = secret;
    chat.send_app_data(kEgor, json{{"v", 1}, {"edit", json::array({stolen})}, {"done", {secret}}, {"del", {secret}}}.dump());
    CHECK(!contains(chat.screen(kEgor).text, "Секрет"));
    const auto item = chat.store.item(secret);
    CHECK(item && item->subject == "Секрет" && !item->assignees.at(0).done);

    json odd = good;  // unknown reminders are ignored
    odd["p"] = {60, 61, "180", nullptr};
    chat.send_app_data(kEgor, json{{"v", 1}, {"add", json::array({odd})}}.dump());
    CHECK(chat.store.pings(secret + 1).size() == 1);

    chat.send_app_data(kStranger, json{{"v", 1}, {"add", json::array({good})}}.dump());
    CHECK(chat.last.stranger == kStranger && chat.messages(kStranger) == 0);
}

void test_app_link_is_limited() {
    Chat chat({kEgor}, at(kMonday, 9), kApp);
    std::string title;
    for (int i = 0; i < 75; ++i) title += "ы😀";
    for (int i = 0; i < 60; ++i) {
        chat.store.add_item(make(Kind::Homework, "Предмет " + std::to_string(i), title, kMonday + i, -1, {kEgor}), chat.now);
    }
    chat.now += 15;
    chat.tick();
    const auto data = chat.app_data(kEgor);  // checks the length
    const auto shown = data.at("i").size();
    CHECK(shown > 5 && data.at("m") == 60 - shown);
    CHECK(data.at("i").at(0).at(2) == "Предмет 0");  // the nearest ones are kept

    std::vector<std::int64_t> ids;
    for (int i = 1; i <= 60; ++i) ids.push_back(i);
    chat.send_app_data(kEgor, json{{"v", 1}, {"done", ids}}.dump());  // the length of the answer
    CHECK(chat.store.active_items(kEgor, chat.now).empty());
}

// Runs the clock day by day at 07:59, 08:00 and 12:00 and notes the days with a message.
std::vector<std::int64_t> message_days(Chat& chat, std::int64_t user, int days) {
    std::vector<std::int64_t> result;
    const auto first = msk::day_of(chat.now) + 1;
    for (auto day = first; day < first + days; ++day) {
        for (const auto time : {at(day, 7, 59), at(day, 8), at(day, 12)}) {
            chat.now = time;
            const auto before = chat.messages(user);
            const bool due = chat.bot.seconds_to_next_event(chat.now - 1) == 1;
            chat.tick();
            if (chat.messages(user) == before) continue;
            CHECK(time == at(day, 8) && due);
            result.push_back(day - kMonday);
        }
    }
    return result;
}

void test_pause_for_a_time() {
    Chat chat({kEgor}, at(kMonday, 12));
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "Выключить сводку");
    chat.press(kEgor, "3 дня");
    CHECK(contains(chat.screen(kEgor).text, "Снова придёт: чт 14.01 в 08:00."));
    CHECK((message_days(chat, kEgor, 5) == std::vector<std::int64_t>{3, 4, 5}));
    CHECK(!contains(chat.screen(kEgor).text, "снова включена"));  // only the first time

    // Up to a chosen date.
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "Выключить сводку");
    chat.press(kEgor, "Выбрать дату");
    CHECK(!chat.has_button(kEgor, "Сегодня") && !chat.has_button(kEgor, "16"));
    chat.press(kEgor, "›");
    chat.press(kEgor, "‹");
    chat.press(kEgor, "18");
    CHECK(contains(chat.screen(kEgor).text, "Снова придёт: пн 18.01"));
    chat.now = at(kMonday + 7, 8);
    chat.tick();
    CHECK(chat.screen(kEgor).text.starts_with("Сводка снова включена.\n\nДоброе утро! Понедельник, 18 января"));

    // The bot was down on the day of return.
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "Выключить сводку");
    chat.press(kEgor, "Неделя");
    chat.now = at(kMonday + 20, 9);
    chat.tick();
    CHECK(chat.screen(kEgor).text.starts_with("Сводка снова включена."));
    chat.tick();
    CHECK(!chat.store.user(kEgor).paused);
}

void test_pause_without_end() {
    Chat chat({kEgor, kSasha}, at(kMonday, 12));
    chat.store.add_item(make(Kind::Homework, "Алгосы", "", kMonday + 20, -1, {kEgor}), chat.now);
    chat.store.add_item(make(Kind::Homework, "Физра", "", kMonday + 1, -1, {kEgor}), chat.now);
    chat.store.add_item(make(Kind::Exam, "Матан", "", kMonday + 29, 600, {kEgor}), chat.now);
    chat.type(kEgor, "/settings");
    chat.press(kEgor, "Выключить сводку");
    chat.press(kEgor, "Пока не включу");
    CHECK(contains(chat.screen(kEgor).text, "Раз в 2 недели буду об этом напоминать"));
    CHECK((message_days(chat, kEgor, 27) == std::vector<std::int64_t>{14}));
    CHECK(chat.messages(kSasha) == 27);  // the other user is not affected
    CHECK_EQUAL(chat.screen(kEgor).text,
                "Напоминаю: утренняя сводка выключена.\nДедлайнов на ближайшие 2 недели: 1.");
    CHECK((message_days(chat, kEgor, 20) == std::vector<std::int64_t>{28, 42}));

    // Both ways out are in the reminder itself.
    const auto reminder = chat.screen(kEgor);
    chat.press(kEgor, "Выключить на срок");
    chat.press(kEgor, "2 недели");
    CHECK(!chat.store.user(kEgor).pause_open);
    chat.press_data(kEgor, reminder.message_id, *Chat::find(reminder, "Включить сводку"));
    CHECK(chat.toast == "Сводка включена" && chat.has_button(kEgor, "Выключить сводку"));
    CHECK((message_days(chat, kEgor, 2) == std::vector<std::int64_t>{48, 49}));

    chat.type(kEgor, "/settings");
    for (const char* data : {"off", "off:for", "off:for:-1", "off:for:9999", "off:day:0", "off:day:99999",
                             "off:month:x", "off:what:1", "pause:x"}) {
        chat.press_data(kEgor, chat.screen(kEgor).message_id, data);
        CHECK(!chat.store.user(kEgor).paused);
    }
}

void test_new_user_gets_no_digest_at_once() {
    Chat chat({kEgor}, at(kMonday, 14));
    chat.tick();
    CHECK(chat.messages(kEgor) == 0);
    chat.now = at(kMonday + 1, 8);
    chat.tick();
    CHECK(chat.messages(kEgor) == 1);
}

void test_long_texts() {
    Chat chat({kEgor}, at(kMonday, 7));
    std::string huge;
    for (int i = 0; i < 600; ++i) huge += "ж😀 ";
    chat.type(kEgor, "/add");
    chat.press(kEgor, "Домашка");
    chat.type(kEgor, huge);
    chat.type(kEgor, huge);
    chat.press(kEgor, "Завтра");
    chat.press(kEgor, "Без времени");
    chat.press(kEgor, "Сохранить");
    const auto item = chat.store.active_items(kEgor, chat.now).at(0);
    for (int i = 0; i < 40; ++i) chat.store.add_item(item, chat.now);

    // The limits are checked on delivery.
    chat.type(kEgor, "/list");
    CHECK(chat.has_button(kEgor, "10") && !chat.has_button(kEgor, "11"));
    for (int i = 0; i < 4; ++i) chat.press(kEgor, "›");
    CHECK(chat.has_button(kEgor, "41") && !chat.has_button(kEgor, "›"));
    chat.now = at(kMonday, 8);
    chat.tick();
    CHECK(chat.screen(kEgor).text.find("все в /list") != std::string::npos);
}

void test_updates() {
    Chat chat;
    chat.type(kStranger, "привет");
    CHECK(chat.last.stranger == kStranger);
    CHECK(chat.messages(kStranger) == 0);
    chat.press_data(kStranger, 1, "add");
    CHECK(chat.last.stranger == kStranger && chat.messages(kStranger) == 0);

    chat.type(kEgor, "/start");
    chat.handle(json(chat.last_update));  // delivered twice
    CHECK(chat.messages(kEgor) == 1);

    chat.handle({{"update_id", 900}, {"message", {{"from", json::object()}, {"chat", json::object()}}}});
    CHECK(chat.last.malformed);
    chat.handle({{"update_id", 901},
                 {"message", {{"from", {{"id", kEgor}}}, {"chat", {{"id", -5}, {"type", "group"}}}}}});
    CHECK(!chat.last.malformed && !chat.last.stranger);
    chat.handle({{"update_id", 902}, {"poll", {{"id", "x"}}}});
    CHECK(!chat.last.malformed);
    CHECK(chat.messages(kEgor) == 1);
}

}  // namespace

void bot_tests() {
    test_add_for_both();
    test_assign_to_friend();
    test_private_items_are_private();
    test_edit();
    test_edit_of_deleted_item();
    test_old_buttons();
    test_past_time();
    test_calendar();
    test_digest();
    test_digest_shows_distant_items();
    test_long_break();
    test_missed_digest();
    test_unsent_digest_is_replaced();
    test_settings();
    test_pings();
    test_pings_of_finished_items();
    test_pings_follow_the_due_time();
    test_ping_choices();
    test_pause_for_a_time();
    test_pause_without_end();
    test_app_round_trip();
    test_app_digest_settings();
    test_app_button_is_refreshed();
    test_app_upgrade();
    test_app_rejects_bad_data();
    test_app_link_is_limited();
    test_new_user_gets_no_digest_at_once();
    test_long_texts();
    test_updates();
}
