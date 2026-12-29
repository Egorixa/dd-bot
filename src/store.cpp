#include "store.hpp"

#include <algorithm>

#include <sqlite3.h>

namespace {

constexpr std::int64_t kDay = 24 * 3600;
// Telegram keeps undelivered updates for a day.
constexpr std::int64_t kProcessedLifetime = 3 * kDay;
constexpr std::int64_t kOutgoingLifetime = kDay / 2;

[[noreturn]] void fail(sqlite3* db) {
    throw StoreError(std::string("database: ") + sqlite3_errmsg(db));
}

class Statement {
public:
    template <typename... Args>
    Statement(sqlite3* db, const std::string& sql, const Args&... args) : db_(db) {
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt_, nullptr) != SQLITE_OK) fail(db);
        int index = 0;
        (bind(++index, args), ...);
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    bool step() {
        const int code = sqlite3_step(stmt_);
        if (code == SQLITE_ROW) return true;
        if (code != SQLITE_DONE) fail(db_);
        return false;
    }
    void run() {
        while (step()) {
        }
    }

    std::int64_t number(int column) const { return sqlite3_column_int64(stmt_, column); }
    std::string text(int column) const {
        const auto* data = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, column));
        return data ? std::string(data, sqlite3_column_bytes(stmt_, column)) : std::string();
    }

private:
    void bind(int index, std::int64_t value) {
        if (sqlite3_bind_int64(stmt_, index, value) != SQLITE_OK) release_and_fail();
    }
    void bind(int index, const std::string& value) {
        if (sqlite3_bind_text(stmt_, index, value.data(), static_cast<int>(value.size()),
                              SQLITE_TRANSIENT) != SQLITE_OK) {
            release_and_fail();
        }
    }
    // The destructor does not run if the constructor throws.
    [[noreturn]] void release_and_fail() {
        sqlite3_finalize(stmt_);
        fail(db_);
    }

    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
};

nlohmann::json to_json(const Draft& d) {
    return {{"step", d.step},           {"kind", static_cast<int>(d.kind)},
            {"subject", d.subject},     {"title", d.title},
            {"day", d.day},             {"minute", d.minute},
            {"assignees", d.assignees}, {"item_id", d.item_id},
            {"reviewed", d.reviewed}};
}

Draft draft_from_json(std::int64_t id, const nlohmann::json& j) {
    Draft d;
    d.id = id;
    d.step = j.at("step").get<std::string>();
    d.kind = static_cast<Kind>(j.at("kind").get<int>());
    d.subject = j.at("subject").get<std::string>();
    d.title = j.at("title").get<std::string>();
    d.day = j.at("day").get<std::int64_t>();
    d.minute = j.at("minute").get<int>();
    d.assignees = j.at("assignees").get<std::vector<std::int64_t>>();
    d.item_id = j.at("item_id").get<std::int64_t>();
    d.reviewed = j.at("reviewed").get<bool>();
    return d;
}

}  // namespace

void Store::Closer::operator()(sqlite3* db) const { sqlite3_close(db); }

Store::Store(const std::string& path) {
    sqlite3* db = nullptr;
    const int code = sqlite3_open(path.c_str(), &db);
    db_.reset(db);
    if (!db) throw StoreError("database: out of memory");
    if (code != SQLITE_OK) fail(db);
    sqlite3_busy_timeout(db, 5000);
    exec("PRAGMA journal_mode = WAL");
    exec("PRAGMA synchronous = FULL");
    exec("PRAGMA foreign_keys = ON");
    migrate();
}

void Store::exec(const char* sql) {
    if (sqlite3_exec(db_.get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK) fail(db_.get());
}

void Store::migrate() {
    std::int64_t version = 0;
    {
        Statement s(db_.get(), "PRAGMA user_version");
        if (s.step()) version = s.number(0);
    }
    if (version > 3) throw StoreError("database: created by a newer version of the bot");
    if (version == 3) return;

    Transaction transaction(*this);
    if (version < 1) create_tables();
    if (version < 2) add_pings();
    // Whoever has paused the digest before gets the first reminder in two weeks.
    exec(R"sql(
        ALTER TABLE users ADD COLUMN pause_day INTEGER NOT NULL DEFAULT 0;
        ALTER TABLE users ADD COLUMN pause_open INTEGER NOT NULL DEFAULT 0;
        UPDATE users SET pause_open = 1, pause_day = (strftime('%s', 'now') + 10800) / 86400 + 14
            WHERE paused;
        PRAGMA user_version = 3;
    )sql");
    transaction.commit();
}

void Store::add_pings() {
    exec(R"sql(
        CREATE TABLE pings (
            item_id INTEGER NOT NULL,
            user_id INTEGER NOT NULL,
            before  INTEGER NOT NULL,
            at      INTEGER NOT NULL,
            sent    INTEGER NOT NULL,
            PRIMARY KEY (item_id, user_id, before),
            FOREIGN KEY (item_id, user_id) REFERENCES assignees(item_id, user_id)
                ON DELETE CASCADE
        ) WITHOUT ROWID;
        CREATE TABLE state (
            key   TEXT PRIMARY KEY,
            value INTEGER NOT NULL
        ) WITHOUT ROWID;
    )sql");
}

void Store::create_tables() {
    exec(R"sql(
        CREATE TABLE users (
            id              INTEGER PRIMARY KEY,
            name            TEXT NOT NULL DEFAULT '',
            digest_minute   INTEGER NOT NULL DEFAULT 480,
            digest_last_day INTEGER NOT NULL,
            paused          INTEGER NOT NULL DEFAULT 0
        );
        CREATE TABLE items (
            id         INTEGER PRIMARY KEY AUTOINCREMENT,
            kind       INTEGER NOT NULL,
            subject    TEXT NOT NULL,
            title      TEXT NOT NULL,
            due_at     INTEGER,
            has_time   INTEGER NOT NULL,
            creator    INTEGER NOT NULL,
            created_at INTEGER NOT NULL,
            updated_at INTEGER NOT NULL,
            deleted_at INTEGER
        );
        CREATE TABLE assignees (
            item_id INTEGER NOT NULL REFERENCES items(id) ON DELETE CASCADE,
            user_id INTEGER NOT NULL,
            done_at INTEGER,
            PRIMARY KEY (item_id, user_id)
        ) WITHOUT ROWID;
        CREATE TABLE drafts (
            id      INTEGER PRIMARY KEY AUTOINCREMENT,
            user_id INTEGER NOT NULL UNIQUE,
            data    TEXT NOT NULL
        );
        CREATE TABLE outbox (
            id         INTEGER PRIMARY KEY AUTOINCREMENT,
            key        TEXT NOT NULL,
            method     TEXT NOT NULL,
            params     TEXT NOT NULL,
            created_at INTEGER NOT NULL
        );
        CREATE TABLE processed (
            update_id INTEGER PRIMARY KEY,
            at        INTEGER NOT NULL
        );
    )sql");
}

Store::Transaction::Transaction(Store& store) : store_(store) { store_.exec("BEGIN IMMEDIATE"); }

Store::Transaction::~Transaction() {
    if (open_) sqlite3_exec(store_.db_.get(), "ROLLBACK", nullptr, nullptr, nullptr);
}

void Store::Transaction::commit() {
    store_.exec("COMMIT");
    open_ = false;
}

bool Store::mark_processed(std::int64_t update_id, std::int64_t now) {
    Statement(db_.get(), "DELETE FROM processed WHERE at < ?", now - kProcessedLifetime).run();
    Statement(db_.get(), "INSERT OR IGNORE INTO processed (update_id, at) VALUES (?, ?)", update_id,
              now)
        .run();
    return sqlite3_changes(db_.get()) == 1;
}

void Store::ensure_user(std::int64_t id, std::int64_t digest_last_day) {
    Statement(db_.get(), "INSERT OR IGNORE INTO users (id, digest_last_day) VALUES (?, ?)", id,
              digest_last_day)
        .run();
}

User Store::user(std::int64_t id) {
    Statement s(db_.get(),
                "SELECT name, digest_minute, digest_last_day, paused, pause_day, pause_open "
                "FROM users WHERE id = ?",
                id);
    if (!s.step()) throw StoreError("database: no such user");
    User user;
    user.id = id;
    user.name = s.text(0);
    user.digest_minute = static_cast<int>(s.number(1));
    user.digest_last_day = s.number(2);
    user.paused = s.number(3) != 0;
    user.pause_day = s.number(4);
    user.pause_open = s.number(5) != 0;
    return user;
}

void Store::save_user(const User& user) {
    Statement(db_.get(),
              "UPDATE users SET name = ?, digest_minute = ?, digest_last_day = ?, paused = ?, "
              "pause_day = ?, pause_open = ? "
              "WHERE id = ?",
              user.name, user.digest_minute, user.digest_last_day, user.paused,
              user.pause_day, user.pause_open, user.id)
        .run();
}

std::int64_t Store::add_item(const Item& item, std::int64_t now) {
    Statement(db_.get(),
              "INSERT INTO items (kind, subject, title, due_at, has_time, creator, created_at, "
              "updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)",
              static_cast<std::int64_t>(item.kind), item.subject, item.title, item.due_at,
              item.has_time, item.creator, now, now)
        .run();
    const std::int64_t id = sqlite3_last_insert_rowid(db_.get());
    for (const auto& assignee : item.assignees) {
        Statement(db_.get(), "INSERT INTO assignees (item_id, user_id) VALUES (?, ?)", id,
                  assignee.user)
            .run();
    }
    return id;
}

void Store::update_item(const Item& item, std::int64_t now) {
    Statement(db_.get(),
              "UPDATE items SET kind = ?, subject = ?, title = ?, due_at = ?, has_time = ?, "
              "updated_at = ? WHERE id = ?",
              static_cast<std::int64_t>(item.kind), item.subject, item.title, item.due_at,
              item.has_time, now, item.id)
        .run();
    for (const auto& old : load_assignees(item.id)) {
        const bool stays = std::any_of(item.assignees.begin(), item.assignees.end(),
                                       [&](const Assignee& a) { return a.user == old.user; });
        if (!stays) {
            Statement(db_.get(), "DELETE FROM assignees WHERE item_id = ? AND user_id = ?", item.id,
                      old.user)
                .run();
        }
    }
    for (const auto& assignee : item.assignees) {
        Statement(db_.get(), "INSERT OR IGNORE INTO assignees (item_id, user_id) VALUES (?, ?)",
                  item.id, assignee.user)
            .run();
    }
}

void Store::delete_item(std::int64_t id, std::int64_t now) {
    Statement(db_.get(), "UPDATE items SET deleted_at = ? WHERE id = ?", now, id).run();
}

std::vector<Assignee> Store::load_assignees(std::int64_t item) {
    std::vector<Assignee> assignees;
    Statement s(db_.get(),
                "SELECT user_id, done_at IS NOT NULL FROM assignees WHERE item_id = ? "
                "ORDER BY user_id",
                item);
    while (s.step()) assignees.push_back({s.number(0), s.number(1) != 0});
    return assignees;
}

std::vector<Item> Store::load_items(const std::string& where, std::int64_t user,
                                    std::int64_t now) {
    std::vector<Item> items;
    Statement s(db_.get(),
                "SELECT id, kind, subject, title, due_at, has_time, creator FROM items "
                "WHERE deleted_at IS NULL AND " +
                    where + " ORDER BY due_at, id",
                user, now);
    while (s.step()) {
        Item item;
        item.id = s.number(0);
        item.kind = static_cast<Kind>(s.number(1));
        item.subject = s.text(2);
        item.title = s.text(3);
        item.due_at = s.number(4);
        item.has_time = s.number(5) != 0;
        item.creator = s.number(6);
        item.assignees = load_assignees(item.id);
        items.push_back(std::move(item));
    }
    return items;
}

std::optional<Item> Store::item(std::int64_t id) {
    auto items = load_items("id = ?1 AND ?2 = ?2", id, 0);
    if (items.empty()) return std::nullopt;
    return std::move(items.front());
}

void Store::set_done(std::int64_t item, std::int64_t user, bool done, std::int64_t now) {
    Statement(db_.get(),
              "UPDATE assignees SET done_at = CASE WHEN ? THEN ? END "
              "WHERE item_id = ? AND user_id = ?",
              done, now, item, user)
        .run();
}

std::vector<Item> Store::active_items(std::int64_t user, std::int64_t now) {
    return load_items(
        "(kind = 0 OR due_at >= ?2) AND id IN "
        "(SELECT item_id FROM assignees WHERE user_id = ?1 AND done_at IS NULL)",
        user, now);
}

std::vector<Item> Store::given_items(std::int64_t user, std::int64_t now) {
    return load_items(
        "creator = ?1 AND (kind = 0 OR due_at >= ?2) "
        "AND id NOT IN (SELECT item_id FROM assignees WHERE user_id = ?1) "
        "AND id IN (SELECT item_id FROM assignees WHERE done_at IS NULL)",
        user, now);
}

std::vector<std::pair<std::int64_t, std::string>> Store::recent_subjects(std::int64_t user,
                                                                         int limit) {
    std::vector<std::pair<std::int64_t, std::string>> subjects;
    Statement s(db_.get(),
                "SELECT max(id) AS latest, subject FROM items "
                "WHERE creator = ?1 OR id IN (SELECT item_id FROM assignees WHERE user_id = ?1) "
                "GROUP BY subject ORDER BY latest DESC LIMIT ?2",
                user, limit);
    while (s.step()) subjects.emplace_back(s.number(0), s.text(1));
    return subjects;
}

void Store::save_ping(const Ping& ping) {
    Statement(db_.get(),
              "INSERT OR REPLACE INTO pings (item_id, user_id, before, at, sent) "
              "VALUES (?, ?, ?, ?, ?)",
              ping.item, ping.user, ping.before, ping.at, ping.sent)
        .run();
}

void Store::drop_ping(std::int64_t item, std::int64_t user, int before) {
    Statement(db_.get(), "DELETE FROM pings WHERE item_id = ? AND user_id = ? AND before = ?", item,
              user, before)
        .run();
}

std::vector<Ping> Store::pings(std::int64_t item) {
    std::vector<Ping> pings;
    Statement s(db_.get(),
                "SELECT user_id, before, at, sent FROM pings WHERE item_id = ? "
                "ORDER BY user_id, before DESC",
                item);
    while (s.step()) {
        pings.push_back({item, s.number(0), static_cast<int>(s.number(1)), s.number(2),
                         s.number(3) != 0});
    }
    return pings;
}

namespace {

constexpr const char* kActivePings =
    " FROM pings JOIN assignees USING (item_id, user_id) JOIN items ON items.id = item_id "
    "WHERE NOT sent AND done_at IS NULL AND deleted_at IS NULL ";

}  // namespace

std::vector<Ping> Store::due_pings(std::int64_t now) {
    std::vector<Ping> pings;
    Statement s(db_.get(),
                std::string("SELECT item_id, user_id, before, at") + kActivePings +
                    "AND at <= ? ORDER BY at",
                now);
    while (s.step()) {
        pings.push_back({s.number(0), s.number(1), static_cast<int>(s.number(2)), s.number(3), false});
    }
    return pings;
}

std::optional<std::int64_t> Store::next_ping_time() {
    Statement s(db_.get(), std::string("SELECT at") + kActivePings + "ORDER BY at LIMIT 1");
    if (!s.step()) return std::nullopt;
    return s.number(0);
}

std::optional<Draft> Store::draft(std::int64_t user) {
    Statement s(db_.get(), "SELECT id, data FROM drafts WHERE user_id = ?", user);
    if (!s.step()) return std::nullopt;
    return draft_from_json(s.number(0), nlohmann::json::parse(s.text(1)));
}

std::int64_t Store::new_draft(std::int64_t user, const Draft& draft) {
    drop_draft(user);
    Statement(db_.get(), "INSERT INTO drafts (user_id, data) VALUES (?, ?)", user,
              to_json(draft).dump())
        .run();
    return sqlite3_last_insert_rowid(db_.get());
}

void Store::save_draft(std::int64_t user, const Draft& draft) {
    Statement(db_.get(), "UPDATE drafts SET data = ? WHERE user_id = ?", to_json(draft).dump(), user)
        .run();
}

void Store::drop_draft(std::int64_t user) {
    Statement(db_.get(), "DELETE FROM drafts WHERE user_id = ?", user).run();
}

void Store::enqueue(const std::string& method, const nlohmann::json& params, std::int64_t now,
                    const std::string& key) {
    if (!key.empty()) Statement(db_.get(), "DELETE FROM outbox WHERE key = ?", key).run();
    Statement(db_.get(), "INSERT INTO outbox (key, method, params, created_at) VALUES (?, ?, ?, ?)",
              key, method, params.dump(), now)
        .run();
}

std::optional<Outgoing> Store::next_outgoing(std::int64_t now) {
    const std::int64_t oldest = now - kOutgoingLifetime;
    Statement s(db_.get(), "SELECT id, method, params, created_at, key FROM outbox ORDER BY id LIMIT 1");
    if (!s.step()) return std::nullopt;
    if (s.number(3) < oldest) {
        Statement(db_.get(), "DELETE FROM outbox WHERE created_at < ?", oldest).run();
        return next_outgoing(now);
    }
    return Outgoing{s.number(0), s.text(4), s.text(1), nlohmann::json::parse(s.text(2))};
}

void Store::drop_outgoing(std::int64_t id) {
    Statement(db_.get(), "DELETE FROM outbox WHERE id = ?", id).run();
}

std::int64_t Store::state(const std::string& key) {
    Statement s(db_.get(), "SELECT value FROM state WHERE key = ?", key);
    return s.step() ? s.number(0) : 0;
}

void Store::set_state(const std::string& key, std::int64_t value) {
    Statement(db_.get(), "INSERT OR REPLACE INTO state (key, value) VALUES (?, ?)", key, value).run();
}

void Store::copy_to(const std::string& path) {
    Statement(db_.get(), "VACUUM INTO ?", path).run();
}

bool Store::is_healthy(const std::string& path) {
    sqlite3* db = nullptr;
    const int code = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, Closer> closer(db);
    if (code != SQLITE_OK) return false;
    try {
        Statement check(db, "PRAGMA integrity_check");
        Statement users(db, "SELECT count(*) FROM users");
        return check.step() && check.text(0) == "ok" && users.step();
    } catch (const StoreError&) {
        return false;
    }
}
