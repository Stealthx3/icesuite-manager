#pragma once
// Reads just enough of a Windows program (PE file) to answer one question without asking Windows: does it carry an
// Authenticode signature, and is that signature all there is at the end of the file?
//
// WinVerifyTrust alone isn't enough. It can answer "no signature" for a signature it can't make sense of, and by
// default it accepts data appended after a valid signature (CVE-2013-3900). Anything unusual here is Malformed.

#include <QString>
#include <QtGlobal>

#include <functional>

namespace icesuite {

enum class PeSignature {
    NotPe,       // doesn't start like a program
    Unsigned,    // a well-formed program with no signature
    Signed,      // a well-formed program with one signature, at the end of the file and with nothing hidden after it
    Malformed,   // starts like a program, but its headers or its signature's frame don't add up
};

// Reads exactly `n` bytes at `offset`; false when it can't.
using ReadAt = std::function<bool(qint64 offset, void *out, qint64 n)>;

PeSignature inspectPe(const ReadAt &readAt, qint64 fileSize, QString *why = nullptr);

} // namespace icesuite
