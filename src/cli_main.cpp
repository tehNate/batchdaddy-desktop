#include "core/config.h"
#include "core/device_info.h"
#include "core/model_manager.h"
#include "core/ocr.h"
#include "core/api_client.h"
#include "core/qwen_engine.h"
#include "core/chat_plan.h"
#include "core/worker.h"
#include <QCoreApplication>
#include <QFile>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QTimer>
#include <csignal>
#include <iostream>
#include <string>
#include <thread>
#include <algorithm>
#include <vector>
static volatile std::sig_atomic_t g_stop = 0;
static void onSig(int) { g_stop = 1; }
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("CoCo");
    QCoreApplication::setApplicationName("BatchDaddyDesktop");
    std::vector<std::string> args(argv + 1, argv + argc);
    auto has = [&](const std::string& a) { for (auto& x : args) if (x == a) return true; return false; };
    auto val = [&](const std::string& a, const std::string& d = "") { for (size_t i = 0; i + 1 < args.size(); ++i) if (args[i] == a) return args[i + 1]; return d; };
    bd::AppConfig cfg = bd::loadConfig();
    if (has("--tracker")) cfg.trackerUrl = val("--tracker", cfg.trackerUrl);
    if (has("--fallback")) cfg.fallbackUrl = val("--fallback", cfg.fallbackUrl);
    if (has("--company")) cfg.companySlug = val("--company", cfg.companySlug);
    if (has("--payout")) cfg.payoutAddress = val("--payout", cfg.payoutAddress);
    if (has("--backend")) cfg.backend = val("--backend", cfg.backend);
    if (has("--models-dir")) cfg.modelsDir = val("--models-dir", cfg.modelsDir);
    if (has("--threads")) cfg.threads = std::stoi(val("--threads", "0"));
    if (has("--print-device")) {
        auto d = bd::detectDeviceInfo();
        std::cout << d.hardwareJson().dump(2) << std::endl;
        std::cout << "OCR: " << tesseractVersion() << std::endl;
        return 0;
    }
    if (has("--verify-models")) {
        bd::ModelManager mgr(bd::configDir(), cfg.modelsDir);
        std::string err;
        bool ok = mgr.verifyBuiltin(has("--vision"), has("--download"),
            [] (long long done, long long total) { static long long last = -1; if (total > 0) { long long p = done * 100 / total; if (p != last) { last = p; std::cerr << "\r" << p << "%" << std::flush; } } },
            [](const std::string& s) { std::cerr << s << std::endl; }, err);
        std::cout << (ok ? "VERIFY_OK" : ("VERIFY_FAIL: " + err)) << std::endl;
        return ok ? 0 : 1;
    }
    if (has("--test-ocr")) {
        std::string path = val("--test-ocr");
        QFile f(QString::fromStdString(path));
        if (!f.open(QIODevice::ReadOnly)) { std::cerr << "cannot open " << path << std::endl; return 1; }
        QByteArray data = f.readAll();
        OcrOptions opts; opts.tesseractBin = cfg.tesseractBin; opts.tessdataDir = cfg.tessdataDir;
        std::vector<OcrPage> pages; std::string err;
        int start = has("--page") ? std::stoi(val("--page", "0")) : 0;
        int end = has("--page-end") ? std::stoi(val("--page-end")) : start + 1;
        bool ok = ocrDocument(std::string(data.data(), data.size()), "", start, end, opts, pages, err);
        if (!ok) { std::cerr << "OCR_FAIL: " << err << std::endl; return 1; }
        for (auto& p : pages) std::cout << "--- page " << p.page << " (" << p.latency_ms << " ms) ---\n" << p.text << "\n";
        return 0;
    }
    if (has("--publish-model")) {
        // BatchDaddy Desktop 0.3.0: publish a GGUF to ModelDock (chunked upload, SQLite registry on 110).
        std::string file = val("--publish-model");
        if (has("--account-token")) cfg.accountToken = val("--account-token");
        if (has("--company-token")) cfg.companyToken = val("--company-token");
        if (has("--company-slug")) cfg.companySlug = val("--company-slug");
        if (has("--model-id")) { /* parsed below */ }
        std::string modelId = val("--model-id", "");
        std::string name = val("--name", val("--model-name", QFileInfo(QString::fromStdString(file)).completeBaseName().toStdString()));
        std::string version = val("--version", val("--model-version", "1.0.0"));
        std::string visibility = val("--visibility", "private");
        std::string description = val("--description", "");
        std::string license = val("--license", "");
        std::string baseModel = val("--base-model", "");
        std::string role = val("--role", "text_model");
        std::vector<std::string> headers;
        if (!cfg.accountToken.empty()) headers.push_back("X-Account-Token: " + cfg.accountToken);
        else if (!cfg.companyToken.empty() && !cfg.companySlug.empty()) {
            headers.push_back("X-Company-Token: " + cfg.companyToken);
            headers.push_back("X-Company-Slug: " + cfg.companySlug);
        }
        if (headers.empty()) { std::cerr << "PUBLISH_FAIL: provide --account-token or --company-token + --company-slug (or set them in config)" << std::endl; return 1; }
        QFile f(QString::fromStdString(file));
        if (!f.open(QIODevice::ReadOnly)) { std::cerr << "PUBLISH_FAIL: cannot open " << file << std::endl; return 1; }
        QByteArray data = f.readAll();
        f.close();
        if (data.size() < 4 || data.left(4) != "GGUF") { std::cerr << "PUBLISH_FAIL: not a GGUF file" << std::endl; return 1; }
        std::string sha = QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex().toStdString();
        bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
        nlohmann::json req = {
            {"name", name}, {"version", version}, {"visibility", visibility},
            {"description", description}, {"license", license}, {"base_model", baseModel},
            {"files", nlohmann::json::array({{{"name", QFileInfo(QString::fromStdString(file)).fileName().toStdString()},
                                              {"role", role}, {"size", (long long)data.size()}, {"sha256", sha}}})}
        };
        if (!modelId.empty()) req["model_id"] = modelId;
        if (!cfg.companySlug.empty() && visibility == "pool") req["company_slug"] = cfg.companySlug;
        auto r = api.request("POST", "/api/modeldock/versions", req.dump(), headers);
        auto j = nlohmann::json::parse(r.body, nullptr, false);
        if (!r.ok() || !j.is_object()) {
            std::string d = j.is_object() && j.contains("detail") && j["detail"].is_string() ? j["detail"].get<std::string>() : r.body.substr(0, 200);
            std::cerr << "PUBLISH_FAIL: create version HTTP " << r.status << ": " << d << std::endl;
            return 1;
        }
        std::string versionId = j.value("version_id", "");
        std::string detectedModelId = j.value("model", nlohmann::json::object()).value("id", modelId);
        auto up = j["uploads"][0];
        std::string uploadId = up.value("upload_id", "");
        int chunkSize = up.value("chunk_size", 4 * 1024 * 1024);
        int chunks = up.value("chunks_total", 0);
        std::cerr << "Uploading " << data.size() / 1048576.0 << " MB in " << chunks << " chunk(s)…" << std::endl;
        for (int i = 0; i < chunks; ++i) {
            QByteArray chunk = data.mid((int)((long long)i * chunkSize), chunkSize);
            std::string body(chunk.constData(), (size_t)chunk.size());
            auto cr = api.request("PUT", "/api/modeldock/uploads/" + uploadId + "/chunks/" + std::to_string(i), body, headers);
            if (!cr.ok()) {
                std::cerr << "PUBLISH_FAIL: chunk " << i << " HTTP " << cr.status << ": " << cr.body.substr(0, 200) << std::endl;
                return 1;
            }
            if (chunks <= 20 || i % 10 == 0 || i == chunks - 1) std::cerr << "  chunk " << (i + 1) << "/" << chunks << std::endl;
        }
        auto comp = api.request("POST", "/api/modeldock/uploads/" + uploadId + "/complete", "{}", headers);
        auto cj = nlohmann::json::parse(comp.body, nullptr, false);
        if (!comp.ok() || !cj.is_object()) {
            std::string d = cj.is_object() && cj.contains("detail") && cj["detail"].is_string() ? cj["detail"].get<std::string>() : comp.body.substr(0, 300);
            std::cerr << "PUBLISH_FAIL: complete HTTP " << comp.status << ": " << d << std::endl;
            return 1;
        }
        auto pub = api.request("POST", "/api/modeldock/versions/" + versionId + "/publish", "{}", headers);
        auto pj = nlohmann::json::parse(pub.body, nullptr, false);
        if (!pub.ok() || !pj.is_object()) {
            std::string d = pj.is_object() && pj.contains("detail") && pj["detail"].is_string() ? pj["detail"].get<std::string>() : pub.body.substr(0, 300);
            std::cerr << "PUBLISH_FAIL: publish HTTP " << pub.status << ": " << d << std::endl;
            return 1;
        }
        std::cout << "PUBLISH_OK " << pj.dump() << std::endl;
        return 0;
    }
    if (has("--chat-smoke")) {
        std::string modelPath = val("--chat-smoke");
        std::string backend = has("--backend") ? cfg.backend : "cpu";
        if (backend == "auto") backend = "cpu";
        int gpuLayers = backend == "cpu" ? 0 : 99;
        auto lr = coco::qwenLoadEx(modelPath, "", 2048, 4, 256, gpuLayers, backend);
        if (!lr.ok) { std::cerr << "LOAD_FAIL: " << lr.error << std::endl; return 1; }
        std::vector<coco::QwenChatMessage> msgs = {
            {"system", "You are a terse test assistant. Reply in one short sentence."},
            {"user", "Say exactly: OK"},
        };
        int streamed = 0;
        coco::QwenChatOptions opts; opts.maxTokens = 24; opts.temperature = 0.0f; opts.topP = 0.9f;
        auto r1 = coco::qwenChat(msgs, opts, [&](const std::string& delta) { std::cout << delta << std::flush; ++streamed; return true; });
        std::cout << std::endl;
        bool ok1 = r1.ok && !r1.cancelled && streamed > 0 && r1.text.find("OK") != std::string::npos;
        msgs.push_back({"assistant", r1.text});
        msgs.push_back({"user", "Now reply with exactly: DONE"});
        int streamed2 = 0;
        auto r2 = coco::qwenChat(msgs, opts, [&](const std::string& delta) { std::cout << delta << std::flush; ++streamed2; return true; });
        std::cout << std::endl;
        bool ok2 = r2.ok && streamed2 > 0 && r2.text.find("DONE") != std::string::npos;
        // cancellation path: callback rejects immediately
        int cancelStreamed = 0;
        auto r3 = coco::qwenChat(msgs, opts, [&](const std::string&) { ++cancelStreamed; return false; });
        bool ok3 = r3.ok && (r3.cancelled || cancelStreamed <= 1);
        std::cout << "CHAT_SMOKE " << ((ok1 && ok2 && ok3) ? "OK" : "FAIL") << " turn1=" << r1.statsJson
                  << " turn2_backend=" << (r2.ok ? "ok" : r2.error) << " cancel=" << (r3.cancelled ? "yes" : "no") << std::endl;
        coco::qwenFree();
        return (ok1 && ok2 && ok3) ? 0 : 1;
    }
    if (has("--chat")) {
        std::string modelPath = val("--chat");
        std::string backend = has("--backend") ? cfg.backend : "cpu";
        if (backend == "auto") backend = "cpu";
        int gpuLayers = backend == "cpu" ? 0 : 99;
        auto lr = coco::qwenLoadEx(modelPath, "", 4096, std::max(2, std::min(8, (int)std::thread::hardware_concurrency() - 1)), 512, gpuLayers, backend);
        if (!lr.ok) { std::cerr << "LOAD_FAIL: " << lr.error << std::endl; return 1; }
        std::vector<coco::QwenChatMessage> msgs = {{"system", bd::defaultChatSystemPrompt()}};
        std::cout << "BatchDaddy local chat (" << backend << "). Type /exit to quit." << std::endl;
        std::string line;
        while (std::getline(std::cin, line)) {
            if (line == "/exit" || line == "/quit") break;
            if (line.empty()) continue;
            msgs.push_back({"user", line});
            coco::QwenChatOptions opts; opts.maxTokens = cfg.chatMaxTokens; opts.temperature = (float)cfg.chatTemperature; opts.topP = 0.9f;
            auto r = coco::qwenChat(msgs, opts, [](const std::string& delta) { std::cout << delta << std::flush; return true; });
            std::cout << std::endl;
            if (r.ok) msgs.push_back({"assistant", r.text}); else std::cerr << "error: " << r.error << std::endl;
        }
        coco::qwenFree();
        return 0;
    }
    if (has("--test-qwen")) {
        std::string modelPath = val("--test-qwen");
        std::string backend = has("--backend") ? cfg.backend : "cpu";
        int layers = backend == "cpu" ? 0 : std::max(1, cfg.gpuLayers);
        int threads = cfg.threads > 0 ? cfg.threads : 4;
        auto lr = coco::qwenLoadEx(modelPath, "", 4096, threads, 512, layers, backend);
        if (!lr.ok) { std::cerr << "LOAD_FAIL: " << lr.error << std::endl; return 1; }
        std::string prompt = val("--prompt", "Reply with exactly: OK");
        std::string raw = coco::qwenGenerate(prompt, "", 32, 0.1f, 0.9f, false, "");
        std::cout << raw << std::endl;
        return 0;
    }
    if (has("--test-api")) {
        bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
        std::vector<nlohmann::json> models; std::string err;
        if (!api.getModels(cfg, models, err)) { std::cerr << "API_FAIL: " << err << std::endl; return 1; }
        std::cout << "MODELS " << models.size() << " " << (models.empty() ? "" : models[0].value("id", "")) << std::endl;
        return 0;
    }
    // worker mode
    bd::Worker worker(cfg);
    QObject::connect(&worker, &bd::Worker::logMessage, [](QString s) { std::cout << s.toStdString() << std::endl; });
    QObject::connect(&worker, &bd::Worker::statusChanged, [](QString s) { std::cout << "[status] " << s.toStdString() << std::endl; });
    std::signal(SIGINT, onSig);
    std::signal(SIGTERM, onSig);
    worker.start();
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, [&] { if (g_stop || !worker.isRunning()) { worker.stop(); QCoreApplication::quit(); } });
    timer.start(300);
    return app.exec();
}
