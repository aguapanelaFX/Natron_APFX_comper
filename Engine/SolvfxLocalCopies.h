/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

// SOLVFX: copies the files of the Read nodes from network drives to a local folder, in the background. As soon as the
// copy of a file is complete the decoder gets the local path (OfxStringInstance::get). Nothing waits for it: until
// then, and whenever something is wrong, the original is read. A copy is good when its size and date are those
// of the original; this is checked once per session and again after "Reload".
#ifndef SOLVFX_LOCALCOPIES_H
#define SOLVFX_LOCALCOPIES_H

#include "Global/Macros.h"

#include <atomic>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QThread>

NATRON_NAMESPACE_ENTER

class SolvfxLocalCopies
    : public QThread
{
public:
    enum PolicyEnum
    {
        ePolicyAuto = 0,    // only files on a network drive, when the preference is on
        ePolicyAlways
    };

    struct Status
    {
        int total = 0, ready = 0, missing = 0, onLocalDisk = 0, failed = 0, waiting = 0;
        quint64 bytes = 0;      // of the ready ones
        double part = 0.;       // done of the file that is being copied, when it belongs to this node
        bool full = false;      // no more room
        bool off = false;       // switched off in the preferences
    };

    SolvfxLocalCopies();
    virtual ~SolvfxLocalCopies();

    // the one of the application, null when there is none (background renders)
    static SolvfxLocalCopies* instance();

    void configure(bool automatic, const QString& folder, quint64 maxBytes);
    void setMinimumFree(quint64 bytes) { _minFree = bytes; }

    // files that a node reads, first the ones to copy first. 'changed' is called from the copy thread, with the lock held:
    // it may only post something
    void setFiles(const void* client, const std::vector<std::string>& files, PolicyEnum policy, const std::function<void()>& changed);
    void removeClient(const void* client);
    void recheck(const void* client);
    Status status(const void* client) const;

    // path to read: the copy, or the same path. Any thread, never waits for the disk of the original
    std::string resolve(const std::string& file);

    // deletes the copies. They are made again after a reload or the next time the comp is opened
    void deleteCopies();
    void stop();

    static bool isOnNetwork(const QString& path);

protected:
    virtual void run() OVERRIDE FINAL;

private:
    enum StateEnum { eNew = 0, eToCopy, eReady, eLocal, eMissing, eFailed, eFull, eDeleted };
    struct Entry
    {
        StateEnum state = eNew;
        QString local;
        quint64 bytes = 0;
        int users = 0;
        int always = 0;         // users that want it wherever it is
        int tries = 0;
        qint64 notBefore = 0;
        unsigned generation = 0;    // changes with every recheck
    };
    typedef std::map<std::string, Entry> Entries;
    struct Client
    {
        std::vector<std::string> files;
        PolicyEnum policy;
        std::function<void()> changed;
    };
    struct Folder
    {
        quint64 bytes = 0;
        qint64 used = 0;
        bool now = false;       // used in this session
    };

    void release(const void* client);
    bool next(std::string* file, bool* copy, qint64* wait);
    void check(const std::string& file);
    void copy(const std::string& file);
    void set(const std::string& file, unsigned generation, StateEnum state, quint64 bytes = 0, qint64 notBefore = 0);
    void scan();
    bool makeRoom(quint64 bytes);
    void removeAll();
    void tell(bool force);
    QString localPath(const std::string& file) const;
    void touchFolder(const std::string& file);
    bool stillWanted(const std::string& file, unsigned generation) const;

    mutable std::mutex _lock;
    std::condition_variable _wake;
    std::map<const void*, Client> _clients;
    Entries _files;
    std::atomic<int> _readyCount;
    bool _quit, _rescan, _delete;
    std::atomic<bool> _automatic;
    std::atomic<quint64> _limit, _minFree;
    QString _root;              // asked for (lock)

    // copy thread only
    QString _folder;
    std::map<QString, Folder> _folders;
    std::map<QString, bool> _network;
    qint64 _told;
    std::string _current;       // lock
    double _currentPart;        // lock
};

NATRON_NAMESPACE_EXIT

#endif // SOLVFX_LOCALCOPIES_H
