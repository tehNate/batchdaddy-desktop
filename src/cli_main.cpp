#include "core/config.h"
#include "core/device_info.h"
#include "core/model_manager.h"
#include "core/ocr.h"
#include "core/qwen_engine.h"
#include "core/worker.h"
#include <QCoreApplication>
#include <QFile>
#include <QTimer>
#include <csignal>
#include <iostream>
#include <string>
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
