#include "ui/main_window.h"
#include "core/device_info.h"
#include <QApplication>
#include <QPalette>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("CoCo");
    QApplication::setApplicationName("BatchDaddyDesktop");
    app.setStyle("Fusion");
    QPalette p = app.palette();
    p.setColor(QPalette::Window, QColor(13, 17, 23));
    p.setColor(QPalette::WindowText, QColor(230, 237, 243));
    p.setColor(QPalette::Base, QColor(22, 27, 34));
    p.setColor(QPalette::AlternateBase, QColor(28, 33, 40));
    p.setColor(QPalette::Text, QColor(230, 237, 243));
    p.setColor(QPalette::Button, QColor(33, 38, 45));
    p.setColor(QPalette::ButtonText, QColor(230, 237, 243));
    p.setColor(QPalette::Highlight, QColor(245, 197, 24));
    p.setColor(QPalette::HighlightedText, QColor(0, 0, 0));
    app.setPalette(p);
    MainWindow w;
    w.show();
    return app.exec();
}
