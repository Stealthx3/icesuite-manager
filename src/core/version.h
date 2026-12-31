#pragma once
#include <QString>

namespace icesuite {

// Compares two SemVer versions (build metadata ignored, pre-releases rank below their release).
// Returns <0, 0 or >0. A version that doesn't parse ranks below every version that does.
int compareVersions(const QString &a, const QString &b);

bool isValidVersion(const QString &v);

} // namespace icesuite
