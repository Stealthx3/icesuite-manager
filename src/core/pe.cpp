#include "pe.h"

#include <QByteArray>
#include <QtEndian>

namespace icesuite {

namespace {
bool u16(const ReadAt &r, qint64 at, quint16 &v)
{
    uchar b[2];
    if (!r(at, b, 2)) return false;
    v = qFromLittleEndian<quint16>(b);
    return true;
}
bool u32(const ReadAt &r, qint64 at, quint32 &v)
{
    uchar b[4];
    if (!r(at, b, 4)) return false;
    v = qFromLittleEndian<quint32>(b);
    return true;
}
} // namespace

PeSignature inspectPe(const ReadAt &read, qint64 fileSize, QString *why)
{
    auto malformed = [why](const char *reason) {
        if (why) *why = QString::fromLatin1(reason);
        return PeSignature::Malformed;
    };
    quint16 mz = 0;
    if (!u16(read, 0, mz) || mz != 0x5a4d) return PeSignature::NotPe;   // "MZ"

    quint32 pe = 0, mark = 0;
    if (!u32(read, 0x3c, pe) || !u32(read, pe, mark) || mark != 0x00004550) return malformed("no PE header");
    quint16 sections = 0, optionalSize = 0, magic = 0;
    const qint64 optional = qint64(pe) + 24;
    if (!u16(read, qint64(pe) + 6, sections) || !u16(read, qint64(pe) + 20, optionalSize) || !u16(read, optional, magic))
        return malformed("cut-off header");
    qint64 dirs = 0;
    if (magic == 0x10b) dirs = 96;         // PE32
    else if (magic == 0x20b) dirs = 112;   // PE32+
    else return malformed("unknown program type");
    quint32 dirCount = 0;
    if (optionalSize < dirs || !u32(read, optional + dirs - 4, dirCount)) return malformed("cut-off header");
    // entry 4 is the certificate table; a header too short to have one is not something our builds produce
    if (dirCount < 5 || dirCount > 16 || optionalSize < dirs + qint64(dirCount) * 8) return malformed("bad directory list");

    // every section must lie inside the file, or this isn't the whole program
    const qint64 table = optional + optionalSize;
    if (sections == 0 || sections > 96) return malformed("bad section count");
    qint64 contentEnd = table + qint64(sections) * 40;
    if (contentEnd > fileSize) return malformed("cut-off section list");
    for (int i = 0; i < sections; ++i) {
        quint32 rawSize = 0, rawAt = 0;
        if (!u32(read, table + i * 40 + 16, rawSize) || !u32(read, table + i * 40 + 20, rawAt)) return malformed("cut-off section list");
        if (rawSize == 0) continue;
        if (qint64(rawAt) + rawSize > fileSize) return malformed("a section lies outside the file");
        contentEnd = qMax(contentEnd, qint64(rawAt) + rawSize);
    }

    quint32 certAt = 0, certSize = 0;
    if (!u32(read, optional + dirs + 32, certAt) || !u32(read, optional + dirs + 36, certSize)) return malformed("cut-off header");
    if (certAt == 0 && certSize == 0) return PeSignature::Unsigned;

    if (certAt < contentEnd || certAt % 8 != 0) return malformed("the signature is in the wrong place");
    if (qint64(certAt) + certSize != fileSize) return malformed("the signature doesn't end the file");
    quint32 length = 0;
    quint16 revision = 0, type = 0;
    if (certSize < 16 || !u32(read, certAt, length) || !u16(read, qint64(certAt) + 4, revision) || !u16(read, qint64(certAt) + 6, type))
        return malformed("cut-off signature");
    if (revision != 0x0200 || type != 0x0002) return malformed("not an Authenticode signature");
    if (length < 16 || length > certSize || certSize - length >= 8) return malformed("more than one signature block");

    // the signature itself (DER) says how long it is; only a few zero bytes of padding may follow it
    uchar der[6];
    const qint64 derAt = qint64(certAt) + 8;
    if (!read(derAt, der, 6) || der[0] != 0x30) return malformed("the signature can't be read");
    qint64 derSize = 0;
    if (der[1] < 0x80) {
        derSize = 2 + der[1];
    } else {
        const int n = der[1] & 0x7f;
        if (n < 1 || n > 4) return malformed("the signature can't be read");
        for (int i = 0; i < n; ++i) derSize = (derSize << 8) | der[2 + i];
        derSize += 2 + n;
    }
    const qint64 left = qint64(certSize) - 8 - derSize;
    if (left < 0) return malformed("cut-off signature");
    if (left >= 16) return malformed("data is appended after the signature");
    QByteArray padding(left, '\0');
    if (left > 0 && !read(derAt + derSize, padding.data(), left)) return malformed("cut-off signature");
    if (padding.count('\0') != left) return malformed("data is appended after the signature");
    return PeSignature::Signed;
}

} // namespace icesuite
