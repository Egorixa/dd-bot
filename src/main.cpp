#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <thread>

#include "backup.hpp"
#include "bot.hpp"
#include "config.hpp"
#include "store.hpp"
#include "telegram.hpp"

namespace {

constexpr int kExitConfig = 78;  // EX_CONFIG: restarting will not help
constexpr int kPollSeconds = 50;
constexpr int kRequestSeconds = 20;
constexpr int kUploadSeconds = 60;
constexpr int kMaxBackoff = 60;
constexpr int kReportSeconds = 6 * 3600;
constexpr std::size_t kMaxStrangersLogged = 20;

volatile std::sig_atomic_t g_stop = 0;

void on_signal(int) { g_stop = 1; }

// systemd reads the <N> prefix as the message priority.
void log_info(const std::string& text) { std::cerr << "<6>" << text << std::endl; }
void log_warning(const std::string& text) { std::cerr << "<4>" << text << std::endl; }
void log_error(const std::string& text) { std::cerr << "<3>" << text << std::endl; }

void wait_seconds(int seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!g_stop && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// Errors after which the same update should be tried again later.
bool is_temporary(const ApiError& e) { return e.code == 429 || e.code >= 500; }
// Telegram does not accept the token.
bool is_fatal(const ApiError& e) { return e.code == 401 || e.code == 404; }

// A repeated press edits a message into itself, a late answer to a press is refused, and
// messages older than two days cannot be deleted. All this is not worth a line in the log.
bool is_harmless(const ApiError& e, const std::string& method) {
    return e.code == 400 && (method.starts_with("edit") || method == "deleteMessage" ||
                              method == "answerCallbackQuery");
}

// Sends everything that waits in the queue. Stops at the first temporary error:
// the rest stays in the database for the next attempt.
void send_queued(Telegram& telegram, Store& store, Bot& bot) {
    while (const auto request = store.next_outgoing(std::time(nullptr))) {
        try {
            nlohmann::json result;
            if (request->method == "sendDocument") {
                // An old copy may have been removed while Telegram was unavailable.
                if (std::filesystem::exists(request->params.at("document").get<std::string>())) {
                    result = telegram.upload(request->method, request->params, "document",
                                             kUploadSeconds);
                }
            } else {
                result = telegram.call(request->method, request->params, kRequestSeconds);
            }
            bot.on_sent(*request, result, std::time(nullptr));
        } catch (const ApiError& e) {
            if (is_temporary(e) || is_fatal(e)) throw;
            if (!is_harmless(e, request->method)) {
                log_warning(request->method + " rejected: " + e.what());
            }
            store.drop_outgoing(request->id);
        }
    }
}

int run(const Config& config) {
    Telegram telegram(config, g_stop);
    Store store(config.db_path);
    Bot bot(store, config.allowed_ids, std::time(nullptr), config.app_url);
    // The first user on the list is the owner.
    Backup backup(store, std::filesystem::path(config.db_path).parent_path() / "backup",
                  config.allowed_ids.empty() ? 0 : config.allowed_ids.front());
    std::set<std::int64_t> strangers;
    std::int64_t offset = 0;
    int backoff = 1;
    bool online = false;
    std::time_t failing_since = 0;
    std::time_t reported_at = 0;

    // An outage must not flood the journal, but a long one must stay visible in it.
    const auto on_failure = [&](const std::string& what, int delay) {
        const std::time_t now = std::time(nullptr);
        online = false;
        if (failing_since == 0) {
            failing_since = reported_at = now;
            log_warning(what + ", retrying");
        } else if (now - reported_at >= kReportSeconds) {
            reported_at = now;
            log_warning("no connection for " + std::to_string((now - failing_since) / 3600) +
                        " h: " + what);
        }
        wait_seconds(std::max(delay, backoff));
        backoff = std::min(backoff * 2, kMaxBackoff);
    };

    log_info("started, users on the list: " + std::to_string(config.allowed_ids.size()) +
             (config.proxy.empty() ? ", no fallback proxy" : ", fallback proxy is set"));
    while (!g_stop) {
        try {
            bot.tick(std::time(nullptr));
            if (const auto error = backup.tick(std::time(nullptr)); !error.empty()) {
                log_warning(error);
            }
            send_queued(telegram, store, bot);

            // Wakes up exactly when the next digest or reminder is due.
            // The first request is short, to find out soon whether there is a connection.
            const auto wait = std::clamp<std::int64_t>(
                bot.seconds_to_next_event(std::time(nullptr)), 1, online ? kPollSeconds : 1);
            const auto updates = telegram.call("getUpdates",
                                               {{"offset", offset},
                                                {"timeout", wait},
                                                {"allowed_updates", {"message", "callback_query"}}},
                                               static_cast<long>(wait) + 15);
            for (const auto& update : updates) {
                const auto handled = bot.handle(update, std::time(nullptr));
                if (handled.malformed) log_warning("skipped an update with an unexpected structure");
                if (handled.stranger && strangers.size() < kMaxStrangersLogged &&
                    strangers.insert(*handled.stranger).second) {
                    log_info("ignored a user who is not on the list, id " +
                             std::to_string(*handled.stranger));
                }
                offset = update.at("update_id").get<std::int64_t>() + 1;
            }
            // Everything is confirmed now. Telegram may restart the numbering from a lower id
            // after a quiet week, and an old offset would hide the new updates.
            if (updates.empty()) offset = 0;

            if (!online) log_info(telegram.via_proxy() ? "connected via proxy" : "connected");
            online = true;
            failing_since = 0;
            backoff = 1;
            bot.on_connection(std::time(nullptr));
        } catch (const Stopped&) {
            break;
        } catch (const ApiError& e) {
            if (is_fatal(e)) {
                log_error("Telegram does not accept the token");
                return kExitConfig;
            }
            on_failure(e.what(), e.retry_after);
        } catch (const NetError& e) {
            telegram.switch_route();
            on_failure(e.what(), 0);
        } catch (const StoreError& e) {
            on_failure(e.what(), 0);
        }
    }
    log_info("stopped");
    return EXIT_SUCCESS;
}

}  // namespace

int main() {
    struct sigaction action {};
    action.sa_handler = on_signal;
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);

    Config config;
    try {
        config = load_config([](const char* name) -> const char* { return std::getenv(name); });
    } catch (const std::invalid_argument& e) {
        log_error(e.what());
        return kExitConfig;
    }

    curl_global_init(CURL_GLOBAL_DEFAULT);
    int code = EXIT_FAILURE;
    try {
        code = run(config);
    } catch (const std::exception& e) {
        log_error(std::string("fatal: ") + e.what());
    }
    curl_global_cleanup();
    return code;
}
