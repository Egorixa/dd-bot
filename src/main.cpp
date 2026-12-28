#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <set>
#include <string>
#include <thread>

#include "bot.hpp"
#include "config.hpp"
#include "telegram.hpp"

namespace {

constexpr int kExitConfig = 78;  // EX_CONFIG: restarting will not help
constexpr int kPollSeconds = 50;
constexpr int kMaxBackoff = 60;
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

void process(Telegram& telegram, const Config& config, const nlohmann::json& update,
             std::set<std::int64_t>& strangers) {
    try {
        const Outcome outcome = handle_update(update, config.allowed_ids);
        if (outcome.stranger && strangers.size() < kMaxStrangersLogged &&
            strangers.insert(*outcome.stranger).second) {
            log_info("ignored a user who is not on the list, id " +
                     std::to_string(*outcome.stranger));
        }
        if (outcome.reply) {
            telegram.call("sendMessage",
                          {{"chat_id", outcome.reply->chat_id}, {"text", outcome.reply->text}}, 20);
        }
    } catch (const ApiError& e) {
        if (is_temporary(e) || is_fatal(e)) throw;
        log_warning(std::string("reply not delivered: ") + e.what());
    } catch (const nlohmann::json::exception&) {
        log_warning("skipped an update with an unexpected structure");
    }
}

int run(const Config& config) {
    Telegram telegram(config, g_stop);
    std::set<std::int64_t> strangers;
    std::int64_t offset = 0;
    int backoff = 1;
    bool failing = false;

    const auto poll_params = [&](int timeout) {
        return nlohmann::json{{"offset", offset},
                              {"timeout", timeout},
                              {"allowed_updates", {"message", "callback_query"}}};
    };
    // Only the first failure in a row is logged, so an outage cannot flood the journal.
    const auto on_failure = [&](const std::string& what, int delay) {
        if (!failing) log_warning(what + ", retrying");
        failing = true;
        wait_seconds(std::max(delay, backoff));
        backoff = std::min(backoff * 2, kMaxBackoff);
    };

    log_info("started, users on the list: " + std::to_string(config.allowed_ids.size()));
    while (!g_stop) {
        try {
            const auto updates = telegram.call("getUpdates", poll_params(kPollSeconds),
                                               kPollSeconds + 15);
            for (const auto& update : updates) {
                process(telegram, config, update, strangers);
                // Moves on only after success: a failed reply is retried with the same update.
                offset = update.at("update_id").get<std::int64_t>() + 1;
            }
            if (failing) {
                log_info(telegram.via_proxy() ? "connected via proxy" : "connected");
            }
            failing = false;
            backoff = 1;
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
        }
    }

    // Confirms the last updates, otherwise they come again after a restart.
    if (offset != 0) {
        try {
            telegram.call("getUpdates", poll_params(0), 5, false);
        } catch (const std::exception& e) {
            log_warning(std::string("last updates not confirmed: ") + e.what());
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
