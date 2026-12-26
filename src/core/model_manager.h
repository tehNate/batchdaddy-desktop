#pragma once
#include "core/api_client.h"
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace bd {
struct ModelFileSpec {
    std::string name, role, quantization;
    long long size_bytes = 0;
    std::string sha256;
    std::vector<std::string> urls;
    bool optional = false;
};
struct ModelSpec {
    std::string id, name, family, license, release_tag;
    std::vector<ModelFileSpec> files;
};
struct InstalledModel {
    std::string id, name, path, sha256, mmproj_path, mmproj_sha256, quantization, license, source;
};
class ModelManager {
public:
    ModelManager(std::string configDir, std::string modelsDir = "");
    static ModelSpec builtinQwen();
    std::string modelsDir() const { return modelsDir_; }
    void setModelsDir(const std::string& d);
    std::string configDir() const { return configDir_; }
    static bool validateFile(const std::string& path, long long sizeBytes, const std::string& sha256, std::string* why = nullptr);
    static bool isGguf(const std::string& path);
    std::vector<InstalledModel> installedModels(const std::function<void(const std::string&)>& log = {}, bool verifyMissingMarkers = false);
    bool findInstalled(const std::string& id, const std::string& sha256, InstalledModel& out,
                       const std::function<void(const std::string&)>& log = {});
    bool ensureBuiltin(const std::string& id, bool includeVision, bool allowDownload,
                       const std::function<void(long long, long long)>& progress,
                       const std::function<void(const std::string&)>& log, std::string& error);
    bool verifyBuiltin(bool includeVision, bool allowRepairDownload,
                       const std::function<void(long long, long long)>& progress,
                       const std::function<void(const std::string&)>& log, std::string& error);
    bool importCustomModel(const std::string& sourcePath, const std::string& name, const std::string& id,
                           const std::function<void(const std::string&)>& log, InstalledModel& out, std::string& error);
    bool registerCustomModel(const InstalledModel& m, const std::string& url, const AppConfig& cfg,
                             const std::function<void(const std::string&)>& log, nlohmann::json& out, std::string& error);
    nlohmann::json modelsJson(const std::vector<InstalledModel>& models) const;
    std::string markerPath(const std::string& file) const { return file + ".sha256.ok"; }
private:
    std::string configDir_, modelsDir_;
    std::string registryPath() const { return modelsDir_ + "/registry.json"; }
    nlohmann::json loadRegistry() const;
    void saveRegistry(const nlohmann::json& j) const;
    bool verifyOrDownloadFile(const ModelFileSpec& f, const std::function<void(long long, long long)>& progress,
                              const std::function<void(const std::string&)>& log, std::string& error,
                              bool allowDownloadIfMissing);
    std::mutex mu_;
    ApiClient api_;
};
}
