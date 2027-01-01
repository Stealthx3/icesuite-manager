#include "inventory.h"
#include "version.h"

#include <algorithm>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace icesuite {

InstalledState compareInstalled(const QString &installedVersion, const QString &offeredVersion)
{
    if (!isValidVersion(installedVersion) || !isValidVersion(offeredVersion)) return InstalledState::UnknownVersion;
    const int c = compareVersions(installedVersion, offeredVersion);
    return c < 0 ? InstalledState::UpdateAvailable : c > 0 ? InstalledState::NewerThanOffered : InstalledState::Current;
}

QString oneLine(const QString &text, int most)
{
    QString line;
    for (const QChar c : text) {
        switch (c.category()) {
        case QChar::Other_Control:
        case QChar::Separator_Line:
        case QChar::Separator_Paragraph: line += u' '; break;
        case QChar::Other_Format: break;                   // direction marks, and others that nobody sees
        default: line += c;
        }
        if (line.size() > 4 * most) break;                 // the rest can't be shown anyway
    }
    line = line.simplified();
    // Letters and signs that look like nothing at all. A line of only those would be an empty name.
    const auto seen = [](QChar c) {
        static const QString blanks = QStringLiteral("\u115f\u1160\u2800\u3164\uffa0");
        return !c.isSpace() && !c.isMark() && !blanks.contains(c);
    };
    if (std::none_of(line.cbegin(), line.cend(), seen)) return {};
    if (line.size() <= most) return line;
    line.truncate(most - 1);
    if (line.back().isHighSurrogate()) line.chop(1);
    return line + QChar(0x2026);
}

#ifdef Q_OS_WIN

namespace {

// A text value, or nothing when it is missing, isn't plain text, or is absurdly long.
QString textValue(HKEY key, const wchar_t *name)
{
    constexpr DWORD kMaxBytes = 32768;
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || type != REG_SZ || bytes > kMaxBytes)
        return {};
    QList<wchar_t> buf(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE *>(buf.data()), &bytes) != ERROR_SUCCESS || type != REG_SZ)
        return {};
    return QString::fromWCharArray(buf.constData());   // stops at the first end-of-text mark; the last one is always ours
}

} // namespace

QStringList installedForUser()
{
    QStringList apps;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_ENUMERATE_SUB_KEYS, &key) != ERROR_SUCCESS) return apps;
    const QString before = QStringLiteral("IceSuite."), after = QStringLiteral("_is1");
    wchar_t name[256];                                 // Windows' own limit for a key's name
    for (DWORD i = 0;; ++i) {
        DWORD size = 256;
        const LSTATUS s = RegEnumKeyExW(key, i, name, &size, nullptr, nullptr, nullptr, nullptr);
        if (s == ERROR_MORE_DATA) continue;
        if (s != ERROR_SUCCESS) break;
        const QString found = QString::fromWCharArray(name, int(size));
        if (!found.startsWith(before) || !found.endsWith(after)) continue;
        const QString app = found.mid(before.size(), found.size() - before.size() - after.size());
        if (uninstallKeyFor(app) == found) apps << app;       // only what is an app's id
    }
    RegCloseKey(key);
    apps.sort();
    return apps;
}

Inventory findInstalled(const QString &app)
{
    Inventory inv;
    const QString name = uninstallKeyFor(app);
    if (name.isEmpty()) { inv.error = QStringLiteral("'%1' is not an app id").arg(app); return inv; }
    const QString path = QStringLiteral("Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\") + name;

    struct Place { HKEY root; Scope scope; REGSAM view; };
    const Place places[] = {{HKEY_CURRENT_USER, Scope::User, KEY_WOW64_64KEY},
                            {HKEY_CURRENT_USER, Scope::User, KEY_WOW64_32KEY},
                            {HKEY_LOCAL_MACHINE, Scope::Machine, KEY_WOW64_64KEY},
                            {HKEY_LOCAL_MACHINE, Scope::Machine, KEY_WOW64_32KEY}};
    for (const Place &p : places) {
        HKEY key = nullptr;
        const LSTATUS opened = RegOpenKeyExW(p.root, reinterpret_cast<LPCWSTR>(path.utf16()), 0, KEY_QUERY_VALUE | p.view, &key);
        if (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND) continue;   // not listed here
        if (opened != ERROR_SUCCESS) {
            inv.error = QStringLiteral("Windows' list of installed apps couldn't be read (error %1)").arg(opened);
            continue;
        }
        InstalledApp a;
        a.scope = p.scope;
        a.in32BitList = p.scope == Scope::Machine && p.view == KEY_WOW64_32KEY;
        a.name = textValue(key, L"DisplayName");
        a.version = textValue(key, L"DisplayVersion");
        a.location = textValue(key, L"InstallLocation");
        a.uninstallCommand = textValue(key, L"UninstallString");
        FILETIME t{};
        if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &t) == ERROR_SUCCESS)
            a.changed = (quint64(t.dwHighDateTime) << 32) | t.dwLowDateTime;
        RegCloseKey(key);
        // this user's list is the same one in both views, so the second look finds the same entry again
        if (!inv.entries.contains(a)) inv.entries << a;
    }
    return inv;
}

#else

QStringList installedForUser() { return {}; }

Inventory findInstalled(const QString &app)
{
    Inventory inv;
    inv.error = uninstallKeyFor(app).isEmpty() ? QStringLiteral("'%1' is not an app id").arg(app)
                                               : QStringLiteral("installed apps can only be read on Windows");
    return inv;
}

#endif

} // namespace icesuite
