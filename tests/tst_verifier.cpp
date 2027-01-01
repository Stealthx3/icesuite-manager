// The verifier's refusals (plan, Testing: "a wrong checksum, an unsigned build outside a test entry, and a build
// signed by another publisher are each refused"), and what holding the file does and doesn't guarantee.
//
// Real files are used throughout: this test program (unsigned, 64-bit), Windows' own 32-bit programs, and a file
// with a valid signature by another publisher, which CI names in ICESUITE_TEST_SIGNED_FILE (Qt's Qt6Core.dll).
#include "httpserver.h"
#include "verifier.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QtEndian>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <wincrypt.h>
#  define NEEDS_WINDOWS
// An authority in this user's own list, written straight into the registry as any program of the user could: Windows asks nobody.
struct UserRoot {
    const wchar_t *place;
    HKEY key = nullptr;
    HCERTSTORE store = nullptr;
    PCCERT_CONTEXT cert = nullptr;
    UserRoot(const wchar_t *where, const QByteArray &der) : place(where)
    {
        if (RegCreateKeyExW(HKEY_CURRENT_USER, place, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) != ERROR_SUCCESS) return;
        store = CertOpenStore(CERT_STORE_PROV_REG, 0, 0, 0, key);
        if (store) CertAddEncodedCertificateToStore(store, X509_ASN_ENCODING, reinterpret_cast<const BYTE *>(der.constData()), DWORD(der.size()), CERT_STORE_ADD_ALWAYS, &cert);
    }
    ~UserRoot()
    {
        if (cert) CertDeleteCertificateFromStore(cert);
        if (store) CertCloseStore(store, 0);
        if (key) RegCloseKey(key);
    }
};
#else
#  define NEEDS_WINDOWS QSKIP("Windows behaviour")
#endif
#define NEEDS_SIGNED_FILE NEEDS_WINDOWS; if (signedFile().isEmpty()) QSKIP("ICESUITE_TEST_SIGNED_FILE not set")

using namespace icesuite;

namespace {
QString writeFile(const QString &path, const QByteArray &bytes)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) qFatal("can't write %s", qPrintable(path));
    return path;
}
QByteArray readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) qFatal("can't read %s", qPrintable(path));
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
Release release(bool isSigned = false)
{
    Release r;
    r.version = QStringLiteral("0.1.0");
    r.isSigned = isSigned;
    return r;
}
QString signedFile() { return qEnvironmentVariable("ICESUITE_TEST_SIGNED_FILE"); }
QByteArray unsignedProgram() { return readFile(QCoreApplication::applicationFilePath()); }

// Writes `bytes` to a fresh folder and verifies them against a feed whose checksum and size match.
struct Checked {
    QTemporaryDir dir;
    std::unique_ptr<VerifiedFile> file;
    Verdict verdict;
};
void check(Checked &c, const QByteArray &bytes, const Channel &channel, Scope scope = Scope::User, bool isSigned = false)
{
    QString err;
    c.file = VerifiedFile::open(writeFile(c.dir.filePath(QStringLiteral("a.exe")), bytes), &err);
    QVERIFY2(c.file, qPrintable(err));
    c.verdict = verify(*c.file, installerFor(bytes), release(isSigned), channel, scope);
}

quint32 get32(const QByteArray &b, qsizetype at) { return qFromLittleEndian<quint32>(b.constData() + at); }
void put32(QByteArray &b, qsizetype at, quint32 v) { qToLittleEndian(v, b.data() + at); }
// Where a program's header names its signature (offset, then size).
qsizetype certEntry(const QByteArray &b)
{
    const qsizetype optional = qsizetype(get32(b, 0x3c)) + 24;
    return optional + (qFromLittleEndian<quint16>(b.constData() + optional) == 0x20b ? 112 : 96) + 32;
}
} // namespace

class TstVerifier : public QObject
{
    Q_OBJECT
private slots:
    void unsignedProgramPassesForThisUserOnTheTestChannelOnly()
    {
        NEEDS_WINDOWS;
        const QByteArray bytes = unsignedProgram();
        Checked ok;
        check(ok, bytes, testChannel());
        QVERIFY2(ok.verdict.ok, qPrintable(ok.verdict.reason + ok.verdict.signature.detail));
        QCOMPARE(ok.verdict.signature.state, SignatureState::Unsigned);

        Channel stable = testChannel();
        stable.name = QStringLiteral("stable");
        Checked no;
        check(no, bytes, stable);
        QVERIFY(!no.verdict.ok);
        QVERIFY(no.verdict.reason.contains(u"unsigned builds are not accepted"));

        Checked liar;
        check(liar, bytes, testChannel(), Scope::User, true);
        QVERIFY(!liar.verdict.ok);
        QVERIFY(liar.verdict.reason.contains(u"says it is signed"));
    }

    void unsignedIsNeverForAllUsers()
    {
        NEEDS_WINDOWS;
        Checked c;
        check(c, unsignedProgram(), testChannel(), Scope::Machine);
        QVERIFY(!c.verdict.ok);
        QVERIFY2(c.verdict.reason.contains(u"unsigned builds can't be installed for all users"), qPrintable(c.verdict.reason));
    }

    void aDifferentSourceIsNeverForAllUsers()
    {
        NEEDS_SIGNED_FILE;
        const QByteArray bytes = readFile(signedFile());
        Checked first;
        check(first, bytes, testChannel());
        Channel other = testChannel();
        other.publisher = first.verdict.signature.subject;   // even a file by the trusted publisher
        Checked fine;
        check(fine, bytes, other, Scope::Machine, true);
        QVERIFY2(fine.verdict.ok, qPrintable(fine.verdict.reason));
        QVERIFY(overrideRoot(other, QUrl(QStringLiteral("https://example.invalid/"))));
        Checked refused;
        check(refused, bytes, other, Scope::Machine, true);
        QVERIFY(!refused.verdict.ok);
        QVERIFY(refused.verdict.reason.contains(u"different source"));
        Checked user;
        check(user, bytes, other, Scope::User, true);
        QVERIFY2(user.verdict.ok, qPrintable(user.verdict.reason));
    }

    void unsigned32BitProgramIsRecognized()
    {
        NEEDS_WINDOWS;
        // signed through Windows' catalogs, so the file itself carries no signature
        const QString path = qEnvironmentVariable("SystemRoot") + QStringLiteral("/SysWOW64/cmd.exe");
        Checked c;
        check(c, readFile(path), testChannel());
        QVERIFY2(c.verdict.signature.state == SignatureState::Unsigned, qPrintable(c.verdict.signature.detail));
    }

    void whatIsNotAProgramIsNeverUnsigned()
    {
        NEEDS_WINDOWS;
        for (const QByteArray &bytes : {QByteArray("PK\3\4 a zip"), QByteArray("MZ not really a program"), QByteArray("text")}) {
            Checked c;
            check(c, bytes, testChannel());
            QVERIFY(!c.verdict.ok);
            QCOMPARE(c.verdict.signature.state, SignatureState::Invalid);
        }
    }

    void onlyExeInstallersAreAccepted_data()
    {
        QTest::addColumn<QString>("type");
        for (const char *t : {"zip", "msi", "msix", "", "EXE"}) QTest::newRow(*t ? t : "none") << QString::fromLatin1(t);
    }
    void onlyExeInstallersAreAccepted()
    {
        NEEDS_WINDOWS;
        QFETCH(QString, type);
        // a well-formed unsigned program with a zip on its end: both readings of the file are "right"
        const QByteArray bytes = unsignedProgram() + "PK\3\4 a zip";
        QTemporaryDir dir;
        QString err;
        auto f = VerifiedFile::open(writeFile(dir.filePath(QStringLiteral("a.exe")), bytes), &err);
        QVERIFY2(f, qPrintable(err));
        Installer in = installerFor(bytes);
        QVERIFY(verify(*f, in, release(), testChannel(), Scope::User).ok);
        in.type = type;
        QVERIFY(!verify(*f, in, release(), testChannel(), Scope::User).ok);
    }

    void aSignedFileThatIsNotAProgramIsRefused()
    {
        NEEDS_WINDOWS;
        // Windows' own signature catalogs are signed, and aren't programs
        const QDir cats(qEnvironmentVariable("SystemRoot") + QStringLiteral("/System32/CatRoot/{F750E6C3-38EE-11D1-85E5-00C04FC295EE}"));
        const QStringList names = cats.entryList({QStringLiteral("*.cat")}, QDir::Files);
        QVERIFY(!names.isEmpty());
        const QByteArray bytes = readFile(cats.filePath(names.first()));
        QTemporaryDir dir;
        QString err;
        auto f = VerifiedFile::open(writeFile(dir.filePath(QStringLiteral("a.cat")), bytes), &err);
        QVERIFY2(f, qPrintable(err));
        const SignatureInfo sig = f->signature();
        qInfo("%s: %s %s", qPrintable(names.first()), qPrintable(sig.subject), qPrintable(sig.detail));
        QVERIFY(!sig.subject.isEmpty());                                   // Windows does find a signer
        Channel test = testChannel();
        test.publisher = sig.subject;
        QVERIFY(!verify(*f, installerFor(bytes), release(true), test, Scope::User).ok);
    }

    void aFeedSizeOverTheLimitIsRefusedHereToo()
    {
        QTemporaryDir dir;
        QString err;
        auto f = VerifiedFile::open(writeFile(dir.filePath(QStringLiteral("a.exe")), "x"), &err);
        QVERIFY2(f, qPrintable(err));
        for (const qint64 size : {kMaxInstallerBytes + 1, qint64(0), qint64(-1)}) {
            Installer in = installerFor("x");
            in.size = size;
            const Verdict v = verify(*f, in, release(), testChannel(), Scope::User);
            QVERIFY(!v.ok);
            QVERIFY2(v.reason.contains(u"no usable checksum or size"), qPrintable(v.reason));
        }
    }

    void wrongChecksumOrSizeIsRefused()
    {
        QTemporaryDir dir;
        const QByteArray bytes("the right bytes");
        QString err;
        auto f = VerifiedFile::open(writeFile(dir.filePath(QStringLiteral("a.exe")), "the wrong bytes"), &err);   // same length
        QVERIFY2(f, qPrintable(err));
        const Verdict v = verify(*f, installerFor(bytes), release(), testChannel(), Scope::User);
        QVERIFY(!v.ok);
        QVERIFY(v.reason.contains(u"checksum"));
        Installer wrongSize = installerFor(bytes);
        wrongSize.size += 1;
        const Verdict s = verify(*f, wrongSize, release(), testChannel(), Scope::User);
        QVERIFY(!s.ok);
        QVERIFY(s.reason.contains(u"size"));
    }

    void signedByAnotherPublisherIsRefused()
    {
        NEEDS_SIGNED_FILE;
        const QByteArray bytes = readFile(signedFile());
        Channel test = testChannel();
        Checked noPin;
        check(noPin, bytes, test);
        QCOMPARE(noPin.verdict.signature.state, SignatureState::Valid);
        const QString subject = noPin.verdict.signature.subject;
        QVERIFY(subject.startsWith(u"CN="));
        QVERIFY(!noPin.verdict.ok);
        QVERIFY(noPin.verdict.reason.contains(u"no publisher is trusted"));

        test.publisher = QStringLiteral("CN=Someone Else");
        Checked wrongPin;
        check(wrongPin, bytes, test);
        QVERIFY(!wrongPin.verdict.ok);
        QVERIFY(wrongPin.verdict.reason.contains(u"not by the trusted publisher"));

        test.publisher = subject;
        Checked rightPin;
        check(rightPin, bytes, test, Scope::User, true);
        QVERIFY2(rightPin.verdict.ok, qPrintable(rightPin.verdict.reason));
    }

    void brokenSignaturesAreRefused_data()
    {
        QTest::addColumn<QString>("how");
        QTest::addColumn<QString>("detail");
        QTest::newRow("a program byte changed") << "program" << "0x80096010";                    // Windows sees it
        QTest::newRow("the signature zeroed") << "zero" << "malformed";
        QTest::newRow("another kind of certificate") << "type" << "not an Authenticode";
        QTest::newRow("data appended after the signature") << "append" << "0x00000000";          // Windows accepts it: only we refuse
        QTest::newRow("the signature hidden from the header") << "offset" << "malformed";
    }
    void brokenSignaturesAreRefused()
    {
        NEEDS_SIGNED_FILE;
        QFETCH(QString, how); QFETCH(QString, detail);
        QByteArray bytes = readFile(signedFile());
        const qsizetype entry = certEntry(bytes);
        const quint32 at = get32(bytes, entry), size = get32(bytes, entry + 4);
        QCOMPARE(qsizetype(at) + size, bytes.size());
        if (how == u"program") bytes[bytes.size() / 2] = char(bytes[bytes.size() / 2] ^ 0x5a);
        if (how == u"zero") bytes.replace(at + 8, size - 8, QByteArray(size - 8, '\0'));
        if (how == u"type") bytes[at + 6] = 1;
        if (how == u"offset") put32(bytes, entry, 0);
        if (how == u"append") {                       // CVE-2013-3900: neither field is covered by the signature
            put32(bytes, entry + 4, size + 64);
            put32(bytes, at, size + 64);
            bytes += QByteArray(64, 'e');
        }
        // the pin is the file's real signer, so only the broken signature stands in the way
        Checked good;
        check(good, readFile(signedFile()), testChannel());
        Channel test = testChannel();
        test.publisher = good.verdict.signature.subject;
        Checked c;
        check(c, bytes, test);
        qInfo("%s", qPrintable(c.verdict.signature.detail));
        QCOMPARE(c.verdict.signature.state, SignatureState::Invalid);
        QVERIFY(!c.verdict.ok);
        QVERIFY(c.verdict.signature.detail.contains(detail));
    }

    void aDistrustedSignerIsRefused()
    {
        NEEDS_SIGNED_FILE;
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_TRUST") != u"1") QSKIP("changes this user's certificate lists; CI only");
        const QByteArray bytes = readFile(signedFile());
        Checked before;
        check(before, bytes, testChannel());
        QCOMPARE(before.verdict.signature.state, SignatureState::Valid);
        Channel test = testChannel();
        test.publisher = before.verdict.signature.subject;
        // the signer's public certificate goes on this user's "disallowed" list for the length of the test
        auto disallow = [](const char *verb) {
            const QString script = QStringLiteral(
                "$ErrorActionPreference='Stop';$c=(Get-AuthenticodeSignature $env:ICESUITE_TEST_SIGNED_FILE).SignerCertificate;"
                "$s=New-Object System.Security.Cryptography.X509Certificates.X509Store 'Disallowed','CurrentUser';"
                "$s.Open('ReadWrite');$s.%1($c);$s.Close()").arg(QLatin1String(verb));
            return QProcess::execute(QStringLiteral("pwsh"), {QStringLiteral("-NoProfile"), QStringLiteral("-Command"), script});
        };
        QCOMPARE(disallow("Add"), 0);
        Checked c;
        check(c, bytes, test);
        const int undone = disallow("Remove");
        qInfo("%s", qPrintable(c.verdict.signature.detail));
        QCOMPARE(undone, 0);
        QCOMPARE(c.verdict.signature.state, SignatureState::Invalid);
        QVERIFY(!c.verdict.ok);
        Checked after;
        check(after, bytes, test);
        QVERIFY2(after.verdict.ok, qPrintable(after.verdict.reason));
    }

    // --- withdrawn certificates, with an authority of our own that exists only while this runs ---

    void withdrawnCertificates()
    {
        NEEDS_WINDOWS;
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_TRUST") != u"1") QSKIP("changes this PC's certificate lists; CI only");
        HttpServer srv;
        QTemporaryDir dir;
        const auto script = [&](const QStringList &more) {
            QProcess p;
            p.setProcessChannelMode(QProcess::MergedChannels);
            p.start(QStringLiteral("pwsh"), QStringList{QStringLiteral("-NoProfile"), QStringLiteral("-File"), QStringLiteral(TESTS_DIR "/throwaway-signer.ps1"), QStringLiteral("-Out"), QDir::toNativeSeparators(dir.path())} + more);
            if (!p.waitForFinished(120000)) return QStringLiteral("no end");
            return p.exitCode() == 0 ? QString() : QString::fromLocal8Bit(p.readAll());
        };
        const auto undo = qScopeGuard([&] { (void)script({QStringLiteral("-Undo")}); });
        const QString trouble = script({QStringLiteral("-Base"), QString::fromLatin1(srv.base()), QStringLiteral("-Program"), QDir::toNativeSeparators(QCoreApplication::applicationFilePath())});
        QVERIFY2(trouble.isEmpty(), qPrintable(trouble));
        const auto serve = [&](const QByteArray &name) {
            const QByteArray list = readFile(dir.filePath(QString::fromLatin1(name) + QStringLiteral(".crl")));
            srv.route('/' + name + ".crl", [list](const HttpRequest &r, QTcpSocket *s) { HttpServer::sendBody(r, s, list); });
        };
        for (const char *name : {"good", "held", "withdrawn", "stale", "issuer", "below", "user"}) serve(name);
        srv.route("/silent.crl", [](const HttpRequest &, QTcpSocket *) {});              // takes the question and never answers
        srv.route("/gone.crl", [](const HttpRequest &, QTcpSocket *s) { s->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); s->disconnectFromHost(); });

        qint64 took = 0;
        // The server answers on this thread, so the check waits on another. With the file's own signer as the pin.
        const auto verdictOn = [&](const char *name, Scope scope = Scope::User) {
            Verdict v;
            const QString path = dir.filePath(QString::fromLatin1(name) + QStringLiteral(".exe"));
            const std::unique_ptr<QThread> t(QThread::create([&] {
                QString err;
                const auto f = VerifiedFile::open(path, &err);
                if (!f) { v.reason = err; return; }
                Channel c = testChannel();
                c.publisher = f->signature().subject;
                QElapsedTimer clock;
                clock.start();
                v = verify(*f, installerFor(readFile(path)), release(true), c, scope);
                took = clock.elapsed();
            }));
            t->start();
            if (!QTest::qWaitFor([&] { return t->isFinished(); }, 90000)) qFatal("the check never ended");
            qInfo("%s: %d, chain %d, %lld ms, %s", name, int(v.ok), int(v.chain), took, qPrintable(v.reason + v.signature.detail));
            return v;
        };
#define IS(verdict, allowed, state) { const Verdict v = verdict; QVERIFY2(v.ok == allowed && v.chain == state, qPrintable(QStringLiteral("%1, chain %2: %3").arg(v.ok).arg(int(v.chain)).arg(v.reason))); }
        IS(verdictOn("good"), true, ChainState::Good);
        IS(verdictOn("good", Scope::Machine), true, ChainState::Good);

        // an answer that Windows holds and that is in date is as good
        IS(verdictOn("held"), true, ChainState::Good);
        srv.route("/held.crl", [](const HttpRequest &, QTcpSocket *s) { s->abort(); });
        IS(verdictOn("held"), true, ChainState::Good);

        IS(verdictOn("withdrawn"), false, ChainState::Withdrawn);
        IS(verdictOn("withdrawn", Scope::Machine), false, ChainState::Withdrawn);
        IS(verdictOn("below"), false, ChainState::Withdrawn);          // the one above it was withdrawn

        IS(verdictOn("gone"), false, ChainState::NoAnswer);
        IS(verdictOn("stale"), false, ChainState::NoAnswer);           // an answer that is out of date is none
        IS(verdictOn("no-address"), false, ChainState::NoAnswer);      // there is nobody to ask
        IS(verdictOn("silent"), false, ChainState::NoAnswer);
        QVERIFY2(took < 13000, qPrintable(QString::number(took)));

        QVERIFY(!verdictOn("user").ok);                                 // nobody trusts it yet
#ifdef Q_OS_WIN
        bool trusted = false;
        for (const wchar_t *place : {L"Software\\Microsoft\\SystemCertificates\\Root", L"Software\\Policies\\Microsoft\\SystemCertificates\\Root"}) {
            const UserRoot root(place, readFile(dir.filePath(QStringLiteral("user-root.cer"))));
            QVERIFY(root.cert);
            QProcess other;                            // what a program sees that starts only now
            other.start(QStringLiteral("pwsh"), {QStringLiteral("-NoProfile"), QStringLiteral("-Command"),
                QStringLiteral("$s=Get-AuthenticodeSignature '%1'; $s.Status; $s.StatusMessage; $t=([System.Security.Cryptography.X509Certificates.X509Certificate2]::new('%2')).Thumbprint; "
                               "'listed: ' + (Test-Path Cert:\\CurrentUser\\Root\\$t); $c=[System.Security.Cryptography.X509Certificates.X509Chain]::new(); $c.ChainPolicy.RevocationMode='NoCheck'; "
                               "'user chain: ' + $c.Build($s.SignerCertificate) + ' ' + ($c.ChainStatus.Status -join ','); Test-Path HKCU:\\Software\\Microsoft\\SystemCertificates\\Root\\ProtectedRoots")
                    .arg(dir.filePath(QStringLiteral("user.exe")), dir.filePath(QStringLiteral("user-root.cer")))});
            QVERIFY(other.waitForFinished(60000));
            qInfo("trusted elsewhere? %s", other.readAllStandardOutput().simplified().constData());
            trusted = QTest::qWaitFor([&] { QTest::qWait(300); return verdictOn("user").ok; }, 2000);
            qInfo("%ls: %s", place, trusted ? "trusted" : "not trusted");
            if (!trusted) continue;
            IS(verdictOn("user"), true, ChainState::Good);
            IS(verdictOn("user", Scope::Machine), false, ChainState::Untrusted);
            break;
        }
        QVERIFY(trusted);
#endif

        serve("gone");                                                 // how soon "Try again" helps: measured, not promised
        (void)verdictOn("gone");
    }

    void nobodyIsAskedAboutAFileThatIsRefusedAnyway()
    {
        NEEDS_SIGNED_FILE;
        Checked c;
        check(c, readFile(signedFile()), testChannel());
        QVERIFY(!c.verdict.ok);
        QVERIFY(c.verdict.chain == ChainState::NotAsked);
        Checked none;
        check(none, unsignedProgram(), testChannel());
        QVERIFY(none.verdict.ok && none.verdict.chain == ChainState::NotAsked);
    }

    // --- what holding the file means ---

    void aHeldFileCantBeNewlyOpenedForWriting()
    {
        NEEDS_WINDOWS;
        QTemporaryDir dir;
        const QString path = writeFile(dir.filePath(QStringLiteral("a.exe")), "checked bytes");
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        QFile w(path);
        QVERIFY(!w.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(!QFile::remove(path));
        QVERIFY(!QFile::rename(path, dir.filePath(QStringLiteral("b.exe"))));
        QFile r(path);
        QVERIFY(r.open(QIODevice::ReadOnly));
        f.reset();
        QVERIFY(w.open(QIODevice::WriteOnly | QIODevice::Append));
    }

    // Measured, not documented by Microsoft: if this ever fails, a mapped file can change after it was checked.
    void aFileSomeoneMappedForWritingCantBeChecked()
    {
        NEEDS_WINDOWS;
#ifdef Q_OS_WIN
        QTemporaryDir dir;
        const QString path = writeFile(dir.filePath(QStringLiteral("a.exe")), QByteArray(8192, 'a'));
        HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READWRITE, 0, 0, nullptr);
        QVERIFY(m);
        char *view = static_cast<char *>(MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, 0));
        QVERIFY(view);
        CloseHandle(m);
        CloseHandle(h);                                   // only the mapping is left
        QString err;
        auto f = VerifiedFile::open(path, &err);
        const bool opened = f != nullptr;
        UnmapViewOfFile(view);
        QVERIFY(!opened);
        f = VerifiedFile::open(path, &err);               // and once the mapping is gone, it can
        QVERIFY2(f, qPrintable(err));
#endif
    }

    // What holding the file does NOT do. This passes while the weakness exists; the installer runner covers it by
    // starting the path the handle reports, from its own private folder.
    void limitThePathCanLeadToAnotherFile()
    {
        NEEDS_WINDOWS;
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir(QStringLiteral("one")) && QDir(dir.path()).mkdir(QStringLiteral("two")));
        writeFile(dir.filePath(QStringLiteral("one/a.exe")), "checked");
        writeFile(dir.filePath(QStringLiteral("two/a.exe")), "another");
        const QString link = QDir::toNativeSeparators(dir.filePath(QStringLiteral("link")));
        auto pointAt = [&](const char *target) {
            return QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"), link,
                                                             QDir::toNativeSeparators(dir.filePath(QLatin1String(target)))});
        };
        QCOMPARE(pointAt("one"), 0);
        const QString path = dir.filePath(QStringLiteral("link/a.exe"));
        QString err;
        auto f = VerifiedFile::open(path, &err);
        QVERIFY2(f, qPrintable(err));
        QCOMPARE(QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("rmdir"), link}), 0);
        QCOMPARE(pointAt("two"), 0);
        QCOMPARE(f->sha256(), QCryptographicHash::hash("checked", QCryptographicHash::Sha256));   // the held file
        QCOMPARE(readFile(path), QByteArray("another"));                                          // the same path
        QProcess::execute(QStringLiteral("cmd"), {QStringLiteral("/c"), QStringLiteral("rmdir"), link});
    }
};

QTEST_GUILESS_MAIN(TstVerifier)
#include "tst_verifier.moc"
