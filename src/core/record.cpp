#include "record.h"
#include "system.h"
#include "version.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace icesuite {

namespace {
QJsonObject toJson(const InstalledApp &a)
{
    return {{QStringLiteral("scope"), scopeName(a.scope)}, {QStringLiteral("in32BitList"), a.in32BitList},
            {QStringLiteral("name"), a.name}, {QStringLiteral("version"), a.version}, {QStringLiteral("location"), a.location},
            {QStringLiteral("uninstallCommand"), a.uninstallCommand}, {QStringLiteral("changed"), QString::number(a.changed)}};
}
InstalledApp fromJson(const QJsonObject &o)
{
    InstalledApp a;
    a.scope = o.value(u"scope").toString() == scopeName(Scope::Machine) ? Scope::Machine : Scope::User;
    a.in32BitList = o.value(u"in32BitList").toBool();
    a.name = o.value(u"name").toString();
    a.version = o.value(u"version").toString();
    a.location = o.value(u"location").toString();
    a.uninstallCommand = o.value(u"uninstallCommand").toString();
    a.changed = o.value(u"changed").toString().toULongLong();
    return a;
}
} // namespace

bool isUninstallerPath(const QString &path)
{
    static const QRegularExpression re(QStringLiteral("\\A[a-z]:[\\\\/](?:[^\"\\x00-\\x1f]*[\\\\/])?unins[0-9]+\\.exe\\z"), QRegularExpression::CaseInsensitiveOption);
    return re.match(path).hasMatch();
}

bool Record::isNewer(const QByteArray &bytes, QString *folder)
{
    const QJsonObject o = QJsonDocument::fromJson(bytes).object();
    if (o.value(u"format").toInt() <= kFormat) return false;
    *folder = o.value(u"folder").toString();
    return true;
}

QByteArray Record::toBytes() const
{
    QJsonArray entries;
    for (const InstalledApp &a : before.entries) entries << toJson(a);
    QJsonObject o{{QStringLiteral("format"), kFormat}, {QStringLiteral("version"), version}, {QStringLiteral("scope"), scopeName(Scope::User)},
                  {QStringLiteral("kind"), kind == Kind::Removal ? QStringLiteral("removal") : QStringLiteral("install")},
                  {QStringLiteral("folder"), folder}, {QStringLiteral("before"), entries}, {QStringLiteral("processId"), qint64(processId)},
                  {QStringLiteral("processStart"), QString::number(processStart)}};
    if (kind == Kind::Removal) {
        o[QStringLiteral("uninstaller")] = uninstaller;
        o[QStringLiteral("unfinished")] = unfinished;
        o[QStringLiteral("repaired")] = repaired;
    } else if (!unfinishedRemoval.isEmpty()) {
        o[QStringLiteral("unfinishedRemoval")] = QJsonDocument::fromJson(unfinishedRemoval).object();
    }
    return QJsonDocument(o).toJson();
}

std::optional<Record> Record::fromBytes(const QByteArray &bytes)
{
    const QJsonObject o = QJsonDocument::fromJson(bytes).object();
    const int format = o.value(u"format").toInt();
    const QString kind = o.value(u"kind").toString();
    Record r;
    if (format == kFormat && kind == u"removal") r.kind = Kind::Removal;
    else if (format != 1 && !(format == kFormat && kind == u"install")) return std::nullopt;
    r.version = o.value(u"version").toString();
    r.folder = o.value(u"folder").toString();
    if (!o.value(u"before").isArray()) return std::nullopt;
    for (const QJsonValue &v : o.value(u"before").toArray()) r.before.entries << fromJson(v.toObject());
    r.processId = quint32(o.value(u"processId").toInteger());
    r.processStart = o.value(u"processStart").toString().toULongLong();
    if (r.kind == Kind::Removal) {
        r.uninstaller = o.value(u"uninstaller").toString();
        r.unfinished = o.value(u"unfinished").toBool();
        r.repaired = r.unfinished && o.value(u"repaired").toBool();
        // a broken entry may hold no usable version; it is never shown then
        if (!isValidVersion(r.version)) r.version.clear();
        if (!isUninstallerPath(r.uninstaller) || !(r.folder.isEmpty() || isRunFolderName(r.folder)) || (r.unfinished && !r.folder.isEmpty())) return std::nullopt;
        return r;
    }
    if (!isValidVersion(r.version) || !isRunFolderName(r.folder)) return std::nullopt;
    if (format == kFormat && o.contains(u"unfinishedRemoval")) {
        r.unfinishedRemoval = QJsonDocument(o.value(u"unfinishedRemoval").toObject()).toJson();
        const auto inner = fromBytes(r.unfinishedRemoval);
        if (!inner || inner->kind != Kind::Removal || !inner->unfinished) return std::nullopt;
    }
    return r;
}

} // namespace icesuite
