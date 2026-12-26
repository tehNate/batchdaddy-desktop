#include "core/api_client.h"
#include <curl/curl.h>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

namespace bd {
static size_t writeCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}
struct ProgressCtx {
    const std::function<void(long long, long long)>* cb;
    std::chrono::steady_clock::time_point last{};
};
static int xferCb(void* p, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<ProgressCtx*>(p);
    if (ctx->cb && *ctx->cb) {
        auto now = std::chrono::steady_clock::now();
        if (now - ctx->last > std::chrono::milliseconds(200) || (dltotal > 0 && dlnow >= dltotal)) {
            ctx->last = now;
            (*ctx->cb)((long long)dlnow, (long long)dltotal);
        }
    }
    return 0;
}
static std::once_flag g_curlOnce;
ApiClient::ApiClient(std::string primary, std::string fallback)
    : primary_(std::move(primary)), fallback_(std::move(fallback)) {
    std::call_once(g_curlOnce, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}
static std::string trimSlash(std::string s) {
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}
ApiResponse ApiClient::request(const std::string& method, const std::string& path,
                               const std::string& body, const std::vector<std::string>& headers) {
    ApiResponse resp;
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        CURL* curl = curl_easy_init();
        if (!curl) { resp.error = "curl init failed"; return resp; }
        std::string url = roots[ri] + path;
        std::string out;
        struct curl_slist* hdrs = nullptr;
        hdrs = curl_slist_append(hdrs, "Accept: application/json");
        hdrs = curl_slist_append(hdrs, "User-Agent: BatchDaddy-Desktop/0.1");
        if (!body.empty()) hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
        for (const auto& h : headers) hdrs = curl_slist_append(hdrs, h.c_str());
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        if (method == "POST") {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body.size());
        } else if (method != "GET" && method != "HEAD") {
            curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method.c_str());
            if (!body.empty()) { curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str()); curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body.size()); }
        }
        CURLcode rc = curl_easy_perform(curl);
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(curl);
        if (rc == CURLE_OK) {
            resp.status = status; resp.body = out; resp.error.clear();
            return resp;
        }
        resp.error = curl_easy_strerror(rc);
        resp.status = 0; resp.body.clear();
        if (ri + 1 < roots.size()) continue; // retry fallback host on network failure
    }
    return resp;
}
static nlohmann::json parseJson(const std::string& s) {
    try { return nlohmann::json::parse(s); } catch (...) { return nlohmann::json::object(); }
}
static std::string errDetail(const ApiResponse& r) {
    auto j = parseJson(r.body);
    std::string d = j.value("detail", "");
    if (d.empty()) d = j.value("error", "");
    if (d.empty()) d = r.body.substr(0, 200);
    return "HTTP " + std::to_string(r.status) + ": " + d;
}
bool ApiClient::registerWorker(AppConfig& cfg, const nlohmann::json& capabilities, const nlohmann::json& hardware,
                               const nlohmann::json& backends, const nlohmann::json& models,
                               const std::string& platform, const std::string& deviceClass,
                               const std::string& appVersion, nlohmann::json& out, std::string& error) {
    nlohmann::json body = {
        {"device_id", cfg.deviceId}, {"device_secret", cfg.deviceSecret}, {"device_name", cfg.deviceName.empty() ? "BatchDaddy Desktop" : cfg.deviceName},
        {"npu", {{"chipset", platform}, {"vendor", ""}, {"driver", ""}, {"api_level", ""}, {"compute_units", 0}, {"max_memory_mb", 0}, {"supported_ops", nlohmann::json::array()}}},
        {"battery_pct", 100}, {"charging", true}, {"android_version", ""}, {"payout_address", cfg.payoutAddress},
        {"capabilities", capabilities}, {"app_version", appVersion}, {"models", models},
        {"platform", platform}, {"device_class", deviceClass}, {"hardware", hardware}, {"backends", backends}
    };
    auto r = request("POST", "/api/worker/register", body.dump());
    if (!r.ok()) { error = errDetail(r); return false; }
    out = parseJson(r.body);
    cfg.workerId = out.value("worker_id", "");
    cfg.apiToken = out.value("api_token", "");
    if (cfg.workerId.empty() || cfg.apiToken.empty()) { error = "tracker returned no worker id/token"; return false; }
    return true;
}
bool ApiClient::joinCompany(const AppConfig& cfg, std::string& error) {
    if (cfg.companySlug.empty()) return true;
    nlohmann::json body = {{"worker_id", cfg.workerId}, {"token", cfg.apiToken}, {"payout_address", cfg.payoutAddress}};
    auto r = request("POST", "/api/companies/" + cfg.companySlug + "/join", body.dump());
    if (!r.ok()) { error = errDetail(r); return false; }
    return true;
}
bool ApiClient::heartbeat(const AppConfig& cfg, const std::string& status, const nlohmann::json& capabilities,
                          const nlohmann::json& hardware, const nlohmann::json& backends, const nlohmann::json& models,
                          const std::string& platform, const std::string& appVersion, std::string& error) {
    nlohmann::json body = {
        {"worker_id", cfg.workerId}, {"token", cfg.apiToken}, {"battery_pct", 100}, {"charging", true},
        {"cpu_load", 0.0}, {"npu_load", 0.0}, {"memory_used_mb", 0}, {"status", status},
        {"capabilities", capabilities}, {"app_version", appVersion}, {"models", models},
        {"platform", platform}, {"device_class", "desktop"}, {"hardware", hardware}, {"backends", backends}
    };
    auto r = request("POST", "/api/worker/heartbeat", body.dump());
    if (!r.ok()) { error = errDetail(r); return false; }
    return true;
}
bool ApiClient::nextTask(const AppConfig& cfg, nlohmann::json& task, std::string& error) {
    nlohmann::json body = {{"worker_id", cfg.workerId}, {"token", cfg.apiToken}, {"max_tasks", 1}};
    auto r = request("POST", "/api/worker/next-task", body.dump());
    if (!r.ok()) { error = errDetail(r); return false; }
    auto j = parseJson(r.body);
    if (j.contains("task")) { task = j["task"]; if (task.is_null()) task = nlohmann::json(); }
    else if (j.contains("task_id")) task = j;
    else task = nlohmann::json();
    return true;
}
bool ApiClient::postResult(const AppConfig& cfg, const std::string& jobId, const std::string& taskId,
                           const std::string& dataB64, double computeMs, const std::string& taskError,
                           nlohmann::json& ack, std::string& error) {
    nlohmann::json body = {{"worker_id", cfg.workerId}, {"token", cfg.apiToken}, {"job_id", jobId},
                           {"task_id", taskId}, {"data_b64", dataB64}, {"compute_time_ms", computeMs}, {"error", taskError}};
    auto r = request("POST", "/api/worker/result", body.dump());
    if (!r.ok()) { error = errDetail(r); return false; }
    ack = parseJson(r.body);
    return true;
}
bool ApiClient::taskInput(const AppConfig& cfg, const std::string& taskId, std::string& bytes, std::string& error) {
    std::vector<std::string> headers = {"X-Worker-Id: " + cfg.workerId, "X-Worker-Token: " + cfg.apiToken};
    // use direct libcurl with longer timeout and binary response
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        CURL* curl = curl_easy_init();
        if (!curl) { error = "curl init failed"; return false; }
        std::string out;
        struct curl_slist* hdrs = nullptr;
        hdrs = curl_slist_append(hdrs, "User-Agent: BatchDaddy-Desktop/0.1");
        for (const auto& h : headers) hdrs = curl_slist_append(hdrs, h.c_str());
        std::string url = roots[ri] + "/api/worker/task-input/" + taskId;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 180L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        CURLcode rc = curl_easy_perform(curl);
        long status = 0; curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        curl_slist_free_all(hdrs); curl_easy_cleanup(curl);
        if (rc == CURLE_OK && status >= 200 && status < 300) { bytes = out; return true; }
        if (rc == CURLE_OK) {
            auto j = parseJson(out);
            error = "HTTP " + std::to_string(status) + ": " + j.value("detail", out.substr(0, 120));
            return false;
        }
        error = curl_easy_strerror(rc);
        if (ri + 1 >= roots.size()) return false;
    }
    return false;
}
bool ApiClient::getModels(const AppConfig&, std::vector<nlohmann::json>& models, std::string& error) {
    auto r = request("GET", "/api/models");
    if (!r.ok()) { error = errDetail(r); return false; }
    auto j = parseJson(r.body);
    models.clear();
    if (j.contains("models") && j["models"].is_array()) for (auto& m : j["models"]) models.push_back(m);
    return true;
}
bool ApiClient::submitModel(const AppConfig& cfg, nlohmann::json manifest, nlohmann::json& out, std::string& error) {
    if (cfg.companyToken.empty()) { error = "company token required in Settings to submit custom models"; return false; }
    manifest["company_slug"] = cfg.companySlug;
    auto r = request("POST", "/api/models", manifest.dump(), {"X-Company-Token: " + cfg.companyToken});
    if (!r.ok()) { error = errDetail(r); return false; }
    out = parseJson(r.body);
    return true;
}
bool ApiClient::downloadFile(const std::string& url, const std::string& dest,
                             const std::function<void(long long, long long)>& progress,
                             std::string& error, bool resume) {
    FILE* fp = nullptr;
    long long existing = 0;
    if (resume) {
        fp = fopen(dest.c_str(), "ab");
        if (fp) { fseek(fp, 0, SEEK_END); existing = ftell(fp); fseek(fp, 0, SEEK_SET); }
    }
    if (!fp) { fp = fopen(dest.c_str(), "wb"); existing = 0; }
    if (!fp) { error = "cannot open output file"; return false; }
    CURL* curl = curl_easy_init();
    std::string errbuf(CURL_ERROR_SIZE, '\0');
    ProgressCtx pctx{&progress, {}};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "BatchDaddy-Desktop/0.1");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf.data());
    if (existing > 0) curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE, (curl_off_t)existing);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, fp);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
        +[](char* ptr, size_t size, size_t nmemb, void* userdata) -> size_t {
            return fwrite(ptr, size, nmemb, static_cast<FILE*>(userdata)) * size;
        });
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferCb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &pctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    CURLcode rc = curl_easy_perform(curl);
    long status = 0; curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    fflush(fp); fclose(fp);
    if (rc != CURLE_OK) { error = errbuf[0] ? std::string(errbuf.c_str()) : curl_easy_strerror(rc); return false; }
    if (status != 200 && status != 206) { error = "HTTP " + std::to_string(status); return false; }
    return true;
}
}
