#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

#include <sqlite3.h>
#include <unistd.h>

#include "backup.hpp"
#include "check.hpp"
#include "msk_time.hpp"

namespace fs = std::filesystem;

namespace {

constexpr std::int64_t kOwner = 101;
const std::int64_t kMonday = msk::day_of(1799614800);  // 2027-01-11

class Directory {
public:
    Directory() {
        std::string name = (fs::temp_directory_path() / "ddbot-test-XXXXXX").string();
        CHECK(mkdtemp(name.data()) != nullptr);
        path = name;
    }
    ~Directory() { fs::remove_all(path); }
    std::set<std::string> files() const {
        std::set<std::string> names;
        for (const auto& entry : fs::directory_iterator(path)) names.insert(entry.path().filename());
        return names;
    }
    fs::path path;
};

std::int64_t at(std::int64_t day, int hour) { return msk::to_utc(day, hour * 60); }

// Takes the queue apart: how many requests of each kind.
int drain(Store& store, const std::string& method, std::int64_t now) {
    int count = 0;
    while (const auto request = store.next_outgoing(now)) {
        if (request->method == method) ++count;
        store.drop_outgoing(request->id);
    }
    return count;
}

void test_schedule() {
    Directory directory;
    Store store(":memory:");
    store.ensure_user(kOwner, 0);
    Backup backup(store, directory.path, kOwner);

    CHECK(backup.tick(at(kMonday, 1)).empty());  // the first copy does not wait
    CHECK((directory.files() == std::set<std::string>{"ddbot-2027-01-11.db"}));
    CHECK(Store::is_healthy((directory.path / "ddbot-2027-01-11.db").string()));
    CHECK(drain(store, "sendDocument", at(kMonday, 1)) == 1);

    backup.tick(at(kMonday, 23));
    backup.tick(at(kMonday + 1, 4));  // too early in the morning
    CHECK(directory.files().size() == 1);

    std::ofstream(directory.path / "notes.txt") << "not a copy";
    int sent = 0;
    for (int day = 1; day <= 20; ++day) {
        CHECK(backup.tick(at(kMonday + day, 5)).empty());
        sent += drain(store, "sendDocument", at(kMonday + day, 5));
    }
    CHECK(sent == 2);  // on the 7th and the 14th day
    const auto files = directory.files();
    CHECK(files.size() == 8 && files.contains("notes.txt"));
    CHECK(files.contains("ddbot-2027-01-25.db") && files.contains("ddbot-2027-01-31.db"));
}

void test_failure() {
    Directory directory;
    const auto blocked = directory.path / "backup";
    std::ofstream(blocked) << "a file where the directory should be";
    Store store(":memory:");
    store.ensure_user(kOwner, 0);
    Backup backup(store, blocked, kOwner);

    CHECK(!backup.tick(at(kMonday, 6)).empty());
    CHECK(backup.tick(at(kMonday, 6) + 60).empty());  // waits before the next attempt
    CHECK(!backup.tick(at(kMonday, 7)).empty());
    CHECK(drain(store, "sendMessage", at(kMonday, 7)) == 1);  // one message a day
    fs::remove(blocked);
    CHECK(backup.tick(at(kMonday, 8)).empty());
    CHECK(fs::exists(blocked / "ddbot-2027-01-11.db"));
}

void test_damaged_copy() {
    Directory directory;
    const auto file = (directory.path / "x.db").string();
    CHECK(!Store::is_healthy(file));
    std::ofstream(file) << std::string(5000, 'x');
    CHECK(!Store::is_healthy(file));
}

// The database made by the previous version is upgraded and keeps its data.
void test_migration() {
    Directory directory;
    const auto file = (directory.path / "x.db").string();
    std::int64_t id = 0;
    {
        Store store(file);
        store.ensure_user(kOwner, 0);
        Item item;
        item.subject = "Матан";
        item.due_at = at(kMonday, 10);
        item.creator = kOwner;
        item.assignees = {{kOwner, false}};
        id = store.add_item(item, 0);
    }
    const auto run = [&](const char* sql) {
        sqlite3* db = nullptr;
        sqlite3_open(file.c_str(), &db);
        const bool ok = sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
        CHECK_EQUAL(ok ? "" : sqlite3_errmsg(db), "");
        sqlite3_close(db);
    };
    run("ALTER TABLE users DROP COLUMN pause_day; ALTER TABLE users DROP COLUMN pause_open;"
        "UPDATE users SET paused = 1; PRAGMA user_version = 2;");
    {
        Store store(file);  // from the second version
        const auto user = store.user(kOwner);
        const auto today = msk::day_of(std::time(nullptr));
        CHECK(user.paused && user.pause_open);
        CHECK(user.pause_day >= today + 13 && user.pause_day <= today + 14);
    }
    run("ALTER TABLE users DROP COLUMN pause_day; ALTER TABLE users DROP COLUMN pause_open;"
        "DROP TABLE pings; DROP TABLE state; PRAGMA user_version = 1;");

    Store store(file);  // from the first one
    CHECK(store.item(id) && store.item(id)->subject == "Матан");
    store.save_ping({id, kOwner, 60, 5, false});
    CHECK(store.next_ping_time() == 5);
    store.set_state("x", 7);
    CHECK(store.state("x") == 7 && store.state("y") == 0);
}

}  // namespace

void backup_tests() {
    test_schedule();
    test_failure();
    test_damaged_copy();
    test_migration();
}
