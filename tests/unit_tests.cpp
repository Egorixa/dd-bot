#include <map>
#include <stdexcept>
#include <string>

#include "check.hpp"
#include "config.hpp"
#include "format.hpp"
#include "msk_time.hpp"

void backup_tests();
void bot_tests();

namespace {

template <typename F>
bool rejects(F f) {
    try {
        f();
    } catch (const std::invalid_argument&) {
        return true;
    }
    return false;
}

Config config_from(const std::map<std::string, std::string>& env) {
    return load_config([&](const char* name) -> const char* {
        const auto it = env.find(name);
        return it == env.end() ? nullptr : it->second.c_str();
    });
}

void test_ids() {
    CHECK(parse_ids("").empty());
    CHECK((parse_ids("1") == std::vector<std::int64_t>{1}));
    CHECK((parse_ids(" 12 , 7000000000 ") == std::vector<std::int64_t>{12, 7000000000}));
    for (const char* bad : {"abc", "1,", "1,,2", "1 2", "-5", "0", "99999999999999999999"}) {
        CHECK(rejects([&] { parse_ids(bad); }));
    }
}

void test_config() {
    const auto config = config_from({{"DDBOT_TOKEN", " 1:Ab_c-9\n"}, {"DDBOT_ALLOWED_IDS", "5"}});
    CHECK(config.token == "1:Ab_c-9");
    CHECK(config.api_base == "https://api.telegram.org");
    CHECK(config.proxy.empty());
    CHECK(config.db_path == "ddbot.db");
    CHECK(config.allowed_ids.size() == 1);
    CHECK(config_from({{"DDBOT_TOKEN", "1:a"}, {"STATE_DIRECTORY", "/s"}}).db_path == "/s/ddbot.db");
    CHECK(config.app_url.empty());
    CHECK(rejects([] { config_from({{"DDBOT_TOKEN", "1:a"}, {"DDBOT_APP_URL", "http://x"}}); }));
    CHECK(rejects([] { config_from({}); }));
    CHECK(rejects([] { config_from({{"DDBOT_TOKEN", "no-colon"}}); }));
    CHECK(rejects([] { config_from({{"DDBOT_TOKEN", "1:a/../b"}}); }));
}

void test_time() {
    // 2027-01-10 20:59:59 UTC is still the 10th in Moscow, one second later is the 11th.
    const std::int64_t midnight = 1799614800;
    const auto day = msk::day_of(midnight);
    CHECK(msk::day_of(midnight - 1) == day - 1);
    CHECK(msk::minute_of(midnight - 1) == 23 * 60 + 59);
    CHECK(msk::minute_of(midnight) == 0);
    CHECK(msk::to_utc(day, 0) == midnight);
    CHECK_EQUAL(msk::day_long(day), "Понедельник, 11 января");
    CHECK_EQUAL(msk::day_short(day + 4), "пт 15.01");
    CHECK_EQUAL(msk::clock(485), "08:05");

    const int january = msk::month_of(day);
    CHECK_EQUAL(msk::month_title(january), "Январь 2027");
    CHECK_EQUAL(msk::month_title(january - 1), "Декабрь 2026");
    CHECK(msk::first_day(january) == day - 10);
    CHECK(msk::first_day(january + 1) == day + 21);
    // Leap year: February 2028 has 29 days.
    CHECK(msk::first_day(january + 14) - msk::first_day(january + 13) == 29);
}

void test_texts() {
    CHECK_EQUAL(clean_text("  a \n\t b  ", 10), "a b");
    CHECK_EQUAL(clean_text(" \n ", 10), "");
    CHECK_EQUAL(clean_text("привет", 6), "привет");
    CHECK_EQUAL(clean_text("приветы", 6), "привет…");
    CHECK_EQUAL(clean_text("ab cd", 3), "ab…");
    CHECK(utf16_length("aж😀") == 4);
    CHECK_EQUAL(msk::iso_date(msk::day_of(1799614800) - 11), "2026-12-31");
    CHECK_EQUAL(base64url(""), "");
    CHECK_EQUAL(base64url("a"), "YQ");
    CHECK_EQUAL(base64url("ab"), "YWI");
    CHECK_EQUAL(base64url("abc\xff\xfe\xfd"), "YWJj__79");
    CHECK_EQUAL(time_left(3 * 3600 - 2), "3 ч");
    CHECK_EQUAL(time_left(59 * 60), "59 мин");
    CHECK_EQUAL(time_left(25 * 3600), "25 ч");
    CHECK_EQUAL(time_left(2 * 86400), "2 дня");

    const std::map<int, std::string> counts = {{1, "1 день"},    {2, "2 дня"},   {5, "5 дней"},
                                               {11, "11 дней"},  {14, "14 дней"}, {21, "21 день"},
                                               {22, "22 дня"},   {30, "30 дней"}, {111, "111 дней"}};
    for (const auto& [n, text] : counts) CHECK_EQUAL(days_count(n), text);
}

}  // namespace

int main() {
    test_ids();
    test_config();
    test_time();
    test_texts();
    bot_tests();
    backup_tests();
    if (failures == 0) std::cout << "all unit tests passed\n";
    return failures == 0 ? 0 : 1;
}
