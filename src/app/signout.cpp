#include "signout.h"

#include "actions.h"
#include "work.h"

#include <QGuiApplication>

#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

// The tests come first: nothing of it is there yet.
SignOutNotice::SignOutNotice(Actions &actions, Work &work, QWindow *window) : m_actions(actions), m_work(work), m_window(window) {}
SignOutNotice::~SignOutNotice() = default;
void SignOutNotice::update() {}
bool SignOutNotice::nativeEventFilter(const QByteArray &, void *, qintptr *) { return false; }
