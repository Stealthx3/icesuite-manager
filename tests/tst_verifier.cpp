// The verifier's refusals (plan, Testing: "a wrong checksum, an unsigned build outside a test entry, and a build
// signed by another publisher are each refused") and the lock that keeps checked bytes from changing.
//
// The signed-file cases need a file with a valid Authenticode signature from a publisher other than ours: CI sets
// ICESUITE_TEST_SIGNED_FILE to Qt's own signed Qt6Core.dll. Without it they are skipped.
#include "verifier.h"

#include <QCryptographicHash>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace icesuite;

namespace {
QString writeFile(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes)
{
    const QString path = dir.filePath(name);
    QFile f(path);
    f.open(QIODevice::WriteOnly);
    f.write(bytes);
    return path;
}
QByteArray readFile(const QString &path)
{
    QFile f(path);
    f.open(QIODevice::ReadOnly);
    return f.readAll();
}
Installer installerFor(const QByteArray &bytes)
{
    Installer in;
    in.arch = QStringLiteral("x64");
    in.type = QStringLiteral("exe");
    in.sha256 = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    in.size = bytes.size();
    return in;
}
Release unsignedRelease()
{
    Release r;
    r.version = QStringLiteral("0.1.0");
    r.isSigned = false;
    return r;
}
QString signedFile()
{
    return qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE");
}
} // namespace

class TstVerifier : public QObject
{
    Q_OBJECT
private slots:
    void unsignedTestBuildPassesOnTheTestChannelOnly()
    {
#ifndef Q_OS_WIN
        QSKIP("Authenticode is checked on Windows only; elsewhere nothing is accepted");
#endif
        QTemporaryDir dir;
        const QByteArray bytes("MZ not really a program, and not signed");
        const QString path = writeFile(dir, QStringLiteral("a.exe"), bytes);
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        const Verdict ok = verify(*f, installerFor(bytes), unsignedRelease(), testChannel());
        QVERIFY2(ok.ok, qPrintable(ok.reason));
        QCOMPARE(ok.signature.state, SignatureState::Unsigned);

        Channel stable = testChannel();
        stable.name = QStringLiteral("stable");
        const Verdict no = verify(*f, installerFor(bytes), unsignedRelease(), stable);
        QVERIFY(!no.ok);
        QVERIFY(no.reason.contains(u"unsigned builds are not accepted"));

        Release claimsSigned = unsignedRelease();
        claimsSigned.isSigned = true;
        const Verdict liar = verify(*f, installerFor(bytes), claimsSigned, testChannel());
        QVERIFY(!liar.ok);
        QVERIFY(liar.reason.contains(u"says it is signed"));
    }

    void wrongChecksumOrSizeIsRefused()
    {
        QTemporaryDir dir;
        const QByteArray bytes("the right bytes");
        const QString path = writeFile(dir, QStringLiteral("a.exe"), QByteArray("the wrong bytes"));   // same length
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        const Verdict v = verify(*f, installerFor(bytes), unsignedRelease(), testChannel());
        QVERIFY(!v.ok);
        QVERIFY(v.reason.contains(u"checksum"));

        Installer wrongSize = installerFor(bytes);
        wrongSize.size += 1;
        const Verdict s = verify(*f, wrongSize, unsignedRelease(), testChannel());
        QVERIFY(!s.ok);
        QVERIFY(s.reason.contains(u"size"));
    }

    void checkedFileCantBeChangedWhileHeld()
    {
#ifndef Q_OS_WIN
        QSKIP("the share-mode lock is Windows behaviour");
#endif
        QTemporaryDir dir;
        const QString path = writeFile(dir, QStringLiteral("a.exe"), QByteArray("checked bytes"));
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        QFile w(path);
        QVERIFY(!w.open(QIODevice::WriteOnly | QIODevice::Append));      // no writer
        QVERIFY(!QFile::remove(path));                                  // no delete
        QVERIFY(!QFile::rename(path, dir.filePath(QStringLiteral("b.exe"))));   // no swap by rename
        QFile r(path);
        QVERIFY(r.open(QIODevice::ReadOnly));                           // readers (the installer) still can
        f.reset();
        QVERIFY(w.open(QIODevice::WriteOnly | QIODevice::Append));      // and once released, it's a normal file
    }

    void signedByAnotherPublisherIsRefused()
    {
#ifndef Q_OS_WIN
        QSKIP("Authenticode is checked on Windows only");
#endif
        if (signedFile().isEmpty()) QSKIP("ICESUITE_TEST_SIGNED_FILE not set");
        QTemporaryDir dir;
        const QByteArray bytes = readFile(signedFile());
        QVERIFY(!bytes.isEmpty());
        const QString path = writeFile(dir, QStringLiteral("signed.dll"), bytes);
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        const SignatureInfo sig = f->signature();
        QCOMPARE(sig.state, SignatureState::Valid);
        QVERIFY(sig.subject.startsWith(u"CN="));
        qInfo("signer: %s", qPrintable(sig.subject));

        // even on the test channel, and even though the release is "unsigned": a signer that isn't ours is refused
        Channel test = testChannel();
        Verdict v = verify(*f, installerFor(bytes), unsignedRelease(), test);
        QVERIFY(!v.ok);
        QVERIFY(v.reason.contains(u"no publisher is trusted"));          // the pin is empty until SignPath

        test.publisher = QStringLiteral("CN=Someone Else");
        v = verify(*f, installerFor(bytes), unsignedRelease(), test);
        QVERIFY(!v.ok);
        QVERIFY(v.reason.contains(u"not by the trusted publisher"));

        test.publisher = sig.subject;                                     // the same file, with its signer pinned
        Release signedRelease = unsignedRelease();
        signedRelease.isSigned = true;
        v = verify(*f, installerFor(bytes), signedRelease, test);
        QVERIFY2(v.ok, qPrintable(v.reason));
    }

    void brokenSignatureIsNeverTakenForUnsigned_data()
    {
        QTest::addColumn<bool>("breakSignature");
        QTest::newRow("one byte of the program changed") << false;
        QTest::newRow("the signature itself wrecked") << true;
    }
    void brokenSignatureIsNeverTakenForUnsigned()
    {
#ifndef Q_OS_WIN
        QSKIP("Authenticode is checked on Windows only");
#endif
        QFETCH(bool, breakSignature);
        if (signedFile().isEmpty()) QSKIP("ICESUITE_TEST_SIGNED_FILE not set");
        QTemporaryDir dir;
        QByteArray bytes = readFile(signedFile());
        QVERIFY(bytes.size() > 8192);
        if (breakSignature) bytes.replace(bytes.size() - 4096, 4096, QByteArray(4096, '\0'));   // signatures sit at the end
        else bytes[bytes.size() / 2] = char(bytes[bytes.size() / 2] ^ 0x5a);
        const QString path = writeFile(dir, QStringLiteral("tampered.dll"), bytes);
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        // the feed's checksum matches the tampered bytes, and the release says "unsigned": only the signature check
        // stands between this file and an install on the test channel
        const Verdict v = verify(*f, installerFor(bytes), unsignedRelease(), testChannel());
        qInfo("%s", qPrintable(v.signature.detail));
        QCOMPARE(v.signature.state, SignatureState::Invalid);
        QVERIFY(!v.ok);
    }
};

QTEST_GUILESS_MAIN(TstVerifier)
#include "tst_verifier.moc"
