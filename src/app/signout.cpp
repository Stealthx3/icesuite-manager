#include "signout.h"

#include "actions.h"
#include "work.h"

#include <QGuiApplication>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

SignOutNotice::SignOutNotice(Actions &actions, Work &work, QWindow *window) : m_actions(actions), m_work(work), m_window(window)
{
    // Asked and ended before the installers, which have the usual 0x280. So this program is gone before it could take one that
    // Windows ended for one that is done.
    SetProcessShutdownParameters(0x3FF, 0);
    connect(&actions, &Actions::progressChanged, this, &SignOutNotice::update);
    connect(&actions, &Actions::messagesChanged, this, &SignOutNotice::update);
    qGuiApp->installNativeEventFilter(this);
    update();
}

SignOutNotice::~SignOutNotice() { qGuiApp->removeNativeEventFilter(this); }

void SignOutNotice::update()
{
    const QString reason = m_actions.signOutReason();
    if (reason == m_shown || !m_window) return;
    const auto window = reinterpret_cast<HWND>(m_window->winId());
    if (reason.isEmpty()) {
        ShutdownBlockReasonDestroy(window);
        m_work.signOutAsked(false);                        // whatever came of it, nothing is left that it could stop
    } else if (!ShutdownBlockReasonCreate(window, reinterpret_cast<const wchar_t *>(reason.utf16()))) {
        return;                                            // tried again at the next change; the answer below is the same
    }
    m_shown = reason;
}

bool SignOutNotice::nativeEventFilter(const QByteArray &, void *message, qintptr *result)
{
    const MSG &m = *static_cast<MSG *>(message);
    if (m.message == WM_QUERYENDSESSION && !m_actions.signOutReason().isEmpty()) {
        m_work.signOutAsked(true);
        if (m.lParam & ENDSESSION_CRITICAL) return false;  // it ends in any case
        update();
        *result = FALSE;
        return true;
    }
    if (m.message == WM_ENDSESSION) {
        if (m.wParam) m_work.stopWaiting();                // the record stays for the next start
        else m_work.signOutAsked(false);
    }
    return false;
}
