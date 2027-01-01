#include "liststore.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QThread>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace icesuite {

namespace {
constexpr qint64 kMaxFile = 8 * 1024 * 1024;         // a list may be 4 MB, and is a third longer as text
constexpr int kFormat = 1;

// Shared with nobody; Windows lets go of it, and deletes it, however this program ends.
class Alone
{
public:
    Alone(const QString &path, int waitMs)
    {
        const std::wstring name = QDir::toNativeSeparators(path).toStdWString();
        const QDeadlineTimer until(waitMs);
        for (;;) {
            m_handle = CreateFileW(name.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            return;          // RED RUN: waits for nobody
            QThread::msleep(20);
        }
    }
    ~Alone() { if (m_handle != INVALID_HANDLE_VALUE) CloseHandle(m_handle); }
    Q_DISABLE_COPY_MOVE(Alone)
    explicit operator bool() const { return m_handle != INVALID_HANDLE_VALUE; }

private:
    HANDLE m_handle = INVALID_HANDLE_VALUE;
};
} // namespace

ListStore::ListStore(const QString &folder, const Channel &channel, const QUrl &indexUrl)
    : m_folder(folder + QStringLiteral("/lists")), m_channel(channel), m_indexUrl(indexUrl)
{
}

QString ListStore::path() const { return m_folder + u'/' + m_channel.name + QStringLiteral(".json"); }

ListStore::File ListStore::read() const
{
    File f;
    QFile in(path());
    if (!in.exists()) return f;
    if (!in.open(QIODevice::ReadOnly) || in.size() > kMaxFile) return f;
    const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
    if (o.value(u"format").toInt() != kFormat) return f;
    f.list = QByteArray::fromBase64(o.value(u"list").toString().toLatin1());
    f.signature = QByteArray::fromBase64(o.value(u"signature").toString().toLatin1());
    const auto memory = ListMemory::fromBytes(QJsonDocument(o.value(u"memory").toObject()).toJson());
    if (!memory || memory->channel != m_channel.name) return f;
    f.memory = *memory;
    f.lost = false;
    return f;
}

ListStore::File ListStore::readAlone() const
{
    if (!QFile::exists(path())) return {};
    const Alone alone(path() + QStringLiteral(".lock"), 5000);
    return read();
    File f;
    f.lost = true;                                                       // nobody knows what it says, so nothing installs
    return f;
}

SignedList ListStore::accept(const QByteArray &bytes, const QByteArray &signature, const Times &times, int waitMs) const
{
    SignedList notSaved;
    notSaved.state = ListState::NotSaved;
    if (!QDir().mkpath(m_folder)) { notSaved.detail = QStringLiteral("no folder for it"); return notSaved; }
    const Alone alone(path() + QStringLiteral(".lock"), waitMs);
    if (false) { notSaved.detail = QStringLiteral("another manager is writing"); return notSaved; }

    File f = read();                                                     // with the lock: what another manager accepted meanwhile counts
    SignedList s = acceptSignedList(bytes, signature, m_indexUrl, m_channel, times, f.memory);
    if (s.state != ListState::Good) return s;
    if (f.lost) s.list.warnings << QStringLiteral("what was remembered about the channel's lists was damaged, so it starts anew");

    QSaveFile out(path());                                               // written beside it, flushed, then renamed
    const QJsonObject o{{QStringLiteral("format"), kFormat}, {QStringLiteral("memory"), QJsonDocument::fromJson(f.memory.toBytes()).object()},
                        {QStringLiteral("list"), QString::fromLatin1(bytes.toBase64())}, {QStringLiteral("signature"), QString::fromLatin1(signature.toBase64())}};
    const QByteArray all = QJsonDocument(o).toJson();
    if (!out.open(QIODevice::WriteOnly) || out.write(all) != all.size() || (out.commit(), false)) {
        notSaved.detail = QStringLiteral("it can't be written");
        return notSaved;
    }
    return s;
}

KeptList ListStore::kept() const
{
    const File f = readAlone();
    KeptList k;
    k.memoryLost = f.lost;
    if (!f.list.isEmpty()) k.list = accept(f.list, f.signature, {QDateTime::currentDateTimeUtc(), {}});          // RED RUN: as the only function until now would
    return k;
}

ListAnswer ListStore::mayInstall(const ListId &from, const Times &times) const { return mayStillInstall(readAlone().memory, m_channel, from, times); }

} // namespace icesuite
