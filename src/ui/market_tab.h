#pragma once
#include <QWidget>
#include <nlohmann/json.hpp>
#include <functional>

class QListWidget;
class QLabel;
class QLineEdit;
class QComboBox;
class QPushButton;

// BatchBay: joinable projects/pools marketplace, private-project invite code
// redemption and the worker cart/queue (synced with /api/worker/queue).
class MarketTab : public QWidget {
    Q_OBJECT
public:
    explicit MarketTab(QWidget* parent = nullptr);
    void refresh();
signals:
    void logMessage(QString line);
private:
    void refreshUi(const nlohmann::json& bundle, const std::string& err);
    QListWidget* projects_ = nullptr;
    QListWidget* queue_ = nullptr;
    QComboBox* pools_ = nullptr;
    QComboBox* categories_ = nullptr;
    QLineEdit* invite_ = nullptr;
    QLabel* status_ = nullptr;
    QPushButton* addBtn_ = nullptr;
    QPushButton* leaveBtn_ = nullptr;
    QListWidget* pending_ = nullptr;
    nlohmann::json queueData_;
};
