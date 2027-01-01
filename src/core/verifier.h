#pragma once
// Verifies a downloaded installer before anything runs it (binding plan: "one check before anything runs").
//
// VerifiedFile opens the file once, with read sharing only, and reads size, SHA-256 and signature through that one
// handle. While it is held, nobody can newly open the file for writing or deleting it. That is less than "the file
// can't change", and nothing may rely on more:
//   - the handle holds the file, not its path: a folder link on the way can be pointed at another file (tested);
//   - a process that mapped the file for writing earlier: Windows Server 2025 on NTFS refuses to open such a file here
//     (tested), but that isn't documented, and other file systems may allow it and let the bytes change.
// So the check is only as good as the folder the file is in. The installer runner must copy it into a fresh folder
// only it (or, for all users, only administrators) can write, check that copy, and start it by the path the handle
// itself reports (P1b).

#include "channel.h"
#include "feed.h"

#include <QByteArray>
#include <QString>

#include <memory>

namespace icesuite {

enum class SignatureState {
    Unsigned,      // a well-formed program with no signature, by Windows' answer and our own reading of the file
    Valid,         // a signature that chains to a trusted root and is intact, with no data appended after it
    Invalid,       // anything else: tampered, untrusted, malformed, or not a program at all
    Unsupported,   // this platform can't check Authenticode (non-Windows builds): never accepted
};

struct SignatureInfo {
    SignatureState state = SignatureState::Unsupported;
    QString subject;   // the signer certificate's subject, "CN=…, O=…, …" (when there is a signer)
    QString detail;    // why it is Invalid
};

// What the authorities say today about the signer's certificate and those that vouch for it (docs/design/REVOCATION.md).
enum class ChainState {
    NotAsked,
    Good,          // none was withdrawn: an answer from now, or one that Windows holds and that is still in date
    Withdrawn,     // also when that was after the signing
    NoAnswer,
    Untrusted,     // it doesn't lead to an authority that counts here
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
    // Only for a file whose signature is Valid. May use the network, and waits at most 10 seconds for an answer. For all users, only
    // the computer's list of trusted authorities counts, not what this user, or a program of theirs, added.
    ChainState chain(Scope scope, QString *detail = nullptr) const;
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
    ChainState chain = ChainState::NotAsked;
};

// The rules, for an install in `scope`: the feed must call it an .exe, the only kind we can check ourselves. Size and SHA-256 must match the feed; any signature must be valid and by the channel's pinned
// publisher; an unsigned file passes only when the configured channel allows unsigned builds and the release says
// it is unsigned. A file signed by anyone else, or with a broken signature, is refused even on the test channel.
// A certificate that was withdrawn is refused, and so is one that nobody can say that about: until feeds are signed, no answer
// means no, for everyone.
// For all users (Scope::Machine) it also refuses everything from an overridden source, and every unsigned file on
// every channel until feeds are signed.
Verdict verify(const VerifiedFile &file, const Installer &installer, const Release &release, const Channel &channel, Scope scope);

} // namespace icesuite
