#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

struct sqlite3;

enum class Kind { Homework = 0, Test = 1, Exam = 2 };

struct User {
    std::int64_t id = 0;
    std::string name;
    int digest_minute = 8 * 60;
    std::int64_t digest_last_day = 0;
    bool paused = false;
    // While paused: the day when the digest comes back, or, if the pause has no end,
    // the day of the next reminder that it is off.
    std::int64_t pause_day = 0;
    bool pause_open = false;
};

struct Assignee {
    std::int64_t user = 0;
    bool done = false;
};

struct Item {
    std::int64_t id = 0;
    Kind kind = Kind::Homework;
    std::string subject;
    std::string title;        // may be empty
    std::int64_t due_at = 0;  // UTC; the last second of the day if there is no time
    bool has_time = false;
    std::int64_t creator = 0;
    std::vector<Assignee> assignees;
};

// A separate reminder about an item, set by a user for themselves.
struct Ping {
    std::int64_t item = 0;
    std::int64_t user = 0;
    int before = 0;       // minutes before the due time
    std::int64_t at = 0;  // when to send, UTC
    bool sent = false;
};

// An unfinished "add" or "edit" dialog. One per user.
struct Draft {
    std::int64_t id = 0;
    std::string step;
    Kind kind = Kind::Homework;
    std::string subject;
    std::string title;
    std::int64_t day = 0;
    int minute = -1;  // -1: no time
    std::vector<std::int64_t> assignees;
    std::int64_t item_id = 0;  // not 0 when an existing item is being edited
    bool reviewed = false;     // the summary was shown, so every step returns to it
};

struct Outgoing {
    std::int64_t id = 0;
    std::string key;
    std::string method;
    nlohmann::json params;
};

// The database is unavailable: disk is full, file is locked and so on.
struct StoreError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class Store {
public:
    explicit Store(const std::string& path);

    // Rolls back unless committed.
    class Transaction {
    public:
        explicit Transaction(Store& store);
        ~Transaction();
        Transaction(const Transaction&) = delete;
        Transaction& operator=(const Transaction&) = delete;
        void commit();

    private:
        Store& store_;
        bool open_ = true;
    };

    // Returns false if this update has already been handled.
    bool mark_processed(std::int64_t update_id, std::int64_t now);

    // Creates the user if needed. digest_last_day is used only for a new one.
    void ensure_user(std::int64_t id, std::int64_t digest_last_day);
    User user(std::int64_t id);
    void save_user(const User& user);

    std::int64_t add_item(const Item& item, std::int64_t now);
    void update_item(const Item& item, std::int64_t now);  // keeps "done" of remaining assignees
    void delete_item(std::int64_t id, std::int64_t now);
    std::optional<Item> item(std::int64_t id);
    void set_done(std::int64_t item, std::int64_t user, bool done, std::int64_t now);

    // Items the user still has to do, by due date. Past tests and exams are left out.
    std::vector<Item> active_items(std::int64_t user, std::int64_t now);
    // Unfinished items the user has created for somebody else only.
    std::vector<Item> given_items(std::int64_t user, std::int64_t now);
    // Recently used subjects the user can see: id of the latest item and the subject.
    std::vector<std::pair<std::int64_t, std::string>> recent_subjects(std::int64_t user, int limit);

    void save_ping(const Ping& ping);
    void drop_ping(std::int64_t item, std::int64_t user, int before);
    std::vector<Ping> pings(std::int64_t item);
    // Unsent reminders whose time has come, except for finished and deleted items.
    std::vector<Ping> due_pings(std::int64_t now);
    std::optional<std::int64_t> next_ping_time();

    std::optional<Draft> draft(std::int64_t user);
    std::int64_t new_draft(std::int64_t user, const Draft& draft);
    void save_draft(std::int64_t user, const Draft& draft);
    void drop_draft(std::int64_t user);

    // Outgoing requests are stored together with the change that caused them,
    // so nothing is lost or repeated if Telegram or the bot goes down.
    // A new request replaces an unsent one with the same non-empty key.
    void enqueue(const std::string& method, const nlohmann::json& params, std::int64_t now,
                 const std::string& key = "");
    std::optional<Outgoing> next_outgoing(std::int64_t now);
    void drop_outgoing(std::int64_t id);

    // Small facts that must survive a restart. 0 if not set.
    std::int64_t state(const std::string& key);
    void set_state(const std::string& key, std::int64_t value);

    // Writes a complete copy of the database to a new file.
    void copy_to(const std::string& path);
    static bool is_healthy(const std::string& path);

private:
    struct Closer {
        void operator()(sqlite3* db) const;
    };

    void exec(const char* sql);
    void migrate();
    void create_tables();
    void add_pings();
    std::vector<Item> load_items(const std::string& where, std::int64_t user, std::int64_t now);
    std::vector<Assignee> load_assignees(std::int64_t item);

    std::unique_ptr<sqlite3, Closer> db_;
};
