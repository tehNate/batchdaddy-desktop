#pragma once
#include "core/api_client.h"
#include "core/config.h"
#include "core/device_info.h"
#include "core/model_manager.h"
#include <QObject>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bd {
class Worker : public QObject {
    Q_OBJECT
public:
    explicit Worker(AppConfig cfg, QObject* parent = nullptr);
    ~Worker() override;
    void start();
    void stop();
    bool isRunning() const { return running_.load(); }
    AppConfig config() const;
    void setConfig(const AppConfig& cfg);
signals:
    void logMessage(QString line);
    void statusChanged(QString status);
    void taskFinished(QString jobType, QString taskId, QString kind, QString detail);
private:
    struct TaskOutcome {
        bool ok = false;
        std::string jsonBody;
        std::string error;
        std::string kind;
        std::string detail;
    };
    void run();
    void sleepInterruptible(int ms);
    void log(const std::string& s);
    void status(const std::string& s);
    nlohmann::json capabilitiesJson(const std::vector<InstalledModel>& models) const;
    nlohmann::json backendsJson() const;
    bool resolveBackend(DeviceInfo& info, std::string& backendName, std::string& error) const;
    bool qwenLoad(const InstalledModel& model, const DeviceInfo& info, std::string& error);
    bool qwenGenerate(const std::string& prompt, const std::string& systemPrompt, int maxTokens,
                      float temperature, float topP, const DeviceInfo& info,
                      std::string& text, nlohmann::json& metrics, std::string& error);
    bool runAnalysis(const nlohmann::json& analyze, const std::string& sourceText, bool isReduce,
                     const DeviceInfo& info, nlohmann::json& analysis, nlohmann::json& metrics, std::string& error);
    TaskOutcome executeTask(const nlohmann::json& task, ApiClient& api, const DeviceInfo& info);
    TaskOutcome executeMatMulTask(const nlohmann::json& payload);
    TaskOutcome executeLLM(const nlohmann::json& task, const nlohmann::json& payload, const DeviceInfo& info);
    TaskOutcome executeDocMap(const nlohmann::json& task, const nlohmann::json& payload, ApiClient& api, const DeviceInfo& info);
    TaskOutcome executeDocReduce(const nlohmann::json& task, const nlohmann::json& payload, ApiClient& api, const DeviceInfo& info);
    void drainOutbox(ApiClient& api);
    std::string outboxPath() const;
    std::string selectedBackend_;
    std::string gpuName_;
    DeviceInfo info_;
    ModelManager mgr_;
    mutable std::mutex cfgMu_;
    AppConfig cfg_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::string loadedModelPath_, loadedBackend_;
    int loadedGpuLayers_ = 0;
    std::mutex qwenMu_;
};
}
