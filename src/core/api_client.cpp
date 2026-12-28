#include "core/api_client.h"
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHttpMultiPart>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace bd {
static std::string trimSlash(std::string s) { while (!s.empty() && s.back() == '/') s.pop_back(); return s; }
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
ApiClient::ApiClient(std::string primary, std::string fallback)
    : primary_(std::move(primary)), fallback_(std::move(fallback)) {}
static QNetworkRequest makeRequest(const QString& url, const std::string& body, const std::vector<std::string>& headers) {
    QNetworkRequest req{QUrl(url)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("User-Agent", "BatchDaddy-Desktop/0.1");
    if (!body.empty()) req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    for (const auto& h : headers) {
        size_t p = h.find(':');
        if (p == std::string::npos) continue;
        req.setRawHeader(QByteArray(h.substr(0, p).c_str()), QByteArray(h.substr(p + 1).c_str()).trimmed());
    }
    return req;
}
static void waitReply(QNetworkReply* reply, int timeoutMs) {
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] { reply->abort(); loop.quit(); });
    timer.start(timeoutMs);
    if (!reply->isFinished()) loop.exec();
    timer.stop();
}
ApiResponse ApiClient::request(const std::string& method, const std::string& path,
                               const std::string& body, const std::vector<std::string>& headers) {
    ApiResponse resp;
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        QNetworkAccessManager nam;
        QString url = QString::fromStdString(roots[ri] + path);
        QNetworkRequest req = makeRequest(url, body, headers);
        QNetworkReply* reply = nullptr;
        if (method == "POST") reply = nam.post(req, QByteArray::fromStdString(body));
        else if (method == "PUT") reply = nam.put(req, QByteArray::fromStdString(body));
        else if (method == "DELETE") reply = nam.sendCustomRequest(req, "DELETE", QByteArray::fromStdString(body));
        else reply = nam.get(req);
        waitReply(reply, 45000);
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QByteArray data = reply->readAll();
        auto netErr = reply->error();
        bool timedOut = netErr == QNetworkReply::OperationCanceledError || netErr == QNetworkReply::TimeoutError;
        delete reply;
        if (status > 0) {
            resp.status = status; resp.body = data.toStdString(); resp.error.clear();
            return resp;
        }
        resp.status = 0; resp.body.clear();
        resp.error = timedOut ? "request timed out" : "network error";
        if (ri + 1 < roots.size()) continue;
    }
    return resp;
}
ApiResponse ApiClient::uploadMultipart(const std::string& path, const std::string& field,
                                       const std::vector<std::pair<std::string, std::string>>& files,
                                       const std::vector<std::string>& headers) {
    ApiResponse resp;
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        QNetworkAccessManager nam;
        auto* multi = new QHttpMultiPart(QHttpMultiPart::FormDataType);
        for (const auto& f : files) {
            auto* file = new QFile(QString::fromStdString(f.first));
            if (!file->open(QIODevice::ReadOnly)) { delete file; continue; }
            QHttpPart part;
            QString disp = QString("form-data; name=\"%1\"; filename=\"%2\"")
                .arg(QString::fromStdString(field), QFileInfo(file->fileName()).fileName());
            part.setHeader(QNetworkRequest::ContentDispositionHeader, disp);
            part.setHeader(QNetworkRequest::ContentTypeHeader, QString("application/octet-stream"));
            part.setBodyDevice(file);
            file->setParent(multi);
            multi->append(part);
        }
        QNetworkRequest req{QUrl(QString::fromStdString(roots[ri] + path))};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setRawHeader("Accept", "application/json");
        req.setRawHeader("User-Agent", "BatchDaddy-Desktop/0.2");
        for (const auto& h : headers) {
            size_t p = h.find(':');
            if (p == std::string::npos) continue;
            req.setRawHeader(QByteArray(h.substr(0, p).c_str()), QByteArray(h.substr(p + 1).c_str()).trimmed());
        }
        QNetworkReply* reply = nam.post(req, multi);
        multi->setParent(reply);
        waitReply(reply, 120000);
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QByteArray data = reply->readAll();
        auto netErr = reply->error();
        bool timedOut = netErr == QNetworkReply::OperationCanceledError || netErr == QNetworkReply::TimeoutError;
        delete reply;
        if (status > 0) {
            resp.status = status; resp.body = data.toStdString(); resp.error.clear();
            return resp;
        }
        resp.status = 0; resp.body.clear();
        resp.error = timedOut ? "request timed out" : "network error";
        if (ri + 1 < roots.size()) continue;
    }
    return resp;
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
    if (!cfg.accountToken.empty()) body["account_token"] = cfg.accountToken;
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
    if (!cfg.accountToken.empty()) body["account_token"] = cfg.accountToken;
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
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        QNetworkAccessManager nam;
        QNetworkRequest req = makeRequest(QString::fromStdString(roots[ri] + "/api/worker/task-input/" + taskId), "", headers);
        req.setRawHeader("Accept", "*/*");
        QNetworkReply* reply = nam.get(req);
        waitReply(reply, 180000);
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        QByteArray data = reply->readAll();
        delete reply;
        if (status >= 200 && status < 300) { bytes = data.toStdString(); return true; }
        if (status > 0) {
            auto j = parseJson(data.toStdString());
            error = "HTTP " + std::to_string(status) + ": " + j.value("detail", data.left(120).toStdString());
            return false;
        }
        error = "network error downloading task input";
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
    (void)resume;
    QFile f(QString::fromStdString(dest));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) { error = "cannot open output file"; return false; }
    QNetworkAccessManager nam;
    QNetworkRequest req{QUrl(QString::fromStdString(url))};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "BatchDaddy-Desktop/0.1");
    QNetworkReply* reply = nam.get(req);
    QEventLoop loop;
    QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] { reply->abort(); loop.quit(); });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        QByteArray chunk = reply->readAll();
        if (!chunk.isEmpty()) { f.write(chunk); f.flush(); }
        if (progress) progress(f.size(), reply->header(QNetworkRequest::ContentLengthHeader).toLongLong());
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&](qint64 rec, qint64 total) {
        if (progress) progress((long long)rec, (long long)total);
    });
    timer.start(10 * 60 * 1000);
    if (!reply->isFinished()) loop.exec();
    timer.stop();
    QByteArray rest = reply->readAll();
    if (!rest.isEmpty()) f.write(rest);
    f.flush(); f.close();
    int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    auto err = reply->error();
    delete reply;
    if (err != QNetworkReply::NoError) { error = "download error"; return false; }
    if (status != 200 && status != 206) { error = "HTTP " + std::to_string(status); return false; }
    if (progress) progress(f.size(), f.size());
    return true;
}

ApiResponse ApiClient::downloadToFile(const std::string& path, const std::string& dest,
                                      const std::vector<std::string>& headers,
                                      const std::function<void(long long, long long)>& progress) {
    ApiResponse resp;
    std::vector<std::string> roots = {trimSlash(primary_)};
    if (!fallback_.empty()) roots.push_back(trimSlash(fallback_));
    for (size_t ri = 0; ri < roots.size(); ++ri) {
        QFile f(QString::fromStdString(dest));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) { resp.error = "cannot open output file"; return resp; }
        QNetworkAccessManager nam;
        QNetworkRequest req{QUrl(QString::fromStdString(roots[ri] + path))};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setRawHeader("User-Agent", "BatchDaddy-Desktop/0.3");
        for (const auto& h : headers) {
            size_t p = h.find(':');
            if (p == std::string::npos) continue;
            req.setRawHeader(QByteArray(h.substr(0, p).c_str()), QByteArray(h.substr(p + 1).c_str()).trimmed());
        }
        QNetworkReply* reply = nam.get(req);
        QEventLoop loop;
        QTimer timer; timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, [&] { reply->abort(); loop.quit(); });
        QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
            QByteArray chunk = reply->readAll();
            if (!chunk.isEmpty()) { f.write(chunk); f.flush(); }
            if (progress) progress(f.size(), reply->header(QNetworkRequest::ContentLengthHeader).toLongLong());
        });
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        timer.start(20 * 60 * 1000);
        if (!reply->isFinished()) loop.exec();
        timer.stop();
        QByteArray rest = reply->readAll();
        if (!rest.isEmpty()) f.write(rest);
        f.flush(); f.close();
        int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        auto err = reply->error();
        delete reply;
        if (status > 0) {
            resp.status = status;
            if (status == 200 || status == 206) {
                resp.error.clear();
                if (progress) progress(f.size(), f.size());
                return resp;
            }
            resp.error = "HTTP " + std::to_string(status);
            return resp;
        }
        resp.status = 0;
        resp.error = (err == QNetworkReply::OperationCanceledError || err == QNetworkReply::TimeoutError) ? "request timed out" : "network error";
        if (ri + 1 < roots.size()) continue;
    }
    return resp;
}
}
