#pragma once
#include "core/config.h"
#include "core/device_info.h"
#include "core/model_manager.h"
#include "core/worker.h"
#include <QMainWindow>
#include <QLabel>
#include <QLineEdit>
#include <QComboBox>
#include <QSpinBox>
#include <QCheckBox>
#include <QPushButton>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QProgressBar>
#include <QTabWidget>
#include <memory>

class ChatTab;
class MarketTab;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;
private slots:
    void saveSettings();
    void toggleWorker();
    void refreshCatalog();
    void installSelectedModel();
    void verifyModels();
    void importCustom();
    void submitCustom();
    void appendLog(const QString& line);
    void updateStatus(const QString& s);
    void onTaskFinished(const QString& jobType, const QString& taskId, const QString& kind, const QString& detail);
    void refreshInstalled();
    void refreshModelDock();
    void installModelDock();
private:
    void buildTabs();
    QWidget* buildWorkerTab();
    QWidget* buildModelsTab();
    QWidget* buildSettingsTab();
    void loadFields();
    void setBusy(bool busy, const QString& text = "");
    bd::AppConfig collectSettings() const;

    bd::AppConfig cfg_;
    bd::DeviceInfo info_;
    bd::ModelManager manager_;
    bd::Worker* worker_ = nullptr;
    QTabWidget* tabs_ = nullptr;
    // worker tab
    QLabel* statusLabel_ = nullptr;
    QLabel* deviceLabel_ = nullptr;
    QPushButton* startBtn_ = nullptr;
    // models tab
    QListWidget* catalogList_ = nullptr;
    QListWidget* mdList_ = nullptr;
    QLabel* mdStatus_ = nullptr;
    QProgressBar* mdProgress_ = nullptr;
    QListWidget* installedList_ = nullptr;
    QLineEdit* customPath_ = nullptr;
    QLineEdit* customName_ = nullptr;
    QLineEdit* customId_ = nullptr;
    QLineEdit* customUrl_ = nullptr;
    QCheckBox* includeVision_ = nullptr;
    QProgressBar* progress_ = nullptr;
    QLabel* progressLabel_ = nullptr;
    QPushButton* installBtn_ = nullptr;
    QPushButton* verifyBtn_ = nullptr;
    // settings
    QLineEdit* accountToken_ = nullptr;
    QSpinBox* chatMaxTokens_ = nullptr;
    QLineEdit* tracker_ = nullptr;
    QLineEdit* fallback_ = nullptr;
    QLineEdit* companySlug_ = nullptr;
    QLineEdit* companyToken_ = nullptr;
    QLineEdit* payout_ = nullptr;
    QLineEdit* deviceName_ = nullptr;
    QLineEdit* modelDir_ = nullptr;
    QLineEdit* tesseractBin_ = nullptr;
    QLineEdit* tessdataDir_ = nullptr;
    QComboBox* backend_ = nullptr;
    QSpinBox* threads_ = nullptr;
    QSpinBox* gpuLayers_ = nullptr;
    QCheckBox* autoStart_ = nullptr;
    // logs
    QPlainTextEdit* logView_ = nullptr;
    ChatTab* chatTab_ = nullptr;
    MarketTab* marketTab_ = nullptr;
    QTableWidget* taskTable_ = nullptr;
};
