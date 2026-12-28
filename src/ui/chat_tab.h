#pragma once
#include "core/config.h"
#include <QWidget>
#include <functional>
#include <memory>

namespace bd { class ModelManager; }

class ChatTab : public QWidget {
    Q_OBJECT
public:
    ChatTab(bd::ModelManager* manager, const bd::AppConfig& cfg,
            std::function<void(const bd::AppConfig&)> onConfigChanged, QWidget* parent = nullptr);
    ~ChatTab() override;
    void setConfig(const bd::AppConfig& cfg);
    bool eventFilter(QObject* watched, QEvent* event) override;
signals:
    void logMessage(QString line);
private:
    struct Private;
    std::unique_ptr<Private> d;
};
