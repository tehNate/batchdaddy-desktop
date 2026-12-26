#include "core/crypto.h"
#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
namespace bd {
static std::string hex(const QByteArray& b) { return b.toHex().toStdString(); }
std::string sha256Hex(const std::string& data) {
    QByteArray ba = QByteArray::fromRawData(data.data(), (int)data.size());
    return hex(QCryptographicHash::hash(ba, QCryptographicHash::Sha256));
}
std::string sha256File(const std::string& path, bool* ok) {
    QFile f(QString::fromStdString(path));
    if (!f.open(QIODevice::ReadOnly)) { if (ok) *ok = false; return ""; }
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) { if (ok) *ok = false; return ""; }
    if (ok) *ok = true;
    return hex(h.result());
}
std::string base64Encode(const std::string& data) {
    QByteArray ba = QByteArray::fromRawData(data.data(), (int)data.size());
    return ba.toBase64().toStdString();
}
std::string base64Decode(const std::string& data) {
    QByteArray out = QByteArray::fromBase64(QByteArray::fromStdString(data));
    return std::string(out.constData(), (size_t)out.size());
}
}
