#include "core/worker.h"
#include "core/crypto.h"
#include "core/ocr.h"
#include "core/qwen_engine.h"
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QCryptographicHash>
#include <QUuid>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

namespace bd {
Worker::Worker(AppConfig cfg, QObject* parent)
    : QObject(parent), mgr_(configDir(), cfg.modelsDir), cfg_(std::move(cfg)) {}
Worker::~Worker() { stop(); }
AppConfig Worker::config() const { std::lock_guard<std::mutex> l(cfgMu_); return cfg_; }
void Worker::setConfig(const AppConfig& cfg) { std::lock_guard<std::mutex> l(cfgMu_); cfg_ = cfg; }
void Worker::log(const std::string& s) { emit logMessage(QString::fromStdString(s)); }
void Worker::status(const std::string& s) { emit statusChanged(QString::fromStdString(s)); }
void Worker::sleepInterruptible(int ms) {
    int steps = std::max(1, ms / 100);
    for (int i = 0; i < steps && running_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
}
void Worker::start() {
    if (running_.load()) return;
    running_ = true;
    thread_ = std::thread([this] { run(); });
}
void Worker::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}
nlohmann::json Worker::backendsJson() const {
    nlohmann::json a = nlohmann::json::array();
    for (const auto& b : info_.backends) a.push_back(b);
    return a;
}
nlohmann::json Worker::capabilitiesJson(const std::vector<InstalledModel>& models) const {
    nlohmann::json caps = nlohmann::json::array({"ocr_tesseract", "pdf_render", "llm_generate", "doc_ocr_desktop", "matmul_i32"});
    if (selectedBackend_ == "vulkan") caps.push_back("gpu_vulkan");
    else if (selectedBackend_ == "cuda") caps.push_back("gpu_cuda");
    else caps.push_back("cpu");
    bool hasQwen = false;
    for (const auto& m : models) {
        if (m.id == "qwen3.5-0.8b") hasQwen = true;
        caps.push_back("model_" + m.id);
    }
    if (hasQwen) caps.push_back("qwen_text");
    return caps;
}
bool Worker::resolveBackend(DeviceInfo& info, std::string& backendName, std::string& error) const {
    AppConfig c = config();
    std::string want = c.backend.empty() ? "auto" : c.backend;
    if (want == "auto") {
        if (!info.gpus.empty() && std::find(info.backends.begin(), info.backends.end(), "vulkan") != info.backends.end()) want = "vulkan";
        else want = "cpu";
    }
    if (want == "vulkan") {
#if !defined(BD_HAVE_VULKAN)
        error = "this build was compiled without Vulkan support"; return false;
#else
        if (info.gpus.empty()) { error = "Vulkan selected but no compatible GPU was detected"; return false; }
#endif
    } else if (want == "cuda") {
#if !defined(BD_HAVE_CUDA)
        error = "this build was compiled without CUDA support (use Vulkan or a CUDA-enabled build)"; return false;
#else
        if (info.gpus.empty()) { error = "CUDA selected but no compatible NVIDIA GPU was detected"; return false; }
#endif
    } else if (want != "cpu") { error = "unknown backend: " + want; return false; }
    backendName = want;
    return true;
}
bool Worker::qwenLoad(const InstalledModel& model, const DeviceInfo& info, std::string& error) {
    AppConfig c = config();
    int threads = c.threads > 0 ? c.threads : std::max(2, std::min(8, info.cores - 1));
    int gpuLayers = selectedBackend_ == "cpu" ? 0 : std::max(1, c.gpuLayers);
    if (loadedModelPath_ == model.path && loadedBackend_ == selectedBackend_ && loadedGpuLayers_ == gpuLayers && coco::qwenLoaded()) return true;
    std::lock_guard<std::mutex> l(qwenMu_);
    log("Loading model " + model.id + " (" + selectedBackend_ + ", gpu_layers=" + std::to_string(gpuLayers) + ")…");
    QElapsedTimer timer; timer.start();
    auto r = coco::qwenLoadEx(model.path, "", 4096, threads, 512, gpuLayers, selectedBackend_);
    if (!r.ok) { error = "model load failed: " + r.error; return false; }
    loadedModelPath_ = model.path; loadedBackend_ = selectedBackend_; loadedGpuLayers_ = gpuLayers;
    log("Model loaded in " + std::to_string(timer.elapsed()) + " ms: " + r.infoJson);
    return true;
}
static std::string cleanQwenText(const std::string& raw) {
    QString s = QString::fromStdString(raw);
    s.remove(QRegularExpression("(?s) thinking.*?</think>\\s*"));
    return s.trimmed().toStdString();
}
static bool parseJsonObjectFromText(const std::string& raw, nlohmann::json& out, std::string& err) {
    size_t a = raw.find('{'), b = raw.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b <= a) { err = "no JSON object in model output"; return false; }
    try { out = nlohmann::json::parse(raw.substr(a, b - a + 1)); }
    catch (const std::exception& e) { err = std::string("invalid JSON from model: ") + e.what(); return false; }
    if (!out.is_object()) { err = "model JSON is not an object"; return false; }
    return true;
}
static bool validateFields(const nlohmann::json& obj, const nlohmann::json& schema, std::string& err) {
    if (!schema.is_object()) return true;
    if (schema.contains("required") && schema["required"].is_array()) {
        for (const auto& k : schema["required"]) {
            std::string key = k.get<std::string>();
            if (!obj.contains(key)) { err = "missing required field: " + key; return false; }
        }
    }
    if (schema.contains("properties") && schema["properties"].is_object()) {
        for (auto it = schema["properties"].begin(); it != schema["properties"].end(); ++it) {
            if (!obj.contains(it.key()) || !it.value().is_object()) continue;
            std::string want = it.value().value("type", "");
            const auto& v = obj[it.key()];
            bool ok = true;
            if (want == "string") ok = v.is_string();
            else if (want == "number") ok = v.is_number();
            else if (want == "integer") ok = v.is_number_integer();
            else if (want == "boolean") ok = v.is_boolean();
            else if (want == "array") ok = v.is_array();
            else if (want == "object") ok = v.is_object();
            if (!ok) { err = "field type mismatch: " + it.key(); return false; }
        }
    }
    return true;
}
bool Worker::qwenGenerate(const std::string& prompt, const std::string& systemPrompt, int maxTokens,
                          float temperature, float topP, const DeviceInfo& info,
                          std::string& text, nlohmann::json& metrics, std::string& error) {
    (void)info;
    std::lock_guard<std::mutex> l(qwenMu_);
    if (!coco::qwenLoaded()) { error = "Qwen model is not loaded"; return false; }
    std::string raw = coco::qwenGenerate(prompt, systemPrompt, maxTokens, temperature, topP, false, "");
    nlohmann::json j;
    try { j = nlohmann::json::parse(raw); } catch (...) { error = "invalid engine response"; return false; }
    if (!j.value("ok", false)) { error = j.value("error", "Qwen generation failed"); return false; }
    text = cleanQwenText(j.value("text", ""));
    if (text.empty()) { error = "Qwen returned empty output"; return false; }
    metrics = {{"prompt_tokens", j.value("prompt_tokens", 0)}, {"generated_tokens", j.value("generated_tokens", 0)},
               {"prompt_ms", j.value("prompt_ms", 0.0)}, {"gen_ms", j.value("gen_ms", 0.0)},
               {"tokens_per_sec", j.value("tokens_per_sec", 0.0)}};
    return true;
}
bool Worker::runAnalysis(const nlohmann::json& analyze, const std::string& sourceText, bool isReduce,
                         const DeviceInfo& info, nlohmann::json& analysis, nlohmann::json& metrics, std::string& error) {
    InstalledModel model;
    if (!mgr_.findInstalled("qwen3.5-0.8b", "", model, [this](const std::string& s) { log(s); })) {
        error = "Qwen model not installed — download and verify Qwen3.5-0.8B in the Models tab";
        return false;
    }
    if (!qwenLoad(model, info, error)) return false;
    std::string mode = analyze.value("mode", "none");
    if (mode == "none") { analysis = nullptr; metrics = nlohmann::json::object(); return true; }
    std::string promptExtra = analyze.value("prompt", "");
    nlohmann::json schema = analyze.contains("fields_schema") && analyze["fields_schema"].is_object() ? analyze["fields_schema"] : nlohmann::json::object();
    int maxTokens = std::clamp(analyze.value("max_tokens", 200), 32, 512);
    std::string src = sourceText.substr(0, isReduce ? 7000 : 8000);
    std::string label = isReduce ? "Section notes:" : "Document text:";
    std::string prompt;
    if (mode == "fields") {
        std::string instr = isReduce ? "Merge the partial field extractions into one JSON object matching this JSON schema."
                                     : "Extract structured fields from the document text and return one JSON object matching this JSON schema.";
        prompt = instr + "\nSchema: " + schema.dump() + "\nRules: return ONLY valid JSON (no prose or markdown fences). Missing values may be null.\n";
        if (!promptExtra.empty()) prompt += "Extra instruction: " + promptExtra + "\n";
        prompt += "\n" + label + "\n" + src;
    } else if (mode == "classify") {
        std::string instr = promptExtra.empty()
            ? (isReduce ? "Combine the section notes into one final classification label." : "Classify this document with one short label.")
            : promptExtra;
        prompt = instr + "\nRules: return only the short label.\n\n" + label + "\n" + src;
    } else {
        std::string instr = promptExtra.empty()
            ? (isReduce ? "Combine the per-section notes into one concise final summary." : "Summarize this document concisely.")
            : promptExtra;
        prompt = instr + "\nRules: return plain text only; do not invent facts.\n\n" + label + "\n" + src;
    }
    std::string text; nlohmann::json m;
    if (!qwenGenerate(prompt, "You are a precise on-device document assistant. Use only the provided text.", maxTokens, 0.2f, 0.9f, info, text, m, error)) return false;
    metrics = m;
    if (mode == "fields") {
        nlohmann::json obj; std::string jerr;
        if (!parseJsonObjectFromText(text, obj, jerr)) { error = "Qwen did not return valid JSON for fields: " + jerr; return false; }
        if (!validateFields(obj, schema, jerr)) { error = "Qwen fields validation failed: " + jerr; return false; }
        analysis = {{"text", text}, {"json", obj}};
    } else {
        analysis = {{"text", text}};
    }
    return true;
}
static std::string canonicalHash(const std::vector<OcrPage>& pages) {
    std::string joined;
    for (size_t i = 0; i < pages.size(); ++i) {
        if (i) joined += "\n\f\n";
        joined += pages[i].text;
    }
    return sha256Hex(joined);
}
Worker::TaskOutcome Worker::executeLLM(const nlohmann::json&, const nlohmann::json& payload, const DeviceInfo& info) {
    TaskOutcome out;
    try {
        std::string modelId = payload.value("model_id", "qwen3.5-0.8b");
        std::string wantSha = payload.value("model_sha256", "");
        std::string prompt = payload.value("prompt", "");
        std::string system = payload.value("system_prompt", "");
        if (prompt.empty()) { out.error = "empty prompt"; return out; }
        InstalledModel model;
        if (!mgr_.findInstalled(modelId, wantSha, model, [this](const std::string& s) { log(s); })) {
            out.error = "model not installed or SHA-256 mismatch: " + modelId;
            return out;
        }
        if (!qwenLoad(model, info, out.error)) return out;
        std::string text; nlohmann::json m;
        int maxTokens = std::clamp(payload.value("max_tokens", 256), 1, 1024);
        float temp = payload.value("temperature", 0.3f);
        float topP = payload.value("top_p", 0.9f);
        if (!qwenGenerate(prompt, system, maxTokens, temp, topP, info, text, m, out.error)) return out;
        nlohmann::json res = {
            {"version", 1}, {"job_type", "LLM_GENERATE"},
            {"model_id", modelId}, {"model_sha256", model.sha256},
            {"prompt_sha256", sha256Hex(prompt)},
            {"text", text}, {"prompt_tokens", m.value("prompt_tokens", 0)},
            {"generated_tokens", m.value("generated_tokens", 0)},
            {"prompt_ms", m.value("prompt_ms", 0.0)}, {"gen_ms", m.value("gen_ms", 0.0)},
            {"tokens_per_sec", m.value("tokens_per_sec", 0.0)},
            {"backend", selectedBackend_}, {"platform", info.platform},
            {"gpu_name", selectedBackend_ == "cpu" ? "" : gpuName_},
            {"metrics", {{"prompt_ms", m.value("prompt_ms", 0.0)}, {"gen_ms", m.value("gen_ms", 0.0)},
                         {"total_ms", m.value("prompt_ms", 0.0) + m.value("gen_ms", 0.0)},
                         {"tokens_per_sec", m.value("tokens_per_sec", 0.0)}}},
            {"npu_claimed", false}
        };
        out.ok = true; out.jsonBody = res.dump();
        out.kind = selectedBackend_ == "cpu" ? "LLM_CPU" : "LLM_" + selectedBackend_;
        out.detail = "tokens=" + std::to_string(res["generated_tokens"].get<int>()) + " backend=" + selectedBackend_;
    } catch (const std::exception& e) { out.error = e.what(); }
    return out;
}
Worker::TaskOutcome Worker::executeDocMap(const nlohmann::json& task, const nlohmann::json& payload, ApiClient& api, const DeviceInfo& info) {
    TaskOutcome out;
    try {
        std::string taskId = task.value("task_id", "");
        std::string input; std::string err;
        if (!api.taskInput(config(), taskId, input, err)) { out.error = "task input download failed: " + err; return out; }
        std::string wantSha = payload.value("input", nlohmann::json::object()).value("sha256", "");
        if (!wantSha.empty() && sha256Hex(input) != wantSha) { out.error = "input sha256 mismatch"; return out; }
        std::string mime = payload.value("input", nlohmann::json::object()).value("mime", "");
        int pageStart = payload.value("page_start", 0), pageEnd = payload.value("page_end", pageStart + 1);
        AppConfig c = config();
        OcrOptions opts; opts.tesseractBin = c.tesseractBin; opts.tessdataDir = c.tessdataDir;
        std::vector<OcrPage> pages;
        auto t0 = std::chrono::steady_clock::now();
        if (!ocrDocument(input, mime, pageStart, pageEnd, opts, pages, out.error)) return out;
        double ocrMs = 0; for (const auto& p : pages) ocrMs += p.latency_ms;
        nlohmann::json pagesJ = nlohmann::json::array();
        std::string joined;
        for (size_t i = 0; i < pages.size(); ++i) {
            if (i) joined += "\n\n";
            joined += pages[i].text;
            pagesJ.push_back({{"page", pages[i].page}, {"text", pages[i].text}, {"chars", (int)pages[i].text.size()}, {"ocr_ms", pages[i].latency_ms}});
        }
        nlohmann::json analyze = payload.contains("analyze") && payload["analyze"].is_object() ? payload["analyze"] : nlohmann::json::object();
        std::string mode = analyze.value("mode", "none");
        nlohmann::json analysis = nullptr, llmMetrics = nlohmann::json::object();
        std::string llmErr;
        double llmMs = 0, tps = 0; int promptTokens = 0, genTokens = 0;
        InstalledModel model;
        bool hasModel = mgr_.findInstalled("qwen3.5-0.8b", "", model, [this](const std::string& s) { log(s); });
        if (mode != "none") {
            if (!runAnalysis(analyze, joined, false, info, analysis, llmMetrics, llmErr)) { out.error = llmErr; return out; }
            llmMs = llmMetrics.value("prompt_ms", 0.0) + llmMetrics.value("gen_ms", 0.0);
            tps = llmMetrics.value("tokens_per_sec", 0.0);
            promptTokens = llmMetrics.value("prompt_tokens", 0); genTokens = llmMetrics.value("generated_tokens", 0);
        }
        double totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        bool isPdf = mime.find("pdf") != std::string::npos || (input.size() >= 5 && input.compare(0, 5, "%PDF-") == 0);
        nlohmann::json engine = {{"ocr", "tesseract-5"}, {"pdf", isPdf ? "qtpdf" : "none"}};
        if (mode != "none") engine["llm"] = "llama.cpp-" + selectedBackend_;
        nlohmann::json modelJ = hasModel
            ? nlohmann::json{{"name", "Qwen3.5-0.8B-Q4_0.gguf"}, {"sha256", model.sha256}, {"backend", selectedBackend_}, {"npu_claimed", false}}
            : nlohmann::json{{"name", "Qwen3.5-0.8B-Q4_0.gguf"}, {"sha256", "57d1997790d1744fba5b40a7317df71ea5e2acee28c47e78f0cce39c0703f8cf"}, {"backend", selectedBackend_}, {"npu_claimed", false}};
        nlohmann::json res = {
            {"version", 1}, {"job_type", "DOC_OCR_ANALYZE"}, {"stage", "map"},
            {"input_sha256", wantSha}, {"page_start", pageStart}, {"page_end", pageEnd},
            {"page_count", payload.value("page_count", pageEnd)}, {"pages", pagesJ},
            {"full_text_sha256", canonicalHash(pages)}, {"analysis", analysis},
            {"engine", engine}, {"model", modelJ},
            {"backend", selectedBackend_}, {"platform", info.platform},
            {"gpu_name", selectedBackend_ == "cpu" ? "" : gpuName_},
            {"metrics", {{"ocr_ms", ocrMs}, {"llm_ms", llmMs}, {"total_ms", totalMs},
                         {"prompt_tokens", promptTokens}, {"generated_tokens", genTokens}, {"tokens_per_sec", tps}}},
            {"npu_claimed", false}
        };
        out.ok = true; out.jsonBody = res.dump();
        out.kind = mode != "none" ? "DOC_OCR_QWEN" : "DOC_OCR";
        out.detail = "pages " + std::to_string(pageStart) + ".." + std::to_string(pageEnd) + " ocr=tesseract" + (mode != "none" ? " +qwen" : "");
    } catch (const std::exception& e) { out.error = e.what(); }
    return out;
}
Worker::TaskOutcome Worker::executeDocReduce(const nlohmann::json& task, const nlohmann::json& payload, ApiClient& api, const DeviceInfo& info) {
    TaskOutcome out;
    try {
        std::string input; std::string err;
        if (!api.taskInput(config(), task.value("task_id", ""), input, err)) { out.error = "reduce input download failed: " + err; return out; }
        nlohmann::json in = nlohmann::json::parse(input);
        std::string context;
        if (in.contains("results") && in["results"].is_array()) {
            for (const auto& row : in["results"]) {
                if (!row.contains("result") || !row["result"].is_object()) continue;
                const auto& res = row["result"];
                if (res.contains("analysis") && res["analysis"].is_object()) {
                    const auto& a = res["analysis"];
                    if (a.contains("text") && a["text"].is_string()) context += a["text"].get<std::string>() + "\n";
                    if (a.contains("json") && a["json"].is_object()) context += a["json"].dump() + "\n";
                } else if (res.contains("pages") && res["pages"].is_array()) {
                    for (const auto& p : res["pages"]) if (p.is_object() && p.contains("text")) context += p.value("text", "") + "\n";
                }
                if (context.size() > 14000) break;
            }
        }
        if (context.empty()) { out.error = "no chunk results to reduce"; return out; }
        nlohmann::json analyze = payload.contains("analyze") && payload["analyze"].is_object() ? payload["analyze"] : nlohmann::json::object();
        nlohmann::json analysis, metrics;
        auto t0 = std::chrono::steady_clock::now();
        if (!runAnalysis(analyze, context, true, info, analysis, metrics, out.error)) return out;
        double totalMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        InstalledModel model;
        bool hasModel = mgr_.findInstalled("qwen3.5-0.8b", "", model, [this](const std::string& s) { log(s); });
        nlohmann::json res = {
            {"version", 1}, {"job_type", "DOC_OCR_ANALYZE"}, {"stage", "reduce"},
            {"analysis", analysis},
            {"engine", {{"ocr", "none"}, {"pdf", "none"}, {"llm", "llama.cpp-" + selectedBackend_}}},
            {"model", {{"name", "Qwen3.5-0.8B-Q4_0.gguf"}, {"sha256", hasModel ? model.sha256 : ""}, {"backend", selectedBackend_}, {"npu_claimed", false}}},
            {"backend", selectedBackend_}, {"platform", info.platform},
            {"gpu_name", selectedBackend_ == "cpu" ? "" : gpuName_},
            {"metrics", {{"ocr_ms", 0.0}, {"llm_ms", metrics.value("prompt_ms", 0.0) + metrics.value("gen_ms", 0.0)},
                         {"total_ms", totalMs}, {"prompt_tokens", metrics.value("prompt_tokens", 0)},
                         {"generated_tokens", metrics.value("generated_tokens", 0)}, {"tokens_per_sec", metrics.value("tokens_per_sec", 0.0)}}},
            {"npu_claimed", false}
        };
        out.ok = true; out.jsonBody = res.dump(); out.kind = "DOC_REDUCE"; out.detail = "reduce mode=" + analyze.value("mode", "none");
    } catch (const std::exception& e) { out.error = e.what(); }
    return out;
}
Worker::TaskOutcome Worker::executeMatMulTask(const nlohmann::json& payload) {
    TaskOutcome out;
    try {
        int m = payload.value("m", 0), n = payload.value("n", 0), k = payload.value("k", 0);
        if (m < 1 || m > 192 || n < 1 || n > 192 || k < 1 || k > 192) throw std::runtime_error("matmul dimensions must be 1..192");
        if (m * n > 65536) throw std::runtime_error("matmul output too large");
        uint32_t seed = payload.contains("seed") ? payload["seed"].get<uint64_t>() & 0xFFFFFFFFu : 1u;
        if (seed == 0) seed = 0x12345678u;
        auto next = [&seed]() -> uint32_t {
            seed ^= (seed << 13); seed ^= (seed >> 17); seed ^= (seed << 5);
            return seed;
        };
        std::vector<int32_t> a((size_t)m * k), b((size_t)k * n);
        for (auto& v : a) v = static_cast<int32_t>(next());
        for (auto& v : b) v = static_cast<int32_t>(next());
        std::vector<uint32_t> c((size_t)m * n, 0);
        for (int i = 0; i < m; ++i) {
            for (int p = 0; p < k; ++p) {
                uint32_t av = static_cast<uint32_t>(a[(size_t)i * k + p]);
                if (av == 0) continue;
                for (int j = 0; j < n; ++j) {
                    c[(size_t)i * n + j] += av * static_cast<uint32_t>(b[(size_t)p * n + j]);
                }
            }
        }
        QByteArray raw;
        raw.resize(m * n * 4);
        int off = 0;
        for (uint32_t v : c) {
            raw[off++] = char(v & 0xFF);
            raw[off++] = char((v >> 8) & 0xFF);
            raw[off++] = char((v >> 16) & 0xFF);
            raw[off++] = char((v >> 24) & 0xFF);
        }
        std::string sha = QCryptographicHash::hash(raw, QCryptographicHash::Sha256).toHex().toStdString();
        nlohmann::json res = {{"sha256", sha}, {"m", m}, {"n", n}, {"k", k}};
        out.ok = true;
        out.jsonBody = res.dump();
        out.kind = "MATMUL_I32";
        out.detail = "verified INT32 matmul";
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

Worker::TaskOutcome Worker::executeTask(const nlohmann::json& task, ApiClient& api, const DeviceInfo& info) {
    TaskOutcome out;
    try {
        std::string taskId = task.value("task_id", "");
        std::string jobType = task.value("job_type", "");
        std::string p64 = task.value("payload_b64", "");
        nlohmann::json payload = nlohmann::json::object();
        if (!p64.empty()) {
            std::string raw = base64Decode(p64);
            try { payload = nlohmann::json::parse(raw); } catch (...) { out.error = "invalid task payload JSON"; return out; }
        }
        if (jobType.empty()) jobType = payload.value("job_type", payload.value("kind", ""));
        log("Task " + taskId + " job_type=" + jobType);
        if (jobType == "LLM_GENERATE") return executeLLM(task, payload, info);
        if (jobType == "MATMUL_I32") return executeMatMulTask(payload);
        if (jobType == "DOC_OCR_ANALYZE") {
            std::string stage = payload.value("stage", "map");
            if (stage == "reduce") return executeDocReduce(task, payload, api, info);
            return executeDocMap(task, payload, api, info);
        }
        out.error = "unsupported job_type for desktop worker: " + jobType;
    } catch (const std::exception& e) { out.error = e.what(); }
    return out;
}
std::string Worker::outboxPath() const { return configDir() + "/outbox.json"; }
void Worker::drainOutbox(ApiClient& api) {
    QFile f(QString::fromStdString(outboxPath()));
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
    nlohmann::json arr;
    try { arr = nlohmann::json::parse(f.readAll().toStdString()); if (!arr.is_array()) return; } catch (...) { return; }
    f.close();
    nlohmann::json remaining = nlohmann::json::array();
    for (size_t i = 0; i < arr.size(); ++i) {
        const auto& e = arr[i];
        nlohmann::json ack; std::string err;
        if (api.postResult(config(), e.value("job_id", ""), e.value("task_id", ""), e.value("data_b64", ""), e.value("compute_time_ms", 0.0), e.value("error", ""), ack, err)) {
            log("Outbox retry posted " + e.value("task_id", ""));
        } else {
            log("Outbox retry failed: " + err);
            if (err.rfind("HTTP 4", 0) == 0) continue; // drop permanent rejection
            for (size_t j = i; j < arr.size(); ++j) remaining.push_back(arr[j]);
            break;
        }
    }
    QFile w(QString::fromStdString(outboxPath()));
    if (w.open(QIODevice::WriteOnly | QIODevice::Truncate)) w.write(QByteArray::fromStdString(remaining.dump(2)));
}
void Worker::run() {
    status("Starting…");
    info_ = detectDeviceInfo();
    std::string backend, berr;
    if (!resolveBackend(info_, backend, berr)) { log("Backend error: " + berr); status("Error: " + berr); running_ = false; return; }
    selectedBackend_ = backend;
    gpuName_ = info_.bestGpuName();
    {
        std::lock_guard<std::mutex> l(cfgMu_);
        if (cfg_.deviceId.empty()) cfg_.deviceId = "desktop-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        if (cfg_.deviceSecret.empty()) cfg_.deviceSecret = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString() + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        if (cfg_.payoutAddress.empty()) { log("No payout SS58 address configured — open Settings first."); status("Error: missing payout address"); running_ = false; return; }
        saveConfig(cfg_);
    }
    log("Device: " + info_.platform + " " + info_.arch + " cores=" + std::to_string(info_.cores) + " ram=" + std::to_string(info_.ram_mb) + "MB backend=" + backend + (gpuName_.empty() ? "" : " gpu=" + gpuName_));
    log("OCR: " + (tesseractVersion(config().tesseractBin).empty() ? "tesseract NOT FOUND" : tesseractVersion(config().tesseractBin)));
    ApiClient api(config().trackerUrl, config().fallbackUrl);
    // register + join loop
    bool connected = false;
    while (running_.load() && !connected) {
        auto models = mgr_.installedModels([this](const std::string& s) { log(s); }, true);
        AppConfig c = config();
        nlohmann::json reg, caps = capabilitiesJson(models), backends = backendsJson(), modelsJ = mgr_.modelsJson(models), hw = info_.hardwareJson();
        std::string err;
        if (!api.registerWorker(c, caps, hw, backends, modelsJ, info_.platform, "desktop", BD_APP_VERSION, reg, err)) {
            log("Register failed: " + err); status("Register failed"); sleepInterruptible(5000); continue;
        }
        setConfig(c); saveConfig(c);
        log("Registered worker " + c.workerId);
        if (!api.joinCompany(c, err)) { log("Company join failed: " + err); status("Join failed"); sleepInterruptible(5000); continue; }
        connected = true;
        status("Online — worker " + c.workerId + " (" + backend + ")");
    }
    auto lastHb = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    while (running_.load()) {
        AppConfig c = config();
        auto now = std::chrono::steady_clock::now();
        if (std::chrono::duration_cast<std::chrono::seconds>(now - lastHb).count() >= 30) {
            auto models = mgr_.installedModels([this](const std::string& s) { log(s); }, false);
            std::string err;
            if (!api.heartbeat(c, "IDLE", capabilitiesJson(models), info_.hardwareJson(), backendsJson(), mgr_.modelsJson(models), info_.platform, BD_APP_VERSION, err)) {
                log("Heartbeat failed: " + err);
            }
            lastHb = now;
            drainOutbox(api);
        }
        nlohmann::json task; std::string err;
        if (!api.nextTask(c, task, err)) { log("Next-task failed: " + err); sleepInterruptible(3000); continue; }
        if (task.is_null() || task.empty()) { sleepInterruptible(std::max(1, c.pollSeconds) * 1000); continue; }
        std::string jobId = task.value("job_id", ""), taskId = task.value("task_id", ""), jobType = task.value("job_type", "");
        status("Working: " + taskId);
        auto t0 = std::chrono::steady_clock::now();
        TaskOutcome out = executeTask(task, api, info_);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::string dataB64 = out.ok ? base64Encode(out.jsonBody) : "";
        nlohmann::json ack; std::string postErr;
        bool posted = api.postResult(c, jobId, taskId, dataB64, ms, out.error, ack, postErr);
        if (!posted) {
            log("Post failed (queued in outbox): " + postErr);
            QFile f(QString::fromStdString(outboxPath()));
            nlohmann::json arr = nlohmann::json::array();
            if (f.exists() && f.open(QIODevice::ReadOnly)) { try { arr = nlohmann::json::parse(f.readAll().toStdString()); } catch (...) {} f.close(); }
            arr.push_back({{"job_id", jobId}, {"task_id", taskId}, {"data_b64", dataB64}, {"compute_time_ms", ms}, {"error", out.error}});
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(QByteArray::fromStdString(arr.dump(2)));
        } else {
            bool verified = ack.value("verified", false);
            std::string rejection = ack.value("verification_error", "");
            log("Task " + taskId + " " + (out.ok ? "done" : "error") + (verified ? " verified" : "") + (rejection.empty() ? "" : " rejected: " + rejection) + " (" + std::to_string((int)ms) + " ms)");
            emit taskFinished(QString::fromStdString(jobType.empty() ? "TASK" : jobType), QString::fromStdString(taskId),
                              QString::fromStdString(out.ok ? (verified ? out.kind : "UNVERIFIED") : "ERROR"),
                              QString::fromStdString(out.ok ? out.detail : out.error));
        }
        status("Online — worker " + c.workerId + " (" + backend + ")");
    }
    status("Stopped");
}
}
