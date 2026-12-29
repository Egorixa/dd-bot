#pragma once

#include <csignal>
#include <memory>
#include <stdexcept>
#include <string>

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include "config.hpp"

// Telegram answered with an error.
struct ApiError : std::runtime_error {
    ApiError(int code_, int retry_after_)
        : std::runtime_error("Telegram error " + std::to_string(code_)),
          code(code_),
          retry_after(retry_after_) {}
    int code;
    int retry_after;  // seconds, 0 if not given
};

// No usable answer: network failure, timeout or a non-JSON body.
struct NetError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The request was cut short because the process is stopping.
struct Stopped {};

class Telegram {
public:
    Telegram(const Config& config, const volatile std::sig_atomic_t& stop);

    // Calls a Bot API method and returns its "result".
    nlohmann::json call(const std::string& method, const nlohmann::json& params, long timeout_s);

    // The same, but the parameter `file_field` holds a path, and the file itself is sent.
    nlohmann::json upload(const std::string& method, const nlohmann::json& params,
                          const std::string& file_field, long timeout_s);

    // Switches between the direct route and the proxy. Returns false if there is no proxy.
    bool switch_route();
    bool via_proxy() const { return via_proxy_; }

private:
    void prepare(const std::string& url, std::string& body, long timeout_s);
    nlohmann::json perform(const std::string& body);

    struct CurlDeleter {
        void operator()(CURL* handle) const { curl_easy_cleanup(handle); }
    };
    struct ListDeleter {
        void operator()(curl_slist* list) const { curl_slist_free_all(list); }
    };

    std::string url_prefix_;
    std::string proxy_;
    bool via_proxy_ = false;
    const volatile std::sig_atomic_t& stop_;
    std::unique_ptr<CURL, CurlDeleter> curl_;
    std::unique_ptr<curl_slist, ListDeleter> headers_;
};
