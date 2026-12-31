#include "system.h"

#include <QDir>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <map>
#include <vector>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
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
        SetInformationJobObject(m_job.get(), JobObjectExtendedLimitInformation, &none, sizeof(none));
        return true;
    }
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

System::System(const QString &dataFolder) : m_data(QDir::cleanPath(QDir(dataFolder).absolutePath())) {}
System::~System() = default;

Elevation System::elevation() const
{
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return Elevation::Unknown;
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
        || !CheckTokenMembership(nullptr, sid, &administrator)) return Elevation::Unknown;
    PSID level = reinterpret_cast<TOKEN_MANDATORY_LABEL *>(label)->Label.Sid;
    const DWORD integrity = *GetSidSubAuthority(level, DWORD(*GetSidSubAuthorityCount(level) - 1));
    // any one of these is enough to refuse
    if (!flag.TokenIsElevated && !administrator && integrity < SECURITY_MANDATORY_HIGH_RID) return Elevation::Normal;
    return type == TokenElevationTypeFull ? Elevation::StartedElevated : Elevation::AlwaysElevated;
}

Inventory System::installed(const QString &app) const { return findInstalled(app); }

QStringList System::openPrograms(const QString &folder) const
{
    if (folder.isEmpty()) return {};
    const Handle dir(CreateFileW(wide(exact(folder)), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!dir) return {};
    QString in = finalPath(dir.get());
    if (in.isEmpty()) return {};
    if (!in.endsWith(u'\\')) in += u'\\';
    QStringList found;
    const Handle all(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    for (BOOL more = all ? Process32FirstW(all.get(), &e) : FALSE; more; more = Process32NextW(all.get(), &e)) {
        const Handle p(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID));
        if (p && programOf(p.get()).startsWith(in, Qt::CaseInsensitive)) found << QString::fromWCharArray(e.szExeFile);
    }
    found.removeDuplicates();
    return found;
}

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
    const Handle parent = openItself(runs, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
    if (!parent || isLink(parent.get())) { *error = QStringLiteral("the manager's folder can't be used"); return std::nullopt; }
    RunFolder f;
    f.name = QStringLiteral("run-") + QUuid::createUuid().toString(QUuid::Id128);
    const QString path = runs + u'/' + f.name;
    f.setup = path + QStringLiteral("/setup");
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

std::unique_ptr<InstallerProcess> System::findProcess(quint32 id, quint64 startTime) const
{
    // one we may not open belongs to someone else, so the id was used again
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, id);
    if (!h) return nullptr;
    auto p = std::make_unique<RealProcess>(h, nullptr, nullptr, id);
    if (startTime == 0 || p->startTime() != startTime) return nullptr;
    return p;
}

bool System::saveRecord(const QString &app, const QByteArray &json)
{
    if (uninstallKeyFor(app).isEmpty() || !QDir().mkpath(m_data + QStringLiteral("/records"))) return false;
    QSaveFile f(m_data + QStringLiteral("/records/%1.json").arg(app));       // written beside it, flushed, then renamed
    return f.open(QIODevice::WriteOnly) && f.write(json) == json.size() && f.commit();
}

QHash<QString, QByteArray> System::records() const
{
    QHash<QString, QByteArray> all;
    const QDir dir(m_data + QStringLiteral("/records"));
    for (const QString &name : dir.entryList({QStringLiteral("*.json")}, QDir::Files)) {
        const QString app = name.chopped(5);
        QFile f(dir.filePath(name));
        if (uninstallKeyFor(app).isEmpty()) continue;
        all.insert(app, f.open(QIODevice::ReadOnly) ? f.read(1 << 20) : QByteArray());
    }
    return all;
}

void System::removeRecord(const QString &app)
{
    if (!uninstallKeyFor(app).isEmpty()) QFile::remove(m_data + QStringLiteral("/records/%1.json").arg(app));
}

QStringList System::runFolders() const
{
    return QDir(m_data + QStringLiteral("/runs")).entryList({QStringLiteral("run-*")}, QDir::Dirs | QDir::Hidden | QDir::System).filter(QRegularExpression(QStringLiteral("\\Arun-[0-9a-f]{32}\\z")));
}

void System::removeRunFolder(const QString &name)
{
    if (!isRunFolderName(name)) return;
    const QString runs = m_data + QStringLiteral("/runs"), path = runs + u'/' + name;
    {
        const Handle parent = openItself(runs, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        const Handle dir = openItself(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE);
        if (!parent || isLink(parent.get()) || !dir || isLink(dir.get())) return;
        const QString marker = path + QStringLiteral("/in-use");
        const Handle mine(CreateFileW(wide(exact(marker)), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!mine && GetLastError() != ERROR_FILE_NOT_FOUND) return;          // someone holds it
    }
    deleteTree(path);
}

} // namespace icesuite
