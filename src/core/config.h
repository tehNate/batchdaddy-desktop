#pragma once
#include <string>
#include <vector>
namespace bd {
struct AppConfig {
    std::string trackerUrl = "https://batch.coco.cc";
    std::string fallbackUrl = "https://batch.cocoio.cc";
    std::string companySlug = "batchdaddy-mainnet";
    std::string companyToken; // optional: submit custom model manifests
    std::string payoutAddress;
    std::string deviceName;
    std::string deviceId;
    std::string deviceSecret;
    std::string workerId;
    std::string apiToken;
    std::string backend = "auto"; // auto|cpu|vulkan|cuda
    std::string accountToken;     // CoCo account token (chat + tracker-funded jobs)
    std::string chatMode = "local"; // local | tracker
    std::string chatSystemPrompt; // empty = built-in BatchDaddy planner prompt
    int chatMaxTokens = 512;
    double chatTemperature = 0.3;
    std::string modelsDir;        // empty = app data/models
    std::string tesseractBin;     // empty = auto-detect
    std::string tessdataDir;      // empty = auto-detect
    int threads = 0;              // 0 = auto
    int gpuLayers = 99;
    int pollSeconds = 3;
    bool autoStart = false;
};
std::string configDir();
std::string defaultModelsDir();
AppConfig loadConfig();
bool saveConfig(const AppConfig& cfg);
}
