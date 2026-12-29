#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "store.hpp"

// Texts shown to people. No I/O here.

// Telegram limits a message to 4096 UTF-16 units; the rest is a reserve.
inline constexpr std::size_t kMaxMessage = 3800;

std::size_t utf16_length(std::string_view text);
// Joins lines and trims spaces. Longer than `limit` characters is cut with an ellipsis.
std::string clean_text(std::string_view text, std::size_t limit);
// 1 день, 2 дня, 5 дней
std::string days_count(std::int64_t days);

std::string base64url(std::string_view data);

std::string kind_name(Kind kind);
// сегодня 23:59 | завтра 10:00 | пт 15.01
std::string due_short(const Item& item, std::int64_t today);
// Матан: контрольная, интегралы (общий)
std::string item_name(const Item& item);

// Moments offered for a separate reminder, in minutes before the due time.
// An item without time is due at the end of the day.
std::vector<int> ping_choices(bool has_time);
std::string ping_name(int before);
std::int64_t ping_time(const Item& item, int before);
// The closest choice after the item has got or lost its time.
int convert_ping(int before, bool has_time);
// 1 день | 3 ч | 2 ч 10 мин
std::string time_left(std::int64_t seconds);

std::string list_text(const std::string& title, const std::vector<Item>& items, std::size_t first,
                      std::size_t count, std::int64_t now);
// `items` are the unfinished items of one user, sorted by due date.
std::string digest_text(const std::vector<Item>& items, std::int64_t now);
