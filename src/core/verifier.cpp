#include "verifier.h"
#include "pe.h"

#include <QCryptographicHash>
#include <QStringList>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  define CERT_CHAIN_PARA_HAS_EXTRA_FIELDS      // for the time limit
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

// Windows' own check of the signature, on the held handle. `use` gets the signer, if it found one, only while this runs. Whether a
// certificate was withdrawn isn't asked here: Windows says nothing when it gets no answer. That is chain()'s.
template <typename Use> void askWindows(HANDLE h, const QString &path, LONG *status, DWORD *lastError, Use use)
{
    LARGE_INTEGER zero{};
    SetFilePointerEx(h, zero, nullptr, FILE_BEGIN);

    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = reinterpret_cast<LPCWSTR>(path.utf16());
    fileInfo.hFile = h;                       // check the held handle, not the path

    WINTRUST_DATA data{};
    data.cbStruct = sizeof(data);
    data.dwUIChoice = WTD_UI_NONE;
    data.fdwRevocationChecks = WTD_REVOKE_NONE;
    data.dwProvFlags = WTD_REVOCATION_CHECK_NONE;
    data.dwUnionChoice = WTD_CHOICE_FILE;
    data.pFile = &fileInfo;
    data.dwStateAction = WTD_STATEACTION_VERIFY;

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    *status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
    *lastError = GetLastError();              // read at once: it says what TRUST_E_NOSIGNATURE really means
    if (data.hWVTStateData)
        if (CRYPT_PROVIDER_DATA *prov = WTHelperProvDataFromStateData(data.hWVTStateData))
            if (CRYPT_PROVIDER_SGNR *signer = WTHelperGetProvSignerFromChain(prov, 0, FALSE, 0))
                if (signer->csCertChain > 0 && signer->pasCertChain && signer->pasCertChain[0].pCert) use(*signer);
    data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &data);
}

constexpr DWORD kWaitForAnswersMs = 10 * 1000;       // in total

// `askAgain`: what Windows remembers, also that there was no answer, doesn't count.
ChainState askAboutChain(const CRYPT_PROVIDER_SGNR &signer, Scope scope, DWORD waitMs, bool askAgain, QString *detail)
{
    HCERTSTORE others = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);          // those that came with the file
    for (DWORD i = 1; others && i < signer.csCertChain; ++i)
        if (signer.pasCertChain[i].pCert) CertAddCertificateContextToStore(others, signer.pasCertChain[i].pCert, CERT_STORE_ADD_ALWAYS, nullptr);

    char codeSigning[] = szOID_PKIX_KP_CODE_SIGNING;
    LPSTR uses[] = {codeSigning};
    CERT_CHAIN_PARA para{};
    para.cbSize = sizeof(para);
    para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
    para.RequestedUsage.Usage = {1, uses};
    para.dwUrlRetrievalTimeout = waitMs;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    if (askAgain) para.pftCacheResync = &now;
    PCCERT_CHAIN_CONTEXT chain = nullptr;
    HCERTCHAINENGINE fresh = nullptr;      // MEASUREMENT ONLY
    CERT_CHAIN_ENGINE_CONFIG config{};
    config.cbSize = sizeof(config);
    if (askAgain) CertCreateCertificateChainEngine(&config, &fresh);
    // As of now, not as of the signing: a certificate that was withdrawn later is refused, too.
    const BOOL built = CertGetCertificateChain(fresh ? fresh : scope == Scope::Machine ? HCCE_LOCAL_MACHINE : HCCE_CURRENT_USER, signer.pasCertChain[0].pCert, nullptr,
                                               others, &para, CERT_CHAIN_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT | CERT_CHAIN_REVOCATION_ACCUMULATIVE_TIMEOUT, nullptr, &chain);
    const DWORD why = GetLastError();
    if (fresh) CertFreeCertificateChainEngine(fresh);
    if (others) CertCloseStore(others, 0);
    if (!built || !chain) {
        if (detail) *detail = QStringLiteral("no chain could be built (error 0x%1)").arg(quint32(why), 8, 16, QLatin1Char('0'));
        return ChainState::NoAnswer;
    }
    const DWORD trust = chain->TrustStatus.dwErrorStatus;
    bool withdrawn = trust & CERT_TRUST_IS_REVOKED, answered = chain->cChain == 1 && chain->rgpChain[0]->cElement > 1;
    QStringList said;
    for (DWORD c = 0; c < chain->cChain; ++c) {
        const CERT_SIMPLE_CHAIN &simple = *chain->rgpChain[c];
        for (DWORD i = 0; i + 1 < simple.cElement; ++i) {              // the last is the root: nobody above it could withdraw it
            const CERT_REVOCATION_INFO *info = simple.rgpElement[i]->pRevocationInfo;
            const DWORD result = info ? info->dwRevocationResult : DWORD(CRYPT_E_NO_REVOCATION_CHECK);
            if (result == DWORD(CRYPT_E_REVOKED)) withdrawn = true;
            if (result != ERROR_SUCCESS) answered = false;
            said << QStringLiteral("0x%1").arg(quint32(result), 8, 16, QLatin1Char('0'));
        }
    }
    CertFreeCertificateChain(chain);
    if (detail) *detail = QStringLiteral("trust 0x%1, answers %2").arg(quint32(trust), 8, 16, QLatin1Char('0')).arg(said.join(u' '));
    if (withdrawn) return ChainState::Withdrawn;
    // Whether the signature was made while the certificate was in date is Windows' question, which it has answered. Everything else counts.
    constexpr DWORD unanswered = CERT_TRUST_REVOCATION_STATUS_UNKNOWN | CERT_TRUST_IS_OFFLINE_REVOCATION;
    if (trust & ~(unanswered | CERT_TRUST_IS_NOT_TIME_VALID)) return ChainState::Untrusted;
    return answered && !(trust & unanswered) ? ChainState::Good : ChainState::NoAnswer;
}

// Windows remembers for a while that there was no answer, and then asks nobody. So without one, ask once more past its memory. An
// answer it holds is taken the first time, so being offline takes none away.
ChainState judgeChain(const CRYPT_PROVIDER_SGNR &signer, Scope scope, QString *detail)
{
    const ULONGLONG start = GetTickCount64();
    const ChainState first = askAboutChain(signer, scope, kWaitForAnswersMs, false, detail);
    const ULONGLONG took = GetTickCount64() - start;
    if (first != ChainState::NoAnswer || took + 1000 > kWaitForAnswersMs) return first;
    return askAboutChain(signer, scope, DWORD(kWaitForAnswersMs - took), true, detail);
}

} // namespace

std::unique_ptr<VerifiedFile> VerifiedFile::open(const QString &path, QString *error)
{
    // FILE_SHARE_READ only: no other handle may write to, delete or rename the file while we hold it
    HANDLE h = CreateFileW(reinterpret_cast<LPCWSTR>(path.utf16()), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (error) *error = QStringLiteral("the file can't be opened for checking (error %1)").arg(GetLastError());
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
    LONG status = 0;
    DWORD lastError = 0;
    askWindows(h, m_path, &status, &lastError, [&info](const CRYPT_PROVIDER_SGNR &signer) {
        // the signer's subject, whenever there is a signer (also for an untrusted chain, for the report)
        DWORD strType = CERT_X500_NAME_STR | CERT_NAME_STR_REVERSE_FLAG;
        PCCERT_CONTEXT cert = signer.pasCertChain[0].pCert;
        const DWORD n = CertGetNameStringW(cert, CERT_NAME_RDN_TYPE, 0, &strType, nullptr, 0);
        if (n <= 1) return;
        std::wstring buf(n, L'\0');
        CertGetNameStringW(cert, CERT_NAME_RDN_TYPE, 0, &strType, buf.data(), n);
        info.subject = QString::fromWCharArray(buf.c_str());
    });

    // Two opinions, Windows' and our own reading of the file, and they must agree. "Unsigned" needs a well-formed
    // program with no signature; "valid" needs one with a signature and nothing hidden behind it. Everything else is
    // Invalid, and so is every file that isn't a program, whoever signed it.
    QString why;
    const PeSignature own = inspectPe([h](qint64 at, void *out, qint64 n) { return readAt(h, at, out, DWORD(n)); }, size(), &why);
    const bool saysNone = status == TRUST_E_NOSIGNATURE && lastError == DWORD(TRUST_E_NOSIGNATURE);
    if (status == ERROR_SUCCESS && own == PeSignature::Signed) {
        info.state = SignatureState::Valid;
    } else if (saysNone && own == PeSignature::Unsigned) {
        info.state = SignatureState::Unsigned;
        info.subject.clear();
    } else {
        info.state = SignatureState::Invalid;
        const char *mine = own == PeSignature::NotPe ? "not a program" : own == PeSignature::Unsigned ? "no signature"
                         : own == PeSignature::Signed ? "a signature" : "malformed";
        info.detail = QStringLiteral("Windows says 0x%1 (0x%2); the file itself: %3%4")
                          .arg(quint32(status), 8, 16, QLatin1Char('0')).arg(quint32(lastError), 8, 16, QLatin1Char('0'))
                          .arg(QLatin1String(mine), why.isEmpty() ? QString() : QStringLiteral(", ") + why);
    }
    return info;
}

ChainState VerifiedFile::chain(Scope scope, QString *detail) const
{
    ChainState state = ChainState::Untrusted;
    LONG status = 0;
    DWORD lastError = 0;
    askWindows(static_cast<HANDLE>(m_handle), m_path, &status, &lastError, [&](const CRYPT_PROVIDER_SGNR &signer) { state = judgeChain(signer, scope, detail); });
    return status == ERROR_SUCCESS ? state : ChainState::Untrusted;
}

#else // not Windows: hashing works (for tests elsewhere), Authenticode doesn't, so nothing is ever accepted

std::unique_ptr<VerifiedFile> VerifiedFile::open(const QString &path, QString *error)
{
    auto *file = new QFile(path);
    if (!file->open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("the file can't be opened for checking");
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

ChainState VerifiedFile::chain(Scope, QString *) const { return ChainState::NoAnswer; }

#endif

Verdict verify(const VerifiedFile &file, const Installer &installer, const Release &release, const Channel &channel, Scope scope)
{
    Verdict v;
    if (installer.type != u"exe") {
        v.reason = QStringLiteral("only .exe installers can be checked so far");
        return v;
    }
    if (scope == Scope::Machine && !channel.allowsElevated()) {
        v.reason = QStringLiteral("nothing from a different source can be installed for all users");
        return v;
    }
    if (installer.sha256.size() != 32 || installer.size <= 0 || installer.size > kMaxInstallerBytes) { v.reason = QStringLiteral("the feed has no usable checksum or size"); return v; }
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
        // until feeds are signed, nothing vouches for an unsigned file but the feed itself
        if (scope == Scope::Machine) {
            v.reason = QStringLiteral("unsigned builds can't be installed for all users");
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
        {
            QString detail;
            v.chain = file.chain(scope, &detail);
            if (v.chain != ChainState::Good) {
                v.reason = (v.chain == ChainState::Withdrawn ? QStringLiteral("a certificate of its signature was withdrawn (%1)")
                            : v.chain == ChainState::NoAnswer ? QStringLiteral("nobody could say whether its certificate was withdrawn (%1)")
                                                              : QStringLiteral("its certificate doesn't lead to an authority that counts here (%1)")).arg(detail);
                return v;
            }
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
