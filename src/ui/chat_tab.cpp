#include "ui/chat_tab.h"
#include "core/api_client.h"
#include "core/chat_plan.h"
#include "core/device_info.h"
#include "core/model_manager.h"
#include "core/qwen_engine.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>

using json = nlohmann::json;

namespace {

QString escHtml(const QString& s) {
    return s.toHtmlEscaped();
}

QString textToHtml(const std::string& text) {
    QString t = escHtml(QString::fromStdString(text).trimmed());
    t.replace("\n", "<br>");
    return t;
}

std::vector<std::string> authHeaders(const bd::AppConfig& cfg) {
    if (!cfg.accountToken.empty()) return {"X-Account-Token: " + cfg.accountToken};
    if (!cfg.companyToken.empty() && !cfg.companySlug.empty())
        return {"X-Company-Token: " + cfg.companyToken, "X-Company-Slug: " + cfg.companySlug};
    return {};
}

std::string resolveLocalBackend(const bd::AppConfig& cfg, const bd::DeviceInfo& info) {
    std::string want = cfg.backend.empty() ? "auto" : cfg.backend;
    if (want == "auto") {
        bool hasVk = std::find(info.backends.begin(), info.backends.end(), "vulkan") != info.backends.end();
        want = (!info.gpus.empty() && hasVk) ? "vulkan" : "cpu";
    }
    if (want == "vulkan") {
#if !defined(BD_HAVE_VULKAN)
        return "cpu";
#else
        if (info.gpus.empty()) return "cpu";
#endif
    } else if (want == "cuda") {
#if !defined(BD_HAVE_CUDA)
        return "cpu";
#else
        if (info.gpus.empty()) return "cpu";
#endif
    } else if (want != "cpu") {
        return "cpu";
    }
    return want;
}

QString formatProjectHtml(const json& p) {
    std::string status = p.value("status", "");
    QString color = (status == "complete") ? "#3fb950" : (status == "failed" ? "#f85149" : (status == "partial" ? "#f5c518" : "#58a6ff"));
    QString html = QString("<div style='color:#e6edf3'><b>📦 %1</b> <span style='color:%2'>[%3]</span>")
        .arg(escHtml(QString::fromStdString(p.value("title", "Project"))), color, escHtml(QString::fromStdString(status)));
    html += QString("<br><span style='color:#8b949e;font-size:11px'>project %1 · ◈ %2 BATCH")
        .arg(escHtml(QString::fromStdString(p.value("id", ""))))
        .arg(p.value("price_batch", 0.0), 0, 'f', 2);
    double refunded = p.value("refunded_batch", 0.0);
    if (refunded > 0) html += QString(" · refunded ◈ %1").arg(refunded, 0, 'f', 2);
    html += "</span>";
    if (p.contains("stages") && p["stages"].is_array()) {
        for (const auto& st : p["stages"]) {
            std::string sst = st.value("status", "");
            QString sc = sst == "done" ? "#3fb950" : (sst == "failed" ? "#f85149" : (sst == "partial" ? "#f5c518" : (sst == "running" ? "#58a6ff" : "#8b949e")));
            html += QString("<br>&nbsp;&nbsp;<span style='color:#8b949e'>%1</span> %2 <span style='color:%3'>[%4]</span> %5✓")
                .arg(st.value("stage_index", 0)).arg(escHtml(QString::fromStdString(st.value("name", st.value("stage_id", "")))))
                .arg(sc).arg(escHtml(QString::fromStdString(sst))).arg(st.value("done", 0));
            if (st.value("failed", 0) > 0) html += QString(" %1✗").arg(st.value("failed", 0));
        }
    }
    std::string err = p.value("error", "");
    if (!err.empty()) html += QString("<br><span style='color:#f85149'>%1</span>").arg(escHtml(QString::fromStdString(err)));
    if (p.contains("outputs") && p["outputs"].is_array() && !p["outputs"].empty()) {
        html += "<br><span style='color:#8b949e'>outputs:</span>";
        int n = 0;
        for (const auto& o : p["outputs"]) {
            if (n++ >= 6) break;
            QString t = escHtml(QString::fromStdString(o.get<std::string>()));
            if (t.size() > 700) t = t.left(700) + "…";
            html += QString("<br><span style='color:#c9d1d9'>• %1</span>").arg(t);
        }
    }
    html += "</div>";
    return html;
}

void pollProject(QPointer<QLabel> label, const QString& pid, bd::AppConfig cfg, std::vector<std::string> headers) {
    if (!label) return;
    auto* timer = new QTimer(label);
    timer->setInterval(3000);
    QPointer<QTimer> timerP(timer);
    auto tick = [label, pid, cfg, headers, timerP]() {
        if (!label || !timerP) return;
        QPointer<QLabel> lbl = label;
        std::thread([lbl, pid, cfg, headers, timerP]() {
            bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
            auto r = api.request("GET", "/api/projects/" + pid.toStdString(), "", headers);
            if (!r.ok()) return;
            auto p = json::parse(r.body, nullptr, false);
            if (!p.is_object()) return;
            std::string status = p.value("status", "");
            bool done = !(status == "queued" || status == "running");
            QString html = formatProjectHtml(p);
            QMetaObject::invokeMethod(lbl.data(), [lbl, html, done, timerP]() {
                if (!lbl) return;
                lbl->setText(html);
                if (done && timerP) timerP->stop();
            }, Qt::QueuedConnection);
        }).detach();
    };
    QObject::connect(timer, &QTimer::timeout, label, tick);
    timer->start();
    tick();
}

QWidget* makeProjectCard(const json& proj, const bd::AppConfig& cfg, const std::vector<std::string>& headers) {
    auto* box = new QFrame;
    box->setStyleSheet("QFrame{background:#101722;border:1px solid #1f3f66;border-radius:8px;} QLabel{border:none;background:transparent;}");
    auto* v = new QVBoxLayout(box);
    auto* label = new QLabel;
    label->setTextFormat(Qt::RichText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setText(formatProjectHtml(proj));
    v->addWidget(label);
    auto* row = new QHBoxLayout;
    auto* cancel = new QPushButton("Cancel project");
    cancel->setStyleSheet("QPushButton{color:#f85149;border:1px solid #5a2420;background:transparent;border-radius:6px;padding:3px 8px;}");
    row->addWidget(cancel);
    row->addStretch();
    v->addLayout(row);
    QPointer<QPushButton> cancelP(cancel);
    QPointer<QLabel> labelP(label);
    std::string status = proj.value("status", "running");
    if (!(status == "queued" || status == "running")) cancel->hide();
    std::string pid = proj.value("id", "");
    QObject::connect(cancel, &QPushButton::clicked, label, [labelP, cancelP, pid, cfg, headers]() {
        if (!cancelP) return;
        cancelP->setEnabled(false);
        cancelP->setText("Cancelling…");
        std::thread([labelP, cancelP, pid, cfg, headers]() {
            bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
            auto r = api.request("POST", "/api/projects/" + pid + "/cancel", "{}", headers);
            if (r.ok()) {
                auto p = json::parse(r.body, nullptr, false);
                QString html = formatProjectHtml(p);
                QMetaObject::invokeMethod(labelP.data(), [labelP, cancelP, html]() {
                    if (labelP) labelP->setText(html);
                    if (cancelP) cancelP->hide();
                }, Qt::QueuedConnection);
            } else {
                QMetaObject::invokeMethod(cancelP.data(), [cancelP]() {
                    if (cancelP) { cancelP->setEnabled(true); cancelP->setText("Cancel project"); }
                }, Qt::QueuedConnection);
            }
        }).detach();
    });
    pollProject(labelP, QString::fromStdString(pid), cfg, headers);
    return box;
}

} // namespace

struct ChatTab::Private {
    ChatTab* q = nullptr;
    bd::ModelManager* manager = nullptr;
    std::function<void(const bd::AppConfig&)> onConfigChanged;
    bd::AppConfig cfg;
    bd::DeviceInfo info;

    QComboBox* mode = nullptr;
    QLabel* status = nullptr;
    QLabel* balance = nullptr;
    QPushButton* linkBtn = nullptr;
    QPushButton* topupBtn = nullptr;
    QPushButton* newBtn = nullptr;
    QScrollArea* scroll = nullptr;
    QWidget* host = nullptr;
    QVBoxLayout* msgLayout = nullptr;
    QPlainTextEdit* input = nullptr;
    QPushButton* sendBtn = nullptr;
    QPushButton* stopBtn = nullptr;
    QLabel* hint = nullptr;

    struct Msg {
        QWidget* row = nullptr;
        QWidget* bubble = nullptr;
        QLabel* content = nullptr;
        QLabel* meta = nullptr;
        QWidget* extrasHost = nullptr;
        QVBoxLayout* extras = nullptr;
    };
    std::vector<Msg> msgs;
    std::vector<std::pair<std::string, std::string>> history;
    std::string trackerConvId;
    int pendingIdx = -1;
    std::string streamBuf;

    std::thread genThread;
    std::thread linkThread;
    std::thread trackerThread;
    std::atomic<bool> cancelFlag{false};
    std::atomic<bool> linkCancel{false};
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> shutdown_{false};
    bool localLoaded = false;
    std::string localPath, localBackend;
    int localGpuLayers = 0;
    QString activeTrackerMid;
    QString depositAddress;
    int depositAsset = 1011;
    double tariffPrice = 0.10;
    std::string modeStr() const { return cfg.chatMode == "tracker" ? "tracker" : "local"; }

    struct PlanState {
        json plan;
        QPointer<QLabel> estimate;
        QPointer<QLabel> err;
        QPointer<QPushButton> validateBtn;
        QPointer<QPushButton> deployBtn;
        QPointer<QWidget> extrasHost;
        QVBoxLayout* projectLayout = nullptr;
        std::map<std::string, QPointer<QPlainTextEdit>> itemEdits;
        std::map<std::string, QStringList> files;
    };
    struct Snapshot {
        std::map<std::string, std::vector<std::string>> items;
        std::map<std::string, QStringList> files;
    };
    std::vector<std::shared_ptr<PlanState>> plans;

    // ── UI construction ──
    void build() {
        auto* root = new QVBoxLayout(q);
        root->setContentsMargins(10, 10, 10, 10);
        auto* top = new QHBoxLayout;
        mode = new QComboBox;
        mode->addItem("Local Qwen · free, this device", "local");
        mode->addItem("BATCH → tracker workers", "tracker");
        hint = new QLabel;
        hint->setStyleSheet("color:#8b949e;font-size:12px;");
        status = new QLabel;
        status->setStyleSheet("color:#c9d1d9;font-size:12px;");
        balance = new QLabel("◈ — BATCH");
        balance->setStyleSheet("color:#f5c518;border:1px solid #5a4a12;border-radius:10px;padding:3px 9px;font-size:12px;");
        linkBtn = new QPushButton("Link CoCo account");
        topupBtn = new QPushButton("Top up");
        newBtn = new QPushButton("New chat");
        top->addWidget(new QLabel("Mode:"));
        top->addWidget(mode);
        top->addWidget(status, 1);
        top->addWidget(balance);
        top->addWidget(linkBtn);
        top->addWidget(topupBtn);
        top->addWidget(newBtn);
        root->addLayout(top);

        scroll = new QScrollArea;
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        host = new QWidget;
        msgLayout = new QVBoxLayout(host);
        msgLayout->addStretch(1);
        scroll->setWidget(host);
        root->addWidget(scroll, 1);

        auto* compRow = new QHBoxLayout;
        input = new QPlainTextEdit;
        input->setPlaceholderText("Message BatchDaddy…  (Enter to send, Shift+Enter for a new line)");
        input->setMaximumHeight(96);
        input->setMinimumHeight(56);
        input->installEventFilter(q); // handled via MainWindow? we install eventFilter on ChatTab? see eventFilter below
        auto* btns = new QVBoxLayout;
        sendBtn = new QPushButton("Send");
        sendBtn->setStyleSheet("QPushButton{background:#1f6feb;border:1px solid #2f81f7;color:white;border-radius:8px;padding:8px 16px;font-weight:600;}");
        stopBtn = new QPushButton("Stop");
        stopBtn->setEnabled(false);
        btns->addWidget(sendBtn);
        btns->addWidget(stopBtn);
        btns->addStretch();
        compRow->addWidget(input, 1);
        compRow->addLayout(btns);
        root->addLayout(compRow);
        root->addWidget(hint);

        QObject::connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), q, [this](int) {
            if (running.load()) { syncModeCombo(); return; }
            cfg.chatMode = mode->currentData().toString().toStdString();
            persistCfg();
            updateHint();
            if (cfg.chatMode == "tracker") refreshMe();
        });
        QObject::connect(sendBtn, &QPushButton::clicked, q, [this]() { send(); });
        QObject::connect(stopBtn, &QPushButton::clicked, q, [this]() { stop(); });
        QObject::connect(newBtn, &QPushButton::clicked, q, [this]() { newChat(); });
        QObject::connect(linkBtn, &QPushButton::clicked, q, [this]() { startLink(); });
        QObject::connect(topupBtn, &QPushButton::clicked, q, [this]() { showTopup(); });
        syncModeCombo();
        updateHint();
        updateButtons();
    }

    void syncModeCombo() {
        int idx = mode->findData(QString::fromStdString(modeStr()));
        if (idx >= 0 && idx != mode->currentIndex()) {
            QSignalBlocker b(mode);
            mode->setCurrentIndex(idx);
        }
    }
    void updateHint() {
        if (modeStr() == "local") {
            hint->setText(QString("Local mode: Qwen runs on this device (%1) — free and private, no BATCH spent. Plans deploy to the tracker when you click Deploy.")
                              .arg(QString::fromStdString(resolveLocalBackend(cfg, info))));
        } else {
            hint->setText(QString("BATCH mode: each turn is a paid tracker job (%1 BATCH/turn, no rate limits). Balance is your prepaid BATCH credit. Plans never deploy without your click.")
                              .arg(tariffPrice, 0, 'f', 2));
        }
    }
    void updateButtons() {
        bool r = running.load();
        sendBtn->setEnabled(!r);
        stopBtn->setEnabled(r);
        stopBtn->setText("Stop");
        newBtn->setEnabled(!r);
        mode->setEnabled(!r);
    }
    void persistCfg() { if (onConfigChanged) onConfigChanged(cfg); }

    // ── history persistence ──
    std::string historyPath() const { return bd::configDir() + "/chat_history.json"; }
    void saveHistory() {
        json j;
        j["trackerConversationId"] = trackerConvId;
        json arr = json::array();
        size_t start = history.size() > 40 ? history.size() - 40 : 0;
        for (size_t i = start; i < history.size(); ++i) arr.push_back({{"role", history[i].first}, {"content", history[i].second}});
        j["messages"] = arr;
        QFile f(QString::fromStdString(historyPath()));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        f.write(QByteArray::fromStdString(j.dump(2)));
    }
    void loadHistory() {
        QFile f(QString::fromStdString(historyPath()));
        if (!f.open(QIODevice::ReadOnly)) return;
        json j = json::parse(f.readAll().toStdString(), nullptr, false);
        if (!j.is_object()) return;
        trackerConvId = j.value("trackerConversationId", "");
        if (!j.contains("messages") || !j["messages"].is_array()) return;
        for (const auto& m : j["messages"]) {
            std::string role = m.value("role", "");
            std::string content = m.value("content", "");
            if (role != "user" && role != "assistant") continue;
            history.push_back({role, content});
            int idx = addMessage(QString::fromStdString(role), "", false);
            renderFinal(idx, QString::fromStdString(content), QString::fromStdString(role) == "assistant" ? QString("saved") : QString());
        }
        scrollDown();
    }

    // ── messages ──
    int addMessage(const QString& role, const QString& text, bool streaming) {
        Msg m;
        m.row = new QWidget;
        auto* h = new QHBoxLayout(m.row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(8);
        auto* avatar = new QLabel(role == "user" ? "You" : "BD");
        avatar->setFixedSize(28, 28);
        avatar->setAlignment(Qt::AlignCenter);
        avatar->setStyleSheet(role == "user"
            ? "background:#1f3f66;color:#58a6ff;border-radius:8px;font-size:11px;font-weight:700;"
            : "background:#3a2f08;color:#f5c518;border-radius:8px;font-size:11px;font-weight:700;");
        m.bubble = new QWidget;
        auto* bv = new QVBoxLayout(m.bubble);
        bv->setContentsMargins(role == "user" ? 10 : 2, role == "user" ? 8 : 2, role == "user" ? 10 : 2, 4);
        m.bubble->setObjectName("bubble");
        m.bubble->setStyleSheet(role == "user" ? "QWidget#bubble{background:#161b22;border:1px solid #30363d;border-radius:10px;}" : "");
        m.content = new QLabel;
        m.content->setWordWrap(true);
        m.content->setTextFormat(streaming ? Qt::PlainText : Qt::RichText);
        m.content->setTextInteractionFlags(Qt::TextSelectableByMouse);
        if (!text.isEmpty()) m.content->setText(streaming ? text : textToHtml(text.toStdString()));
        m.extrasHost = new QWidget;
        m.extras = new QVBoxLayout(m.extrasHost);
        m.extras->setContentsMargins(0, 0, 0, 0);
        m.extras->setSpacing(6);
        m.meta = new QLabel;
        m.meta->setWordWrap(true);
        m.meta->setStyleSheet("color:#8b949e;font-size:11px;");
        bv->addWidget(m.content);
        bv->addWidget(m.extrasHost);
        bv->addWidget(m.meta);
        h->addWidget(avatar, 0, Qt::AlignTop);
        h->addWidget(m.bubble, 1);
        msgLayout->insertWidget(msgLayout->count() - 1, m.row);
        msgs.push_back(m);
        scrollDown();
        return (int)msgs.size() - 1;
    }
    void clearExtras(Msg& m) {
        while (QLayoutItem* it = m.extras->takeAt(0)) {
            if (it->widget()) it->widget()->deleteLater();
            delete it;
        }
    }
    void scrollDown() {
        QTimer::singleShot(0, q, [this]() {
            if (scroll && scroll->verticalScrollBar()) scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        });
    }
    void renderFinal(int idx, const QString& raw, const QString& metaHtml) {
        if (idx < 0 || idx >= (int)msgs.size()) return;
        Msg& m = msgs[idx];
        clearExtras(m);
        m.content->setVisible(false);
        m.content->setTextFormat(Qt::RichText);
        auto segs = bd::splitBatchPlans(raw.toStdString());
        bool anyText = false;
        for (const auto& seg : segs) {
            if (!seg.isPlan) {
                if (seg.text.empty()) continue;
                anyText = true;
                auto* lbl = new QLabel;
                lbl->setWordWrap(true);
                lbl->setTextFormat(Qt::RichText);
                lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                lbl->setText(textToHtml(seg.text));
                m.extras->addWidget(lbl);
            } else {
                anyText = true;
                m.extras->addWidget(buildPlanCard(seg.plan, m));
            }
        }
        if (!anyText) {
            m.content->setVisible(true);
            m.content->setTextFormat(Qt::RichText);
            m.content->setText("");
        }
        m.meta->setText(metaHtml);
        scrollDown();
    }
    void setPendingText(int idx, const QString& text) {
        if (idx < 0 || idx >= (int)msgs.size()) return;
        Msg& m = msgs[idx];
        clearExtras(m);
        m.content->setVisible(true);
        m.content->setTextFormat(Qt::PlainText);
        m.content->setText(text);
        m.meta->setText("");
        scrollDown();
    }

    // ── plan card ──
    QWidget* buildPlanCard(const json& plan, Msg msg) {
        auto st = std::make_shared<PlanState>();
        st->plan = plan;
        auto* card = new QFrame;
        card->setStyleSheet("QFrame#planCard{background:#1b1a12;border:1px solid #5a4a12;border-radius:10px;} QLabel{background:transparent;border:none;}");
        card->setObjectName("planCard");
        auto* v = new QVBoxLayout(card);
        auto* title = new QLabel(QString("<b>⚡ %1</b>").arg(escHtml(QString::fromStdString(plan.value("title", "BatchPlan")))));
        title->setTextFormat(Qt::RichText);
        title->setStyleSheet("font-size:14px;");
        v->addWidget(title);
        std::string summary = plan.value("summary", "");
        if (!summary.empty()) {
            auto* sl = new QLabel(escHtml(QString::fromStdString(summary)));
            sl->setWordWrap(true); sl->setStyleSheet("color:#8b949e;");
            v->addWidget(sl);
        }
        if (plan.contains("stages") && plan["stages"].is_array()) {
            int n = 0;
            for (const auto& s : plan["stages"]) {
                ++n;
                std::string name = s.value("name", s.value("id", "stage"));
                std::string jt = s.value("job_type", "");
                std::string src;
                if (s.contains("input_ref") && s["input_ref"].is_string()) src = "input: " + s["input_ref"].get<std::string>();
                if (s.contains("inputs_from") && s["inputs_from"].is_object())
                    src = "from " + s["inputs_from"].value("stage", "") + " · " + s["inputs_from"].value("wiring", "");
                auto* row = new QLabel(QString("<b>%1. %2</b> <span style='color:#f5c518'>[%3]</span> %4<br><span style='color:#8b949e'>%5</span>")
                    .arg(n).arg(escHtml(QString::fromStdString(name)), escHtml(QString::fromStdString(jt)),
                                 escHtml(QString::fromStdString(src)),
                                 escHtml(QString::fromStdString(s.value("instructions", "")).left(500))));
                row->setWordWrap(true); row->setTextFormat(Qt::RichText);
                row->setStyleSheet("background:#0d1117;border:1px solid #30363d;border-radius:6px;padding:6px;");
                v->addWidget(row);
            }
        }
        // inputs
        if (plan.contains("inputs") && plan["inputs"].is_array() && !plan["inputs"].empty()) {
            for (const auto& inp : plan["inputs"]) {
                std::string id = inp.value("id", "");
                std::string kind = inp.value("kind", "items");
                std::string label = inp.value("label", id);
                auto* lbl = new QLabel(QString("<span style='color:#8b949e'>%1 — %2</span>")
                    .arg(escHtml(QString::fromStdString(label)),
                         kind == "files" ? "upload files" : "one item per line"));
                lbl->setTextFormat(Qt::RichText);
                v->addWidget(lbl);
                if (kind == "files") {
                    auto* rowW = new QWidget;
                    auto* rh = new QHBoxLayout(rowW);
                    rh->setContentsMargins(0, 0, 0, 0);
                    auto* pick = new QPushButton("Choose files…");
                    auto* fl = new QLabel("none selected");
                    fl->setStyleSheet("color:#8b949e;");
                    rh->addWidget(pick); rh->addWidget(fl, 1);
                    v->addWidget(rowW);
                    QPointer<QPushButton> pickP(pick); QPointer<QLabel> flP(fl);
                    QObject::connect(pick, &QPushButton::clicked, pick, [this, st, pickP, flP, id]() {
                        QStringList files = QFileDialog::getOpenFileNames(q, "Select files for " + QString::fromStdString(id),
                            QDir::homePath(), "Documents (*.pdf *.png *.jpg *.jpeg *.webp);;All files (*)");
                        if (files.isEmpty()) return;
                        st->files[id] = files;
                        if (flP) flP->setText(QString("%1 file(s) selected").arg(files.size()));
                    });
                } else {
                    auto* ed = new QPlainTextEdit;
                    ed->setPlaceholderText("Paste items here, one per line…");
                    ed->setMaximumHeight(70);
                    st->itemEdits[id] = ed;
                    v->addWidget(ed);
                }
            }
        }
        auto* actions = new QHBoxLayout;
        auto* valBtn = new QPushButton("Validate & estimate");
        auto* depBtn = new QPushButton("Deploy to tracker…");
        depBtn->setStyleSheet("QPushButton{background:#1f6feb;border:1px solid #2f81f7;color:white;border-radius:6px;padding:5px 10px;}");
        auto* jsonBtn = new QPushButton("View JSON");
        actions->addWidget(valBtn); actions->addWidget(depBtn); actions->addWidget(jsonBtn);
        actions->addStretch();
        v->addLayout(actions);
        auto* est = new QLabel;
        est->setTextFormat(Qt::RichText); est->setWordWrap(true);
        auto* err = new QLabel;
        err->setTextFormat(Qt::RichText); err->setWordWrap(true);
        err->setStyleSheet("color:#f85149;");
        auto* jsonLbl = new QLabel(QString::fromStdString(plan.dump(2)));
        jsonLbl->setVisible(false);
        jsonLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        jsonLbl->setStyleSheet("background:#0d1117;border:1px solid #30363d;border-radius:6px;padding:6px;color:#8b949e;font-family:monospace;font-size:11px;");
        jsonLbl->setWordWrap(true);
        v->addWidget(est); v->addWidget(err); v->addWidget(jsonLbl);
        st->estimate = est; st->err = err; st->validateBtn = valBtn; st->deployBtn = depBtn;
        st->projectLayout = msg.extras;
        st->extrasHost = msg.extrasHost;
        QPointer<QPushButton> valP(valBtn), depP(depBtn), jsonP(jsonBtn);
        QPointer<QLabel> estP(est), errP(err), jsonLblP(jsonLbl);
        QPointer<ChatTab> selfQ(q);

        auto collect = [st]() {
            Snapshot snap;
            for (const auto& kv : st->itemEdits) {
                if (!kv.second) continue;
                QStringList lines = kv.second->toPlainText().split('\n', Qt::SkipEmptyParts);
                for (const auto& ln : lines) { std::string t = ln.trimmed().toStdString(); if (!t.empty()) snap.items[kv.first].push_back(t); }
            }
            snap.files = st->files;
            return snap;
        };
        auto setBusy = [valP, depP](bool b) {
            if (valP) valP->setEnabled(!b);
            if (depP) depP->setEnabled(!b);
        };
        auto applyResult = [estP, errP](const json& res) {
            if (!errP || !estP) return;
            errP->setText("");
            if (res.value("ok", false)) {
                const auto& e = res["estimate"];
                QString html = QString("Estimated cost: <b style='color:#f5c518'>◈ %1 BATCH</b>").arg(e.value("total_batch", 0.0), 0, 'f', 2);
                if (e.value("fee_batch", 0.0) > 0)
                    html += QString(" (jobs %1 + %2% fee %3)").arg(e.value("job_budget_batch", 0.0), 0, 'f', 2).arg(e.value("fee_pct", 0.0), 0, 'g').arg(e.value("fee_batch", 0.0), 0, 'f', 2);
                if (e.value("incomplete", false)) html += " <span style='color:#f5c518'>[incomplete — add inputs]</span>";
                html += "<br><span style='color:#8b949e'>";
                bool first = true;
                for (const auto& s : e.value("stages", json::array())) {
                    if (!first) html += " · ";
                    first = false;
                    int tasks = s.contains("expected_tasks") && s["expected_tasks"].is_number() ? s["expected_tasks"].get<int>() : -1;
                    html += QString("%1: %2 task(s)").arg(escHtml(QString::fromStdString(s.value("name", s.value("stage_id", "")))))
                                .arg(tasks >= 0 ? QString::number(tasks) : QString("?"));
                }
                html += "</span>";
                if (res.contains("needs_inputs") && res["needs_inputs"].is_array() && !res["needs_inputs"].empty()) {
                    QStringList needs;
                    for (const auto& n : res["needs_inputs"]) needs << QString::fromStdString(n.value("label", n.value("input_id", "")));
                    html += QString("<br><span style='color:#8b949e'>Needs: %1</span>").arg(escHtml(needs.join(", ")));
                }
                if (res.contains("balance") && res["balance"].is_number())
                    html += QString("<br><span style='color:#8b949e'>Your balance: ◈ %1 BATCH</span>").arg(res["balance"].get<double>(), 0, 'f', 2);
                estP->setText(html);
            } else {
                estP->setText("");
                QStringList errs;
                for (const auto& e2 : res.value("errors", json::array())) errs << QString::fromStdString(e2.get<std::string>());
                errP->setText(escHtml(errs.join("\n")));
            }
        };

        QObject::connect(valBtn, &QPushButton::clicked, valBtn, [selfQ, st, collect, setBusy, applyResult, estP, errP]() {
            if (!selfQ) return;
            if (errP) errP->setText("");
            setBusy(true);
            Snapshot snap = collect();
            bd::AppConfig cfgCopy = selfQ->d->cfg;
            auto headers = authHeaders(cfgCopy);
            json plan = st->plan;
            std::thread([selfQ, st, snap, cfgCopy, headers, plan, setBusy, applyResult, estP, errP]() {
                bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
                json body; std::string err;
                if (!buildProjectBody(api, plan, snap, headers, body, err)) {
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ, err, setBusy, applyResult, estP, errP]() {
                        if (!selfQ) return;
                        setBusy(false);
                        if (errP) errP->setText(escHtml(QString::fromStdString(err)));
                    }, Qt::QueuedConnection);
                    return;
                }
                auto r = api.request("POST", "/api/plans/validate", body.dump(), headers);
                json res = json::parse(r.body, nullptr, false);
                if (!r.ok() || !res.is_object()) {
                    std::string msg = "HTTP " + std::to_string(r.status) + (r.error.empty() ? "" : " — " + r.error);
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ, msg, setBusy, applyResult, estP, errP]() {
                        if (!selfQ) return;
                        setBusy(false);
                        if (errP) errP->setText(escHtml(QString::fromStdString(msg)));
                    }, Qt::QueuedConnection);
                    return;
                }
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, res, setBusy, applyResult, estP, errP]() {
                    if (!selfQ) return;
                    setBusy(false);
                    applyResult(res);
                }, Qt::QueuedConnection);
            }).detach();
        });

        QObject::connect(depBtn, &QPushButton::clicked, depBtn, [selfQ, st, collect, setBusy, estP, errP, depP, jsonLblP]() {
            if (!selfQ) return;
            if (errP) errP->setText("");
            Snapshot snap = collect();
            bd::AppConfig cfgCopy = selfQ->d->cfg;
            auto headers = authHeaders(cfgCopy);
            if (headers.empty()) {
                if (errP) errP->setText("Link a CoCo account (or set a company token in Settings) to deploy.");
                return;
            }
            if (QMessageBox::question(selfQ.data(), "Deploy batch plan",
                    QString("Deploy \"%1\" to the tracker?\n\nEstimated BATCH cost will be debited from your balance after validation.")
                        .arg(QString::fromStdString(st->plan.value("title", "BatchPlan")))) != QMessageBox::Yes)
                return;
            setBusy(true);
            json plan = st->plan;
            QPointer<QLabel> hostLbl = nullptr;
            std::shared_ptr<PlanState> stCopy = st;
            std::thread([selfQ, stCopy, snap, cfgCopy, headers, plan, setBusy, estP, errP, depP, jsonLblP]() {
                bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
                json body; std::string err;
                if (!buildProjectBody(api, plan, snap, headers, body, err)) {
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ, err, setBusy, errP]() {
                        if (!selfQ) return; setBusy(false);
                        if (errP) errP->setText(escHtml(QString::fromStdString(err)));
                    }, Qt::QueuedConnection);
                    return;
                }
                auto r = api.request("POST", "/api/projects", body.dump(), headers);
                json j = json::parse(r.body, nullptr, false);
                if (!r.ok() || !j.is_object()) {
                    bool pay = r.status == 402;
                    QString msg;
                    if (pay) {
                        double need = j.contains("needed") ? j.value("needed", 0.0) : 0.0;
                        double have = j.contains("balance") ? j.value("balance", 0.0) : 0.0;
                        msg = QString("Insufficient BATCH credit — need ◈ %1, balance ◈ %2. Use Top up to add BATCH.").arg(need, 0, 'f', 2).arg(have, 0, 'f', 2);
                    } else {
                        std::string d = j.contains("detail") ? (j["detail"].is_string() ? j["detail"].get<std::string>() : j["detail"].dump()) : r.error;
                        msg = QString("Deploy failed (HTTP %1): %2").arg(r.status).arg(QString::fromStdString(d));
                    }
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ, msg, setBusy, errP, pay]() {
                        if (!selfQ) return; setBusy(false);
                        if (errP) errP->setText(escHtml(msg));
                        if (pay) selfQ->d->showTopup();
                    }, Qt::QueuedConnection);
                    return;
                }
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, stCopy, j, cfgCopy, headers, setBusy, depP, estP]() {
                    if (!selfQ) return;
                    setBusy(false);
                    if (stCopy->extrasHost && stCopy->extrasHost->layout()) {
                        auto* lay = qobject_cast<QVBoxLayout*>(stCopy->extrasHost->layout());
                        if (lay) lay->addWidget(makeProjectCard(j, cfgCopy, headers));
                    }
                    if (depP) { depP->setText("Deployed ✓"); depP->setEnabled(false); }
                    if (estP) estP->setText(estP->text() + QString("<br><span style='color:#3fb950'>Deployed project %1 — tracking below.</span>")
                        .arg(escHtml(QString::fromStdString(j.value("id", "")))));
                    selfQ->d->refreshMe();
                }, Qt::QueuedConnection);
            }).detach();
        });

        QObject::connect(jsonBtn, &QPushButton::clicked, jsonBtn, [jsonLblP]() {
            if (jsonLblP) jsonLblP->setVisible(!jsonLblP->isVisible());
        });
        plans.push_back(st);
        return card;
    }


    static bool buildProjectBody(bd::ApiClient& api, const json& plan, const Snapshot& snap,
                                 const std::vector<std::string>& headers, json& body, std::string& err) {
        json input_values = json::object();
        json uploads = json::object();
        for (const auto& kv : snap.items) input_values[kv.first] = kv.second;
        if (plan.contains("inputs") && plan["inputs"].is_array()) {
            for (const auto& inp : plan["inputs"]) {
                if (inp.value("kind", "") != "files") continue;
                std::string id = inp.value("id", "");
                auto it = snap.files.find(id);
                if (it == snap.files.end() || it->second.isEmpty()) continue;
                std::vector<std::pair<std::string, std::string>> files;
                for (const auto& path : it->second) files.push_back({path.toStdString(), path.toStdString()});
                auto r = api.uploadMultipart("/api/projects/uploads", "files", files, headers);
                json j = json::parse(r.body, nullptr, false);
                if (!r.ok() || !j.is_object() || !j.contains("uploads")) {
                    err = "File upload failed (HTTP " + std::to_string(r.status) + ")";
                    if (j.contains("detail") && j["detail"].is_string()) err += ": " + j["detail"].get<std::string>();
                    return false;
                }
                json ids = json::array();
                for (const auto& u : j["uploads"]) ids.push_back(u.value("upload_id", ""));
                uploads[id] = ids;
            }
        }
        body = {{"plan", plan}, {"input_values", input_values}, {"uploads", uploads}};
        return true;
    }

    // ── account / balance ──
    void updateBalance(double bal) {
        balance->setText(QString("◈ %1 BATCH").arg(bal, 0, 'f', 2));
    }
    void refreshMe() {
        auto headers = authHeaders(cfg);
        if (headers.empty()) {
            balance->setText("◈ — BATCH");
            status->setText(modeStr() == "tracker" ? "Not linked — click Link CoCo account (or set a company token in Settings)" : "");
            return;
        }
        bd::AppConfig cfgCopy = cfg;
        QPointer<ChatTab> selfQ(q);
        std::thread([selfQ, cfgCopy, headers]() {
            bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
            auto r = api.request("GET", "/api/chat/me", "", headers);
            if (!r.ok()) {
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, r]() {
                    if (!selfQ) return;
                    selfQ->d->status->setText(r.status == 401 || r.status == 403 ? "Link expired or invalid — link again" : QString("Tracker unavailable (HTTP %1)").arg(r.status));
                }, Qt::QueuedConnection);
                return;
            }
            json j = json::parse(r.body, nullptr, false);
            if (!j.is_object()) return;
            double bal = j.contains("credit") ? j["credit"].value("balance", 0.0) : 0.0;
            double tprice = (j.contains("tariff") && j["tariff"].is_object()) ? j["tariff"].value("chat_turn_price", 0.10) : 0.10;
            std::string who;
            if (j.contains("account") && j["account"].is_object()) {
                std::string w = j["account"].value("wallet_address", "");
                who = w.size() > 14 ? w.substr(0, 8) + "…" + w.substr(w.size() - 6) : w;
            } else if (j.contains("company_slug")) who = j.value("company_slug", "");
            std::string treasury;
            int asset = 1011;
            if (j.contains("credit") && j["credit"].contains("deposit")) {
                treasury = j["credit"]["deposit"].value("treasury_address", "");
                asset = j["credit"]["deposit"].value("asset_id", 1011);
            }
            QMetaObject::invokeMethod(selfQ.data(), [selfQ, bal, who, treasury, asset, tprice]() {
                if (!selfQ) return;
                selfQ->d->updateBalance(bal);
                selfQ->d->status->setText("Linked: " + QString::fromStdString(who));
                if (!treasury.empty()) selfQ->d->depositAddress = QString::fromStdString(treasury);
                selfQ->d->depositAsset = asset;
                selfQ->d->tariffPrice = tprice;
                selfQ->d->updateHint();
            }, Qt::QueuedConnection);
        }).detach();
    }
    void showTopup() {
        QString addr = depositAddress.isEmpty() ? QString("(open batch.cocoio.cc/chat while linked to load the treasury address)") : depositAddress;
        QMessageBox box(q);
        box.setWindowTitle("Top up with BATCH");
        box.setTextFormat(Qt::RichText);
        box.setText(QString("<b>Top up your chat balance with BATCH</b><br><br>"
                            "Send <b>BATCH</b> on CoCo Mainnet (asset #%1) to the BatchDaddy treasury from your linked BATCH wallet. "
                            "Your balance updates automatically after the transfer finalizes. No rate limits — usage is paid from this balance.")
                     .arg(depositAsset));
        box.setInformativeText(QString("Treasury address:\n%1").arg(addr));
        auto* copyBtn = box.addButton("Copy address", QMessageBox::ActionRole);
        box.addButton(QMessageBox::Close);
        box.exec();
        if (box.clickedButton() == copyBtn && !depositAddress.isEmpty()) QApplication::clipboard()->setText(depositAddress);
    }
    void startLink() {
        if (linkThread.joinable()) linkThread.join();
        linkCancel.store(false);
        QPointer<ChatTab> selfQ(q);
        bd::AppConfig cfgCopy = cfg;
        status->setText("Starting device link…");
        linkThread = std::thread([this, selfQ, cfgCopy]() {
            bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
            auto r = api.request("POST", "/api/chat/link/start", "{}");
            json j = json::parse(r.body, nullptr, false);
            if (!r.ok() || !j.is_object() || !j.contains("code")) {
                QMetaObject::invokeMethod(selfQ.data(), [selfQ]() { if (selfQ) selfQ->d->status->setText("Could not start device link (tracker unreachable?)"); }, Qt::QueuedConnection);
                return;
            }
            std::string code = j.value("code", "");
            std::string secret = j.value("poll_secret", "");
            std::string url = j.value("url", "");
            QMetaObject::invokeMethod(selfQ.data(), [selfQ, url, code]() {
                if (!selfQ) return;
                selfQ->d->status->setText(QString("Linking: approve code %1 at %2 (opened in browser)…").arg(QString::fromStdString(code), QString::fromStdString(url)));
                QDesktopServices::openUrl(QUrl(QString::fromStdString(url)));
                if (auto* p = selfQ->d.get()) {
                    int idx = p->addMessage("assistant", "", false);
                    p->renderFinal(idx, QString("**Link a device:** open %1 in your browser (already opened) and approve code **%2**. Waiting…").arg(QString::fromStdString(url), QString::fromStdString(code)), "");
                }
            }, Qt::QueuedConnection);
            for (int i = 0; i < 300 && !selfQ.isNull(); ++i) {
                if (linkCancel.load()) return;
                std::this_thread::sleep_for(std::chrono::seconds(2));
                auto pr = api.request("GET", "/api/chat/link/" + code + "?poll_secret=" + secret, "");
                json pj = json::parse(pr.body, nullptr, false);
                if (!pr.ok() || !pj.is_object()) continue;
                std::string st = pj.value("status", "pending");
                if (st == "approved") {
                    std::string token = pj.value("account_token", "");
                    std::string wallet = pj.value("wallet_address", "");
                    double bal = pj.value("balance", 0.0);
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ, token, wallet, bal]() {
                        if (!selfQ) return;
                        auto* p = selfQ->d.get();
                        p->cfg.accountToken = token;
                        p->cfg.chatMode = "tracker";
                        p->persistCfg();
                        p->syncModeCombo();
                        p->updateHint();
                        p->updateBalance(bal);
                        p->status->setText("Linked: " + QString::fromStdString(wallet.size() > 14 ? wallet.substr(0, 8) + "…" + wallet.substr(wallet.size() - 6) : wallet));
                        int idx = p->addMessage("assistant", "", false);
                        p->renderFinal(idx, "CoCo account linked ✓ — BATCH mode is ready.", "");
                        emit selfQ->logMessage("Chat: linked CoCo account " + QString::fromStdString(wallet));
                    }, Qt::QueuedConnection);
                    return;
                }
                if (st == "expired" || st == "consumed") {
                    QMetaObject::invokeMethod(selfQ.data(), [selfQ]() { if (selfQ) selfQ->d->status->setText("Link code expired — click Link CoCo account again."); }, Qt::QueuedConnection);
                    return;
                }
            }
        });
    }

    // ── send / stop ──
    void send() {
        if (running.load()) return;
        QString content = input->toPlainText().trimmed();
        if (content.isEmpty()) return;
        input->clear();
        history.push_back({"user", content.toStdString()});
        int uidx = addMessage("user", content, false);
        if (modeStr() == "tracker") sendTracker(content);
        else sendLocal(content);
    }

    void sendLocal(const QString& content) {
        auto models = manager->installedModels();
        if (models.empty()) {
            int idx = addMessage("assistant", "", false);
            renderFinal(idx, "No local model installed. Open the **Models & OCR** tab to download Qwen3.5-0.8B (563 MB) or import a GGUF, or switch Mode to BATCH → tracker workers.", "");
            history.pop_back();
            return;
        }
        bd::InstalledModel model = models.front();
        for (const auto& m : models) if (m.id.find("qwen3.5-0.8b") != std::string::npos) { model = m; break; }
        std::string backend = resolveLocalBackend(cfg, info);
        int threads = cfg.threads > 0 ? cfg.threads : std::max(2, std::min(8, info.cores - 1));
        int gpuLayers = backend == "cpu" ? 0 : std::max(1, cfg.gpuLayers);
        std::string sysPrompt = cfg.chatSystemPrompt.empty() ? bd::defaultChatSystemPrompt() : cfg.chatSystemPrompt;
        std::vector<std::pair<std::string, std::string>> hist(history.begin(), history.end());
        if (!hist.empty()) hist.pop_back(); // new user message added separately
        auto msgs = bd::buildChatHistory(sysPrompt, hist, content.toStdString());
        std::vector<coco::QwenChatMessage> qmsgs;
        for (const auto& m : msgs) qmsgs.push_back({m.first, m.second});
        coco::QwenChatOptions opts;
        opts.maxTokens = std::max(1, std::min(cfg.chatMaxTokens, 1024));
        opts.temperature = (float)std::max(0.0, std::min(cfg.chatTemperature, 2.0));
        opts.topP = 0.9f;
        if (genThread.joinable()) genThread.join();
        running.store(true);
        cancelFlag.store(false);
        stopRequested.store(false);
        updateButtons();
        pendingIdx = addMessage("assistant", "Loading local model…", true);
        streamBuf.clear();
        QPointer<ChatTab> selfQ(q);
        std::string modelPath = model.path;
        genThread = std::thread([this, selfQ, qmsgs, opts, modelPath, backend, threads, gpuLayers]() {
            auto post = [selfQ](std::function<void()> fn) {
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, fn]() { if (selfQ) fn(); }, Qt::QueuedConnection);
            };
            if (!(coco::qwenLoaded() && localLoaded && localPath == modelPath && localBackend == backend && localGpuLayers == gpuLayers)) {
                post([selfQ]() { if (selfQ) selfQ->d->setPendingText(selfQ->d->pendingIdx, "Loading local model…"); });
                auto lr = coco::qwenLoadEx(modelPath, "", 4096, threads, 512, gpuLayers, backend);
                if (!lr.ok) {
                    std::string e = "Local model failed to load: " + lr.error;
                    post([selfQ, e]() { if (selfQ) selfQ->d->finishLocal(QString(), false, QString::fromStdString(e)); });
                    return;
                }
                localLoaded = true; localPath = modelPath; localBackend = backend; localGpuLayers = gpuLayers;
            }
            post([selfQ, backend]() { if (selfQ) selfQ->d->setPendingText(selfQ->d->pendingIdx, "Generating on " + QString::fromStdString(backend) + "…"); });
            coco::QwenTokenCallback cb = [this, &post, selfQ](const std::string& delta) -> bool {
                if (cancelFlag.load()) return false;
                std::string d = delta;
                post([selfQ, d]() { if (selfQ) selfQ->d->onLocalToken(QString::fromStdString(d)); });
                return !cancelFlag.load();
            };
            auto res = coco::qwenChat(qmsgs, opts, cb);
            std::string stats = res.statsJson;
            std::string err = res.ok ? "" : res.error;
            bool cancelled = res.cancelled;
            post([selfQ, stats, err, cancelled]() {
                if (selfQ) selfQ->d->finishLocal(QString::fromStdString(stats), cancelled, QString::fromStdString(err));
            });
        });
    }
    void onLocalToken(const QString& delta) {
        streamBuf += delta.toStdString();
        if (pendingIdx >= 0 && pendingIdx < (int)msgs.size()) {
            msgs[pendingIdx].content->setText(QString::fromStdString(streamBuf));
            scrollDown();
        }
    }
    void finishLocal(const QString& statsJson, bool cancelled, const QString& error) {
        int idx = pendingIdx;
        running.store(false);
        updateButtons();
        if (idx < 0 || idx >= (int)msgs.size()) { history.pop_back(); return; }
        if (!error.isEmpty()) {
            renderFinal(idx, "", "");
            msgs[idx].content->setVisible(true);
            msgs[idx].content->setTextFormat(Qt::PlainText);
            msgs[idx].content->setText(error);
            history.pop_back();
            emit q->logMessage("Chat (local): " + error);
            return;
        }
        QString raw = QString::fromStdString(streamBuf);
        QString meta = "local · " + QString::fromStdString(resolveLocalBackend(cfg, info));
        json st = json::parse(statsJson.toStdString(), nullptr, false);
        if (st.is_object()) {
            if (st.value("generated_tokens", 0) > 0)
                meta += QString(" · %1 tok · %2 tok/s").arg(st.value("generated_tokens", 0)).arg(st.value("tokens_per_sec", 0.0), 0, 'f', 1);
            if (cancelled) meta += " · stopped";
        }
        renderFinal(idx, raw, meta);
        if (!raw.trimmed().isEmpty()) history.push_back({"assistant", raw.toStdString()});
        saveHistory();
        pendingIdx = -1;
        streamBuf.clear();
    }

    void sendTracker(const QString& content) {
        auto headers = authHeaders(cfg);
        if (headers.empty()) {
            int idx = addMessage("assistant", "", false);
            renderFinal(idx, "BATCH mode needs a linked CoCo account (click **Link CoCo account**) or a company token in Settings. Local mode is free.", "");
            history.pop_back();
            return;
        }
        if (trackerThread.joinable()) trackerThread.join();
        running.store(true);
        stopRequested.store(false);
        updateButtons();
        pendingIdx = addMessage("assistant", "Dispatching paid turn to tracker workers…", true);
        activeTrackerMid.clear();
        bd::AppConfig cfgCopy = cfg;
        std::string convId = trackerConvId;
        bool companyMode = cfgCopy.accountToken.empty();
        QPointer<ChatTab> selfQ(q);
        trackerThread = std::thread([this, selfQ, cfgCopy, headers, content, convId, companyMode]() {
            bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
            json body = {{"content", content.toStdString()}, {"max_tokens", cfgCopy.chatMaxTokens}, {"temperature", cfgCopy.chatTemperature}};
            if (companyMode) body["company_slug"] = cfgCopy.companySlug;
            std::string path = convId.empty() ? "/api/chat/turns" : "/api/chat/conversations/" + convId + "/turns";
            auto r = api.request("POST", path, body.dump(), headers);
            json j = json::parse(r.body, nullptr, false);
            if (!r.ok() || !j.is_object()) {
                bool pay = r.status == 402;
                QString msg;
                if (pay) {
                    double need = j.contains("needed") ? j.value("needed", 0.0) : 0.0;
                    double have = j.contains("balance") ? j.value("balance", 0.0) : 0.0;
                    msg = QString("Insufficient BATCH credit — need ◈ %1, balance ◈ %2. Click Top up to add BATCH.").arg(need, 0, 'f', 2).arg(have, 0, 'f', 2);
                } else {
                    std::string d = r.error.empty() ? (j.contains("detail") ? (j["detail"].is_string() ? j["detail"].get<std::string>() : j["detail"].dump()) : "") : r.error;
                    msg = QString("Tracker error (HTTP %1): %2").arg(r.status).arg(QString::fromStdString(d));
                }
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, msg, pay]() { if (selfQ) selfQ->d->failTrackerPending(msg, pay); }, Qt::QueuedConnection);
                return;
            }
            std::string conv = j.value("conversation_id", "");
            std::string mid = j.contains("assistant_message") ? j["assistant_message"].value("id", "") : "";
            double price = j.value("price_batch", 0.0);
            double bal = j.value("balance", 0.0);
            if (mid.empty()) {
                QMetaObject::invokeMethod(selfQ.data(), [selfQ]() { if (selfQ) selfQ->d->failTrackerPending("Tracker returned no message id", false); }, Qt::QueuedConnection);
                return;
            }
            QMetaObject::invokeMethod(selfQ.data(), [selfQ, conv, mid, price, bal]() {
                if (!selfQ) return;
                auto* p = selfQ->d.get();
                if (!conv.empty()) p->trackerConvId = conv;
                p->activeTrackerMid = QString::fromStdString(mid);
                p->updateBalance(bal);
                if (p->pendingIdx >= 0 && p->pendingIdx < (int)p->msgs.size())
                    p->msgs[p->pendingIdx].meta->setText(QString("pending · ◈ %1 BATCH").arg(price, 0, 'f', 2));
                p->saveHistory();
            }, Qt::QueuedConnection);
            int failures = 0;
            while (!shutdown_.load()) {
                auto tr = api.request("GET", "/api/chat/turns/" + mid + "?wait=15", "", headers);
                json tj = json::parse(tr.body, nullptr, false);
                if (!tr.ok() || !tj.is_object()) {
                    if (++failures >= 3) {
                        QMetaObject::invokeMethod(selfQ.data(), [selfQ]() { if (selfQ) selfQ->d->failTrackerPending("Lost connection to tracker while waiting for the turn", false); }, Qt::QueuedConnection);
                        return;
                    }
                    std::this_thread::sleep_for(std::chrono::seconds(2));
                    continue;
                }
                failures = 0;
                std::string st = tj.value("status", "pending");
                if (st == "pending") {
                    if (stopRequested.load()) {
                        api.request("POST", "/api/chat/turns/" + mid + "/cancel", "{}", headers);
                        stopRequested.store(false);
                    }
                    continue;
                }
                std::string tjDump = tj.dump();
                QMetaObject::invokeMethod(selfQ.data(), [selfQ, tjDump, bal]() {
                    if (!selfQ) return;
                    auto* p = selfQ->d.get();
                    p->finishTracker(json::parse(tjDump), bal);
                }, Qt::QueuedConnection);
                return;
            }
        });
    }
    void failTrackerPending(const QString& msg, bool pay) {
        int idx = pendingIdx;
        running.store(false);
        updateButtons();
        pendingIdx = -1;
        if (idx >= 0 && idx < (int)msgs.size()) {
            renderFinal(idx, "", "");
            msgs[idx].content->setVisible(true);
            msgs[idx].content->setTextFormat(Qt::PlainText);
            msgs[idx].content->setText(msg);
        }
        if (!history.empty() && history.back().first == "user") history.pop_back();
        emit q->logMessage("Chat (tracker): " + msg);
        if (pay) showTopup();
    }
    void finishTracker(const json& m, double balanceAfter) {
        int idx = pendingIdx;
        running.store(false);
        updateButtons();
        pendingIdx = -1;
        activeTrackerMid.clear();
        updateBalance(balanceAfter);
        if (idx < 0 || idx >= (int)msgs.size()) return;
        std::string st = m.value("status", "done");
        std::string content = m.value("content", "");
        std::string err = m.value("error", "");
        double price = m.value("price_batch", 0.0);
        bool refunded = m.value("refunded", false);
        if (st == "done") {
            QString meta = "tracker";
            if (m.contains("backend") && !m.value("backend", "").empty()) meta += " · " + QString::fromStdString(m.value("backend", ""));
            if (m.contains("stats") && m["stats"].is_object()) {
                const auto& s = m["stats"];
                if (s.value("generated_tokens", 0) > 0)
                    meta += QString(" · %1 tok · %2 tok/s").arg(s.value("generated_tokens", 0)).arg(s.value("tokens_per_sec", 0.0), 0, 'f', 1);
            }
            if (price > 0) meta += QString(" · ◈ %1 BATCH").arg(price, 0, 'f', 2);
            renderFinal(idx, QString::fromStdString(content), meta);
            history.push_back({"assistant", content});
            saveHistory();
        } else {
            QString msg = st == "cancelled" ? "Cancelled — BATCH refunded." : ("Turn failed: " + QString::fromStdString(err.empty() ? "no worker completed it" : err));
            if (refunded && st != "cancelled") msg += " (BATCH refunded)";
            renderFinal(idx, "", "");
            msgs[idx].content->setVisible(true);
            msgs[idx].content->setTextFormat(Qt::PlainText);
            msgs[idx].content->setText(msg);
            if (st != "cancelled" && !history.empty() && history.back().first == "user") history.pop_back();
        }
    }

    void stop() {
        if (!running.load()) return;
        stopBtn->setEnabled(false);
        stopBtn->setText("Stopping…");
        if (modeStr() == "local") {
            cancelFlag.store(true);
        } else {
            stopRequested.store(true);
            QString mid = activeTrackerMid;
            if (!mid.isEmpty()) {
                bd::AppConfig cfgCopy = cfg;
                auto headers = authHeaders(cfgCopy);
                QPointer<ChatTab> selfQ(q);
                std::thread([cfgCopy, headers, mid, selfQ]() {
                    bd::ApiClient api(cfgCopy.trackerUrl, cfgCopy.fallbackUrl);
                    api.request("POST", "/api/chat/turns/" + mid.toStdString() + "/cancel", "{}", headers);
                }).detach();
            }
        }
        QTimer::singleShot(1500, q, [this]() { if (!running.load()) stopBtn->setText("Stop"); });
    }
    void newChat() {
        if (running.load()) return;
        history.clear();
        trackerConvId.clear();
        planCardsReset();
        for (auto& m : msgs) if (m.row) { m.row->deleteLater(); }
        msgs.clear();
        pendingIdx = -1;
        saveHistory();
        scrollDown();
    }
    void planCardsReset() { plans.clear(); }
};

// ChatTab public wrapper

ChatTab::ChatTab(bd::ModelManager* manager, const bd::AppConfig& cfg,
                 std::function<void(const bd::AppConfig&)> onConfigChanged, QWidget* parent)
    : QWidget(parent), d(new Private) {
    d->q = this;
    d->manager = manager;
    d->onConfigChanged = std::move(onConfigChanged);
    d->cfg = cfg;
    d->info = bd::detectDeviceInfo();
    d->build();
    d->loadHistory();
    // Enter sends, Shift+Enter newline
    connect(this, &QObject::objectNameChanged, this, []() {});
    if (cfg.chatMode == "tracker") d->refreshMe();
}

ChatTab::~ChatTab() {
    if (!d) return;
    d->shutdown_.store(true);
    d->cancelFlag.store(true);
    d->linkCancel.store(true);
    d->stopRequested.store(true);
    if (d->genThread.joinable()) d->genThread.join();
    if (d->linkThread.joinable()) d->linkThread.join();
    if (d->trackerThread.joinable()) d->trackerThread.join();
}

void ChatTab::setConfig(const bd::AppConfig& cfg) {
    if (!d) return;
    d->cfg = cfg;
    d->syncModeCombo();
    d->updateHint();
    if (d->modeStr() == "tracker") d->refreshMe();
}

bool ChatTab::eventFilter(QObject* watched, QEvent* event) {
    if (d && watched == d->input && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) && !(ke->modifiers() & Qt::ShiftModifier)) {
            d->send();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}
