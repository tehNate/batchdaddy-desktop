#include "core/model_manager.h"
#include "core/config.h"
#include "core/crypto.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <chrono>
#include <fstream>
#include <cctype>
#include <thread>

namespace bd {
ModelSpec ModelManager::builtinQwen() {
    ModelSpec s;
    s.id = "qwen3.5-0.8b"; s.name = "Qwen3.5-0.8B"; s.family = "qwen3.5"; s.license = "Apache-2.0"; s.release_tag = "models-v1";
    s.files = {
        {"Qwen3.5-0.8B-Q4_0.gguf", "text_model", "Q4_0", 563036064LL,
         "57d1997790d1744fba5b40a7317df71ea5e2acee28c47e78f0cce39c0703f8cf",
         {"https://huggingface.co/ggml-org/Qwen3.5-0.8B-GGUF/resolve/main/Qwen3.5-0.8B-Q4_0.gguf?download=true",
          "https://github.com/tehNate/npu-king-models/releases/download/models-v1/Qwen3.5-0.8B-Q4_0.gguf"}, false},
        {"mmproj-Qwen3.5-0.8B-Q8_0.gguf", "vision_projector", "Q8_0", 115923616LL,
         "6c956be1be0cedf25f0c0452c0ec3d084608a5207ffca064f28ced88ace4d84d",
         {"https://huggingface.co/ggml-org/Qwen3.5-0.8B-GGUF/resolve/main/mmproj-Qwen3.5-0.8B-Q8_0.gguf?download=true",
          "https://github.com/tehNate/npu-king-models/releases/download/models-v1/mmproj-Qwen3.5-0.8B-Q8_0.gguf"}, true},
    };
    return s;
}
ModelManager::ModelManager(std::string configDir, std::string modelsDir)
    : configDir_(std::move(configDir)), modelsDir_(modelsDir.empty() ? configDir_ + "/models" : std::move(modelsDir)),
      api_("https://huggingface.co", "") {
    QDir().mkpath(QString::fromStdString(modelsDir_));
}
void ModelManager::setModelsDir(const std::string& d) {
    std::lock_guard<std::mutex> lock(mu_);
    modelsDir_ = d.empty() ? configDir_ + "/models" : d;
    QDir().mkpath(QString::fromStdString(modelsDir_));
}
bool ModelManager::isGguf(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    char magic[4] = {0};
    in.read(magic, 4);
    return in.gcount() == 4 && magic[0] == 'G' && magic[1] == 'G' && magic[2] == 'U' && magic[3] == 'F';
}
bool ModelManager::validateFile(const std::string& path, long long sizeBytes, const std::string& sha256, std::string* why) {
    QFileInfo fi(QString::fromStdString(path));
    if (!fi.exists() || !fi.isFile()) { if (why) *why = "missing"; return false; }
    if (sizeBytes > 0 && fi.size() != sizeBytes) { if (why) *why = "size mismatch (" + std::to_string(fi.size()) + " vs " + std::to_string(sizeBytes) + ")"; return false; }
    if (!isGguf(path)) { if (why) *why = "invalid GGUF header"; return false; }
    bool ok = false;
    std::string got = sha256File(path, &ok);
    if (!ok || got != sha256) { if (why) *why = "SHA-256 mismatch"; return false; }
    return true;
}
static void writeMarker(const std::string& file, const std::string& sha) {
    std::ofstream out(file + ".sha256.ok", std::ios::binary | std::ios::trunc);
    out << sha << "\n";
}
static bool markerValid(const std::string& file, const std::string& sha) {
    std::ifstream in(file + ".sha256.ok");
    std::string line; if (!std::getline(in, line)) return false;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || line.back() == ' ')) line.pop_back();
    return line == sha;
}
nlohmann::json ModelManager::loadRegistry() const {
    QFile f(QString::fromStdString(registryPath()));
    if (!f.open(QIODevice::ReadOnly)) return nlohmann::json::array();
    try { auto j = nlohmann::json::parse(f.readAll().toStdString()); if (j.is_array()) return j; } catch (...) {}
    return nlohmann::json::array();
}
void ModelManager::saveRegistry(const nlohmann::json& j) const {
    QFile f(QString::fromStdString(registryPath()));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QByteArray::fromStdString(j.dump(2)));
}
std::vector<InstalledModel> ModelManager::installedModels(const std::function<void(const std::string&)>& log, bool verifyMissingMarkers) {
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<InstalledModel> out;
    ModelSpec q = builtinQwen();
    const auto& textFile = q.files[0];
    std::string qpath = modelsDir_ + "/" + textFile.name;
    if (QFileInfo::exists(QString::fromStdString(qpath))) {
        bool ok = markerValid(qpath, textFile.sha256);
        if (!ok && verifyMissingMarkers) {
            std::string why;
            ok = validateFile(qpath, textFile.size_bytes, textFile.sha256, &why);
            if (ok) writeMarker(qpath, textFile.sha256);
            else if (log) log("Model " + textFile.name + " invalid: " + why);
        }
        if (ok) {
            InstalledModel m;
            m.id = q.id; m.name = q.name; m.path = qpath; m.sha256 = textFile.sha256;
            m.quantization = textFile.quantization; m.license = q.license; m.source = "builtin";
            std::string mmpath = modelsDir_ + "/" + q.files[1].name;
            if (QFileInfo::exists(QString::fromStdString(mmpath)) && markerValid(mmpath, q.files[1].sha256)) {
                m.mmproj_path = mmpath; m.mmproj_sha256 = q.files[1].sha256;
            }
            out.push_back(m);
        }
    }
    auto reg = loadRegistry();
    for (const auto& e : reg) {
        try {
            InstalledModel m;
            m.id = e.value("id", ""); m.name = e.value("name", m.id); m.path = e.value("path", "");
            m.sha256 = e.value("sha256", ""); m.quantization = e.value("quantization", "GGUF");
            m.license = e.value("license", ""); m.source = e.value("source", "custom");
            m.mmproj_path = e.value("mmproj_path", ""); m.mmproj_sha256 = e.value("mmproj_sha256", "");
            if (m.id.empty() || m.path.empty() || !QFileInfo::exists(QString::fromStdString(m.path))) continue;
            bool ok = markerValid(m.path, m.sha256);
            if (!ok && verifyMissingMarkers) {
                std::string why;
                ok = validateFile(m.path, QFileInfo(QString::fromStdString(m.path)).size(), m.sha256, &why);
                if (ok) writeMarker(m.path, m.sha256);
            }
            if (ok) out.push_back(m);
        } catch (...) {}
    }
    return out;
}
bool ModelManager::findInstalled(const std::string& id, const std::string& sha256, InstalledModel& out,
                                 const std::function<void(const std::string&)>& log) {
    auto list = installedModels(log, true);
    for (const auto& m : list) {
        if ((id.empty() || m.id == id) && (sha256.empty() || m.sha256 == sha256)) { out = m; return true; }
        // also accept model filename or name matching id
        if ((id.empty() || m.name == id) && (sha256.empty() || m.sha256 == sha256)) { out = m; return true; }
    }
    return false;
}
bool ModelManager::verifyOrDownloadFile(const ModelFileSpec& f, const std::function<void(long long, long long)>& progress,
                                        const std::function<void(const std::string&)>& log, std::string& error,
                                        bool allowDownloadIfMissing) {
    std::string target = modelsDir_ + "/" + f.name;
    std::string why;
    if (QFileInfo::exists(QString::fromStdString(target))) {
        if (validateFile(target, f.size_bytes, f.sha256, &why)) {
            writeMarker(target, f.sha256);
            return true;
        }
        if (log) log("Verify failed for " + f.name + ": " + why + " — repairing from mirror");
        QFile::remove(QString::fromStdString(target));
        QFile::remove(QString::fromStdString(markerPath(target)));
        allowDownloadIfMissing = true; // self-heal existing corrupt file
    }
    if (!allowDownloadIfMissing) { error = f.name + " is not installed (use Download & Install)"; return false; }
    std::string part = target + ".part";
    std::string lastErr;
    for (int round = 0; round < 2; ++round) {
        for (size_t ui = 0; ui < f.urls.size(); ++ui) {
            if (log) log("Downloading " + f.name + " (source " + std::to_string(ui + 1) + "/" + std::to_string(f.urls.size()) + ", attempt " + std::to_string(round + 1) + ")");
            QFile::remove(QString::fromStdString(part));
            auto wrapped = [&](long long done, long long total) {
                if (progress) progress(done, total > 0 ? total : f.size_bytes);
            };
            std::string derr;
            if (!api_.downloadFile(f.urls[ui], part, wrapped, derr, false)) {
                lastErr = derr; if (log) log("Download failed: " + derr); continue;
            }
            QFileInfo pi(QString::fromStdString(part));
            if (pi.size() != f.size_bytes) { lastErr = "size mismatch"; QFile::remove(QString::fromStdString(part)); continue; }
            if (!isGguf(part)) { lastErr = "invalid GGUF header"; QFile::remove(QString::fromStdString(part)); continue; }
            if (log) log("Verifying SHA-256 " + f.name + "…");
            bool ok = false; std::string got = sha256File(part, &ok);
            if (!ok || got != f.sha256) { lastErr = "SHA-256 mismatch"; QFile::remove(QString::fromStdString(part)); continue; }
            QFile::remove(QString::fromStdString(target));
            if (!QFile::rename(QString::fromStdString(part), QString::fromStdString(target))) {
                if (!QFile::copy(QString::fromStdString(part), QString::fromStdString(target))) { lastErr = "rename failed"; QFile::remove(QString::fromStdString(part)); continue; }
                QFile::remove(QString::fromStdString(part));
            }
            // final re-verification at target path
            if (!validateFile(target, f.size_bytes, f.sha256, &why)) {
                QFile::remove(QString::fromStdString(target)); lastErr = "final verification: " + why; continue;
            }
            writeMarker(target, f.sha256);
            if (progress) progress(f.size_bytes, f.size_bytes);
            return true;
        }
    }
    error = "failed to install " + f.name + (lastErr.empty() ? "" : " (" + lastErr + ")");
    return false;
}
bool ModelManager::ensureBuiltin(const std::string& id, bool includeVision, bool allowDownload,
                                 const std::function<void(long long, long long)>& progress,
                                 const std::function<void(const std::string&)>& log, std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    if (id != "qwen3.5-0.8b") { error = "unknown builtin model " + id; return false; }
    ModelSpec q = builtinQwen();
    for (size_t i = 0; i < q.files.size(); ++i) {
        if (i == 1 && !includeVision) continue;
        if (!verifyOrDownloadFile(q.files[i], progress, log, error, allowDownload)) return false;
    }
    return true;
}
bool ModelManager::verifyBuiltin(bool includeVision, bool allowRepairDownload,
                                 const std::function<void(long long, long long)>& progress,
                                 const std::function<void(const std::string&)>& log, std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    ModelSpec q = builtinQwen();
    for (size_t i = 0; i < q.files.size(); ++i) {
        if (i == 1 && !includeVision) continue;
        const auto& f = q.files[i];
        std::string target = modelsDir_ + "/" + f.name;
        if (!QFileInfo::exists(QString::fromStdString(target))) {
            if (!allowRepairDownload) continue;
            if (!verifyOrDownloadFile(f, progress, log, error, true)) return false;
            continue;
        }
        std::string why;
        if (validateFile(target, f.size_bytes, f.sha256, &why)) { writeMarker(target, f.sha256); continue; }
        if (log) log("Verify failed for " + f.name + ": " + why + " — repairing");
        if (!allowRepairDownload) { error = f.name + ": " + why; return false; }
        if (!verifyOrDownloadFile(f, progress, log, error, true)) return false;
    }
    return true;
}
static std::string sanitizeId(std::string s) {
    std::string out;
    for (char c : s) {
        if (std::isalnum((unsigned char)c) || c == '.' || c == '-' || c == '_') out.push_back((char)std::tolower((unsigned char)c));
        else if (c == ' ') out.push_back('-');
    }
    return out;
}
bool ModelManager::importCustomModel(const std::string& sourcePath, const std::string& name, const std::string& id,
                                     const std::function<void(const std::string&)>& log, InstalledModel& out, std::string& error) {
    std::lock_guard<std::mutex> lock(mu_);
    QFileInfo src(QString::fromStdString(sourcePath));
    if (!src.exists() || !src.isFile()) { error = "file not found"; return false; }
    if (!isGguf(sourcePath)) { error = "file is not a GGUF model"; return false; }
    std::string mid = sanitizeId(id.empty() ? ("custom-" + src.completeBaseName().toStdString()) : id);
    if (mid.empty()) mid = "custom-model";
    if (mid == "qwen3.5-0.8b") { error = "cannot replace built-in qwen3.5-0.8b"; return false; }
    std::string ext = src.suffix().isEmpty() ? "gguf" : src.suffix().toStdString();
    std::string dest = modelsDir_ + "/" + mid + "." + ext;
    if (QFileInfo(QString::fromStdString(sourcePath)).absoluteFilePath() != QFileInfo(QString::fromStdString(dest)).absoluteFilePath()) {
        QFile::remove(QString::fromStdString(dest));
        if (!QFile::copy(sourcePath.c_str(), QString::fromStdString(dest))) { error = "could not copy model into data directory"; return false; }
    }
    bool ok = false; std::string sha = sha256File(dest, &ok);
    if (!ok || sha.size() != 64) { error = "could not hash model"; return false; }
    writeMarker(dest, sha);
    InstalledModel m; m.id = mid; m.name = name.empty() ? src.baseName().toStdString() : name;
    m.path = dest; m.sha256 = sha; m.quantization = "GGUF"; m.source = "custom";
    auto reg = loadRegistry();
    nlohmann::json arr = nlohmann::json::array();
    for (auto& e : reg) if (e.value("id", "") != mid) arr.push_back(e);
    arr.push_back({{"id", m.id}, {"name", m.name}, {"path", m.path}, {"sha256", m.sha256},
                   {"quantization", m.quantization}, {"license", ""}, {"source", "custom"}});
    saveRegistry(arr);
    if (log) log("Imported custom model " + m.id + " (" + m.name + "), sha256=" + sha.substr(0, 16) + "…");
    out = m;
    return true;
}
bool ModelManager::registerCustomModel(const InstalledModel& m, const std::string& url, const AppConfig& cfg,
                                       const std::function<void(const std::string&)>& log, nlohmann::json& out, std::string& error) {
    if (url.empty()) { error = "URL required to register a custom model with the tracker"; return false; }
    QFileInfo fi(QString::fromStdString(m.path));
    nlohmann::json manifest = {
        {"id", m.id}, {"name", m.name}, {"family", "custom"}, {"format", "GGUF"}, {"license", "custom"},
        {"min_ram_mb", 2048}, {"recommended_backends", {"vulkan", "cuda", "cpu"}},
        {"files", nlohmann::json::array({{{"name", fi.fileName().toStdString()}, {"role", "text_model"},
                                           {"quantization", m.quantization}, {"size_bytes", fi.size()},
                                           {"sha256", m.sha256}, {"urls", {url}}}})}
    };
    if (!api_.submitModel(cfg, manifest, out, error)) return false;
    if (log) log("Submitted model manifest to tracker (pending admin approval): " + m.id);
    return true;
}
nlohmann::json ModelManager::modelsJson(const std::vector<InstalledModel>& models) const {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& m : models) {
        arr.push_back({{"id", m.id}, {"name", m.name}, {"sha256", m.sha256}, {"quantization", m.quantization},
                       {"license", m.license}, {"source", m.source}});
    }
    return arr;
}
}
