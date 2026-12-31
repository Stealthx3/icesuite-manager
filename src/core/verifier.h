#pragma once
// Verifies a downloaded installer before anything runs it (binding plan: "one check before anything runs").
//
// VerifiedFile opens the file once, with read sharing only, and keeps it open: while it lives, nobody can write,
// replace, rename or delete the file, so the bytes that were checked are the bytes the installer runner starts
// (the runner starts the installer while it still holds the VerifiedFile). Size, SHA-256 and the Authenticode
// signature are all read through that one handle.

#include "channel.h"
#include "feed.h"

#include <QByteArray>
#include <QString>

#include <memory>

namespace icesuite {

enum class SignatureState {
    Unsigned,      // no signature at all (or a format that can't carry one, such as .zip)
    Valid,         // a signature that chains to a trusted root, intact, not revoked
    Invalid,       // a signature that is there but fails: tampered, untrusted root, expired, revoked …
    Unsupported,   // this platform can't check Authenticode (non-Windows builds): never accepted
};

struct SignatureInfo {
    SignatureState state = SignatureState::Unsupported;
    QString subject;   // the signer certificate's subject, "CN=…, O=…, …" (when there is a signer)
    QString detail;    // why it is Invalid
};

class VerifiedFile
{
public:
    // Opens `path` with read sharing only. Returns nullptr (and sets *error) when it can't.
    static std::unique_ptr<VerifiedFile> open(const QString &path, QString *error);
    ~VerifiedFile();
    VerifiedFile(const VerifiedFile &) = delete;
    VerifiedFile &operator=(const VerifiedFile &) = delete;

    QString path() const { return m_path; }
    qint64 size() const;
    QByteArray sha256() const;              // 32 raw bytes, read through the held handle
    SignatureInfo signature() const;        // Authenticode, checked through the held handle
    void *nativeHandle() const { return m_handle; }

private:
    VerifiedFile() = default;
    QString m_path;
    void *m_handle = nullptr;               // Windows: HANDLE; elsewhere: a QFile*
};

struct Verdict {
    bool ok = false;
    QString reason;                         // why it was refused (empty when ok)
    SignatureInfo signature;
};

// The rules: size and SHA-256 must match the feed; any signature must be valid and by the channel's pinned
// publisher; an unsigned file passes only when the configured channel allows unsigned builds and the release says
// it is unsigned. A file signed by anyone else, or with a broken signature, is refused even on the test channel.
Verdict verify(const VerifiedFile &file, const Installer &installer, const Release &release, const Channel &channel);

} // namespace icesuite
