#include "msk_time.hpp"

#include <array>
#include <chrono>
#include <cstdio>

namespace msk {
namespace {

constexpr std::int64_t kOffset = 3 * 3600;
constexpr std::int64_t kDay = 24 * 3600;

constexpr std::array kWeekdaysShort = {"пн", "вт", "ср", "чт", "пт", "сб", "вс"};
constexpr std::array kWeekdaysLong = {"Понедельник", "Вторник", "Среда",      "Четверг",
                                      "Пятница",     "Суббота", "Воскресенье"};
constexpr std::array kMonths = {"Январь", "Февраль", "Март",     "Апрель",  "Май",    "Июнь",
                                "Июль",   "Август",  "Сентябрь", "Октябрь", "Ноябрь", "Декабрь"};
constexpr std::array kMonthsGenitive = {"января",   "февраля", "марта",  "апреля",
                                        "мая",      "июня",    "июля",   "августа",
                                        "сентября", "октября", "ноября", "декабря"};

std::chrono::year_month_day civil(std::int64_t day) {
    return std::chrono::sys_days(std::chrono::days(day));
}

std::string two_numbers(const char* format, int a, int b) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, format, a, b);
    return buffer;
}

}  // namespace

std::int64_t day_of(std::int64_t utc) { return (utc + kOffset) / kDay; }

int minute_of(std::int64_t utc) { return static_cast<int>((utc + kOffset) % kDay / 60); }

std::int64_t to_utc(std::int64_t day, int minute) { return day * kDay + minute * 60 - kOffset; }

// 1970-01-01 was a Thursday.
int weekday(std::int64_t day) { return static_cast<int>((day + 3) % 7); }

int day_of_month(std::int64_t day) {
    return static_cast<int>(static_cast<unsigned>(civil(day).day()));
}

int month_of(std::int64_t day) {
    const auto date = civil(day);
    return static_cast<int>(date.year()) * 12 +
           static_cast<int>(static_cast<unsigned>(date.month())) - 1;
}

std::int64_t first_day(int month) {
    const std::chrono::year_month_day date{std::chrono::year(month / 12),
                                           std::chrono::month(static_cast<unsigned>(month % 12 + 1)),
                                           std::chrono::day(1)};
    return std::chrono::sys_days(date).time_since_epoch().count();
}

std::string clock(int minute) { return two_numbers("%02d:%02d", minute / 60, minute % 60); }

std::string day_short(std::int64_t day) {
    return std::string(kWeekdaysShort[weekday(day)]) + " " +
           two_numbers("%02d.%02d", day_of_month(day), month_of(day) % 12 + 1);
}

std::string day_long(std::int64_t day) {
    return std::string(kWeekdaysLong[weekday(day)]) + ", " + std::to_string(day_of_month(day)) +
           " " + kMonthsGenitive[month_of(day) % 12];
}

std::string iso_date(std::int64_t day) {
    const int month = month_of(day);
    return std::to_string(month / 12) + two_numbers("-%02d-%02d", month % 12 + 1, day_of_month(day));
}

std::string month_title(int month) {
    return std::string(kMonths[month % 12]) + " " + std::to_string(month / 12);
}

}  // namespace msk
