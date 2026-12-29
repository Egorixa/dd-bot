#pragma once

#include <cstdint>
#include <string>

// Moscow calendar. Moscow has no daylight saving time, so the offset is fixed.
// A "day" is the number of days since 1970-01-01, a "minute" is counted from midnight,
// a "month" is year * 12 + (month - 1).
namespace msk {

std::int64_t day_of(std::int64_t utc);
int minute_of(std::int64_t utc);
std::int64_t to_utc(std::int64_t day, int minute);

int weekday(std::int64_t day);  // 0 is Monday
int day_of_month(std::int64_t day);
int month_of(std::int64_t day);
std::int64_t first_day(int month);

std::string clock(int minute);                  // 08:00
std::string day_short(std::int64_t day);        // пт 15.01
std::string day_long(std::int64_t day);         // Пятница, 15 января
std::string month_title(int month);             // Январь 2027
std::string iso_date(std::int64_t day);         // 2027-01-15

}  // namespace msk
