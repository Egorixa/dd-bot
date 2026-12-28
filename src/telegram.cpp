#include "telegram.hpp"

namespace {

constexpr std::size_t kMaxResponse = 4 * 1024 * 1024;

std::size_t on_data(char* data, std::size_t, std::size_t size, void* user) {
    auto& body = *static_cast<std::string*>(user);
    if (body.size() + size > kMaxResponse) return 0;  // makes curl fail the request
    body.append(data, size);
    return size;
}

int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return *static_cast<const volatile std::sig_atomic_t*>(user) != 0;
}

}  // namespace

Telegram::Telegram(const Config& config, const volatile std::sig_atomic_t& stop)
    : url_prefix_(config.api_base + "/bot" + config.token + "/"),
      proxy_(config.proxy),
      stop_(stop),
      curl_(curl_easy_init()),
      headers_(curl_slist_append(nullptr, "Content-Type: application/json")) {
    if (!curl_ || !headers_) throw std::runtime_error("cannot initialise curl");
}

bool Telegram::switch_route() {
    if (proxy_.empty()) return false;
    via_proxy_ = !via_proxy_;
    return true;
}

nlohmann::json Telegram::call(const std::string& method, const nlohmann::json& params,
                              long timeout_s, bool interruptible) {
    CURL* curl = curl_.get();
    const std::string url = url_prefix_ + method;
    const std::string request = params.dump();
    std::string body;

    curl_easy_reset(curl);  // keeps the open connection
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers_.get());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.size()));
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_data);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_s);
    // Set explicitly so that proxy variables in the environment have no effect.
    curl_easy_setopt(curl, CURLOPT_PROXY, via_proxy_ ? proxy_.c_str() : "");
    curl_easy_setopt(curl, CURLOPT_NOPROXY, "");
    if (interruptible) {
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA,
                         const_cast<std::sig_atomic_t*>(&stop_));
    }

    const CURLcode code = curl_easy_perform(curl);
    if (code == CURLE_ABORTED_BY_CALLBACK) throw Stopped{};
    // curl_easy_strerror gives a fixed text without the URL, so the token stays out of the log.
    if (code != CURLE_OK) throw NetError(curl_easy_strerror(code));

    const auto answer = nlohmann::json::parse(body, nullptr, false);
    if (!answer.is_object() || !answer.contains("ok")) {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        throw NetError("unexpected answer, HTTP " + std::to_string(status));
    }
    if (!answer.at("ok").get<bool>()) {
        int retry_after = 0;
        if (const auto p = answer.find("parameters"); p != answer.end()) {
            retry_after = p->value("retry_after", 0);
        }
        throw ApiError(answer.value("error_code", 0), retry_after);
    }
    return answer.at("result");
}
