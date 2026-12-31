// The program-header reader on made-up programs: 32- and 64-bit, unsigned, signed, and every way a header or a
// signature's frame can be wrong. Needs no Windows and no signed file.
#include "pe.h"

#include <QTest>
#include <QtEndian>

#include <cstring>

using namespace icesuite;

namespace {
void put16(QByteArray &b, qsizetype at, quint16 v) { qToLittleEndian(v, b.data() + at); }
void put32(QByteArray &b, qsizetype at, quint32 v) { qToLittleEndian(v, b.data() + at); }

constexpr int kPe = 0x80;
int dirsAt(bool plus) { return kPe + 24 + (plus ? 112 : 96); }

// One section of 512 bytes at 0x400; the file ends at 0x600.
QByteArray program(bool plus)
{
    QByteArray b(0x600, '\0');
    b[0] = 'M'; b[1] = 'Z';
    put32(b, 0x3c, kPe);
    put32(b, kPe, 0x00004550);
    put16(b, kPe + 6, 1);
    const int optional = kPe + 24, dirs = dirsAt(plus);
    put16(b, kPe + 20, quint16(dirs - optional + 16 * 8));
    put16(b, optional, plus ? 0x20b : 0x10b);
    put32(b, dirs - 4, 16);
    const int section = dirs + 16 * 8;
    put32(b, section + 16, 0x200);
    put32(b, section + 20, 0x400);
    return b;
}
// Adds a signature frame around a DER value of `der` bytes, then `extra` inside the frame.
QByteArray sign(QByteArray b, bool plus, int der = 40, const QByteArray &extra = QByteArray())
{
    const qsizetype at = b.size();
    QByteArray cert(8, '\0');
    cert += char(0x30);
    cert += char(der - 2);
    cert += QByteArray(der - 2, 'x');
    cert += extra;
    while (cert.size() % 8) cert += '\0';
    put32(cert, 0, quint32(cert.size()));
    put16(cert, 4, 0x0200);
    put16(cert, 6, 0x0002);
    put32(b, dirsAt(plus) + 32, quint32(at));
    put32(b, dirsAt(plus) + 36, quint32(cert.size()));
    return b + cert;
}
PeSignature inspect(const QByteArray &b, QString *why = nullptr)
{
    return inspectPe([&](qint64 at, void *out, qint64 n) {
        if (at < 0 || n < 0 || at + n > b.size()) return false;
        std::memcpy(out, b.constData() + at, size_t(n));
        return true;
    }, b.size(), why);
}
} // namespace

class TstPe : public QObject
{
    Q_OBJECT
private slots:
    void wellFormedPrograms_data()
    {
        QTest::addColumn<bool>("plus");
        QTest::newRow("PE32") << false;
        QTest::newRow("PE32+") << true;
    }
    void wellFormedPrograms()
    {
        QFETCH(bool, plus);
        QCOMPARE(inspect(program(plus)), PeSignature::Unsigned);
        QCOMPARE(inspect(program(plus) + "an installer's payload"), PeSignature::Unsigned);   // Inno Setup does this
        QCOMPARE(inspect(sign(program(plus), plus)), PeSignature::Signed);
        QCOMPARE(inspect(sign(program(plus), plus, 41)), PeSignature::Signed);                // zero padding is fine
    }

    void notPrograms()
    {
        QCOMPARE(inspect({}), PeSignature::NotPe);
        QCOMPARE(inspect("PK\3\4 a zip"), PeSignature::NotPe);
        QCOMPARE(inspect("MZ but nothing more"), PeSignature::Malformed);
    }

    void brokenSignatureFrames_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("why");
        const int dir = dirsAt(true) + 32;
        const QByteArray good = sign(program(true), true);
        auto edited = [&](auto f) { QByteArray b = good; f(b); return b; };
        QTest::newRow("data after the signature, inside its frame") << sign(program(true), true, 40, QByteArray(32, 'e')) << "appended";
        QTest::newRow("a few bytes hidden in the padding") << sign(program(true), true, 41, "e") << "appended";
        QTest::newRow("many zero bytes appended") << sign(program(true), true, 40, QByteArray(32, '\0')) << "appended";
        QTest::newRow("data after the frame") << good + QByteArray(8, 'e') << "doesn't end the file";
        QTest::newRow("points past the file") << edited([&](QByteArray &b) { put32(b, dir, 0x10000000); }) << "doesn't end the file";
        QTest::newRow("place but no size") << edited([&](QByteArray &b) { put32(b, dir + 4, 0); }) << "doesn't end the file";
        QTest::newRow("size but no place") << edited([&](QByteArray &b) { put32(b, dir, 0); }) << "wrong place";
        QTest::newRow("inside the program") << edited([&](QByteArray &b) { put32(b, dir, 0x400); put32(b, dir + 4, quint32(b.size() - 0x400)); }) << "wrong place";
        QTest::newRow("another kind of certificate") << edited([&](QByteArray &b) { put16(b, 0x606, 1); }) << "not an Authenticode";
        QTest::newRow("two blocks") << edited([&](QByteArray &b) { put32(b, 0x600, 24); }) << "more than one";
        QTest::newRow("unreadable signature") << edited([&](QByteArray &b) { b[0x608] = 0; }) << "can't be read";
        QTest::newRow("signature longer than its frame") << edited([&](QByteArray &b) { b[0x609] = 0x7f; }) << "cut-off";
    }
    void brokenSignatureFrames()
    {
        QFETCH(QByteArray, bytes); QFETCH(QString, why);
        QString got;
        QCOMPARE(inspect(bytes, &got), PeSignature::Malformed);
        QVERIFY2(got.contains(why), qPrintable(got));
    }

    void brokenHeaders()
    {
        const QByteArray good = program(true);
        const int dirs = dirsAt(true);
        QByteArray b = good; put16(b, kPe + 24, 0x107);
        QCOMPARE(inspect(b), PeSignature::Malformed);                       // not PE32 or PE32+
        b = good; put32(b, dirs - 4, 4);
        QCOMPARE(inspect(b), PeSignature::Malformed);                       // says it has no certificate entry
        b = good; put16(b, kPe + 6, 0);
        QCOMPARE(inspect(b), PeSignature::Malformed);
        b = good; put32(b, dirs + 16 * 8 + 16, 0x300);
        QCOMPARE(inspect(b), PeSignature::Malformed);                       // a section runs past the end
        // cut anywhere, a program is never "unsigned" and never "signed"
        const QByteArray whole = sign(good, true);
        for (qsizetype n = 2; n < whole.size(); ++n)
            QCOMPARE(inspect(whole.left(n)), PeSignature::Malformed);
        for (qsizetype n = 2; n < good.size(); ++n)
            QCOMPARE(inspect(good.left(n)), PeSignature::Malformed);
    }
};

QTEST_GUILESS_MAIN(TstPe)
#include "tst_pe.moc"
