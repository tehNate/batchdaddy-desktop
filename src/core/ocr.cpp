#include "core/ocr.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QPdfDocument>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <algorithm>
#include <cstdlib>
static QString findTesseract(const std::string& forced) {
    if (!forced.empty() && QFileInfo::exists(QString::fromStdString(forced))) return QString::fromStdString(forced);
    const char* env = std::getenv("TESSERACT_BIN");
    if (env && *env && QFileInfo::exists(env)) return QString::fromUtf8(env);
    QString appDir = QCoreApplication::applicationDirPath();
    QStringList cands = {
        appDir + "/tesseract/tesseract.exe", appDir + "/tesseract.exe",
        appDir + "/tesseract/tesseract", appDir + "/tesseract"
    };
    for (const auto& c : cands) if (QFileInfo::exists(c)) return c;
    return QStandardPaths::findExecutable("tesseract");
}
static QString findTessdata(const std::string& forced) {
    if (!forced.empty() && QFileInfo::exists(QString::fromStdString(forced) + "/eng.traineddata")) return QString::fromStdString(forced);
    const char* env = std::getenv("TESSDATA_PREFIX");
    if (env && *env) {
        QString e = QString::fromUtf8(env);
        if (QFileInfo::exists(e + "/eng.traineddata")) return e;
        if (QFileInfo::exists(e + "/tessdata/eng.traineddata")) return e + "/tessdata";
    }
    QString appDir = QCoreApplication::applicationDirPath();
    QStringList cands = {appDir + "/tessdata", appDir + "/tesseract/tessdata",
                         "/usr/share/tesseract-ocr/5/tessdata", "/usr/share/tesseract-ocr/4.00/tessdata",
                         "/usr/share/tessdata"};
    for (const auto& c : cands) if (QFileInfo::exists(c + "/eng.traineddata")) return c;
    return "";
}
std::string tesseractVersion(const std::string& forcedBin) {
    QString bin = findTesseract(forcedBin);
    if (bin.isEmpty()) return "";
    QProcess p;
    p.start(bin, {"--version"});
    if (!p.waitForFinished(5000)) return "";
    QString out = QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError()).trimmed();
    return out.section('\n', 0, 0).toStdString();
}
static bool runTesseractOnImage(const QImage& img, const OcrOptions& opts, const QString& tmpDir,
                                std::string& text, std::string& error) {
    QString bin = findTesseract(opts.tesseractBin);
    if (bin.isEmpty()) { error = "tesseract executable not found (install tesseract or bundle it next to the app)"; return false; }
    QString tessdata = findTessdata(opts.tessdataDir);
    if (tessdata.isEmpty()) { error = "tessdata/eng.traineddata not found"; return false; }
    static int seq = 0;
    QString path = tmpDir + QString("/page-%1.png").arg(++seq);
    if (!img.save(path, "PNG")) { error = "failed to write page image"; return false; }
    QProcess proc;
    QStringList args = {path, "stdout", "-l", QString::fromStdString(opts.language),
                        "--tessdata-dir", tessdata, "--psm", "6"};
    proc.start(bin, args);
    if (!proc.waitForStarted(5000)) { error = "failed to start tesseract"; return false; }
    if (!proc.waitForFinished(120000)) { proc.kill(); error = "tesseract timed out"; return false; }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        error = "tesseract failed: " + proc.readAllStandardError().toStdString().substr(0, 200);
        return false;
    }
    text = proc.readAllStandardOutput().toStdString();
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    while (!text.empty() && (text.front() == '\n' || text.front() == '\r' || text.front() == ' ')) text.erase(text.begin());
    QFile::remove(path);
    return true;
}
bool ocrDocument(const std::string& bytes, const std::string& mime, int pageStart, int pageEnd,
                 const OcrOptions& opts, std::vector<OcrPage>& pages, std::string& error) {
    pages.clear();
    if (bytes.empty()) { error = "empty input"; return false; }
    QTemporaryDir tempDir;
    if (!tempDir.isValid()) { error = "temporary directory unavailable"; return false; }
    bool isPdf = mime.find("pdf") != std::string::npos || (bytes.size() >= 5 && bytes.compare(0, 5, "%PDF-") == 0);
    if (isPdf) {
        QString pdfPath = tempDir.path() + "/input.pdf";
        QFile f(pdfPath);
        if (!f.open(QIODevice::WriteOnly)) { error = "cannot write temp PDF"; return false; }
        f.write(bytes.data(), (qint64)bytes.size());
        f.close();
        QPdfDocument doc;
        auto err = doc.load(pdfPath);
        if (err != QPdfDocument::Error::None || doc.status() != QPdfDocument::Status::Ready) {
            error = "failed to load PDF (QTpdf error " + std::to_string((int)err) + ")"; return false;
        }
        int count = doc.pageCount();
        if (pageStart < 0 || pageEnd > count || pageStart >= pageEnd) {
            error = "invalid page range " + std::to_string(pageStart) + ".." + std::to_string(pageEnd) + " for " + std::to_string(count) + " pages"; return false;
        }
        for (int i = pageStart; i < pageEnd; ++i) {
            QSizeF pt = doc.pagePointSize(i);
            double w = std::max(1.0, pt.width()), h = std::max(1.0, pt.height());
            double scale = std::min(4.0, (double)opts.maxDim / std::max(w, h));
            QSize sz(std::max(1, (int)(w * scale)), std::max(1, (int)(h * scale)));
            QElapsedTimer timer; timer.start();
            QImage img = doc.render(i, sz);
            if (img.isNull()) { error = "failed to render page " + std::to_string(i); return false; }
            std::string text;
            if (!runTesseractOnImage(img, opts, tempDir.path(), text, error)) return false;
            OcrPage p; p.page = i; p.text = text; p.latency_ms = (double)timer.elapsed(); p.width = img.width(); p.height = img.height();
            pages.push_back(p);
        }
        return true;
    }
    QImage img = QImage::fromData((const uchar*)bytes.data(), (int)bytes.size());
    if (img.isNull()) { error = "unsupported or corrupt image"; return false; }
    if (img.width() > opts.maxDim || img.height() > opts.maxDim) {
        img = img.scaled(opts.maxDim, opts.maxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QElapsedTimer timer; timer.start();
    std::string text;
    if (!runTesseractOnImage(img, opts, tempDir.path(), text, error)) return false;
    OcrPage p; p.page = pageStart; p.text = text; p.latency_ms = (double)timer.elapsed(); p.width = img.width(); p.height = img.height();
    pages.push_back(p);
    return true;
}
