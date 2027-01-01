#include "feed.h"
#include "version.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>

#include <cmath>
#include <functional>
#include <utility>

namespace icesuite {

QString scopeName(Scope s)
{
    return s == Scope::User ? QStringLiteral("user") : QStringLiteral("machine");
}

bool Installer::isInstallable() const
{
    if (scopes.isEmpty() || identity.isEmpty())
        return false;
    if (type == u"exe" && (silentArgs.isEmpty() || identity.uninstallKey.isEmpty()))
        return false;
    return true;
}

namespace {

const QRegularExpression &slugRe()
{
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9-]*$"));
    return re;
}

const QRegularExpression &hexRe()
{
    static const QRegularExpression re(QStringLiteral("^[0-9a-f]{64}$"));
    return re;
}

// Small typed readers: each returns false (and says why) instead of guessing.
bool str(const QJsonObject &o, const char *key, QString &out, QStringList &why, bool required = true)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isUndefined()) {
        if (required) why << QStringLiteral("missing '%1'").arg(QLatin1String(key));
        return !required;
    }
    if (!v.isString()) { why << QStringLiteral("'%1' is not a string").arg(QLatin1String(key)); return false; }
    out = v.toString();
    return true;
}

bool httpsUrl(const QJsonObject &o, const char *key, QUrl &out, QStringList &why, bool required = true)
{
    QString s;
    if (!str(o, key, s, why, required)) return false;
    if (s.isEmpty() && !required) return true;
    const QUrl u(s, QUrl::StrictMode);
    if (!u.isValid() || u.scheme() != u"https") {
        why << QStringLiteral("'%1' is not an https address").arg(QLatin1String(key));
        return false;
    }
    out = u;
    return true;
}

bool dateTime(const QJsonObject &o, const char *key, QDateTime &out, QStringList &why, bool required = true)
{
    QString s;
    if (!str(o, key, s, why, required)) return false;
    if (s.isEmpty() && !required) return true;
    out = QDateTime::fromString(s, Qt::ISODate);
    if (!out.isValid()) { why << QStringLiteral("'%1' is not a date-time").arg(QLatin1String(key)); return false; }
    return true;
}

// Every argument must be on its allow-list, and none may repeat.
bool argList(const QJsonValue &v, QStringList &out, const std::function<bool(const QString &)> &allowed)
{
    if (!v.isArray()) return false;
    QStringList args;
    for (const QJsonValue &x : v.toArray()) {
        const QString arg = x.toString();
        if (!x.isString() || !allowed(arg) || args.contains(arg)) return false;
        args << arg;
    }
    out = args;
    return true;
}

bool parseInstaller(const QJsonObject &o, Installer &in, QStringList &why)
{
    bool ok = str(o, "arch", in.arch, why) & str(o, "type", in.type, why) & httpsUrl(o, "url", in.url, why);
    str(o, "name", in.name, why, false);
    if (ok && !QStringList{QStringLiteral("x64"), QStringLiteral("arm64"), QStringLiteral("neutral")}.contains(in.arch)) {
        why << QStringLiteral("unknown arch '%1'").arg(in.arch); ok = false;
    }
    if (ok && !QStringList{QStringLiteral("exe"), QStringLiteral("msi"), QStringLiteral("msix"), QStringLiteral("zip")}.contains(in.type)) {
        why << QStringLiteral("unknown installer type '%1'").arg(in.type); ok = false;
    }
    QString sha;
    if (str(o, "sha256", sha, why)) {
        if (hexRe().match(sha).hasMatch()) in.sha256 = QByteArray::fromHex(sha.toLatin1());
        else { why << QStringLiteral("'sha256' is not 64 lowercase hex digits"); ok = false; }
    } else ok = false;
    // the range is checked before the conversion: casting a double outside qint64's range is undefined
    const double size = o.value(u"size").toDouble(-1);
    if (!(size >= 1 && size <= double(kMaxInstallerBytes)) || std::floor(size) != size) {
        why << QStringLiteral("'size' is not a whole number from 1 to %1").arg(kMaxInstallerBytes); ok = false;
    } else in.size = qint64(size);

    // Proposed fields: optional; a malformed one makes the installer non-installable, never the feed unusable.
    const bool isExe = in.type == u"exe";
    if (o.contains(u"silentArgs")
        && !argList(o.value(u"silentArgs"), in.silentArgs, [&](const QString &a) { return isExe && isAllowedSilentArg(a); })) {
        why << QStringLiteral("'silentArgs' holds something other than the allowed switches (ignored)");
    }
    if (o.contains(u"scopes")) {
        const QJsonValue sv = o.value(u"scopes");
        const QJsonObject so = sv.toObject();
        bool good = sv.isObject();
        for (auto it = so.begin(); good && it != so.end(); ++it) {
            // an unknown scope name is skipped: a newer feed may add one this manager can't offer
            if (it.key() != u"user" && it.key() != u"machine") continue;
            const Scope scope = it.key() == u"user" ? Scope::User : Scope::Machine;
            // an .exe names exactly its scope's switch, anything else names none; either way it is never passed on
            const QJsonArray expected = isExe ? QJsonArray{scopeSwitch(scope)} : QJsonArray();
            if (!it.value().isArray() || it.value().toArray() != expected) { good = false; break; }
            in.scopes << scope;
        }
        if (!good) { why << QStringLiteral("'scopes' is malformed (ignored)"); in.scopes.clear(); }
    }
    if (o.contains(u"identity")) {
        const QJsonObject io = o.value(u"identity").toObject();
        in.identity.uninstallKey = io.value(u"uninstallKey").toString();
        in.identity.productCode = io.value(u"productCode").toString();
        in.identity.packageFamilyName = io.value(u"packageFamilyName").toString();
        if (in.identity.uninstallKey.contains(u'\\') || in.identity.uninstallKey.contains(u'/')) {
            why << QStringLiteral("'identity.uninstallKey' must be a single key name (ignored)");
            in.identity = {};
        }
    }
    return ok;
}

bool parseRelease(const QJsonObject &o, Release &r, QStringList &why)
{
    bool ok = str(o, "version", r.version, why) & dateTime(o, "published", r.published, why)
            & httpsUrl(o, "notesUrl", r.notesUrl, why) & str(o, "minManagerVersion", r.minManagerVersion, why);
    str(o, "commit", r.commit, why, false);
    httpsUrl(o, "releaseUrl", r.releaseUrl, why, false);
    if (ok && !isValidVersion(r.version)) { why << QStringLiteral("version '%1' is not SemVer").arg(r.version); ok = false; }
    if (ok && !isValidVersion(r.minManagerVersion)) { why << QStringLiteral("'minManagerVersion' is not SemVer"); ok = false; }
    const QJsonValue sig = o.value(u"signed");
    if (!sig.isUndefined() && !sig.isBool()) { why << QStringLiteral("'signed' is not a boolean"); ok = false; }
    r.isSigned = sig.toBool(false);  // absent means unsigned: the safe reading
    const QJsonValue ins = o.value(u"installers");
    if (!ins.isArray()) { why << QStringLiteral("'installers' is not a list"); return false; }
    for (const QJsonValue &v : ins.toArray()) {
        Installer in;
        QStringList w;
        if (v.isObject() && parseInstaller(v.toObject(), in, w)) {
            r.installers << in;
            if (!w.isEmpty()) why << QStringLiteral("installer %1: %2").arg(in.name, w.join(u"; "));
        } else {
            why << QStringLiteral("installer skipped: %1").arg(w.join(u"; "));
        }
    }
    if (r.installers.isEmpty()) { why << QStringLiteral("no usable installer"); ok = false; }
    return ok;
}

QJsonObject parseObject(const QByteArray &json, QStringList &errors)
{
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(json, &pe);
    if (pe.error != QJsonParseError::NoError) { errors << QStringLiteral("not JSON: %1").arg(pe.errorString()); return {}; }
    if (!doc.isObject()) { errors << QStringLiteral("not a JSON object"); return {}; }
    return doc.object();
}

} // namespace

Parsed<AppFeed> parseAppFeed(const QByteArray &json)
{
    Parsed<AppFeed> p;
    const QJsonObject o = parseObject(json, p.errors);
    if (!p.ok()) return p;
    const QJsonValue fv = o.value(u"feedVersion");
    if (!fv.isDouble()) { p.errors << QStringLiteral("missing 'feedVersion'"); return p; }
    p.value.feedVersion = fv.toInt();
    if (p.value.feedVersion > kFeedVersion) {
        p.errors << QStringLiteral("feed version %1 is newer than this manager understands (%2); update the manager")
                        .arg(p.value.feedVersion).arg(kFeedVersion);
        return p;
    }
    if (p.value.feedVersion < 1) { p.errors << QStringLiteral("feed version %1 is not supported").arg(p.value.feedVersion); return p; }

    QStringList why;
    bool ok = str(o, "app", p.value.app, why) & str(o, "name", p.value.name, why)
            & str(o, "channel", p.value.channel, why) & dateTime(o, "updated", p.value.updated, why);
    httpsUrl(o, "homepage", p.value.homepage, why, false);
    if (o.contains(u"publisher")) {
        const QJsonValue pv = o.value(u"publisher");
        if (pv.isObject() && pv.toObject().value(u"subject").isString())
            p.value.publisher = pv.toObject().value(u"subject").toString();
        else why << QStringLiteral("'publisher' is malformed (ignored)");
    }
    if (ok && !slugRe().match(p.value.app).hasMatch()) { why << QStringLiteral("'app' is not a slug"); ok = false; }
    if (ok && p.value.channel != u"test" && p.value.channel != u"stable") {
        why << QStringLiteral("unknown channel '%1'").arg(p.value.channel); ok = false;
    }
    if (!ok) { p.errors << why; return p; }
    p.warnings << why;

    const QJsonValue rels = o.value(u"releases");
    if (!rels.isArray()) { p.errors << QStringLiteral("'releases' is not a list"); return p; }
    for (const QJsonValue &v : rels.toArray()) {
        Release r;
        QStringList w;
        if (v.isObject() && parseRelease(v.toObject(), r, w)) {
            for (Installer &in : r.installers) {
                if (in.identity.uninstallKey.isEmpty() || in.identity.uninstallKey == uninstallKeyFor(p.value.app)) continue;
                w << QStringLiteral("installer %1 names another program's entry (ignored)").arg(in.name);
                in.identity = {};
            }
            p.value.releases << r;
            p.warnings << w;  // optional-field notes on a kept release
        } else {
            p.warnings << QStringLiteral("release skipped: %1").arg(w.join(u"; "));
        }
    }
    if (p.value.releases.isEmpty()) p.errors << QStringLiteral("no usable release");
    return p;
}

Parsed<ChannelIndex> parseChannelIndex(const QByteArray &json, const QUrl &indexUrl, const QUrl &root)
{
    Parsed<ChannelIndex> p;
    const QJsonObject o = parseObject(json, p.errors);
    if (!p.ok()) return p;
    const QJsonValue iv = o.value(u"indexVersion");
    if (!iv.isDouble()) { p.errors << QStringLiteral("missing 'indexVersion'"); return p; }
    p.value.indexVersion = iv.toInt();
    if (p.value.indexVersion > kIndexVersion) {
        p.errors << QStringLiteral("index version %1 is newer than this manager understands (%2); update the manager")
                        .arg(p.value.indexVersion).arg(kIndexVersion);
        return p;
    }
    QStringList why;
    if (!(str(o, "channel", p.value.channel, why) & dateTime(o, "updated", p.value.updated, why))) {
        p.errors << why; return p;
    }
    // Only a signed list needs these, and signedlist.cpp refuses one without them. A date without its time zone isn't one.
    constexpr qint64 mostExact = 9007199254740991;                   // the largest whole number that JSON's readers agree on
    if (const QJsonValue n = o.value(u"sequence"); n.isDouble() && n.toInteger(-1) >= 1 && n.toInteger(-1) <= mostExact) p.value.sequence = n.toInteger();
    for (const auto &[key, date] : {std::pair{"signedAt", &p.value.signedAt}, std::pair{"expires", &p.value.expires}}) {
        const QDateTime t = QDateTime::fromString(o.value(QLatin1String(key)).toString(), Qt::ISODate);
        if (t.isValid() && t.timeSpec() != Qt::LocalTime) *date = t;
    }
    const QJsonValue apps = o.value(u"apps");
    if (!apps.isArray()) { p.errors << QStringLiteral("'apps' is not a list"); return p; }
    if (apps.toArray().size() > kMaxApps) {
        p.errors << QStringLiteral("it lists more than %1 apps").arg(kMaxApps); return p;
    }
    for (const QJsonValue &v : apps.toArray()) {
        IndexEntry e;
        QStringList w;
        const QJsonObject a = v.toObject();
        QString feed;
        bool ok = v.isObject() && str(a, "app", e.app, w) & str(a, "name", e.name, w) & str(a, "feed", feed, w);
        str(a, "summary", e.summary, w, false);
        str(a, "version", e.version, w, false);
        str(a, "minManagerVersion", e.minManagerVersion, w, false);
        if (const QString sum = a.value(u"feedSha256").toString(); hexRe().match(sum).hasMatch()) e.feedSha256 = QByteArray::fromHex(sum.toLatin1());
        QString icon;
        if (str(a, "icon", icon, w, false) && !icon.isEmpty()) {
            const QUrl u = indexUrl.resolved(QUrl(icon));
            if (isUnderRoot(u, root)) e.icon = u;
            else p.warnings << QStringLiteral("%1: icon address leaves the channel's site (ignored)").arg(e.app);
        }
        if (ok && !slugRe().match(e.app).hasMatch()) { w << QStringLiteral("'app' is not a slug"); ok = false; }
        if (ok) {
            e.feed = indexUrl.resolved(QUrl(feed));
            // a feed must live under the configured channel's root: same scheme, host, port and path prefix
            if (!isUnderRoot(e.feed, root)) {
                w << QStringLiteral("feed address leaves the channel's site"); ok = false;
            }
        }
        if (ok) p.value.apps << e;
        else p.warnings << QStringLiteral("app skipped: %1").arg(w.join(u"; "));
    }
    return p;
}

const Installer *selectInstaller(const Release &release, const QString &arch)
{
    const Installer *neutral = nullptr;
    for (const Installer &in : release.installers) {
        if (in.arch == arch) return &in;
        if (in.arch == u"neutral" && !neutral) neutral = &in;
    }
    return neutral;
}

qsizetype selectRelease(const AppFeed &feed, const QString &managerVersion, const QString &arch)
{
    qsizetype best = -1;
    for (qsizetype i = 0; i < feed.releases.size(); ++i) {
        const Release &r = feed.releases[i];
        if (compareVersions(managerVersion, r.minManagerVersion) < 0) continue;
        if (!selectInstaller(r, arch)) continue;
        if (best < 0 || compareVersions(r.version, feed.releases[best].version) > 0) best = i;
    }
    return best;
}

bool isAllowedSilentArg(const QString &arg)
{
    // Inno Setup's switches for a quiet install
    static const QStringList allowed{QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"),
                                     QStringLiteral("/NORESTART"), QStringLiteral("/NOCANCEL"), QStringLiteral("/SP-")};
    return allowed.contains(arg);
}

QString uninstallKeyFor(const QString &app)
{
    static const QRegularExpression id(QStringLiteral("\\A[a-z0-9][a-z0-9-]{0,99}\\z"));
    return id.match(app).hasMatch() ? QStringLiteral("IceSuite.%1_is1").arg(app) : QString();   // Inno Setup adds "_is1"
}

QString scopeSwitch(Scope scope)
{
    return scope == Scope::User ? QStringLiteral("/CURRENTUSER") : QStringLiteral("/ALLUSERS");
}

std::optional<QStringList> installArguments(const Installer &installer, Scope scope)
{
    if (installer.type != u"exe" || !installer.isInstallable() || !installer.scopes.contains(scope)) return std::nullopt;
    QStringList args{QStringLiteral("/VERYSILENT"), QStringLiteral("/SUPPRESSMSGBOXES"), QStringLiteral("/NORESTART"),
                     QStringLiteral("/RESTARTEXITCODE=3010"), QStringLiteral("/NOCLOSEAPPLICATIONS"), scopeSwitch(scope)};
    for (const QString &a : installer.silentArgs)
        if (!args.contains(a)) args << a;
    return args;
}

bool unsignedAllowed(const Channel &channel, const Release &release)
{
    return channel.allowsUnsigned() && !release.isSigned;
}

QStringList checkAgainstChannel(const AppFeed &feed, const Channel &channel)
{
    QStringList why;
    if (feed.channel != channel.name)
        why << QStringLiteral("the feed is for the %1 channel, not %2").arg(feed.channel, channel.name);
    if (!feed.publisher.isEmpty() && feed.publisher != channel.publisher)
        why << QStringLiteral("the feed's publisher differs from the one this manager trusts for the %1 channel")
                   .arg(channel.name);
    return why;
}

} // namespace icesuite
