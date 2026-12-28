#include <iostream>
#include <map>
#include <stdexcept>
#include <string>

#include "bot.hpp"
#include "config.hpp"

namespace {

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (ok) return;
    ++failures;
    std::cerr << "line " << line << ": " << what << '\n';
}
#define CHECK(expr) check((expr), #expr, __LINE__)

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

nlohmann::json message(std::int64_t from, const std::string& chat_type) {
    return {{"update_id", 1},
            {"message",
             {{"from", {{"id", from}}},
              {"chat", {{"id", from}, {"type", chat_type}}},
              {"text", "привет"}}}};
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
    CHECK(config.allowed_ids.size() == 1);
    CHECK(rejects([] { config_from({}); }));
    CHECK(rejects([] { config_from({{"DDBOT_TOKEN", "no-colon"}}); }));
    CHECK(rejects([] { config_from({{"DDBOT_TOKEN", "1:a/../b"}}); }));
}

void test_updates() {
    const std::vector<std::int64_t> allowed{10, 20};

    const auto known = handle_update(message(20, "private"), allowed);
    CHECK(known.reply && known.reply->chat_id == 20);
    CHECK(!known.stranger);

    const auto unknown = handle_update(message(30, "private"), allowed);
    CHECK(!unknown.reply);
    CHECK(unknown.stranger == 30);

    const auto group = handle_update(message(10, "group"), allowed);
    CHECK(!group.reply && !group.stranger);

    const auto other = handle_update({{"update_id", 1}, {"poll", {{"id", "x"}}}}, allowed);
    CHECK(!other.reply && !other.stranger);

    CHECK(!handle_update(message(10, "private"), {}).reply);
}

}  // namespace

int main() {
    test_ids();
    test_config();
    test_updates();
    if (failures == 0) std::cout << "all unit tests passed\n";
    return failures == 0 ? 0 : 1;
}
