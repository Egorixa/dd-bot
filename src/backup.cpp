#include "backup.hpp"

#include <algorithm>
#include <utility>
#include <vector>

#include "msk_time.hpp"

namespace fs = std::filesystem;

namespace {

constexpr int kBackupMinute = 5 * 60;
constexpr std::size_t kCopiesKept = 7;
constexpr std::int64_t kDaysBetweenFiles = 7;
constexpr std::int64_t kRetrySeconds = 3600;

constexpr const char* kPrefix = "ddbot-";
constexpr const char* kSuffix = ".db";

}  // namespace

Backup::Backup(Store& store, fs::path directory, std::int64_t owner)
    : store_(store), directory_(std::move(directory)), owner_(owner) {}

std::string Backup::tick(std::int64_t now) {
    const std::int64_t today = msk::day_of(now);
    const std::int64_t last = store_.state("backup_day");
    const bool due = last == 0 || (last < today && msk::minute_of(now) >= kBackupMinute);
    if (!due || now < next_attempt_) return "";

    try {
        const fs::path file = directory_ / (kPrefix + msk::iso_date(today) + kSuffix);
        make_copy(file);
        remove_old_copies();

        Store::Transaction transaction(store_);
        store_.set_state("backup_day", today);
        const std::int64_t sent = store_.state("backup_sent_day");
        if (owner_ != 0 && (sent == 0 || today - sent >= kDaysBetweenFiles)) {
            store_.enqueue("sendDocument",
                           {{"chat_id", owner_},
                            {"document", file.string()},
                            {"caption", "Копия базы за " + msk::day_short(today) +
                                            ". Пригодится, если с сервером что-то случится."},
                            {"disable_notification", true}},
                           now, "backup");
            store_.set_state("backup_sent_day", today);
        }
        transaction.commit();
        return "";
    } catch (const std::exception& e) {
        next_attempt_ = now + kRetrySeconds;
        const std::string reason = std::string("backup failed: ") + e.what();
        if (owner_ != 0 && reported_day_ != today) {
            reported_day_ = today;
            try {
                store_.enqueue("sendMessage",
                               {{"chat_id", owner_},
                                {"text", "Не получилось сделать копию базы. Попробую ещё раз через "
                                         "час, причина записана в журнале на сервере."}},
                               now, "backup-failed");
            } catch (const StoreError&) {
                // The database itself is unavailable, the log is the only place left.
            }
        }
        return reason;
    }
}

void Backup::make_copy(const fs::path& file) {
    fs::create_directories(directory_);
    const fs::path draft = directory_ / "unfinished";
    fs::remove(draft);
    try {
        store_.copy_to(draft.string());
        if (!Store::is_healthy(draft.string())) throw StoreError("the copy is damaged");
        fs::rename(draft, file);
    } catch (...) {
        std::error_code ignored;
        fs::remove(draft, ignored);
        throw;
    }
}

void Backup::remove_old_copies() {
    std::vector<fs::path> copies;
    for (const auto& entry : fs::directory_iterator(directory_)) {
        const auto name = entry.path().filename().string();
        if (name.starts_with(kPrefix) && name.ends_with(kSuffix)) copies.push_back(entry.path());
    }
    // The names contain ISO dates, so the alphabetical order is the order of time.
    std::sort(copies.begin(), copies.end());
    for (std::size_t i = 0; i + kCopiesKept < copies.size(); ++i) fs::remove(copies[i]);
}
