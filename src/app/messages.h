#pragma once
// What the window says after a refusal or a result, and what it offers then (docs/design/RUNNER.md and UNINSTALL.md). Pure:
// looks at nothing and does nothing. No text here ever holds a path; an old folder stands beside the text, for the window only.

#include "runner.h"

#include <QList>
#include <QString>

enum class Choice {
    Start,            // the question's yes
    Dismiss,          // its no; also "Close"
    TryAgain,
    SaysClosed,       // the app is closed: for this one try only
    GoOn,             // in spite of files that the next restart deletes
    InstallAnyway,    // an older version, or one that can't be compared
    Repair,           // asks first
    Remove,           // asks first
    FinishRemoval,    // doesn't ask again
    Keep,
    Forget,
    OpenWindowsList,
    OpenFolder,
};
struct Offer {
    Choice choice;
    QString label;
};
struct Message {
    QString text;
    QString folder;                    // where old files may still be. Never in the text, never in a report
    QList<Offer> offers;
    bool isEmpty() const { return text.isEmpty(); }
};

struct Situation {
    QString name;                      // the app's name
    bool removing = false;             // what was tried: removing, not installing
    bool canRepair = false;            // the channel offers a version to put back
    int failedRemovals = 0;            // tries since it was last installed or removed
    bool repairedToRemove = false;     // the install was a repair, so that the app can be removed properly
};

inline constexpr int kTriesToRemove = 2;      // then a repair is offered, not one more try

Message about(const icesuite::Refused &no, const Situation &at);
Message about(const icesuite::Outcome &outcome, const Situation &at);
Message about(const icesuite::Unresolved &unresolved, const QString &name);

// Before anything starts. `gone`: the version that was there, when the channel no longer has it.
enum class Install { New, Update, Repair, RepairToRemove };
Message askToInstall(Install what, const QString &name, const QString &version, const QString &gone);
Message askToRemove(const QString &name);
Message stillThere(const QString &name);                 // an earlier installer or uninstaller that doesn't end
Message cantForget(const QString &name);
Message cantDownload(const QString &name, const QString &reason);
Message nothingOffered(const QString &name);
QString whyTheWindowStays(const QString &name, bool cantTell, bool removing);
