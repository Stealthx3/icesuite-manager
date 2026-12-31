#include "verifier.h"

#include <QCryptographicHash>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <softpub.h>
#  include <wincrypt.h>
#  include <wintrust.h>
#  include <string>
#else
#  include <QFile>
#endif

namespace icesuite {

#ifdef Q_OS_WIN

namespace {

bool readAt(HANDLE h, qint64 offset, void *out, DWORD n)
{
    LARGE_INTEGER pos;
    pos.QuadPart = offset;
    DWORD got = 0;
    return SetFilePointerEx(h, pos, nullptr, FILE_BEGIN) && ReadFile(h, out, n, &got, nullptr) && got == n;
}

// Whether a program (PE file) carries an embedded signature, read from its own header: the certificate-table entry
// of the data directories. Independent of WinVerifyTrust, so a signature Windows can't make sense of still counts
// as "signed" and can't pass for an unsigned build.
bool hasEmbeddedSignature(HANDLE h)
{
    quint16 mz = 0, magic = 0;
    quint32 pe = 0, sig = 0, dirCount = 0;
    if (!readAt(h, 0, &mz, 2) || mz != 0x5a4d) return false;                 // "MZ"
    if (!readAt(h, 0x3c, &pe, 4) || !readAt(h, pe, &sig, 4) || sig != 0x00004550) return false;   // "PE\0\0"
    const qint64 optional = qint64(pe) + 24;
    if (!readAt(h, optional, &magic, 2)) return false;
    qint64 dirs = 0;
    if (magic == 0x10b) dirs = optional + 96;                                // PE32
    else if (magic == 0x20b) dirs = optional + 112;                          // PE32+
    else return false;
    if (!readAt(h, dirs - 4, &dirCount, 4) || dirCount <= 4) return false;
    quint32 entry[2] = {0, 0};                                               // file offset, size
    return readAt(h, dirs + 4 * 8, entry, sizeof(entry)) && (entry[0] != 0 || entry[1] != 0);
}

} // namespace

std::unique_ptr<VerifiedFile> VerifiedFile::open(const QString &path, QString *error)
{
    // FILE_SHARE_READ only: no other handle may write to, delete or rename the file while we hold it
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = QStringLiteral("can't open %1 for checking (error %2)").arg(path).arg(GetLastError());
        return nullptr;
    }
    std::unique_ptr<VerifiedFile> f(new VerifiedFile);
    f->m_path = path;
    f->m_handle = h;
    return f;
}

VerifiedFile::~VerifiedFile()
{
    if (m_handle) CloseHandle(static_cast<HANDLE>(m_handle));
}

qint64 VerifiedFile::size() const
{
    LARGE_INTEGER s;
    return GetFileSizeEx(static_cast<HANDLE>(m_handle), &s) ? qint64(s.QuadPart) : -1;
}

QByteArray VerifiedFile::sha256() const
{
    HANDLE h = static_cast<HANDLE>(m_handle);
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buf(1 << 20, Qt::Uninitialized);
    DWORD got = 0;
    for (;;) {
        if (!ReadFile(h, buf.data(), DWORD(buf.size()), &got, nullptr)) return {};
        if (got == 0) break;
        hash.addData(QByteArrayView(buf.constData(), got));
    }
    return hash.result();
}

SignatureInfo VerifiedFile::signature() const
{
    SignatureInfo info;
    HANDLE h = static_cast<HANDLE>(m_handle);
    LARGE_INTEGER zero{};
    SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);

    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = reinterpret_cast<LPCWSTR>(m_path.utf16());
    fileInfo.hFile = h;                       // check the held handle, not the path

    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &fileInfo;
    data.dwStateAction = WTD_STATEACTION_VERIFY;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    const DWORD lastError = GetLastError();   // read at once: it says what TRUST_E_NOSIGNATURE really means

    // the signer's subject, whenever WinVerifyTrust found a signer (also for an untrusted chain, for the report)
    if (data.hWVTStateData) {
        if (CRYPT_PROVIDER_DATA *prov = WTHelperProvDataFromStateData(data.hWVTStateData)) {
            if (CRYPT_PROVIDER_SGNR *signer = WTHelperGetProvSignerFromChain(prov, 0, FALSE, 0)) {
                if (signer->csCertChain > 0 && signer->pasCertChain && signer->pasCertChain[0].pCert) {
                    DWORD strType = CERT_X500_NAME_STR | CERT_NAME_STR_REVERSE_FLAG;
                    PCCERT_CONTEXT cert = signer->pasCertChain[0].pCert;
                    const DWORD n = CertGetNameStringW(cert, CERT_NAME_RDN_TYPE, 0, &strType, nullptr, 0);
                    if (n > 1) {
                        std::wstring buf(n, L'\0');
                        CertGetNameStringW(cert, CERT_NAME_RDN_TYPE, 0, &strType, buf.data(), n);
                        info.subject = QString::fromWCharArray(buf.c_str());
                    }
                }
            }
        }
    }
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);

    // Windows answers TRUST_E_NOSIGNATURE both for "there is none" and for "there is one, but it can't be validated";
    // GetLastError tells them apart. Only the first is unsigned, and never when the file itself carries a signature.
    auto meansNone = [](DWORD code) {
        return code == DWORD(TRUST_E_NOSIGNATURE) || code == DWORD(TRUST_E_SUBJECT_FORM_UNKNOWN)
            || code == DWORD(TRUST_E_PROVIDER_UNKNOWN);
    };
    const bool saysNone = meansNone(DWORD(status)) && (status != TRUST_E_NOSIGNATURE || meansNone(lastError));
    if (status == ERROR_SUCCESS) {
        info.state = SignatureState::Valid;
    } else if (saysNone && !hasEmbeddedSignature(h)) {
        info.state = SignatureState::Unsigned;
        info.subject.clear();
    } else {
        info.state = SignatureState::Invalid;
        info.detail = QStringLiteral("WinVerifyTrust: 0x%1, last error 0x%2")
                          .arg(quint32(status), 8, 16, QLatin1Char('0')).arg(quint32(lastError), 8, 16, QLatin1Char('0'));
    }
    return info;
}

#else // not Windows: hashing works (for tests elsewhere), Authenticode doesn't, so nothing is ever accepted

std::unique_ptr<VerifiedFile> VerifiedFile::open(const QString &path, QString *error)
{
    auto *file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("can't open %1 for checking").arg(path);
        delete file;
        return nullptr;
    }
    std::unique_ptr<VerifiedFile> f(new VerifiedFile);
    f->m_path = path;
    f->m_handle = file;
    return f;
}

VerifiedFile::~VerifiedFile() { delete static_cast<QFile *>(m_handle); }
qint64 VerifiedFile::size() const { return static_cast<QFile *>(m_handle)->size(); }

QByteArray VerifiedFile::sha256() const
{
    auto *f = static_cast<QFile *>(m_handle);
    f->seek(0);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(f);
    return hash.result();
}

SignatureInfo VerifiedFile::signature() const
{
    SignatureInfo info;
    info.state = SignatureState::Unsupported;
    info.detail = QStringLiteral("Authenticode can only be checked on Windows");
    return info;
}

#endif

Verdict verify(const VerifiedFile &file, const Installer &installer, const Release &release, const Channel &channel)
{
    Verdict v;
    if (installer.sha256.size() != 32 || installer.size <= 0) { v.reason = QStringLiteral("the feed has no usable checksum or size"); return v; }
    if (file.size() != installer.size) {
        v.reason = QStringLiteral("the size is %1 bytes, the feed says %2").arg(file.size()).arg(installer.size);
        return v;
    }
    if (file.sha256() != installer.sha256) { v.reason = QStringLiteral("the checksum doesn't match the feed"); return v; }

    v.signature = file.signature();
    switch (v.signature.state) {
    case SignatureState::Unsigned:
        if (!unsignedAllowed(channel, release)) {
            v.reason = release.isSigned ? QStringLiteral("the feed says it is signed, but it isn't")
                                        : QStringLiteral("unsigned builds are not accepted on the %1 channel").arg(channel.name);
            return v;
        }
        break;
    case SignatureState::Valid:
        if (channel.publisher.isEmpty()) {
            v.reason = QStringLiteral("it is signed by %1, but no publisher is trusted on the %2 channel yet")
                           .arg(v.signature.subject, channel.name);
            return v;
        }
        if (v.signature.subject != channel.publisher) {
            v.reason = QStringLiteral("it is signed by %1, not by the trusted publisher").arg(v.signature.subject);
            return v;
        }
        break;
    case SignatureState::Invalid:
        v.reason = QStringLiteral("its signature is not valid (%1)").arg(v.signature.detail);
        return v;
    case SignatureState::Unsupported:
        v.reason = v.signature.detail;
        return v;
    }
    v.ok = true;
    return v;
}

} // namespace icesuite
