#pragma once
// Where a channel's signed list is kept: one file for each channel, with the list, its signature and what is remembered, so that the three
// can't get out of step. Nothing is held in memory: every question reads the file again, because another manager may have written it.

#include "signedlist.h"

namespace icesuite {

struct KeptList {
    SignedList list;                // to be shown, whatever its age; empty if there is none or it isn't the signed one
    bool memoryLost = false;        // something was there and is damaged. Nothing installs until the server sent a list; say so in a report
};

class ListStore
{
public:
    // `folder`: the manager's own folder of this user.
    ListStore(const QString &folder, const Channel &channel, const QUrl &indexUrl);

    // A list that the server just sent: checked against what the file says now, written, and only then Good. One manager at a time.
    // If it can't be written it is NotSaved, and the one before stays. Waits up to `waitMs` for another manager, so not for the window's thread.
    SignedList accept(const QByteArray &bytes, const QByteArray &signature, const Times &times, int waitMs = 5000) const;

    KeptList kept() const;          // changes nothing, also not how long the list still counts
    ListAnswer mayInstall(const ListId &from, const Times &times) const;

    QString path() const;

private:
    struct File { QByteArray list, signature; ListMemory memory; bool lost = false; };
    File read() const;              // with the lock only: Windows can't replace a file that somebody reads
    File readAlone() const;

    QString m_folder;
    Channel m_channel;
    QUrl m_indexUrl;
};

} // namespace icesuite
