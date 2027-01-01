// The inventory against real registry entries under made-up app ids: this user's list always, and the lists for all users
// when ICESUITE_TEST_MAY_CHANGE_SYSTEM is set (CI). Every entry is removed again.
#include "inventory.h"

#include <QFile>
#include <QTest>
#include <QUuid>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <sddl.h>
#endif

using namespace icesuite;

#ifdef Q_OS_WIN
namespace {
// One made-up entry in one of Windows' lists, gone again when this goes away.
class Entry
{
public:
    Entry(const QString &app, HKEY root, REGSAM view)
        : m_root(root), m_view(view), m_path(QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + uninstallKeyFor(app))
    {
        const LSTATUS s = RegCreateKeyExW(root, wide(m_path), 0, nullptr, 0, KEY_ALL_ACCESS | view, nullptr, &m_key, nullptr);
        if (s != ERROR_SUCCESS) qFatal("can't create a test entry (error %ld)", long(s));
    }
    ~Entry()
    {
        RegCloseKey(m_key);
        RegDeleteKeyExW(m_root, wide(m_path), m_view, 0);
    }
    Entry(const Entry &) = delete;
    Entry &operator=(const Entry &) = delete;

    void text(const wchar_t *name, const QString &v) { raw(name, REG_SZ, v.utf16(), DWORD((v.size() + 1) * 2)); }
    void raw(const wchar_t *name, DWORD type, const void *data, DWORD bytes)
    {
        if (RegSetValueExW(m_key, name, 0, type, static_cast<const BYTE *>(data), bytes) != ERROR_SUCCESS) qFatal("can't write a test value");
    }
    void access(const wchar_t *sddl)
    {
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)
            || RegSetKeySecurity(m_key, DACL_SECURITY_INFORMATION, sd) != ERROR_SUCCESS) qFatal("can't change a test entry's access");
        LocalFree(sd);
    }

private:
    static LPCWSTR wide(const QString &s) { return reinterpret_cast<LPCWSTR>(s.utf16()); }
    HKEY m_root, m_key = nullptr;
    REGSAM m_view;
    QString m_path;
};
QString madeUpApp() { return QStringLiteral("test-") + QUuid::createUuid().toString(QUuid::Id128); }
} // namespace
#endif

class TstInventory : public QObject
{
    Q_OBJECT
private slots:
    void initTestCase()
    {
#ifndef Q_OS_WIN
        QSKIP("reads the Windows registry");
#endif
    }

    void keysComeFromTheAppIdOnly()
    {
        QCOMPARE(uninstallKeyFor(QStringLiteral("icesuite-hello-qt")), QStringLiteral("IceSuite.icesuite-hello-qt_is1"));
        for (const char *bad : {"", "..\\Run", "a/b", "A", "-a", "a\n", "a b"}) {
            QVERIFY2(uninstallKeyFor(QString::fromLatin1(bad)).isEmpty(), bad);
            QVERIFY(!findInstalled(QString::fromLatin1(bad)).isKnown());
        }
        QVERIFY(uninstallKeyFor(QString(101, u'a')).isEmpty());
        // and it is the form icesuite-release writes into its shared example feed
        QFile f(QStringLiteral(FIXTURES_DIR "/icesuite-release/windows-feed-v1.example.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const auto feed = parseAppFeed(f.readAll());
        QCOMPARE(feed.value.releases[0].installers[0].identity.uninstallKey, uninstallKeyFor(feed.value.app));
    }

    void versionsAreCompared()
    {
        const auto cmp = [](const char *a, const char *b) { return compareInstalled(QString::fromLatin1(a), QString::fromLatin1(b)); };
        QVERIFY(cmp("0.1.0", "0.1.0") == InstalledState::Current);
        QVERIFY(cmp("0.1.0-alpha.1", "0.1.0") == InstalledState::UpdateAvailable);
        QVERIFY(cmp("0.2.0", "0.1.0") == InstalledState::NewerThanOffered);
        QVERIFY(cmp("", "0.1.0") == InstalledState::UnknownVersion);
        QVERIFY(cmp("1.0", "0.1.0") == InstalledState::UnknownVersion);
    }

    void textFromElsewhereIsOneShortLine()
    {
        QCOMPARE(oneLine(QStringLiteral("  IceSuite Hello Qt "), 100), QStringLiteral("IceSuite Hello Qt"));
        QCOMPARE(oneLine(QStringLiteral("a\r\nb\tc\u2028d\u2029e"), 100), QStringLiteral("a b c d e"));
        QCOMPARE(oneLine(QStringLiteral("a\u202eb\u2066c\u200fd\u200be"), 100), QStringLiteral("abcde"));
        QCOMPARE(oneLine(QString(200, u'x'), 10), QString(9, u'x') + QChar(0x2026));
        QCOMPARE(oneLine(QString(8, u'x') + QStringLiteral("\U0001F600") + QStringLiteral("yyy"), 10), QString(8, u'x') + QChar(0x2026));      // no half character
        QCOMPARE(oneLine(QStringLiteral("\n\u202e"), 10), QString());
        for (const char16_t c : {u'\u3164', u'\u2800', u'\u115f', u'\u1160', u'\uffa0', u'\u00a0', u'\u034f', u'\ufe0f'})
            QCOMPARE(oneLine(QString(3, QChar(c)) + u' ' + QChar(c), 10), QString());                     // nobody would see a name
        QCOMPARE(oneLine(QStringLiteral("a\u3164b"), 10), QStringLiteral("a\u3164b"));
    }

#ifdef Q_OS_WIN
    void nothingListedIsKnownToBeNothing()
    {
        const Inventory inv = findInstalled(madeUpApp());
        QVERIFY2(inv.isKnown(), qPrintable(inv.error));
        QVERIFY(inv.entries.isEmpty());
    }

    void everyAppOfOursForThisUserIsFound()
    {
        const QString app = QStringLiteral("made-up-") + QUuid::createUuid().toString(QUuid::Id128);
        QVERIFY(!installedForUser().contains(app));
        Entry e(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);
        QCOMPARE(installedForUser().count(app), 1);
        for (const QString &found : installedForUser()) QVERIFY(!uninstallKeyFor(found).isEmpty());
    }

    void anAppForThisUserIsFoundOnce()
    {
        const QString app = madeUpApp();
        Entry e(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);
        e.text(L"DisplayName", QStringLiteral("Probe"));
        e.text(L"DisplayVersion", QStringLiteral("0.1.0-alpha.1"));
        e.text(L"InstallLocation", QStringLiteral("C:\\Somewhere\\"));
        e.text(L"UninstallString", QStringLiteral("\"C:\\Somewhere\\unins000.exe\""));
        const Inventory inv = findInstalled(app);
        QVERIFY2(inv.isKnown(), qPrintable(inv.error));
        QCOMPARE(inv.entries.size(), qsizetype(1));
        const InstalledApp &a = inv.entries[0];
        QVERIFY(a.scope == Scope::User);
        QCOMPARE(a.name, QStringLiteral("Probe"));
        QCOMPARE(a.version, QStringLiteral("0.1.0-alpha.1"));
        QCOMPARE(a.location, QStringLiteral("C:\\Somewhere\\"));
        QCOMPARE(a.uninstallCommand, QStringLiteral("\"C:\\Somewhere\\unins000.exe\""));
        QVERIFY(a.changed != 0);
    }

    void bothListsForAllUsersAreRead()
    {
        if (qEnvironmentVariable("ICESUITE_TEST_MAY_CHANGE_SYSTEM") != u"1") QSKIP("writes to the list for all users; CI only");
        const QString app = madeUpApp();
        Entry user(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY), wide(app, HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY),
              narrow(app, HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY);
        user.text(L"DisplayVersion", QStringLiteral("1.0.0"));
        wide.text(L"DisplayVersion", QStringLiteral("2.0.0"));
        narrow.text(L"DisplayVersion", QStringLiteral("3.0.0"));
        const Inventory inv = findInstalled(app);
        QVERIFY2(inv.isKnown(), qPrintable(inv.error));
        QCOMPARE(inv.entries.size(), qsizetype(3));
        QVERIFY(inv.entries[0].scope == Scope::User && inv.entries[0].version == u"1.0.0");
        QVERIFY(inv.entries[1].scope == Scope::Machine && !inv.entries[1].in32BitList && inv.entries[1].version == u"2.0.0");
        QVERIFY(inv.entries[2].scope == Scope::Machine && inv.entries[2].in32BitList && inv.entries[2].version == u"3.0.0");
    }

    void whatCountsAsAChange()
    {
        const QString app = madeUpApp(), version = QStringLiteral("1.0.0");
        auto look = [&] { return findInstalled(app).entries.value(0); };
        InstalledApp first;
        {
            Entry e(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);
            e.text(L"DisplayVersion", version);
            first = look();
            QTest::qWait(50);
            QVERIFY(look() == first);                                  // looking changes nothing
            e.text(L"DisplayVersion", version);
            QVERIFY(look() == first);                                  // nor does writing the same value again
        }
        QTest::qWait(50);
        Entry again(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);          // made anew with the same content, as Inno Setup does
        again.text(L"DisplayVersion", version);
        const InstalledApp second = look();
        QCOMPARE(second.version, first.version);
        QVERIFY(second.changed > first.changed);
    }

    void oddValuesAreLeftEmpty()
    {
        const QString app = madeUpApp();
        Entry e(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);
        const DWORD number = 7;
        e.raw(L"DisplayVersion", REG_DWORD, &number, sizeof(number));
        const wchar_t expandable[] = L"%SystemRoot%\\x.exe";
        e.raw(L"UninstallString", REG_EXPAND_SZ, expandable, sizeof(expandable));
        e.text(L"InstallLocation", QString(20000, u'a'));
        const wchar_t unfinished[] = {L'P', L'r', L'o', L'b', L'e'};   // no end-of-text mark
        e.raw(L"DisplayName", REG_SZ, unfinished, sizeof(unfinished));
        const Inventory inv = findInstalled(app);
        QVERIFY(inv.isKnown());
        QCOMPARE(inv.entries.size(), qsizetype(1));                    // still listed: the app is there
        QVERIFY(inv.entries[0].version.isEmpty());
        QVERIFY(inv.entries[0].uninstallCommand.isEmpty());
        QVERIFY(inv.entries[0].location.isEmpty());
        QCOMPARE(inv.entries[0].name, QStringLiteral("Probe"));
    }

    void anUnreadableEntryIsNotCalledNotInstalled()
    {
        const QString app = madeUpApp();
        Entry e(app, HKEY_CURRENT_USER, KEY_WOW64_64KEY);
        e.access(L"D:P(D;;KR;;;WD)");                                  // nobody may read it
        const Inventory inv = findInstalled(app);
        e.access(L"D:P(A;;KA;;;WD)");
        QVERIFY(!inv.isKnown());
        QVERIFY(inv.entries.isEmpty());
        QVERIFY(findInstalled(app).isKnown());
    }
#endif
};

QTEST_GUILESS_MAIN(TstInventory)
#include "tst_inventory.moc"
