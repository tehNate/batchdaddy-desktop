#include "ui/main_window.h"
#include "ui/chat_tab.h"
#include "ui/market_tab.h"
#include "core/qwen_engine.h"
#include <QCryptographicHash>
#include <QThread>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <algorithm>
#include "core/api_client.h"
#include "core/ocr.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QScrollBar>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QDir>
#include <QFile>
#include <QPointer>
#include <algorithm>
#include <QTimer>
#include <QTime>
#include <QVBoxLayout>
#include <thread>

using json = nlohmann::json;

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent), cfg_(bd::loadConfig()), manager_(bd::configDir(), cfg_.modelsDir) {
    setWindowTitle("BatchDaddy Desktop " BD_APP_VERSION);
    resize(1080, 760);
    info_ = bd::detectDeviceInfo();
    buildTabs();
    loadFields();
    refreshInstalled();
    appendLog("BatchDaddy Desktop " BD_APP_VERSION + QString(" — ") + QString::fromStdString(info_.platform) + "/" + QString::fromStdString(info_.arch) +
              QString(" cores=") + QString::number(info_.cores) + " ram=" + QString::number(info_.ram_mb) + "MB");
    QString tg = QString::fromStdString(tesseractVersion(cfg_.tesseractBin));
    appendLog(tg.isEmpty() ? "OCR: tesseract not found (install/bundle tesseract + tessdata/eng.traineddata)" : "OCR: " + tg);
    if (cfg_.autoStart) QTimer::singleShot(500, this, &MainWindow::toggleWorker);
    QTimer* timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, [this] { refreshInstalled(); });
    timer->start(10000);
}
MainWindow::~MainWindow() {
    if (worker_) { worker_->stop(); delete worker_; worker_ = nullptr; }
}
void MainWindow::appendLog(const QString& line) {
    if (!logView_) return;
    logView_->appendPlainText(QString("[%1] %2").arg(QTime::currentTime().toString("HH:mm:ss"), line));
    logView_->verticalScrollBar()->setValue(logView_->verticalScrollBar()->maximum());
}
void MainWindow::updateStatus(const QString& s) {
    if (statusLabel_) statusLabel_->setText(s);
}
void MainWindow::onTaskFinished(const QString& jobType, const QString& taskId, const QString& kind, const QString& detail) {
    if (!taskTable_) return;
    int row = taskTable_->rowCount();
    taskTable_->insertRow(row);
    taskTable_->setItem(row, 0, new QTableWidgetItem(QTime::currentTime().toString("HH:mm:ss")));
    taskTable_->setItem(row, 1, new QTableWidgetItem(jobType));
    taskTable_->setItem(row, 2, new QTableWidgetItem(taskId));
    taskTable_->setItem(row, 3, new QTableWidgetItem(kind));
    taskTable_->setItem(row, 4, new QTableWidgetItem(detail));
    taskTable_->scrollToBottom();
}
void MainWindow::buildTabs() {
    auto* central = new QWidget(this);
    auto* outer = new QVBoxLayout(central);
    tabs_ = new QTabWidget(central);
    tabs_->addTab(buildWorkerTab(), "Worker");
    chatTab_ = new ChatTab(&manager_, cfg_, [this](const bd::AppConfig& c) {
        cfg_.accountToken = c.accountToken;
        cfg_.chatMode = c.chatMode;
        cfg_.chatSystemPrompt = c.chatSystemPrompt;
        cfg_.chatMaxTokens = c.chatMaxTokens;
        cfg_.chatTemperature = c.chatTemperature;
        bd::saveConfig(cfg_);
        if (accountToken_) accountToken_->setText(QString::fromStdString(cfg_.accountToken));
        if (chatMaxTokens_) chatMaxTokens_->setValue(cfg_.chatMaxTokens);
    }, central);
    connect(chatTab_, &ChatTab::logMessage, this, &MainWindow::appendLog);
    tabs_->addTab(chatTab_, "Chat");
    marketTab_ = new MarketTab(central);
    connect(marketTab_, &MarketTab::logMessage, this, &MainWindow::appendLog);
    tabs_->addTab(marketTab_, "Projects & Queue");
    tabs_->addTab(buildModelsTab(), "Models & OCR");
    tabs_->addTab(buildSettingsTab(), "Settings");
    outer->addWidget(tabs_, 3);

    auto* logBox = new QGroupBox("Activity / Task history");
    auto* lv = new QVBoxLayout(logBox);
    taskTable_ = new QTableWidget(0, 5, logBox);
    taskTable_->setHorizontalHeaderLabels({"Time", "Job type", "Task", "Kind", "Detail"});
    taskTable_->horizontalHeader()->setStretchLastSection(true);
    taskTable_->setMaximumHeight(150);
    taskTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    lv->addWidget(taskTable_);
    logView_ = new QPlainTextEdit(logBox);
    logView_->setReadOnly(true);
    logView_->setMaximumBlockCount(800);
    lv->addWidget(logView_);
    outer->addWidget(logBox, 2);
    setCentralWidget(central);
}
QWidget* MainWindow::buildWorkerTab() {
    auto* w = new QWidget;
    auto* v = new QVBoxLayout(w);
    auto* box = new QGroupBox("Worker");
    auto* f = new QVBoxLayout(box);
    statusLabel_ = new QLabel("Stopped");
    statusLabel_->setStyleSheet("font-size:16px;font-weight:600;");
    f->addWidget(statusLabel_);
    QString gpuTxt = QString("Platform: %1 · CPU cores: %2 · RAM: %3 MB · Backends: %4")
        .arg(QString::fromStdString(info_.platform)).arg(info_.cores).arg(info_.ram_mb)
        .arg(QString::fromStdString([&] { std::string s; for (size_t i = 0; i < info_.backends.size(); ++i) { if (i) s += ","; s += info_.backends[i]; } return s; }()));
    if (!info_.gpus.empty()) gpuTxt += "\nGPU: " + QString::fromStdString(info_.bestGpuName()) + QString(" (%1 MB VRAM)").arg(info_.gpus.front().vram_mb);
    else gpuTxt += "\nGPU: none detected (CPU inference available)";
    deviceLabel_ = new QLabel(gpuTxt);
    f->addWidget(deviceLabel_);
    auto* row = new QHBoxLayout;
    startBtn_ = new QPushButton("Start worker");
    connect(startBtn_, &QPushButton::clicked, this, &MainWindow::toggleWorker);
    row->addWidget(startBtn_);
    row->addStretch();
    f->addLayout(row);
    v->addWidget(box);
    auto* info = new QLabel("Desktop workers run the same BatchDaddy tracker protocol as NPU King: register, join company, heartbeat, claim tasks, verify/download models, post results. OCR uses Tesseract + Qt PDF; LLM uses Qwen3.5-0.8B through llama.cpp (CPU/Vulkan/CUDA selected in Settings).");
    info->setWordWrap(true);
    v->addWidget(info);
    v->addStretch();
    return w;
}
QWidget* MainWindow::buildModelsTab() {
    auto* w = new QWidget;
    auto* v = new QVBoxLayout(w);
    auto* top = new QHBoxLayout;
    auto* catBox = new QGroupBox("Tracker model catalog (/api/models)");
    auto* cv = new QVBoxLayout(catBox);
    catalogList_ = new QListWidget;
    cv->addWidget(catalogList_);
    auto* r1 = new QHBoxLayout;
    auto* refresh = new QPushButton("Refresh catalog");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshCatalog);
    includeVision_ = new QCheckBox("Include vision projector (116 MB)");
    installBtn_ = new QPushButton("Download & Install selected");
    connect(installBtn_, &QPushButton::clicked, this, &MainWindow::installSelectedModel);
    verifyBtn_ = new QPushButton("Verify / Repair models");
    connect(verifyBtn_, &QPushButton::clicked, this, &MainWindow::verifyModels);
    r1->addWidget(refresh); r1->addWidget(includeVision_); r1->addWidget(installBtn_); r1->addWidget(verifyBtn_);
    cv->addLayout(r1);
    progress_ = new QProgressBar; progress_->setRange(0, 100); progress_->setValue(0);
    progressLabel_ = new QLabel("Models folder: " + QString::fromStdString(manager_.modelsDir()));
    cv->addWidget(progress_); cv->addWidget(progressLabel_);
    top->addWidget(catBox, 3);

    auto* instBox = new QGroupBox("Installed / verified models");
    auto* iv = new QVBoxLayout(instBox);
    installedList_ = new QListWidget;
    iv->addWidget(installedList_);
    top->addWidget(instBox, 2);
    v->addLayout(top);

    auto* customBox = new QGroupBox("Custom model (local GGUF import)");
    auto* cf = new QFormLayout(customBox);
    customPath_ = new QLineEdit; customPath_->setPlaceholderText("path/to/model.gguf");
    auto* browse = new QPushButton("Browse…");
    auto* pathRow = new QHBoxLayout; pathRow->addWidget(customPath_); pathRow->addWidget(browse);
    connect(browse, &QPushButton::clicked, this, [this] {
        QString p = QFileDialog::getOpenFileName(this, "Select GGUF model", QDir::homePath(), "GGUF models (*.gguf);;All files (*)");
        if (!p.isEmpty()) customPath_->setText(p);
    });
    customName_ = new QLineEdit; customName_->setPlaceholderText("Display name (e.g. My Fine-tuned Qwen)");
    customId_ = new QLineEdit; customId_->setPlaceholderText("model id (a-z0-9._-); optional");
    customUrl_ = new QLineEdit; customUrl_->setPlaceholderText("https://… download URL (required only to submit manifest to tracker)");
    auto* customRow = new QHBoxLayout;
    auto* importBtn = new QPushButton("Import custom GGUF");
    auto* submitBtn = new QPushButton("Submit manifest to tracker");
    connect(importBtn, &QPushButton::clicked, this, &MainWindow::importCustom);
    connect(submitBtn, &QPushButton::clicked, this, &MainWindow::submitCustom);
    customRow->addWidget(importBtn); customRow->addWidget(submitBtn); customRow->addStretch();
    cf->addRow("GGUF file", pathRow);
    cf->addRow("Name", customName_);
    cf->addRow("Model ID", customId_);
    cf->addRow("Download URL", customUrl_);
    cf->addRow(customRow);
    v->addWidget(customBox);

    auto* mdBox = new QGroupBox("ModelDock — public & pool models (tracker registry, no GitHub)");
    auto* mv = new QVBoxLayout(mdBox);
    mdList_ = new QListWidget;
    mdList_->setMaximumHeight(130);
    auto* mdRow = new QHBoxLayout;
    auto* mdRefresh = new QPushButton("Refresh ModelDock catalog");
    auto* mdInstall = new QPushButton("Download & install selected");
    mdProgress_ = new QProgressBar; mdProgress_->setRange(0, 100); mdProgress_->setValue(0); mdProgress_->setVisible(false);
    mdStatus_ = new QLabel("ModelDock: click Refresh to list public/pool models for your linked worker/account.");
    mdStatus_->setWordWrap(true);
    connect(mdRefresh, &QPushButton::clicked, this, &MainWindow::refreshModelDock);
    connect(mdInstall, &QPushButton::clicked, this, &MainWindow::installModelDock);
    mdRow->addWidget(mdRefresh); mdRow->addWidget(mdInstall); mdRow->addStretch();
    mv->addWidget(mdList_); mv->addLayout(mdRow); mv->addWidget(mdProgress_); mv->addWidget(mdStatus_);
    v->addWidget(mdBox);
    return w;
}
QWidget* MainWindow::buildSettingsTab() {
    auto* w = new QWidget;
    auto* v = new QVBoxLayout(w);
    auto* box = new QGroupBox("Tracker, worker & inference settings");
    auto* f = new QFormLayout(box);
    accountToken_ = new QLineEdit; accountToken_->setEchoMode(QLineEdit::Password);
    accountToken_->setPlaceholderText("CoCo account token (use Chat → Link CoCo account)");
    chatMaxTokens_ = new QSpinBox; chatMaxTokens_->setRange(64, 1024); chatMaxTokens_->setValue(512);
    tracker_ = new QLineEdit; fallback_ = new QLineEdit; companySlug_ = new QLineEdit;
    companyToken_ = new QLineEdit; companyToken_->setEchoMode(QLineEdit::Password);
    payout_ = new QLineEdit; payout_->setPlaceholderText("CoCo Mainnet SS58 payout address");
    deviceName_ = new QLineEdit;
    modelDir_ = new QLineEdit; modelDir_->setPlaceholderText("default: app data/models");
    tesseractBin_ = new QLineEdit; tesseractBin_->setPlaceholderText("auto-detect / bundled");
    tessdataDir_ = new QLineEdit; tessdataDir_->setPlaceholderText("auto-detect / bundled tessdata");
    backend_ = new QComboBox;
    backend_->addItem("Auto (Vulkan if available, else CPU)", "auto");
    backend_->addItem("Vulkan (GPU)", "vulkan");
    backend_->addItem("CUDA (NVIDIA GPU build)", "cuda");
    backend_->addItem("CPU", "cpu");
    threads_ = new QSpinBox; threads_->setRange(0, 64); threads_->setSpecialValueText("Auto");
    gpuLayers_ = new QSpinBox; gpuLayers_->setRange(0, 999);
    autoStart_ = new QCheckBox("Start worker automatically on launch");
    f->addRow("Primary tracker URL", tracker_);
    f->addRow("Fallback tracker URL", fallback_);
    f->addRow("Company slug", companySlug_);
    f->addRow("Company token (optional, custom model submit)", companyToken_);
    f->addRow("CoCo account token (chat / paid jobs)", accountToken_);
    f->addRow("Chat max tokens (local & tracker)", chatMaxTokens_);
    f->addRow("SS58 payout address", payout_);
    f->addRow("Device name", deviceName_);
    f->addRow("Backend", backend_);
    f->addRow("CPU threads (0=auto)", threads_);
    f->addRow("GPU layers (Vulkan/CUDA)", gpuLayers_);
    f->addRow("Models directory", modelDir_);
    f->addRow("Tesseract executable", tesseractBin_);
    f->addRow("Tessdata directory", tessdataDir_);
    f->addRow(autoStart_);
    auto* save = new QPushButton("Save settings");
    connect(save, &QPushButton::clicked, this, &MainWindow::saveSettings);
    f->addRow(save);
    v->addWidget(box);
    auto* note = new QLabel("CPU / Vulkan / CUDA choice is yours. Tracker records backend on every task; for desktop LLM jobs payouts are weighted (default: Vulkan/CUDA 1.0×, CPU 0.5×) or at minimum reported in statistics. Android NPU King remains CPU-only and unpenalized.");
    note->setWordWrap(true);
    v->addWidget(note);
    v->addStretch();
    return w;
}
void MainWindow::loadFields() {
    tracker_->setText(QString::fromStdString(cfg_.trackerUrl));
    fallback_->setText(QString::fromStdString(cfg_.fallbackUrl));
    companySlug_->setText(QString::fromStdString(cfg_.companySlug));
    companyToken_->setText(QString::fromStdString(cfg_.companyToken));
    accountToken_->setText(QString::fromStdString(cfg_.accountToken));
    chatMaxTokens_->setValue(cfg_.chatMaxTokens);
    payout_->setText(QString::fromStdString(cfg_.payoutAddress));
    deviceName_->setText(QString::fromStdString(cfg_.deviceName));
    modelDir_->setText(QString::fromStdString(cfg_.modelsDir));
    tesseractBin_->setText(QString::fromStdString(cfg_.tesseractBin));
    tessdataDir_->setText(QString::fromStdString(cfg_.tessdataDir));
    int bi = backend_->findData(QString::fromStdString(cfg_.backend));
    backend_->setCurrentIndex(bi >= 0 ? bi : 0);
    threads_->setValue(cfg_.threads);
    gpuLayers_->setValue(cfg_.gpuLayers);
    autoStart_->setChecked(cfg_.autoStart);
    QStringList backends;
    for (const auto& b : info_.backends) backends << QString::fromStdString(b);
    if (info_.gpus.empty()) backend_->setToolTip("No Vulkan GPU detected on this machine; Auto uses CPU.");
}
bd::AppConfig MainWindow::collectSettings() const {
    bd::AppConfig c = cfg_;
    c.trackerUrl = tracker_->text().trimmed().toStdString();
    c.fallbackUrl = fallback_->text().trimmed().toStdString();
    c.companySlug = companySlug_->text().trimmed().toStdString();
    c.companyToken = companyToken_->text().trimmed().toStdString();
    c.accountToken = accountToken_->text().trimmed().toStdString();
    c.chatMaxTokens = chatMaxTokens_->value();
    c.payoutAddress = payout_->text().trimmed().toStdString();
    c.deviceName = deviceName_->text().trimmed().toStdString();
    c.modelsDir = modelDir_->text().trimmed().toStdString();
    c.tesseractBin = tesseractBin_->text().trimmed().toStdString();
    c.tessdataDir = tessdataDir_->text().trimmed().toStdString();
    c.backend = backend_->currentData().toString().toStdString();
    c.threads = threads_->value();
    c.gpuLayers = gpuLayers_->value();
    c.autoStart = autoStart_->isChecked();
    return c;
}
void MainWindow::saveSettings() {
    if (worker_ && worker_->isRunning()) { appendLog("Stop the worker before changing settings."); return; }
    cfg_ = collectSettings();
    bd::saveConfig(cfg_);
    if (chatTab_) chatTab_->setConfig(cfg_);
    appendLog("Settings saved.");
    refreshInstalled();
}
void MainWindow::toggleWorker() {
    if (worker_ && worker_->isRunning()) {
        statusLabel_->setText("Stopping…");
        worker_->stop();
        startBtn_->setText("Start worker");
        statusLabel_->setText("Stopped");
        return;
    }
    cfg_ = collectSettings();
    if (cfg_.payoutAddress.empty()) { QMessageBox::warning(this, "Missing payout address", "Enter your CoCo Mainnet SS58 payout address in Settings first."); return; }
    bd::saveConfig(cfg_);
    if (worker_) { worker_->stop(); delete worker_; }
    manager_.setModelsDir(cfg_.modelsDir);
    worker_ = new bd::Worker(cfg_, this);
    connect(worker_, &bd::Worker::logMessage, this, &MainWindow::appendLog);
    connect(worker_, &bd::Worker::statusChanged, this, &MainWindow::updateStatus);
    connect(worker_, &bd::Worker::taskFinished, this, &MainWindow::onTaskFinished);
    worker_->start();
    startBtn_->setText("Stop worker");
    statusLabel_->setText("Starting…");
}
void MainWindow::refreshInstalled() {
    if (!installedList_) return;
    auto models = manager_.installedModels();
    installedList_->clear();
    if (models.empty()) installedList_->addItem("No verified models installed yet.");
    for (const auto& m : models) {
        QString line = QString("%1 · %2 · %3 · %4…").arg(QString::fromStdString(m.id), QString::fromStdString(m.name), QString::fromStdString(m.quantization), QString::fromStdString(m.sha256.substr(0, 12)));
        if (!m.mmproj_path.empty()) line += " + vision";
        installedList_->addItem(line);
    }
}
void MainWindow::refreshCatalog() {
    bd::AppConfig c = collectSettings();
    bd::ApiClient api(c.trackerUrl, c.fallbackUrl);
    std::vector<json> models; std::string err;
    catalogList_->clear();
    if (!api.getModels(c, models, err)) { appendLog("Catalog fetch failed: " + QString::fromStdString(err)); return; }
    for (const auto& m : models) {
        QString label = QString::fromStdString(m.value("id", "")) + " — " + QString::fromStdString(m.value("name", ""));
        label += QString(" [%1]").arg(QString::fromStdString(m.value("status", "")));
        if (m.contains("min_vram_mb") && m["min_vram_mb"].is_number()) label += QString(" · VRAM ~%1 MB").arg(m["min_vram_mb"].get<long long>());
        auto* item = new QListWidgetItem(label);
        item->setData(Qt::UserRole, QString::fromStdString(m.dump()));
        catalogList_->addItem(item);
    }
    appendLog(QString("Loaded %1 model(s) from tracker catalog.").arg(models.size()));
}
void MainWindow::setBusy(bool busy, const QString& text) {
    installBtn_->setEnabled(!busy); verifyBtn_->setEnabled(!busy);
    tabs_->setTabEnabled(4, !busy);
    progressLabel_->setText(text);
    if (!busy) QApplication::restoreOverrideCursor();
    else QApplication::setOverrideCursor(Qt::WaitCursor);
    QCoreApplication::processEvents();
}
void MainWindow::installSelectedModel() {
    auto* item = catalogList_->currentItem();
    if (!item) { QMessageBox::information(this, "Select a model", "Choose a model in the tracker catalog first."); return; }
    json m = json::parse(item->data(Qt::UserRole).toString().toStdString());
    std::string id = m.value("id", "");
    if (id != "qwen3.5-0.8b") { QMessageBox::information(this, "Custom/other model", "Automatic catalog download is implemented for qwen3.5-0.8b today. For other catalog models use Import custom GGUF with the same hash, or wait for generic catalog download."); return; }
    setBusy(true, "Installing " + QString::fromStdString(id) + "…");
    std::string err;
    bool ok = manager_.ensureBuiltin(id, includeVision_->isChecked(), true,
        [this](long long done, long long total) {
            int pct = total > 0 ? (int)(done * 100 / total) : 0;
            progress_->setValue(std::min(100, pct));
            progressLabel_->setText(QString("Downloading… %1% (%2 / %3 MB)").arg(pct).arg(done / 1048576).arg(total / 1048576));
            QCoreApplication::processEvents();
        },
        [this](const std::string& s) { appendLog(QString::fromStdString(s)); QCoreApplication::processEvents(); }, err);
    setBusy(false, ok ? "Installed and verified ✓" : "Failed");
    if (ok) { progress_->setValue(100); appendLog("Model installed and verified."); refreshInstalled(); }
    else { appendLog("Install failed: " + QString::fromStdString(err)); QMessageBox::warning(this, "Model install failed", QString::fromStdString(err)); }
}
void MainWindow::verifyModels() {
    setBusy(true, "Verifying / repairing models…");
    std::string err;
    bool ok = manager_.verifyBuiltin(includeVision_->isChecked(), true,
        [this](long long done, long long total) {
            int pct = total > 0 ? (int)(done * 100 / total) : 0; progress_->setValue(std::min(100, pct));
            progressLabel_->setText(QString("Repairing… %1%").arg(pct)); QCoreApplication::processEvents();
        },
        [this](const std::string& s) { appendLog(QString::fromStdString(s)); QCoreApplication::processEvents(); }, err);
    setBusy(false, ok ? "Verify complete ✓" : "Verify failed");
    appendLog(ok ? "Verify/repair complete — models are valid." : ("Verify failed: " + QString::fromStdString(err)));
    refreshInstalled();
}
void MainWindow::importCustom() {
    std::string err; bd::InstalledModel m;
    setBusy(true, "Importing custom GGUF…");
    bool ok = manager_.importCustomModel(customPath_->text().trimmed().toStdString(), customName_->text().trimmed().toStdString(), customId_->text().trimmed().toStdString(), [this](const std::string& s) { appendLog(QString::fromStdString(s)); }, m, err);
    setBusy(false, ok ? "Custom model imported" : "Import failed");
    if (ok) { appendLog(QString("Imported %1 · sha256=%2…").arg(QString::fromStdString(m.id), QString::fromStdString(m.sha256.substr(0, 16)))); refreshInstalled(); }
    else QMessageBox::warning(this, "Import failed", QString::fromStdString(err));
}
void MainWindow::submitCustom() {
    std::string err; json out;
    auto models = manager_.installedModels();
    std::string cid = customId_->text().trimmed().toStdString();
    bd::InstalledModel found;
    bool okFind = false;
    for (const auto& m : models) if (m.source == "custom" && (cid.empty() || m.id == cid)) { found = m; okFind = true; break; }
    if (!okFind) { QMessageBox::information(this, "No custom model", "Import a custom GGUF first (or fill the Model ID of an imported model)."); return; }
    bd::AppConfig cfg = collectSettings();
    bool ok = manager_.registerCustomModel(found, customUrl_->text().trimmed().toStdString(), cfg, [this](const std::string& s) { appendLog(QString::fromStdString(s)); }, out, err);
    if (!ok) QMessageBox::warning(this, "Submit failed", QString::fromStdString(err));
    else appendLog("Custom model submitted to tracker: " + QString::fromStdString(out.dump()));
}

static std::vector<std::string> modeldockHeaders(const bd::AppConfig& cfg) {
    if (!cfg.accountToken.empty()) return {"X-Account-Token: " + cfg.accountToken};
    if (!cfg.companyToken.empty() && !cfg.companySlug.empty())
        return {"X-Company-Token: " + cfg.companyToken, "X-Company-Slug: " + cfg.companySlug};
    if (!cfg.workerId.empty() && !cfg.apiToken.empty())
        return {"X-Worker-Id: " + cfg.workerId, "X-Worker-Token: " + cfg.apiToken};
    return {};
}

void MainWindow::refreshModelDock() {
    if (!mdList_) return;
    bd::AppConfig cfg = collectSettings();
    auto headers = modeldockHeaders(cfg);
    mdStatus_->setText("Loading ModelDock catalog…");
    QPointer<MainWindow> self(this);
    std::thread([self, cfg, headers]() {
        bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
        auto r = api.request("GET", "/api/modeldock/models?limit=100", "", headers);
        json j = json::parse(r.body, nullptr, false);
        QString msg;
        std::vector<std::pair<QString, QString>> items;
        if (!r.ok()) msg = QString("ModelDock: HTTP %1 %2").arg(r.status).arg(QString::fromStdString(j.is_object() && j.contains("detail") && j["detail"].is_string() ? j["detail"].get<std::string>() : r.error));
        else {
            auto models = j.value("models", json::array());
            for (const auto& m : models) {
                double mb = m.value("size_bytes", 0LL) / 1048576.0;
                QString label = QString("[%1] %2 %3 — %4 MB · %5 file(s) · %6 download(s)%7")
                    .arg(QString::fromStdString(m.value("visibility", "")).toUpper())
                    .arg(QString::fromStdString(m.value("name", "")), QString::fromStdString(m.value("latest_version", "")))
                    .arg(mb, 0, 'f', 1).arg((int)m.value("files", json::array()).size())
                    .arg(m.value("downloads", 0))
                    .arg(m.value("company_slug", "").empty() ? QString() : QString(" · pool %1").arg(QString::fromStdString(m.value("company_slug", ""))));
                items.push_back({label, QString::fromStdString(m.dump())});
            }
            msg = QString("ModelDock: %1 model(s) available.").arg(items.size());
        }
        QMetaObject::invokeMethod(self.data(), [self, msg, items]() {
            if (!self || !self->mdList_) return;
            self->mdList_->clear();
            for (const auto& it : items) {
                auto* li = new QListWidgetItem(it.first);
                li->setData(Qt::UserRole, it.second);
                self->mdList_->addItem(li);
            }
            self->mdStatus_->setText(msg);
        }, Qt::QueuedConnection);
    }).detach();
}

void MainWindow::installModelDock() {
    auto* item = mdList_ ? mdList_->currentItem() : nullptr;
    if (!item) { QMessageBox::information(this, "Select a model", "Pick a ModelDock model in the list first."); return; }
    json model = json::parse(item->data(Qt::UserRole).toString().toStdString(), nullptr, false);
    if (!model.is_object()) return;
    bd::AppConfig cfg = collectSettings();
    auto headers = modeldockHeaders(cfg);
    if (headers.empty()) { QMessageBox::information(this, "No tracker identity", "Link a CoCo account (Chat tab), set a company token, or start the worker once to download pool/private models."); return; }
    std::string modelId = model.value("id", "");
    std::string modelName = model.value("name", modelId);
    json files = model.value("files", json::array());
    if (files.empty()) { QMessageBox::information(this, "No files", "This model has no published files yet."); return; }
    mdProgress_->setVisible(true); mdProgress_->setValue(0);
    mdStatus_->setText("Downloading " + QString::fromStdString(modelName) + "…");
    QPointer<MainWindow> self(this);
    bd::ModelManager* mgr = &manager_;
    std::string baseDir = bd::configDir() + "/modeldock_tmp/" + modelId;
    QDir().mkpath(QString::fromStdString(baseDir));
    std::thread([self, cfg, headers, modelId, modelName, files, mgr, baseDir]() {
        bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
        QString status;
        bool ok = true;
        QStringList extras;
        for (const auto& f : files) {
            std::string fname = f.value("name", "model.gguf");
            std::string role = f.value("role", "text_model");
            long long size = f.value("size", 0LL);
            std::string sha = f.value("sha256", "");
            std::string url = f.value("download_url", "");
            if (url.empty() || !f.contains("file_id")) continue;
            if (url.find("/api/modeldock/files/") == std::string::npos && f.contains("file_id"))
                url = "/api/modeldock/files/" + f["file_id"].get<std::string>();
            std::string dest = baseDir + "/" + fname;
            auto r = api.downloadToFile(url, dest, headers, [self, fname](long long done, long long total) {
                if (total <= 0) return;
                int pct = (int)(done * 100 / total);
                QMetaObject::invokeMethod(self.data(), [self, pct, fname]() {
                    if (!self) return;
                    if (self->mdProgress_) self->mdProgress_->setValue(std::min(100, pct));
                    if (self->mdStatus_) self->mdStatus_->setText(QString("Downloading %1… %2%").arg(QString::fromStdString(fname)).arg(pct));
                }, Qt::QueuedConnection);
            });
            if (!r.ok()) {
                ok = false;
                std::string d = r.error.empty() ? "download failed" : r.error;
                status = QString("Download failed for %1: %2").arg(QString::fromStdString(fname), QString::fromStdString(d));
                break;
            }
            if (!bd::ModelManager::validateFile(dest, size, sha)) {
                ok = false;
                status = QString("Verification failed for %1 (size/SHA-256 mismatch).").arg(QString::fromStdString(fname));
                break;
            }
            if (role == "text_model") {
                std::string err; bd::InstalledModel out;
                if (!mgr->importCustomModel(dest, modelName, modelId, {}, out, err)) {
                    ok = false; status = QString("Import failed: %1").arg(QString::fromStdString(err)); break;
                }
            } else {
                std::string extraDest = mgr->modelsDir() + "/" + modelId + "-" + fname;
                QFile::remove(QString::fromStdString(extraDest));
                QFile::copy(QString::fromStdString(dest), QString::fromStdString(extraDest));
                extras << QString::fromStdString(fname);
            }
        }
        if (ok && status.isEmpty()) {
            status = QString("Installed ModelDock model %1 (%2)%3").arg(QString::fromStdString(modelName), QString::fromStdString(modelId))
                .arg(extras.isEmpty() ? QString() : QString(" — extra files: %1").arg(extras.join(", ")));
        }
        QMetaObject::invokeMethod(self.data(), [self, ok, status]() {
            if (!self) return;
            if (self->mdProgress_) self->mdProgress_->setVisible(false);
            if (self->mdStatus_) self->mdStatus_->setText(status);
            self->appendLog(status);
            if (ok) self->refreshInstalled();
            else QMessageBox::warning(self, "ModelDock install", status);
        }, Qt::QueuedConnection);
    }).detach();
}
