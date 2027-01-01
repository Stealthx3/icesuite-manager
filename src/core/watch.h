#pragma once
// Waiting for an installer or uninstaller until it is over: when nothing of it runs any more. Inno Setup does the work in a
// second program, which goes on if someone ends the first. Only the runner (runner.cpp, removal.cpp) uses this.

#include "system.h"

#include <functional>
#include <optional>

namespace icesuite {

inline constexpr int kLookEveryMs = 500;
inline constexpr int kSessionEndsWithinMs = 10 * 1000;

class Watch
{
public:
    // `open`: what of it still runs. `allGone`, for a removal: nothing is left of the app, so programs that can't be looked at
    // must be someone else's.
    Watch(InstallerProcess *process, std::function<OpenPrograms()> open, std::function<bool()> allGone = {})
        : m_process(process), m_open(std::move(open)), m_allGone(std::move(allGone)) {}

    enum class State { Running, Over, CantTell };
    State look(const System &system, int waitMs);
    bool waitsForProcess() const { return m_process != nullptr; }
    std::optional<quint32> exitCode() const { return m_exitCode; }        // once over

private:
    static constexpr int kUnknownLooks = 10, kSecondLookMs = 100;
    InstallerProcess *m_process;
    std::function<OpenPrograms()> m_open;
    std::function<bool()> m_allGone;
    std::optional<quint32> m_exitCode;
    int m_unknown = 0;
};

// Something is over while the person's session may be ending too. Then nobody would see a result that is told now, and its record
// would be gone. So this waits a moment for the end to come. True: it does, and the record must stay for the next start.
bool endsWithTheSession(const System &system);

struct End {
    bool over = false;                       // false: it can't be told, so nothing of it may be touched
    std::optional<quint32> exitCode;         // only when the program we started did all of the work
};
// Waits as long as it takes, unless the window closes. One that Windows would end with us is waited for even then.
// `stillRunning` is called once, after System::patienceMs().
End waitUntilOver(System &system, InstallerProcess &process, Watch watch, const std::function<void()> &stillRunning);

} // namespace icesuite
