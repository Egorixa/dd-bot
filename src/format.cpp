#include "format.hpp"

#include "msk_time.hpp"

namespace {

constexpr std::int64_t kHomeworkHorizon = 14;
constexpr std::int64_t kExamHorizon = 30;
constexpr std::size_t kLaterItems = 5;

bool starts_character(char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }

std::string due_time(const Item& item) {
    return item.has_time ? msk::clock(msk::minute_of(item.due_at)) : std::string();
}

std::string digest_line(const Item& item, std::int64_t today, bool with_count) {
    const std::int64_t day = msk::day_of(item.due_at);
    std::string when;
    if (day != today && day != today + 1) when = msk::day_short(day);
    if (item.has_time) when += (when.empty() ? "" : " ") + due_time(item);

    std::string line = "• " + (when.empty() ? "" : when + "  ") + item_name(item);
    if (with_count) line += ", через " + days_count(day - today);
    return line;
}

}  // namespace

std::size_t utf16_length(std::string_view text) {
    std::size_t length = 0;
    for (const char c : text) {
        if (starts_character(c)) length += static_cast<unsigned char>(c) >= 0xF0 ? 2 : 1;
    }
    return length;
}

std::string clean_text(std::string_view text, std::size_t limit) {
    std::string result;
    std::size_t characters = 0;
    bool space = false;
    for (std::size_t i = 0; i < text.size();) {
        std::size_t next = i + 1;
        while (next < text.size() && !starts_character(text[next])) ++next;
        if (static_cast<unsigned char>(text[i]) <= ' ') {
            space = !result.empty();
        } else {
            if (characters + (space ? 1 : 0) >= limit) return result + "…";
            if (space) {
                result += ' ';
                ++characters;
                space = false;
            }
            result.append(text.substr(i, next - i));
            ++characters;
        }
        i = next;
    }
    return result;
}

std::string days_count(std::int64_t days) {
    const auto tens = days % 100;
    const auto ones = days % 10;
    const char* word = "дней";
    if (tens < 11 || tens > 14) {
        if (ones == 1) word = "день";
        if (ones >= 2 && ones <= 4) word = "дня";
    }
    return std::to_string(days) + " " + word;
}

std::string base64url(std::string_view data) {
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    unsigned buffer = 0;
    int bits = 0;
    for (const char c : data) {
        buffer = (buffer << 8 | static_cast<unsigned char>(c)) & 0xFFFFFF;
        for (bits += 8; bits >= 6; bits -= 6) result += alphabet[buffer >> (bits - 6) & 63];
    }
    if (bits > 0) result += alphabet[buffer << (6 - bits) & 63];
    return result;
}

std::string kind_name(Kind kind) {
    switch (kind) {
        case Kind::Homework: return "Домашка";
        case Kind::Test: return "Контрольная";
        case Kind::Exam: return "Экзамен";
    }
    return "";
}

std::string due_short(const Item& item, std::int64_t today) {
    const std::int64_t day = msk::day_of(item.due_at);
    std::string text = day == today       ? "сегодня"
                       : day == today + 1 ? "завтра"
                                          : msk::day_short(day);
    if (item.has_time) text += " " + due_time(item);
    return text;
}

std::string item_name(const Item& item) {
    std::string text = item.subject + ": ";
    switch (item.kind) {
        case Kind::Homework: text += item.title.empty() ? "домашка" : item.title; break;
        case Kind::Test: text += "контрольная"; break;
        case Kind::Exam: text += "ЭКЗАМЕН"; break;
    }
    if (item.kind != Kind::Homework && !item.title.empty()) text += ", " + item.title;
    if (item.assignees.size() > 1) text += " (общий)";
    return text;
}

std::vector<int> ping_choices(bool has_time) {
    if (has_time) return {24 * 60, 3 * 60, 60};
    return {28 * 60, 6 * 60};
}

std::string ping_name(int before) {
    switch (before) {
        case 24 * 60: return "за день";
        case 3 * 60: return "за 3 часа";
        case 60: return "за час";
        case 28 * 60: return "накануне в 20:00";
        case 6 * 60: return "в тот же день в 18:00";
        default: return "за " + time_left(before * 60);
    }
}

std::int64_t ping_time(const Item& item, int before) {
    const std::int64_t end = item.has_time ? item.due_at : item.due_at + 1;
    return end - static_cast<std::int64_t>(before) * 60;
}

int convert_ping(int before, bool has_time) {
    const bool day_before = before >= 24 * 60;
    if (has_time) return before == 28 * 60 ? 24 * 60 : before == 6 * 60 ? 3 * 60 : before;
    return day_before ? 28 * 60 : 6 * 60;
}

std::string time_left(std::int64_t seconds) {
    const std::int64_t minutes = (seconds + 59) / 60;
    if (minutes >= 24 * 60 && minutes % (24 * 60) == 0) return days_count(minutes / (24 * 60));
    const auto hours = minutes / 60;
    const auto rest = minutes % 60;
    std::string text = hours > 0 ? std::to_string(hours) + " ч" : "";
    if (rest > 0 || hours == 0) text += (hours > 0 ? " " : "") + std::to_string(rest) + " мин";
    return text;
}

std::string list_text(const std::string& title, const std::vector<Item>& items, std::size_t first,
                      std::size_t count, std::int64_t now) {
    std::string text = title + "\n";
    for (std::size_t i = first; i < items.size() && i < first + count; ++i) {
        text += "\n" + std::to_string(i + 1) + ". " + due_short(items[i], msk::day_of(now)) + "  " +
                item_name(items[i]);
        if (items[i].due_at < now) text += " (просрочено)";
    }
    return text;
}

std::string digest_text(const std::vector<Item>& items, std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    std::string text = msk::minute_of(now) < 12 * 60 ? "Доброе утро! " : "";
    text += msk::day_long(today);
    if (items.empty()) return text + "\n\nДедлайнов нет.";

    std::vector<Item> near, later;
    for (const auto& item : items) {
        const auto horizon = item.kind == Kind::Homework ? kHomeworkHorizon : kExamHorizon;
        (msk::day_of(item.due_at) > today + horizon ? later : near).push_back(item);
    }

    const char* section = "";
    std::size_t hidden = 0;
    const auto add = [&](const Item& item, const char* own_section, bool with_count) {
        std::string block = "\n";
        if (std::string_view(section) != own_section) block += "\n" + std::string(own_section) + "\n";
        block += digest_line(item, today, with_count);
        if (hidden > 0 || utf16_length(text) + utf16_length(block) > kMaxMessage) {
            ++hidden;
            return;
        }
        section = own_section;
        text += block;
    };

    for (const auto& item : near) {
        const std::int64_t day = msk::day_of(item.due_at);
        add(item,
            item.due_at < now  ? "ПРОСРОЧЕНО"
            : day == today     ? "СЕГОДНЯ"
            : day == today + 1 ? "ЗАВТРА"
                               : "ДАЛЬШЕ",
            item.kind != Kind::Homework && day > today + 1);
    }
    if (near.empty()) text += "\n\nНа ближайшие 2 недели ничего нет.";
    // Nothing should look forgotten, but a whole semester is too much for every morning.
    for (std::size_t i = 0; i < later.size(); ++i) {
        if (i < kLaterItems) {
            add(later[i], "ПОЗЖЕ", true);
        } else {
            ++hidden;
        }
    }
    if (hidden > 0) text += "\n\nИ ещё " + std::to_string(hidden) + ", все в /list";
    return text;
}
