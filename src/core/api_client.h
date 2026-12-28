#pragma once
#include "core/config.h"
#include <functional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace bd {
struct ApiResponse {
    long status = 0;
    std::string body;
    std::string error;
    bool transportOk() const { return error.empty(); }
    bool ok() const { return error.empty() && status >= 200 && status < 300; }
};

class ApiClient {
public:
    ApiClient(std::string primary, std::string fallback = "");
    ApiResponse request(const std::string& method, const std::string& path,
                        const std::string& body = "",
                        const std::vector<std::string>& headers = {});
    ApiResponse uploadMultipart(const std::string& path, const std::string& field,
                                const std::vector<std::pair<std::string, std::string>>& files,
                                const std::vector<std::string>& headers = {});
    // Stream a GET path (relative to the tracker root) to a local file with auth headers.
    ApiResponse downloadToFile(const std::string& path, const std::string& dest,
                               const std::vector<std::string>& headers,
                               const std::function<void(long long, long long)>& progress);
    bool registerWorker(AppConfig& cfg, const nlohmann::json& capabilities,
                        const nlohmann::json& hardware, const nlohmann::json& backends,
                        const nlohmann::json& models, const std::string& platform,
                        const std::string& deviceClass, const std::string& appVersion,
                        nlohmann::json& out, std::string& error);
    bool joinCompany(const AppConfig& cfg, std::string& error);
    bool heartbeat(const AppConfig& cfg, const std::string& status,
                   const nlohmann::json& capabilities, const nlohmann::json& hardware,
                   const nlohmann::json& backends, const nlohmann::json& models,
                   const std::string& platform, const std::string& appVersion,
                   std::string& error);
    bool nextTask(const AppConfig& cfg, nlohmann::json& task, std::string& error);
    bool postResult(const AppConfig& cfg, const std::string& jobId, const std::string& taskId,
                    const std::string& dataB64, double computeMs, const std::string& taskError,
                    nlohmann::json& ack, std::string& error);
    bool taskInput(const AppConfig& cfg, const std::string& taskId, std::string& bytes, std::string& error);
    bool getModels(const AppConfig& cfg, std::vector<nlohmann::json>& models, std::string& error);
    bool submitModel(const AppConfig& cfg, nlohmann::json manifest, nlohmann::json& out, std::string& error);
    bool downloadFile(const std::string& url, const std::string& dest,
                      const std::function<void(long long, long long)>& progress,
                      std::string& error, bool resume = true);

private:
    std::string primary_, fallback_;
};
}
