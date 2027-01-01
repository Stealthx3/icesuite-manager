#include "system.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <map>
#include <vector>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <userenv.h>

namespace icesuite {

namespace {

LPCWSTR wide(const QString &s) { return reinterpret_cast<LPCWSTR>(s.utf16()); }
// The form that turns off path length limits and every other reading of the name.
QString exact(const QString &path) { return QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(QDir::cleanPath(path)); }
QString lastError(const char *what) { return QStringLiteral("%1 (error %2)").arg(QLatin1String(what)).arg(GetLastError()); }

class Handle : public Hold
{
public:
    explicit Handle(HANDLE h = nullptr) : m_h(h == INVALID_HANDLE_VALUE ? nullptr : h) {}
    ~Handle() override { if (m_h) CloseHandle(m_h); }
    Handle(Handle &&o) noexcept : m_h(o.m_h) { o.m_h = nullptr; }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    HANDLE get() const { return m_h; }
    explicit operator bool() const { return m_h != nullptr; }
    void leak() { m_h = nullptr; }

private:
    HANDLE m_h;
};

// Opens the thing itself, not what a link points at.
Handle openItself(const QString &path, DWORD access, DWORD share)
{
    return Handle(CreateFileW(wide(exact(path)), access, share, nullptr, OPEN_EXISTING,
                              FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}
bool isLink(HANDLE h)
{
    FILE_ATTRIBUTE_TAG_INFO info{};
    return !GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof(info)) || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

// Where a handle really is: "C:\…", or nothing for a network place or a drive without a letter.
QString finalPath(HANDLE h)
{
    std::vector<wchar_t> buf(32768);
    const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    if (n == 0 || n >= buf.size()) return {};
    static const QRegularExpression local(QStringLiteral("\\A\\\\\\\\\\?\\\\([A-Za-z]:\\\\.*)\\z"), QRegularExpression::DotMatchesEverythingOption);
    return local.match(QString::fromWCharArray(buf.data(), int(n))).captured(1);
}
bool sameFile(HANDLE a, HANDLE b)
{
    FILE_ID_INFO x{}, y{};
    return GetFileInformationByHandleEx(a, FileIdInfo, &x, sizeof(x)) && GetFileInformationByHandleEx(b, FileIdInfo, &y, sizeof(y))
        && x.VolumeSerialNumber == y.VolumeSerialNumber && memcmp(&x.FileId, &y.FileId, sizeof(x.FileId)) == 0;
}
QString programOf(HANDLE process)
{
    std::vector<wchar_t> buf(32768);
    DWORD n = DWORD(buf.size());
    return QueryFullProcessImageNameW(process, 0, buf.data(), &n) ? QString::fromWCharArray(buf.data(), int(n)) : QString();
}
// The same, in the form finalPath() gives, for comparing: short names ("RUNNER~1") are spelled out.
QString realProgramOf(HANDLE process)
{
    const QString program = programOf(process);
    if (!program.contains(u'~')) return program;
    const Handle h = openItself(program, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
    const QString real = h ? finalPath(h.get()) : QString();
    return real.isEmpty() ? program : real;
}
// The names of the programs in an app's folder, in lower case. False when there is too much in it to look through.
bool programNames(const QString &folder, QSet<QString> *names)
{
    // nearly every app has one of these, so the name says nothing
    static const QRegularExpression uninstaller(QStringLiteral("\\Aunins[0-9]+\\.exe\\z"));
    int left = 20000;
    QDirIterator it(folder, QDir::Files | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        if (--left < 0) return false;
        it.next();
        const QString name = it.fileName().toLower();
        if (name.endsWith(u".exe") && !uninstaller.match(name).hasMatch()) names->insert(name);
    }
    return true;
}
// Where a folder really is, following links, ending in a backslash.
QString realFolder(const QString &folder, bool *missing)
{
    const Handle dir(CreateFileW(wide(exact(folder)), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    const DWORD why = dir ? 0 : GetLastError();
    *missing = why == ERROR_FILE_NOT_FOUND || why == ERROR_PATH_NOT_FOUND;
    QString real = dir ? finalPath(dir.get()) : QString();
    if (!real.isEmpty() && !real.endsWith(u'\\')) real += u'\\';
    return real;
}
quint64 startTimeOf(HANDLE process)
{
    FILETIME start{}, a{}, b{}, c{};
    return GetProcessTimes(process, &start, &a, &b, &c) ? (quint64(start.dwHighDateTime) << 32) | start.dwLowDateTime : 0;
}

// Deletes a folder and what is in it. A link inside is removed itself, never followed.
void deleteTree(const QString &path)
{
    WIN32_FIND_DATAW d{};
    const HANDLE find = FindFirstFileW(wide(exact(path) + QStringLiteral("\\*")), &d);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const QString name = QString::fromWCharArray(d.cFileName);
            if (name == u"." || name == u"..") continue;
            const QString child = path + u'/' + name, native = QStringLiteral("\\\\?\\") + QDir::toNativeSeparators(child);
            if (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(wide(native), d.dwFileAttributes & ~DWORD(FILE_ATTRIBUTE_READONLY));
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(wide(native));
            else if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(wide(native));
            else deleteTree(child);
        } while (FindNextFileW(find, &d));
        FindClose(find);
    }
    RemoveDirectoryW(wide(exact(path)));
}

class RealProcess : public InstallerProcess
{
public:
    RealProcess(HANDLE process, HANDLE thread, HANDLE job, quint32 id)
        : m_process(process), m_thread(thread), m_job(job), m_id(id), m_start(startTimeOf(process)) {}

    quint32 id() const override { return m_id; }
    quint64 startTime() const override { return m_start; }
    bool runsFile(const VerifiedFile &file) const override
    {
        const QString program = programOf(m_process.get());
        if (program.isEmpty()) return false;
        const Handle h = openItself(program, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        return h && sameFile(h.get(), static_cast<HANDLE>(file.nativeHandle()));
    }
    bool letGo() override
    {
        if (ResumeThread(m_thread.get()) == DWORD(-1)) return false;
        // Until here, the job ended the process with us. From now on it must outlive a crash of ours. In this order a crash
        // in between ends an installer that has barely begun; the other way round it would leave one paused for ever.
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION none{};
        // If untying fails, never close the job while we live, because closing it would end the installer.
        if (!SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &none, sizeof(none))) {
            m_job.leak();
            m_endsWithUs = true;
        }
        return true;
    }
    bool endsWithUs() const override { return m_endsWithUs; }
    Wait wait(int ms) override
    {
        switch (WaitForSingleObject(m_process.get(), DWORD(ms))) {
        case WAIT_OBJECT_0: return Wait::Ended;
        case WAIT_TIMEOUT: return Wait::StillRunning;
        default: return Wait::Failed;
        }
    }
    std::optional<quint32> exitCode() const override
    {
        DWORD code = 0;
        if (WaitForSingleObject(m_process.get(), 0) != WAIT_OBJECT_0 || !GetExitCodeProcess(m_process.get(), &code)) return std::nullopt;
        return quint32(code);
    }

private:
    Handle m_process, m_thread, m_job;
    quint32 m_id;
    quint64 m_start;
    bool m_endsWithUs = false;
};

// This user's environment as Windows makes it at sign-in, not ours: nothing we were started with is passed on.
std::vector<wchar_t> cleanEnvironment(const QString &temp)
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &raw)) return {};
    const Handle token(raw);
    void *block = nullptr;
    if (!CreateEnvironmentBlock(&block, token.get(), FALSE)) return {};
    struct NoCase { bool operator()(const QString &a, const QString &b) const { return a.compare(b, Qt::CaseInsensitive) < 0; } };
    std::map<QString, QString, NoCase> vars;
    for (const wchar_t *p = static_cast<const wchar_t *>(block); *p; p += wcslen(p) + 1) {
        const QString line = QString::fromWCharArray(p);
        const qsizetype eq = line.indexOf(u'=', 1);
        if (eq > 0 && !line.startsWith(u'=') && !line.startsWith(u"__")) vars[line.left(eq)] = line.mid(eq + 1);   // "__COMPAT_LAYER" changes how programs start
    }
    DestroyEnvironmentBlock(block);
    vars[QStringLiteral("TEMP")] = vars[QStringLiteral("TMP")] = temp;
    std::vector<wchar_t> out;
    for (const auto &[name, value] : vars) {
        const std::wstring line = (name + u'=' + value).toStdWString();
        out.insert(out.end(), line.begin(), line.end());
        out.push_back(L'\0');
    }
    out.push_back(L'\0');
    return out;
}

} // namespace

bool isRunFolderName(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("\\Arun-[0-9a-f]{32}\\z"));
    return re.match(name).hasMatch();
}

QString installerName(const QString &runFolder) { return QStringLiteral("installer-") + runFolder.mid(4, 8); }

QString folderOf(const QString &program)
{
    const QString p = QDir::toNativeSeparators(program);
    return p.left(p.lastIndexOf(u'\\'));
}

QStringList parsePlannedChanges(const QByteArray &utf16)
{
    // split at every end of text, over the whole length: an empty text in the middle is a deletion's second half, not the end
    const QString all(reinterpret_cast<const QChar *>(utf16.constData()), utf16.size() / 2);
    QStringList paths;
    for (QString p : all.split(QChar(u'\0'), Qt::SkipEmptyParts)) {
        const qsizetype at = p.indexOf(u"\\??\\");          // what is before it, such as "!", says how to move
        if (at >= 0) p = p.mid(at + 4);
        else if (p.startsWith(u'!')) p = p.mid(1);
        if (!p.isEmpty()) paths << p;
    }
    return paths;
}

QStringList inFolder(const QStringList &paths, const QString &folder)
{
    const auto spelledOut = [](const QString &path) {      // short names ("RUNNER~1") where Windows can tell what they mean
        if (!path.contains(u'~')) return path;
        std::vector<wchar_t> buf(32768);
        QString known = path, rest;                        // the last parts may be gone already
        while (known.size() > 3) {
            const DWORD n = GetLongPathNameW(wide(known), buf.data(), DWORD(buf.size()));
            if (n > 0 && n < buf.size()) return QString::fromWCharArray(buf.data(), int(n)) + rest;
            const qsizetype cut = known.lastIndexOf(u'\\');
            if (cut < 0) break;
            rest = known.mid(cut) + rest;
            known = known.left(cut);
        }
        return path;
    };
    const QString in = spelledOut(QDir::toNativeSeparators(QDir::cleanPath(folder))) + u'\\';
    QStringList found;
    for (const QString &p : paths)
        if ((spelledOut(QDir::toNativeSeparators(p)) + u'\\').startsWith(in, Qt::CaseInsensitive)) found << p;
    return found;
}

System::System(const QString &dataFolder) : m_data(QDir::cleanPath(QDir(dataFolder).absolutePath())) {}
System::~System() = default;

Elevation judgeElevation(const std::optional<RightsSigns> &s)
{
    if (!s) return Elevation::Unknown;
    if (!s->flag && !s->administrator && !s->highIntegrity && !s->byPrompt) return Elevation::Normal;
    return s->byPrompt ? Elevation::StartedElevated : Elevation::AlwaysElevated;
}

Elevation System::elevation() const
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return judgeElevation(std::nullopt);
    const Handle token(raw);
    DWORD n = 0;
    TOKEN_ELEVATION flag{};
    TOKEN_ELEVATION_TYPE type{};
    alignas(TOKEN_MANDATORY_LABEL) BYTE label[256];
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sidSize = sizeof(sid);
    BOOL administrator = FALSE;
    if (!GetTokenInformation(token.get(), TokenElevation, &flag, sizeof(flag), &n)
        || !GetTokenInformation(token.get(), TokenElevationType, &type, sizeof(type), &n)
        || !GetTokenInformation(token.get(), TokenIntegrityLevel, label, sizeof(label), &n)
        || !CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &sidSize)
        || !CheckTokenMembership(nullptr, sid, &administrator)) return judgeElevation(std::nullopt);
    PSID level = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(label)->Label.Sid;
    const DWORD integrity = *GetSidSubAuthority(level, DWORD(*GetSidSubAuthorityCount(level) - 1));
    return judgeElevation(RightsSigns{flag.TokenIsElevated != 0, administrator != FALSE, integrity >= SECURITY_MANDATORY_HIGH_RID,
                                      type == TokenElevationTypeFull});
}

Inventory System::installed(const QString &app) const { return findInstalled(app); }

namespace {
// Looks at every running program. `ours` gets real paths. One that we may not look at makes the answer "can't say" when its
// name is among the suspects; most of those are Windows' own or another account's.
OpenPrograms lookAtPrograms(const std::function<bool(const QString &)> &ours, const QSet<QString> &suspects, bool suspectAll,
                            const std::function<bool(const QString &, quint64 start)> &maybeOurs = {})
{
    const Handle all(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    if (!all || !Process32FirstW(all.get(), &e)) return {{}, false};
    OpenPrograms found;
    bool unseen = false;
    do {
        const QString name = QString::fromWCharArray(e.szExeFile);
        const Handle p(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID));
        const QString program = p ? realProgramOf(p.get()) : QString();
        if (!program.isEmpty() && ours(program)) found.names << name;
        // our installer looks like this once it was given another account's rights, and an app that is open in another account
        else if (program.isEmpty() && (suspectAll || suspects.contains(name.toLower()))) unseen = true;
        else if (!program.isEmpty() && maybeOurs && maybeOurs(program, startTimeOf(p.get()))) unseen = true;
    } while (Process32NextW(all.get(), &e));
    found.known = GetLastError() == ERROR_NO_MORE_FILES && !unseen;
    found.names.removeDuplicates();
    return found;
}
} // namespace

OpenPrograms System::openPrograms(const QString &folder) const
{
    if (folder.isEmpty()) return {{}, false};
    bool missing = false;
    const QString in = realFolder(folder, &missing);
    if (missing) return {{}, true};                       // nothing can run from a folder that isn't there
    if (in.isEmpty()) return {{}, false};
    QSet<QString> suspects;
    bool listed = true;
    const QString path = QDir::cleanPath(folder), run = path.section(u'/', -1);
    if (isRunFolderName(run) && path.compare(runFolderPath(run), Qt::CaseInsensitive) == 0)
        suspects = {installerName(run) + QStringLiteral(".exe"), installerName(run) + QStringLiteral(".tmp")};
    else
        listed = programNames(folder, &suspects);
    return lookAtPrograms([&](const QString &program) { return program.startsWith(in, Qt::CaseInsensitive); }, suspects, !listed);
}

OpenPrograms System::openUninstallers(const QString &uninstaller, const QString &runFolder, quint64 since) const
{
    bool missing = false;
    const QString in = runFolder.isEmpty() ? QString() : realFolder(runFolder, &missing);
    if (in.isEmpty() && !missing && !runFolder.isEmpty()) return {{}, false};
    const QString program = QDir::toNativeSeparators(uninstaller);
    if (runFolder.isEmpty()) return lookAtPrograms([&](const QString &p) { return p.compare(program, Qt::CaseInsensitive) == 0; }, {}, false);
    bool noRuns = false;
    const QString runs = realFolder(m_data + QStringLiteral("/runs"), &noRuns);
    return lookAtPrograms([&](const QString &p) {
        return p.compare(program, Qt::CaseInsensitive) == 0 || (!in.isEmpty() && p.startsWith(in, Qt::CaseInsensitive));
    }, {QFileInfo(uninstaller).fileName().toLower(), QStringLiteral("_unins.tmp")}, false, [&](const QString &p, quint64 start) {
        if (start != 0 && start < since) return false;
        return p.endsWith(u"\\_unins.tmp", Qt::CaseInsensitive) && (runs.isEmpty() || !p.startsWith(runs, Qt::CaseInsensitive));
    });
}

Remains System::remains(const QString &uninstaller) const
{
    Remains r;
    const auto there = [&r](const QString &path, bool *empty) {
        const Handle h = openItself(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE);
        const DWORD why = h ? 0 : GetLastError();
        FILE_STANDARD_INFO info{};
        if (h && empty) {
            if (GetFileInformationByHandleEx(h.get(), FileStandardInfo, &info, sizeof(info))) *empty = info.EndOfFile.QuadPart == 0;
            else r.known = false;
        }
        if (!h && why != ERROR_FILE_NOT_FOUND && why != ERROR_PATH_NOT_FOUND) r.known = false;
        return bool(h);
    };
    bool empty = false;
    r.folder = there(folderOf(uninstaller), nullptr);
    r.exe = there(uninstaller, nullptr);
    r.dat = there(uninstaller.chopped(4) + QStringLiteral(".dat"), &empty) && !empty;
    // a drive that isn't there looks the same as a deleted folder
    if (!r.folder && !there(uninstaller.left(3), nullptr)) r.known = false;
    return r;
}

namespace {
QString knownFolder(const KNOWNFOLDERID &id)
{
    wchar_t *p = nullptr;
    const HRESULT ok = SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &p);
    const QString path = SUCCEEDED(ok) && p ? QString::fromWCharArray(p) : QString();
    CoTaskMemFree(p);
    return path;
}
// Where every listed app says it is, except this one. Nothing when a list can't be read to its end.
std::optional<QStringList> otherApps(const QString &app)
{
    QStringList l;
    const struct { HKEY root; REGSAM view; } places[] = {{HKEY_CURRENT_USER, KEY_WOW64_64KEY}, {HKEY_LOCAL_MACHINE, KEY_WOW64_64KEY}, {HKEY_LOCAL_MACHINE, KEY_WOW64_32KEY}};
    for (const auto &p : places) {
        HKEY list = nullptr;
        const LSTATUS opened = RegOpenKeyExW(p.root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | p.view, &list);
        if (opened == ERROR_FILE_NOT_FOUND) continue;      // this list doesn't exist
        if (opened != ERROR_SUCCESS) return std::nullopt;
        wchar_t key[256];                                  // the longest name a key can have
        LSTATUS more = ERROR_SUCCESS;
        for (DWORD i = 0, n = 256; (more = RegEnumKeyExW(list, i, key, &n, nullptr, nullptr, nullptr, nullptr)) == ERROR_SUCCESS; ++i, n = 256) {
            if (QString::fromWCharArray(key, int(n)).compare(uninstallKeyFor(app), Qt::CaseInsensitive) == 0) continue;
            std::vector<wchar_t> text(32768);
            DWORD bytes = DWORD(text.size() * sizeof(wchar_t));
            if (RegGetValueW(list, key, L"InstallLocation", RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS) continue;
            const QString where = QString::fromWCharArray(text.data()).remove(u'"').trimmed();
            if (!where.isEmpty()) l << where;
        }
        RegCloseKey(list);
        if (more != ERROR_NO_MORE_ITEMS) return std::nullopt;
    }
    return l;
}
} // namespace

QString System::folderNotAllowed(const QString &folder, const QString &app) const
{
    const QString drive = folder.left(3);
    if (drive.size() < 3 || folder.size() <= 3) return QStringLiteral("it is a whole drive");
    const UINT type = GetDriveTypeW(wide(drive));
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) return QStringLiteral("it isn't on a drive of this PC");
    const QString mine = folder + u'\\';
    const auto holds = [&mine](const QString &other) {     // it is that folder, or above it; by real paths
        bool missing = false;
        const QString real = realFolder(other, &missing);
        return !real.isEmpty() && real.startsWith(mine, Qt::CaseInsensitive);
    };
    const QString local = knownFolder(FOLDERID_LocalAppData), windows = knownFolder(FOLDERID_Windows), profile = knownFolder(FOLDERID_Profile);
    if (local.isEmpty() || windows.isEmpty() || profile.isEmpty()) return QStringLiteral("Windows didn't say where its own folders are");
    for (const QString &p : {profile, windows, knownFolder(FOLDERID_ProgramFilesX64), knownFolder(FOLDERID_ProgramFilesX86), local, knownFolder(FOLDERID_RoamingAppData),
                             local + QStringLiteral("\\Programs"), local + QStringLiteral("\\Programs\\IceSuite")})
        if (!p.isEmpty() && holds(p)) return QStringLiteral("it is a folder that many programs share");
    bool missing = false;
    if (const QString w = realFolder(windows, &missing); w.isEmpty() || mine.startsWith(w, Qt::CaseInsensitive)) return QStringLiteral("it is in Windows' own folder");
    const auto others = otherApps(app);
    if (!others) return QStringLiteral("Windows' list of installed apps couldn't be read");
    for (const QString &p : *others)
        if (QDir::isAbsolutePath(p) && !p.startsWith(u"\\\\") && holds(p)) return QStringLiteral("another app is in it");
    return {};
}

std::optional<QStringList> System::plannedChanges() const
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager", 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return std::nullopt;
    QStringList paths;
    bool ok = true;
    for (const wchar_t *name : {L"PendingFileRenameOperations", L"PendingFileRenameOperations2"}) {
        QByteArray raw;
        DWORD bytes = 0;
        LSTATUS s = RegQueryValueExW(key, name, nullptr, nullptr, nullptr, &bytes);
        for (int i = 0; i < 5 && (s == ERROR_SUCCESS || s == ERROR_MORE_DATA); ++i) {   // it may grow in between
            raw.resize(qsizetype(bytes) + 2);
            bytes = DWORD(raw.size());
            s = RegQueryValueExW(key, name, nullptr, nullptr, reinterpret_cast<BYTE *>(raw.data()), &bytes);
            if (s == ERROR_SUCCESS) { raw.resize(qsizetype(bytes)); break; }
        }
        if (s == ERROR_SUCCESS) paths << parsePlannedChanges(raw);
        else if (s != ERROR_FILE_NOT_FOUND) ok = false;
    }
    RegCloseKey(key);
    return ok ? std::optional(paths) : std::nullopt;
}

QString System::standardFolder(const QString &name) const
{
    const QString local = knownFolder(FOLDERID_LocalAppData);
    return local.isEmpty() || name.isEmpty() ? QString() : local + QStringLiteral("\\Programs\\IceSuite\\") + name;
}

qint64 System::startedAt() const { return QDateTime::currentMSecsSinceEpoch() - qint64(GetTickCount64()); }

bool System::outlivedARestart(const QString &app, const QStringList &changes)
{
    if (uninstallKeyFor(app).isEmpty()) return false;
    QStringList sorted = changes;
    sorted.sort(Qt::CaseInsensitive);
    // only a checksum is written: the paths hold the user's name
    const QByteArray which = QCryptographicHash::hash(sorted.join(u'\n').toLower().toUtf8(), QCryptographicHash::Sha256).toHex();
    const QString path = m_data + QStringLiteral("/planned/") + app;
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QList<QByteArray> parts = f.read(200).split(' ');
        f.close();
        constexpr qint64 kClockSlack = 60 * 1000;          // the clock may have been set meanwhile
        if (parts.size() == 2 && parts[0] == which) return startedAt() > parts[1].toLongLong() + kClockSlack;
    }
    QDir().mkpath(m_data + QStringLiteral("/planned"));
    QSaveFile out(path);
    if (out.open(QIODevice::WriteOnly) && out.write(which + ' ' + QByteArray::number(startedAt())) > 0) out.commit();
    return false;
}

std::unique_ptr<Hold> System::stayOpen()
{
    struct Open : Hold {
        explicit Open(std::atomic<int> &n) : count(n) { ++count; }
        ~Open() override { --count; }
        std::atomic<int> &count;
    };
    return std::make_unique<Open>(m_tied);
}

void System::pause(int ms) const { Sleep(DWORD(ms)); }

namespace {
// Making and removing private folders exclude each other, so that a new one can't be taken for a leftover before it is
// marked as in use. Held for moments only.
Handle holdRuns(const QString &data)
{
    QDir().mkpath(data + QStringLiteral("/locks"));
    for (int i = 0; i < 50; ++i) {
        Handle h(CreateFileW(wide(exact(data + QStringLiteral("/locks/.runs"))), GENERIC_WRITE | DELETE, 0, nullptr, OPEN_ALWAYS,
                             FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (h) return h;
        Sleep(100);
    }
    return Handle();
}
} // namespace

std::unique_ptr<Hold> System::lockApp(const QString &app)
{
    if (uninstallKeyFor(app).isEmpty()) return nullptr;
    QDir().mkpath(m_data + QStringLiteral("/locks"));
    // shared with nobody; Windows lets go of it, and deletes it, however this program ends
    auto h = std::make_unique<Handle>(CreateFileW(wide(exact(m_data + QStringLiteral("/locks/") + app)), GENERIC_WRITE | DELETE, 0, nullptr,
                                                  OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!*h) return nullptr;
    return h;
}

std::optional<RunFolder> System::makeRunFolder(QString *error)
{
    const QString runs = m_data + QStringLiteral("/runs");
    QDir().mkpath(runs);
    const Handle alone = holdRuns(m_data);
    if (!alone) { *error = QStringLiteral("the manager's folder is busy"); return std::nullopt; }
    const Handle parent = openItself(runs, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
    if (!parent || isLink(parent.get())) { *error = QStringLiteral("the manager's folder can't be used"); return std::nullopt; }
    RunFolder f;
    f.name = QStringLiteral("run-") + QUuid::createUuid().toString(QUuid::Id128);
    const QString path = runs + u'/' + f.name;
    f.setup = path + QStringLiteral("/setup");
    f.installer = f.setup + u'/' + installerName(f.name) + QStringLiteral(".exe");
    f.temp = path + QStringLiteral("/temp");
    for (const QString &p : {path, f.setup, f.temp})                        // fails when it already exists
        if (!CreateDirectoryW(wide(exact(p)), nullptr)) { *error = lastError("can't make a private folder"); return std::nullopt; }
    auto inUse = std::make_unique<Handle>(CreateFileW(wide(exact(path + QStringLiteral("/in-use"))), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                                      FILE_FLAG_DELETE_ON_CLOSE, nullptr));
    if (!*inUse) { *error = lastError("can't hold the private folder"); return std::nullopt; }
    f.inUse = std::move(inUse);
    return f;
}

bool System::copyIn(const QString &from, const QString &to, qint64 size, QString *error)
{
    const Handle in = openItself(from, GENERIC_READ, FILE_SHARE_READ);
    if (!in) { *error = lastError("can't read the download"); return false; }
    if (isLink(in.get())) { *error = QStringLiteral("the download is a link"); return false; }
    const Handle out(CreateFileW(wide(exact(to)), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!out) { *error = lastError("can't copy the download"); return false; }
    std::vector<char> buf(1 << 20);
    qint64 done = 0;
    for (;;) {
        DWORD got = 0, put = 0;
        if (!ReadFile(in.get(), buf.data(), DWORD(buf.size()), &got, nullptr)) { *error = lastError("can't read the download"); return false; }
        if (got == 0) break;
        if ((done += got) > size) { *error = QStringLiteral("the download is larger than the feed says"); return false; }
        if (!WriteFile(out.get(), buf.data(), got, &put, nullptr) || put != got) { *error = lastError("can't copy the download"); return false; }
    }
    if (!FlushFileBuffers(out.get())) { *error = lastError("can't copy the download"); return false; }
    return true;
}

bool System::isDirectlyIn(const VerifiedFile &file, const QString &folder, QString *realPath) const
{
    const Handle dir = openItself(folder, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
    if (!dir || isLink(dir.get())) return false;
    const QString d = finalPath(dir.get()), f = finalPath(static_cast<HANDLE>(file.nativeHandle()));
    if (d.isEmpty() || f.isEmpty() || !f.startsWith(d + u'\\', Qt::CaseInsensitive) || f.mid(d.size() + 1).contains(u'\\')) return false;
    *realPath = f;
    return true;
}

System::Product System::product(const QString &program) const
{
    DWORD ignored = 0;
    const DWORD size = GetFileVersionInfoSizeW(wide(program), &ignored);
    if (size == 0) return {};
    std::vector<BYTE> data(size);
    struct Language { WORD language, codepage; } *lang = nullptr;
    UINT n = 0;
    if (!GetFileVersionInfoW(wide(program), 0, size, data.data())
        || !VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&lang), &n) || n < sizeof(Language)) return {};
    const auto text = [&](const char *field) -> QString {
        const QString key = QStringLiteral("\\StringFileInfo\\%1%2\\%3")
                                .arg(lang->language, 4, 16, QLatin1Char('0')).arg(lang->codepage, 4, 16, QLatin1Char('0')).arg(QLatin1String(field));
        wchar_t *value = nullptr;
        UINT length = 0;
        if (!VerQueryValueW(data.data(), wide(key), reinterpret_cast<void **>(&value), &length) || length == 0) return {};
        return QString::fromWCharArray(value, int(wcsnlen(value, length))).trimmed();   // Inno Setup pads with spaces
    };
    return {text("ProductName"), text("ProductVersion")};
}

System::Started System::startPaused(const QString &program, const QStringList &arguments, const QString &temp)
{
    Started r;
    for (const QString &a : arguments)                                       // ours are plain switches; nothing needs quoting
        if (a.contains(u' ') || a.contains(u'"') || a.isEmpty()) { r.error = QStringLiteral("unexpected argument"); return r; }
    if (program.contains(u'"')) { r.error = QStringLiteral("unexpected path"); return r; }
    std::vector<wchar_t> env = cleanEnvironment(QDir::toNativeSeparators(temp));
    if (env.empty()) { r.error = lastError("can't make a clean environment"); return r; }

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION withUs{};
    withUs.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &withUs, sizeof(withUs))) { r.error = lastError("can't prepare the start"); return r; }

    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<BYTE> list(size);
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    HANDLE jobs[] = {job.get()};
    if (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size)) { r.error = lastError("can't prepare the start"); return r; }
    const bool inJob = UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, jobs, sizeof(jobs), nullptr, nullptr);

    wchar_t system[MAX_PATH + 1] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    std::wstring command = (u'"' + program + QStringLiteral("\" ") + arguments.join(u' ')).toStdWString();
    PROCESS_INFORMATION pi{};
    const BOOL ok = inJob && CreateProcessW(wide(program), command.data(), nullptr, nullptr, FALSE,
                                            CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT, env.data(), system, &si.StartupInfo, &pi);
    const DWORD why = GetLastError();
    DeleteProcThreadAttributeList(si.lpAttributeList);
    if (!ok) {
        r.needsElevation = why == ERROR_ELEVATION_REQUIRED;
        r.error = QStringLiteral("Windows didn't start it (error %1)").arg(why);
        return r;
    }
    HANDLE j = nullptr;   // the process object owns the job from here
    DuplicateHandle(GetCurrentProcess(), job.get(), GetCurrentProcess(), &j, 0, FALSE, DUPLICATE_SAME_ACCESS);
    r.process = std::make_unique<RealProcess>(pi.hProcess, pi.hThread, j, quint32(pi.dwProcessId));
    return r;
}

std::unique_ptr<InstallerProcess> System::findProcess(quint32 id, quint64 startTime, const QString &folder) const
{
    // one we may not open belongs to someone else, so the id was used again
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
    if (!h) return nullptr;
    auto p = std::make_unique<RealProcess>(h, nullptr, nullptr, id);
    if (startTime == 0 || p->startTime() != startTime) return nullptr;
    bool missing = false;
    const QString in = realFolder(folder, &missing);
    if (in.isEmpty() || !realProgramOf(h).startsWith(in, Qt::CaseInsensitive)) return nullptr;   // no installer of ours
    return p;
}

bool System::sessionMayEnd() const { return m_signOutAsked || GetSystemMetrics(SM_SHUTTINGDOWN) != 0; }

bool System::saveRecord(const QString &app, const QByteArray &json)
{
    if (uninstallKeyFor(app).isEmpty() || !QDir().mkpath(m_data + QStringLiteral("/records"))) return false;
    for (int i = 0; i < 20; ++i) {                                           // another program may have it open for a moment
        if (i > 0) Sleep(50);
        QSaveFile f(m_data + QStringLiteral("/records/%1.json").arg(app));   // written beside it, flushed, then renamed
        if (f.open(QIODevice::WriteOnly) && f.write(json) == json.size() && f.commit()) return true;
    }
    return false;
}

QStringList System::recordedApps() const
{
    QStringList apps;
    for (const QString &name : QDir(m_data + QStringLiteral("/records")).entryList({QStringLiteral("*.json")}, QDir::Files))
        if (!uninstallKeyFor(name.chopped(5)).isEmpty()) apps << name.chopped(5);
    return apps;
}

StoredRecord System::readRecord(const QString &app) const
{
    if (uninstallKeyFor(app).isEmpty()) return {};
    QFile f(m_data + QStringLiteral("/records/%1.json").arg(app));
    if (!f.exists()) return {};
    if (!f.open(QIODevice::ReadOnly)) return {StoredRecord::Unreadable, {}};
    const QByteArray bytes = f.read(1 << 20);
    if (f.error() != QFileDevice::NoError) return {StoredRecord::Unreadable, {}};
    return {StoredRecord::Read, bytes};
}

QString System::runFolderPath(const QString &name) const { return m_data + QStringLiteral("/runs/") + name; }

void System::removeRecord(const QString &app)
{
    if (uninstallKeyFor(app).isEmpty()) return;
    const QString path = m_data + QStringLiteral("/records/%1.json").arg(app);
    for (int i = 0; i < 20 && !QFile::remove(path) && QFile::exists(path); ++i) Sleep(50);
}

QStringList System::runFolders() const
{
    return QDir(m_data + QStringLiteral("/runs")).entryList({QStringLiteral("run-*")}, QDir::Dirs | QDir::Hidden | QDir::System).filter(QRegularExpression(QStringLiteral("\\Arun-[0-9a-f]{32}\\z")));
}

void System::removeRunFolder(const QString &name)
{
    if (!isRunFolderName(name)) return;
    const QString runs = m_data + QStringLiteral("/runs"), path = runFolderPath(name);
    const Handle alone = holdRuns(m_data);
    if (!alone) return;
    {
        const Handle parent = openItself(runs, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        const Handle dir = openItself(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        if (!parent || isLink(parent.get()) || !dir || isLink(dir.get())) return;
        const QString marker = path + QStringLiteral("/in-use");
        const Handle mine(CreateFileW(wide(exact(marker)), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!mine && GetLastError() != ERROR_FILE_NOT_FOUND) return;          // someone holds it
    }
    if (!openPrograms(path).none()) return;
    deleteTree(path);
}

} // namespace icesuite
