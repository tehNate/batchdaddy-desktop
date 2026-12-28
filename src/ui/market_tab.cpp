#include "ui/market_tab.h"
#include "core/api_client.h"
#include "core/config.h"
#include <QComboBox>
#include <QDesktopServices>
#include <QUrl>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QThread>
#include <QVBoxLayout>
#include <thread>

using json = nlohmann::json;

namespace {
std::vector<std::string> workerHeaders(const bd::AppConfig& cfg) {
    std::vector<std::string> h;
    if (!cfg.workerId.empty() && !cfg.apiToken.empty()) {
        h.push_back("X-Worker-Id: " + cfg.workerId);
        h.push_back("X-Worker-Token: " + cfg.apiToken);
    }
    return h;
}
std::string detailOf(const bd::ApiResponse& r) {
    json j = json::parse(r.body, nullptr, false);
    if (j.is_object()) {
        if (j.contains("detail")) {
            if (j["detail"].is_string()) return j["detail"].get<std::string>();
            return j["detail"].dump();
        }
        if (j.contains("error")) return j.value("error", "");
    }
    if (!r.error.empty()) return r.error;
    return "HTTP " + std::to_string(r.status);
}
QString projectLine(const json& p, bool inQueue) {
    std::string vis = p.value("visibility", "private");
    std::string title = p.value("title", "Project");
    std::string pool = p.value("pool_name", p.value("pool_slug", ""));
    double reward = p.value("reward_per_task", 0.0);
    int done = p.value("tasks_done", 0), total = p.value("tasks_total", 0), open = p.value("tasks_open", 0);
    std::string policy = p.value("join_policy", "");
    std::string cat = p.value("category", "");
    std::string autoMode = p.value("automation_mode", "one_shot");
    QString joined = p.value("joined", false) ? "[joined]" : "";
    return QString("%1%2 [%3 · %4] %5 — %6 · %7/task · %8/%9 done (%10 open) · %11")
        .arg(inQueue ? "★ " : "", QString::fromStdString(vis).toUpper(),
             QString::fromStdString(cat), QString::fromStdString(autoMode))
        .arg(QString::fromStdString(title), QString::fromStdString(pool))
        .arg(reward, 0, 'f', 2).arg(done).arg(total).arg(open)
        .arg(QString("%1 %2").arg(QString::fromStdString(policy), joined));
}
}

MarketTab::MarketTab(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    auto* intro = new QLabel("Browse joinable projects, redeem private-project invite codes, and manage your cart/queue. "
                             "Tasks from queued projects are claimed first. Private projects are unlisted — only invite codes work.");
    intro->setWordWrap(true);
    root->addWidget(intro);

    auto* tools = new QHBoxLayout;
    auto* refreshBtn = new QPushButton("Refresh marketplace");
    connect(refreshBtn, &QPushButton::clicked, this, &MarketTab::refresh);
    invite_ = new QLineEdit;
    invite_->setPlaceholderText("Invite code (BD-XXXX-XXXX) for a private project");
    auto* redeemBtn = new QPushButton("Redeem invite code → cart");
    auto* joinPoolBtn = new QPushButton("Join selected pool");
    pools_ = new QComboBox;
    pools_->setMinimumWidth(240);
    tools->addWidget(refreshBtn);
    tools->addWidget(invite_, 1);
    tools->addWidget(redeemBtn);
    root->addLayout(tools);

    auto* poolRow = new QHBoxLayout;
    poolRow->addWidget(new QLabel("Company pools:"));
    poolRow->addWidget(pools_, 1);
    poolRow->addWidget(joinPoolBtn);
    poolRow->addWidget(new QLabel("Job type:"));
    categories_ = new QComboBox;
    categories_->addItem("All job types", "");
    poolRow->addWidget(categories_);
    auto* profileBtn = new QPushButton("My profile ↗");
    connect(profileBtn, &QPushButton::clicked, this, []() {
        bd::AppConfig cfg = bd::loadConfig();
        QDesktopServices::openUrl(QUrl(QString::fromStdString(cfg.fallbackUrl.empty() ? cfg.trackerUrl : cfg.fallbackUrl) + "/profile"));
    });
    poolRow->addWidget(profileBtn);
    root->addLayout(poolRow);

    auto* lists = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    left->addWidget(new QLabel("Marketplace projects (public / pool)"));
    projects_ = new QListWidget;
    projects_->setWordWrap(true);
    left->addWidget(projects_, 1);
    auto* projBtns = new QHBoxLayout;
    addBtn_ = new QPushButton("Add selected to cart / join");
    leaveBtn_ = new QPushButton("Leave selected project");
    projBtns->addWidget(addBtn_);
    projBtns->addWidget(leaveBtn_);
    projBtns->addStretch();
    left->addLayout(projBtns);
    lists->addLayout(left, 3);

    auto* right = new QVBoxLayout;
    right->addWidget(new QLabel("Your cart / queue (claimed first, in order)"));
    queue_ = new QListWidget;
    queue_->setWordWrap(true);
    right->addWidget(queue_, 1);
    auto* qBtns = new QHBoxLayout;
    auto* upBtn = new QPushButton("↑ Up");
    auto* downBtn = new QPushButton("↓ Down");
    auto* removeBtn = new QPushButton("Remove from cart");
    auto* leaveBtn2 = new QPushButton("Leave project");
    qBtns->addWidget(upBtn);
    qBtns->addWidget(downBtn);
    qBtns->addWidget(removeBtn);
    qBtns->addWidget(leaveBtn2);
    qBtns->addStretch();
    right->addLayout(qBtns);
    right->addWidget(new QLabel("Pending join requests"));
    pending_ = new QListWidget;
    pending_->setMaximumHeight(90);
    right->addWidget(pending_);
    lists->addLayout(right, 2);
    root->addLayout(lists, 1);

    status_ = new QLabel;
    status_->setWordWrap(true);
    status_->setStyleSheet("color:#8b949e;");
    root->addWidget(status_);

    auto call = [this](std::function<json(bd::ApiClient&, const bd::AppConfig&, std::string&)> work,
                       std::function<void(json, std::string)> done) {
        QPointer<MarketTab> self(this);
        bd::AppConfig cfg = bd::loadConfig();
        std::thread([self, cfg, work, done]() {
            bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
            std::string err;
            json out = work(api, cfg, err);
            QMetaObject::invokeMethod(self.data(), [self, out, err, done]() {
                if (self) done(out, err);
            }, Qt::QueuedConnection);
        }).detach();
    };

    auto addToCart = [this, call]() {
        auto* item = projects_->currentItem();
        if (!item) { status_->setText("Select a project first."); return; }
        std::string pid = item->data(Qt::UserRole).toString().toStdString();
        std::string code = invite_->text().trimmed().toStdString();
        call([pid, code](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            if (wh.empty()) { err = "Start the worker once so it registers a worker identity (needed to join/pull tasks)."; return json(); }
            json body = {{"project_id", pid}};
            if (!code.empty()) body["invite_code"] = code;
            auto r = api.request("POST", "/api/worker/queue", body.dump(), wh);
            json j = json::parse(r.body, nullptr, false);
            if (r.status == 202 && j.is_object()) { j["_pending"] = true; return j; }
            if (!r.ok()) { err = detailOf(r); return json(); }
            return j;
        }, [this](json j, std::string err) {
            if (!err.empty()) { status_->setText("Add to cart: " + QString::fromStdString(err)); emit logMessage("Market: " + QString::fromStdString(err)); return; }
            if (j.value("_pending", false)) status_->setText("Join request submitted — waiting for owner approval.");
            else { status_->setText("Added to cart."); invite_->clear(); }
            refresh();
        });
    };
    connect(addBtn_, &QPushButton::clicked, this, addToCart);

    auto redeem = [this, call]() {
        std::string code = invite_->text().trimmed().toStdString();
        if (code.empty()) { status_->setText("Enter an invite code first."); return; }
        call([code](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            if (wh.empty()) { err = "Start the worker once so it registers a worker identity (needed to redeem invites)."; return json(); }
            auto r = api.request("POST", "/api/market/invites/redeem", json({{"code", code}}).dump(), wh);
            if (!r.ok()) { err = detailOf(r); return json(); }
            return json::parse(r.body, nullptr, false);
        }, [this](json j, std::string err) {
            if (!err.empty()) { status_->setText("Invite: " + QString::fromStdString(err)); emit logMessage("Market invite: " + QString::fromStdString(err)); return; }
            status_->setText(QString("Joined private project '%1' and added it to your cart.")
                                 .arg(QString::fromStdString(j.value("project", json::object()).value("title", "project"))));
            invite_->clear();
            refresh();
        });
    };
    connect(redeemBtn, &QPushButton::clicked, this, redeem);

    auto leave = [this, call](std::string pid) {
        if (pid.empty()) { status_->setText("Select a project first."); return; }
        call([pid](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            auto r = api.request("DELETE", "/api/market/projects/" + pid + "/join", "", wh);
            if (!r.ok()) { err = detailOf(r); }
            return json();
        }, [this](json, std::string err) {
            status_->setText(err.empty() ? "Left project." : "Leave: " + QString::fromStdString(err));
            refresh();
        });
    };
    connect(leaveBtn_, &QPushButton::clicked, this, [this, leave]() {
        auto* item = projects_->currentItem();
        if (item) leave(item->data(Qt::UserRole).toString().toStdString());
    });
    connect(leaveBtn2, &QPushButton::clicked, this, [this, leave]() {
        auto* item = queue_->currentItem();
        if (!item) return;
        std::string pid = item->data(Qt::UserRole).toString().toStdString();
        if (!pid.empty() && pid.rfind("pending:", 0) != 0) leave(pid);
    });

    auto reorder = [this, call](int delta) {
        int row = queue_->currentRow();
        QStringList ids;
        for (int i = 0; i < queue_->count(); ++i) {
            QString id = queue_->item(i)->data(Qt::UserRole).toString();
            if (!id.isEmpty() && !id.startsWith("pending:")) ids << id;
        }
        if (row < 0 || row >= queue_->count()) return;
        int a = ids.indexOf(queue_->item(row)->data(Qt::UserRole).toString());
        int b = a + delta;
        if (a < 0 || b < 0 || b >= ids.size()) return;
        ids.swapItemsAt(a, b);
        json arr = json::array();
        for (const auto& id : ids) arr.push_back(id.toStdString());
        call([arr](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            auto r = api.request("PUT", "/api/worker/queue", json({{"project_ids", arr}}).dump(), wh);
            if (!r.ok()) err = detailOf(r);
            return json();
        }, [this](json, std::string err) {
            if (!err.empty()) status_->setText("Reorder: " + QString::fromStdString(err));
            refresh();
        });
    };
    connect(upBtn, &QPushButton::clicked, this, [reorder]() { reorder(-1); });
    connect(downBtn, &QPushButton::clicked, this, [reorder]() { reorder(1); });

    connect(removeBtn, &QPushButton::clicked, this, [this, call]() {
        auto* item = queue_->currentItem();
        if (!item) return;
        std::string pid = item->data(Qt::UserRole).toString().toStdString();
        if (pid.empty() || pid.rfind("pending:", 0) == 0) return;
        call([pid](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            auto r = api.request("DELETE", "/api/worker/queue/" + pid, "", wh);
            if (!r.ok()) err = detailOf(r);
            return json();
        }, [this](json, std::string err) {
            if (!err.empty()) status_->setText("Remove: " + QString::fromStdString(err));
            refresh();
        });
    });

    connect(joinPoolBtn, &QPushButton::clicked, this, [this, call]() {
        std::string slug = pools_->currentData().toString().toStdString();
        if (slug.empty()) return;
        call([slug](bd::ApiClient& api, const bd::AppConfig& cfg, std::string& err) {
            auto wh = workerHeaders(cfg);
            if (wh.empty()) { err = "Start the worker once first."; return json(); }
            if (cfg.payoutAddress.empty()) { err = "Set your SS58 payout address in Settings first."; return json(); }
            json body = {{"worker_id", cfg.workerId}, {"token", cfg.apiToken}, {"payout_address", cfg.payoutAddress}};
            auto r = api.request("POST", "/api/companies/" + slug + "/join", body.dump());
            if (!r.ok()) { err = detailOf(r); return json(); }
            return json::parse(r.body, nullptr, false);
        }, [this, slug](json, std::string err) {
            status_->setText(err.empty() ? "Joined pool " + QString::fromStdString(slug) + "." : "Join pool: " + QString::fromStdString(err));
            refresh();
        });
    });

    connect(categories_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { refresh(); });
    refresh();
}

void MarketTab::refresh() {
    QPointer<MarketTab> self(this);
    bd::AppConfig cfg = bd::loadConfig();
    std::string cat = categories_ ? categories_->currentData().toString().toStdString() : "";
    std::thread([self, cfg, cat]() {
        bd::ApiClient api(cfg.trackerUrl, cfg.fallbackUrl);
        auto wh = workerHeaders(cfg);
        json bundle; std::string err;
        std::string path = "/api/market/projects?limit=100";
        if (!cat.empty()) path += "&category=" + cat;
        auto r = api.request("GET", path, "", wh);
        if (r.ok()) { auto j = json::parse(r.body, nullptr, false); bundle["projects"] = j.is_object() ? j.value("projects", json::array()) : json::array(); }
        else err = "Marketplace: " + detailOf(r);
        if (!wh.empty()) {
            auto q = api.request("GET", "/api/worker/queue", "", wh);
            if (q.ok()) bundle["queue"] = json::parse(q.body, nullptr, false);
            else bundle["queue_err"] = detailOf(q);
        } else {
            bundle["queue_err"] = "Start the worker once to register a worker identity (needed for the cart and private projects).";
        }
        auto p = api.request("GET", "/api/market/pools", "");
        if (p.ok()) { auto j = json::parse(p.body, nullptr, false); bundle["pools"] = j.is_object() ? j.value("pools", json::array()) : json::array(); }
        auto cr = api.request("GET", "/api/market/categories", "");
        if (cr.ok()) { auto j = json::parse(cr.body, nullptr, false); bundle["categories"] = j.is_object() ? j.value("categories", json::array()) : json::array(); }
        QMetaObject::invokeMethod(self.data(), [self, bundle, err]() {
            if (self) self->refreshUi(bundle, err);
        }, Qt::QueuedConnection);
    }).detach();
}

void MarketTab::refreshUi(const json& bundle, const std::string& err) {
    queueData_ = bundle.value("queue", json::object());
    QString selectedPool = pools_->currentData().toString();
    // projects
    QString keepProj;
    if (auto* cur = projects_->currentItem()) keepProj = cur->data(Qt::UserRole).toString();
    projects_->clear();
    std::map<std::string, bool> inQueue;
    if (queueData_.contains("queue") && queueData_["queue"].is_array())
        for (const auto& q : queueData_["queue"]) inQueue[q.value("id", "")] = true;
    if (bundle.contains("projects") && bundle["projects"].is_array()) {
        for (const auto& p : bundle["projects"]) {
            std::string id = p.value("id", "");
            auto* item = new QListWidgetItem(projectLine(p, inQueue.count(id) > 0));
            item->setData(Qt::UserRole, QString::fromStdString(id));
            item->setToolTip(QString::fromStdString(p.value("summary", "")));
            projects_->addItem(item);
            if (QString::fromStdString(id) == keepProj) projects_->setCurrentItem(item);
        }
    }
    if (projects_->count() == 0) projects_->addItem("No published projects yet — publish a project or redeem an invite code.");
    // queue
    queue_->clear();
    if (queueData_.contains("queue") && queueData_["queue"].is_array()) {
        int n = 0;
        for (const auto& q : queueData_["queue"]) {
            ++n;
            auto* item = new QListWidgetItem(QString("%1. %2").arg(n).arg(projectLine(q, true)));
            item->setData(Qt::UserRole, QString::fromStdString(q.value("id", "")));
            queue_->addItem(item);
        }
    }
    if (queue_->count() == 0) queue_->addItem("Your cart is empty — add a project from the marketplace or redeem an invite code.");
    // pending
    pending_->clear();
    if (queueData_.contains("pending") && queueData_["pending"].is_array()) {
        for (const auto& p : queueData_["pending"]) {
            auto* item = new QListWidgetItem(QString("⏳ %1 — pending owner approval (%2)")
                .arg(QString::fromStdString(p.value("title", p.value("project_id", ""))),
                     QString::fromStdString(p.value("created_at", ""))));
            item->setData(Qt::UserRole, QString::fromStdString("pending:" + p.value("project_id", "")));
            pending_->addItem(item);
        }
    }
    // categories
    if (bundle.contains("categories") && bundle["categories"].is_array()) {
        QString curCat = categories_->currentData().toString();
        categories_->blockSignals(true);
        categories_->clear();
        categories_->addItem("All job types", "");
        for (const auto& c : bundle["categories"])
            categories_->addItem(QString("%1 (%2)").arg(QString::fromStdString(c.value("label", "")), QString::fromStdString(c.value("slug", ""))),
                                 QString::fromStdString(c.value("slug", "")));
        int ci = categories_->findData(curCat);
        categories_->setCurrentIndex(ci >= 0 ? ci : 0);
        categories_->blockSignals(false);
    }
    // pools
    pools_->clear();
    if (bundle.contains("pools") && bundle["pools"].is_array()) {
        for (const auto& pl : bundle["pools"]) {
            QString text = QString("%1 (%2) — %3 workers · %4 projects · reward %5 %6/task")
                .arg(QString::fromStdString(pl.value("name", "")), QString::fromStdString(pl.value("slug", "")))
                .arg(pl.value("workers_active", 0)).arg(pl.value("open_projects", 0))
                .arg(pl.value("reward_task", 0.0), 0, 'f', 2).arg(QString::fromStdString(pl.value("coin_symbol", "BATCH")));
            pools_->addItem(text, QString::fromStdString(pl.value("slug", "")));
        }
        int idx = pools_->findData(selectedPool);
        if (idx >= 0) pools_->setCurrentIndex(idx);
    }
    QStringList msgs;
    if (!err.empty()) msgs << QString::fromStdString(err);
    if (bundle.contains("queue_err")) msgs << QString::fromStdString(bundle["queue_err"].get<std::string>());
    msgs << QString("Marketplace updated — %1 open project(s), %2 in cart.").arg(projects_->count()).arg(queueData_.value("queue", json::array()).size());
    status_->setText(msgs.join(" · "));
}
