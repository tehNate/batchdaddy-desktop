#include "core/config.h"
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <nlohmann/json.hpp>
using json = nlohmann::json;
namespace bd {
std::string configDir() {
    QString d = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (d.isEmpty()) d = QDir::homePath() + "/.batchdaddy";
    QDir().mkpath(d);
    return d.toStdString();
}
std::string defaultModelsDir() { return configDir() + "/models"; }
static std::string s(const json& j, const char* k, const std::string& d = "") {
    return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : d;
}
AppConfig loadConfig() {
    AppConfig c;
    QFile f(QString::fromStdString(configDir() + "/config.json"));
    if (!f.open(QIODevice::ReadOnly)) return c;
    try {
        json j = json::parse(f.readAll().toStdString());
        c.trackerUrl = s(j, "trackerUrl", c.trackerUrl);
        c.fallbackUrl = s(j, "fallbackUrl", c.fallbackUrl);
        c.companySlug = s(j, "companySlug", c.companySlug);
        c.companyToken = s(j, "companyToken");
        c.payoutAddress = s(j, "payoutAddress");
        c.deviceName = s(j, "deviceName");
        c.deviceId = s(j, "deviceId");
        c.deviceSecret = s(j, "deviceSecret");
        c.workerId = s(j, "workerId");
        c.apiToken = s(j, "apiToken");
        c.backend = s(j, "backend", "auto");
        c.accountToken = s(j, "accountToken");
        c.chatMode = s(j, "chatMode", "local");
        c.chatSystemPrompt = s(j, "chatSystemPrompt");
        c.chatMaxTokens = j.value("chatMaxTokens", 512);
        c.chatTemperature = j.value("chatTemperature", 0.3);
        c.modelsDir = s(j, "modelsDir");
        c.tesseractBin = s(j, "tesseractBin");
        c.tessdataDir = s(j, "tessdataDir");
        c.threads = j.value("threads", 0);
        c.gpuLayers = j.value("gpuLayers", 99);
        c.pollSeconds = j.value("pollSeconds", 3);
        c.autoStart = j.value("autoStart", false);
    } catch (...) {}
    return c;
}
bool saveConfig(const AppConfig& c) {
    json j = {
        {"trackerUrl", c.trackerUrl}, {"fallbackUrl", c.fallbackUrl},
        {"companySlug", c.companySlug}, {"companyToken", c.companyToken},
        {"payoutAddress", c.payoutAddress}, {"deviceName", c.deviceName},
        {"deviceId", c.deviceId}, {"deviceSecret", c.deviceSecret},
        {"workerId", c.workerId}, {"apiToken", c.apiToken}, {"backend", c.backend},
        {"accountToken", c.accountToken}, {"chatMode", c.chatMode},
        {"chatSystemPrompt", c.chatSystemPrompt}, {"chatMaxTokens", c.chatMaxTokens},
        {"chatTemperature", c.chatTemperature},
        {"modelsDir", c.modelsDir}, {"tesseractBin", c.tesseractBin}, {"tessdataDir", c.tessdataDir},
        {"threads", c.threads}, {"gpuLayers", c.gpuLayers}, {"pollSeconds", c.pollSeconds},
        {"autoStart", c.autoStart}
    };
    QFile f(QString::fromStdString(configDir() + "/config.json"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    QByteArray data = QByteArray::fromStdString(j.dump(2));
    f.write(data);
    f.close();
    return true;
}
}
