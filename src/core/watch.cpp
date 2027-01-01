#include "watch.h"

namespace icesuite {

Watch::State Watch::look(const System &system, int waitMs)
{
    if (m_process) {
        switch (m_process->wait(waitMs)) {
        case InstallerProcess::Wait::StillRunning: return State::Running;
        case InstallerProcess::Wait::Failed: return m_allGone && m_allGone() ? State::Over : State::CantTell;
        case InstallerProcess::Wait::Ended: break;
        }
        m_exitCode = m_process->exitCode();
        m_process = nullptr;
    }
    OpenPrograms open = m_open();
    if (!open.none() && m_exitCode) {                      // one that just ended may be listed for a moment longer
        system.pause(kSecondLookMs);
        open = m_open();
    }
    if (open.none()) return State::Over;
    if (open.names.isEmpty() && m_allGone && m_allGone()) return State::Over;
    // Normally the first program waits for the second. Anything still here outlived it, so its answer says nothing.
    m_exitCode.reset();
    if (!open.names.isEmpty()) { m_unknown = 0; return State::Running; }
    return ++m_unknown < kUnknownLooks ? State::Running : State::CantTell;
}

bool endsWithTheSession(const System &system)
{
    for (int waited = 0; system.sessionMayEnd() && !system.stopped() && waited < kSessionEndsWithinMs; waited += kLookEveryMs)
        system.pause(kLookEveryMs);
    return system.sessionMayEnd() && system.stopped();
}

End waitUntilOver(System &system, InstallerProcess &process, Watch watch, const std::function<void()> &stillRunning)
{
    auto tied = process.endsWithUs() ? system.stayOpen() : nullptr;
    bool told = false;
    for (qint64 waited = 0; tied || !system.stopped(); waited += kLookEveryMs) {
        const bool onProcess = watch.waitsForProcess();
        switch (watch.look(system, kLookEveryMs)) {
        case Watch::State::Over:
            if (endsWithTheSession(system)) return {};
            return {true, watch.exitCode()};
        case Watch::State::CantTell:
            (void)tied.release();                          // it may still run: this program must stay until the person ends it
            return {};
        case Watch::State::Running: break;
        }
        if (!told && waited + kLookEveryMs >= system.patienceMs()) {
            told = true;
            if (stillRunning) stillRunning();
        }
        if (!onProcess || !watch.waitsForProcess()) system.pause(kLookEveryMs);
    }
    return {};
}

} // namespace icesuite
