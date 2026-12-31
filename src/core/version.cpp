#include "version.h"

#include <QRegularExpression>
#include <QStringList>

namespace icesuite {

namespace {
const QRegularExpression &semverRe()
{
    static const QRegularExpression re(
        QStringLiteral(R"(^(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?(?:\+[0-9A-Za-z.-]+)?$)"));
    return re;
}

int comparePre(const QString &a, const QString &b)
{
    if (a == b) return 0;
    if (a.isEmpty()) return 1;   // a release ranks above any pre-release
    if (b.isEmpty()) return -1;
    const QStringList pa = a.split(u'.'), pb = b.split(u'.');
    for (qsizetype i = 0; i < qMin(pa.size(), pb.size()); ++i) {
        bool na = false, nb = false;
        const qulonglong ia = pa[i].toULongLong(&na), ib = pb[i].toULongLong(&nb);
        if (na && nb) { if (ia != ib) return ia < ib ? -1 : 1; continue; }
        if (na != nb) return na ? -1 : 1;  // numeric identifiers rank below alphanumeric ones
        const int c = QString::compare(pa[i], pb[i]);
        if (c) return c < 0 ? -1 : 1;
    }
    return pa.size() == pb.size() ? 0 : (pa.size() < pb.size() ? -1 : 1);
}
} // namespace

bool isValidVersion(const QString &v)
{
    return semverRe().match(v).hasMatch();
}

int compareVersions(const QString &a, const QString &b)
{
    const auto ma = semverRe().match(a), mb = semverRe().match(b);
    if (!ma.hasMatch() || !mb.hasMatch())
        return ma.hasMatch() ? 1 : (mb.hasMatch() ? -1 : 0);
    for (int i = 1; i <= 3; ++i) {
        const qulonglong x = ma.captured(i).toULongLong(), y = mb.captured(i).toULongLong();
        if (x != y) return x < y ? -1 : 1;
    }
    return comparePre(ma.captured(4), mb.captured(4));
}

} // namespace icesuite
