#pragma once
// While an app is being installed or removed, Windows is asked to hold a sign-out, restart or shutdown, and shows why. It is only
// asked: the person can go on anyway, and a forced one doesn't ask at all. Then the record on the disk is what counts, and the
// next start sorts it out (System::sessionMayEnd()).

#include <QAbstractNativeEventFilter>
#include <QObject>
#include <QPointer>
#include <QWindow>

class Actions;
class Work;

class SignOutNotice : public QObject, public QAbstractNativeEventFilter
{
public:
    // On the window's thread, for a window that is there: Windows listens only to a program with a visible one.
    SignOutNotice(Actions &actions, Work &work, QWindow *window);
    ~SignOutNotice() override;
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *result) override;

private:
    void update();
    Actions &m_actions;
    Work &m_work;
    QPointer<QWindow> m_window;
    QString m_shown;
};
