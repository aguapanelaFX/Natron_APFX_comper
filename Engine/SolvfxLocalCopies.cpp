/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/SolvfxLocalCopies.h"

#include <algorithm>
#include <chrono>

#include <QtCore/QCoreApplication>
#include <QtCore/QCryptographicHash>
#include <QtCore/QDateTime>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QStorageInfo>

#ifdef __NATRON_WIN32__
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

NATRON_NAMESPACE_ENTER

namespace {
std::atomic<SolvfxLocalCopies*> gInstance(0);
const char* const kMark = "source.txt";     // in every folder of copies: where they come from, its date = last use

QString
qs(const std::string& s)
{
    return QString::fromUtf8( s.c_str() );
}

qint64
nowMs()
{
    return QDateTime::currentMSecsSinceEpoch();
}

bool
sameDate(const QDateTime& a, const QDateTime& b)
{
    // file systems keep dates with a precision of up to 2 seconds
    return qAbs( a.toMSecsSinceEpoch() - b.toMSecsSinceEpoch() ) <= 2000;
}
} // anon

SolvfxLocalCopies::SolvfxLocalCopies()
    : _readyCount(0)
    , _quit(false)
    , _rescan(true)
    , _delete(false)
    , _automatic(true)
    , _limit(100ull << 30)
    , _minFree(20ull << 30)
    , _told(0)
    , _currentPart(0.)
{
    gInstance = this;
}

SolvfxLocalCopies::~SolvfxLocalCopies()
{
    gInstance = 0;
    stop();
}

SolvfxLocalCopies*
SolvfxLocalCopies::instance()
{
    return gInstance;
}

void
SolvfxLocalCopies::stop()
{
    {
        std::lock_guard<std::mutex> l(_lock);
        _quit = true;
    }
    _wake.notify_all();
    wait();
}

void
SolvfxLocalCopies::configure(bool automatic, const QString& folder, quint64 maxBytes)
{
    {
        std::lock_guard<std::mutex> l(_lock);
        const bool moved = folder != _root;
        const bool more = maxBytes > _limit;
        const bool changed = automatic != _automatic;
        _automatic = automatic;
        _limit = maxBytes;
        _root = folder;
        _rescan = _rescan || moved;
        for (Entries::iterator it = _files.begin(); it != _files.end(); ++it) {
            Entry& e = it->second;
            if ( moved || ( more && (e.state == eFull) ) || ( changed && (e.always == 0) ) ) {
                if (e.state == eReady) {
                    --_readyCount;
                }
                e.state = eNew;
                e.tries = 0;
                e.notBefore = 0;
                ++e.generation;
            }
        }
    }
    _wake.notify_all();
}

void
SolvfxLocalCopies::release(const void* client)
{
    std::map<const void*, Client>::iterator c = _clients.find(client);
    if ( c == _clients.end() ) {
        return;
    }
    for (const std::string& f : c->second.files) {
        Entries::iterator e = _files.find(f);
        if ( e == _files.end() ) {
            continue;
        }
        if (c->second.policy == ePolicyAlways) {
            --e->second.always;
        }
        if (--e->second.users <= 0) {
            if (e->second.state == eReady) {
                --_readyCount;
            }
            _files.erase(e);
        }
    }
    _clients.erase(c);
}

void
SolvfxLocalCopies::setFiles(const void* client, const std::vector<std::string>& files, PolicyEnum policy, const std::function<void()>& changed)
{
    {
        std::lock_guard<std::mutex> l(_lock);
        Client n;
        n.policy = policy;
        n.changed = changed;
        std::set<std::string> once;
        for (const std::string& f : files) {
            if ( !f.empty() && once.insert(f).second ) {
                n.files.push_back(f);
                // before the old list goes away: what stays keeps its state
                Entry& e = _files[f];
                ++e.users;
                if (policy == ePolicyAlways) {
                    ++e.always;
                    if (e.state == eLocal) {
                        e.state = eNew;
                    }
                }
            }
        }
        release(client);
        if ( !n.files.empty() ) {
            _clients[client] = n;
        }
    }
    _wake.notify_all();
}

void
SolvfxLocalCopies::removeClient(const void* client)
{
    std::lock_guard<std::mutex> l(_lock);
    release(client);
}

void
SolvfxLocalCopies::recheck(const void* client)
{
    {
        std::lock_guard<std::mutex> l(_lock);
        std::map<const void*, Client>::iterator c = _clients.find(client);
        if ( c == _clients.end() ) {
            return;
        }
        for (const std::string& f : c->second.files) {
            Entry& e = _files[f];
            if (e.state == eReady) {
                --_readyCount;
            }
            e.state = eNew;
            e.tries = 0;
            e.notBefore = 0;
            ++e.generation;
        }
    }
    _wake.notify_all();
}

SolvfxLocalCopies::Status
SolvfxLocalCopies::status(const void* client) const
{
    Status s;
    std::lock_guard<std::mutex> l(_lock);
    std::map<const void*, Client>::const_iterator c = _clients.find(client);
    if ( c == _clients.end() ) {
        return s;
    }
    s.off = (c->second.policy == ePolicyAuto) && !_automatic;
    for (const std::string& f : c->second.files) {
        Entries::const_iterator it = _files.find(f);
        if ( it == _files.end() ) {
            continue;
        }
        const Entry& e = it->second;
        ++s.total;
        switch (e.state) {
        case eReady: ++s.ready; s.bytes += e.bytes; break;
        case eLocal: ++s.onLocalDisk; break;
        case eMissing: ++s.missing; break;
        case eFailed: ++s.failed; break;
        case eFull: s.full = true; break;
        case eDeleted: break;
        default: ++s.waiting; break;
        }
        if (f == _current) {
            s.part = _currentPart;
        }
    }

    return s;
}

std::string
SolvfxLocalCopies::resolve(const std::string& file)
{
    if (_readyCount <= 0) {
        return file;
    }
    QString local;
    {
        std::lock_guard<std::mutex> l(_lock);
        Entries::const_iterator it = _files.find(file);
        if ( ( it == _files.end() ) || (it->second.state != eReady) ) {
            return file;
        }
        local = it->second.local;
    }
    if ( QFile::exists(local) ) {
        return std::string( local.toUtf8().constData() );
    }
    // somebody deleted it
    std::lock_guard<std::mutex> l(_lock);
    Entries::iterator it = _files.find(file);
    if ( ( it != _files.end() ) && (it->second.state == eReady) ) {
        --_readyCount;
        it->second.state = eNew;
        ++it->second.generation;
        _wake.notify_all();
    }

    return file;
}

void
SolvfxLocalCopies::deleteCopies()
{
    {
        std::lock_guard<std::mutex> l(_lock);
        _delete = true;
        for (Entries::iterator it = _files.begin(); it != _files.end(); ++it) {
            if (it->second.state != eLocal) {
                it->second.state = eDeleted;
                ++it->second.generation;
            }
        }
        _readyCount = 0;
    }
    _wake.notify_all();
}

bool
SolvfxLocalCopies::isOnNetwork(const QString& path)
{
#ifdef __NATRON_WIN32__
    const QString p = QDir::toNativeSeparators(path);
    if ( p.startsWith( QLatin1String("\\\\") ) ) {
        return true;
    }
    if ( (p.size() < 2) || ( p[1] != QLatin1Char(':') ) ) {
        return false;
    }
    const std::wstring root = p.left(2).toStdWString() + L"\\";

    return GetDriveTypeW( root.c_str() ) == DRIVE_REMOTE;
#else
    // the closest folder that exists
    QString p = path;
    while ( !p.isEmpty() && ( p != QLatin1String("/") ) && !QFileInfo(p).exists() ) {
        p = QFileInfo(p).path();
    }
    const QByteArray t = QStorageInfo(p).fileSystemType().toLower();
    static const char* const remote[] = { "nfs", "cifs", "smb", "afp", "ncp", "fuse.sshfs", "fuse.rclone", "fuse.gvfsd", "9p", "ceph", "gluster", "lustre", "beegfs", "webdav", "davfs" };
    for (const char* r : remote) {
        if ( t.startsWith(r) ) {
            return true;
        }
    }

    return false;
#endif
}

QString
SolvfxLocalCopies::localPath(const std::string& file) const
{
    // one folder of copies for each original folder; the name stays (the decoders and colourspace rules look at it)
    const QFileInfo f( qs(file) );
    const QByteArray h = QCryptographicHash::hash( QDir::cleanPath( f.path() ).toUtf8(), QCryptographicHash::Md5 ).toHex().left(16);

    return _folder + QLatin1Char('/') + QString::fromLatin1(h) + QLatin1Char('/') + f.fileName();
}

bool
SolvfxLocalCopies::stillWanted(const std::string& file, unsigned generation) const
{
    std::lock_guard<std::mutex> l(_lock);
    Entries::const_iterator it = _files.find(file);

    return !_quit && !_rescan && ( it != _files.end() ) && (it->second.generation == generation);
}

void
SolvfxLocalCopies::set(const std::string& file, unsigned generation, StateEnum state, quint64 bytes, qint64 notBefore)
{
    std::lock_guard<std::mutex> l(_lock);
    Entries::iterator it = _files.find(file);
    if ( ( it == _files.end() ) || (it->second.generation != generation) ) {
        return; // asked again, or not needed any more
    }
    Entry& e = it->second;
    if (e.state == eReady) {
        --_readyCount;
    }
    if (state == eReady) {
        ++_readyCount;
        e.local = localPath(file);
    }
    e.state = state;
    e.bytes = bytes;
    e.notBefore = notBefore;
}

bool
SolvfxLocalCopies::next(std::string* file, bool* copy, qint64* wait)
{
    // called with the lock. First what has only to be checked: the copies that are there get used at once
    const qint64 now = nowMs();
    for (int pass = 0; pass < 2; ++pass) {
        const StateEnum want = pass == 0 ? eNew : eToCopy;
        for (std::map<const void*, Client>::const_iterator c = _clients.begin(); c != _clients.end(); ++c) {
            for (const std::string& f : c->second.files) {
                const Entry& e = _files[f];
                if (e.state != want) {
                    continue;
                }
                if (e.notBefore > now) {
                    *wait = std::min(*wait, e.notBefore - now);
                    continue;
                }
                *file = f;
                *copy = pass == 1;

                return true;
            }
        }
    }

    return false;
}

void
SolvfxLocalCopies::tell(bool force)
{
    const qint64 now = nowMs();
    if ( !force && (now - _told < 400) ) {
        return;
    }
    _told = now;
    std::lock_guard<std::mutex> l(_lock);
    for (std::map<const void*, Client>::const_iterator c = _clients.begin(); c != _clients.end(); ++c) {
        if (c->second.changed) {
            c->second.changed();
        }
    }
}

void
SolvfxLocalCopies::scan()
{
    _folders.clear();
    if ( _folder.isEmpty() ) {
        return;
    }
    QDirIterator it(_folder, QDir::Dirs | QDir::NoDotAndDotDot);
    while ( it.hasNext() ) {
        it.next();
        const QString path = it.filePath();
        const QFileInfo mark( path + QLatin1Char('/') + QLatin1String(kMark) );
        if ( !mark.exists() ) {
            continue;   // not made here: never touched
        }
        Folder f;
        f.used = mark.lastModified().toMSecsSinceEpoch();
        QDirIterator in(path, QDir::Files);
        while ( in.hasNext() ) {
            in.next();
            const QFileInfo i = in.fileInfo();
            if ( i.fileName().endsWith( QLatin1String(".part") ) && ( i.lastModified().toMSecsSinceEpoch() < nowMs() - 86400000 ) ) {
                QFile::remove( i.filePath() );  // left from a crash
                continue;
            }
            f.bytes += (quint64)i.size();
        }
        _folders[ it.fileName() ] = f;
    }
}

void
SolvfxLocalCopies::touchFolder(const std::string& file)
{
    const QString dir = QFileInfo( localPath(file) ).path();
    Folder& f = _folders[ QFileInfo(dir).fileName() ];
    if (f.now) {
        return;
    }
    QDir().mkpath(dir);
    QFile mark( dir + QLatin1Char('/') + QLatin1String(kMark) );
    if ( mark.open(QIODevice::WriteOnly | QIODevice::Truncate) ) {
        mark.write( QFileInfo( qs(file) ).path().toUtf8() );
        mark.close();
        f.now = true;
    }
    f.used = nowMs();
}

bool
SolvfxLocalCopies::makeRoom(quint64 bytes)
{
    for (;;) {
        quint64 used = 0;
        for (std::map<QString, Folder>::const_iterator it = _folders.begin(); it != _folders.end(); ++it) {
            used += it->second.bytes;
        }
        QDir().mkpath(_folder);
        const qint64 available = QStorageInfo(_folder).bytesAvailable();
        const quint64 room = available > 0 ? (quint64)available : 0;
        if ( (used + bytes <= _limit) && (room >= bytes + _minFree) ) {
            return true;
        }
        // the shots that were not opened in this session go first, the oldest one first
        std::map<QString, Folder>::iterator oldest = _folders.end();
        for (std::map<QString, Folder>::iterator it = _folders.begin(); it != _folders.end(); ++it) {
            if ( !it->second.now && ( ( oldest == _folders.end() ) || (it->second.used < oldest->second.used) ) ) {
                oldest = it;
            }
        }
        if ( oldest == _folders.end() ) {
            return false;
        }
        QDir( _folder + QLatin1Char('/') + oldest->first ).removeRecursively();
        _folders.erase(oldest);
    }
}

void
SolvfxLocalCopies::removeAll()
{
    scan();
    for (std::map<QString, Folder>::const_iterator it = _folders.begin(); it != _folders.end(); ++it) {
        QDir( _folder + QLatin1Char('/') + it->first ).removeRecursively();
    }
    scan(); // files in use may stay
}

void
SolvfxLocalCopies::check(const std::string& file)
{
    unsigned generation;
    bool always;
    {
        std::lock_guard<std::mutex> l(_lock);
        Entries::const_iterator it = _files.find(file);
        if ( it == _files.end() ) {
            return;
        }
        generation = it->second.generation;
        always = it->second.always > 0;
    }
    const QString source = qs(file);
    if (!always) {
        if (!_automatic) {
            set(file, generation, eLocal);

            return;
        }
        const QString dir = QFileInfo(source).path();
        std::map<QString, bool>::iterator n = _network.find(dir);
        if ( n == _network.end() ) {
            n = _network.insert( std::make_pair( dir, isOnNetwork(dir) ) ).first;
        }
        if (!n->second) {
            set(file, generation, eLocal);

            return;
        }
    }
    const QFileInfo from(source), to( localPath(file) );
    if ( !from.exists() ) {
        // a frame that is not there, or the network is down: then the copy is better than nothing
        const bool down = !QFileInfo( from.path() ).exists();
        if ( down && to.exists() ) {
            touchFolder(file);
            set( file, generation, eReady, (quint64)to.size() );
        } else {
            set(file, generation, eMissing);
        }

        return;
    }
    if ( to.exists() && ( to.size() == from.size() ) && sameDate( to.lastModified(), from.lastModified() ) ) {
        touchFolder(file);
        set( file, generation, eReady, (quint64)to.size() );

        return;
    }
    set(file, generation, eToCopy);
}

void
SolvfxLocalCopies::copy(const std::string& file)
{
    unsigned generation;
    int tries;
    {
        std::lock_guard<std::mutex> l(_lock);
        Entries::iterator it = _files.find(file);
        if ( it == _files.end() ) {
            return;
        }
        generation = it->second.generation;
        tries = ++it->second.tries;
        _current = file;
        _currentPart = 0.;
    }
    const auto later = [&](qint64 ms) {
        if (tries >= 20) {
            set(file, generation, eFailed);
        } else {
            set(file, generation, eToCopy, 0, nowMs() + ms);
        }
    };
    const QString source = qs(file), target = localPath(file);
    const QFileInfo from(source);
    if ( !from.exists() ) {
        set(file, generation, eMissing);

        return;
    }
    const qint64 size = from.size();
    const QDateTime date = from.lastModified();
    if ( qAbs( nowMs() - date.toMSecsSinceEpoch() ) < 5000 ) {
        later(6000);    // may still be written by a render
        return;
    }
    if ( !makeRoom( (quint64)size ) ) {
        set(file, generation, eFull);

        return;
    }
    touchFolder(file);
    const QString part = target + QLatin1Char('.') + QString::number( QCoreApplication::applicationPid() ) + QLatin1String(".part");
    QFile in(source), out(part);
    bool ok = in.open(QIODevice::ReadOnly | QIODevice::Unbuffered) && out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Unbuffered);
    bool stopped = false;
    if (ok) {
        std::vector<char> buffer(4 << 20);
        qint64 done = 0;
        for (;;) {
            const qint64 n = in.read( buffer.data(), (qint64)buffer.size() );
            if (n < 0) {
                ok = false;
            }
            if (n <= 0) {
                break;
            }
            if (out.write(buffer.data(), n) != n) {
                ok = false;
                break;
            }
            done += n;
            if ( !stillWanted(file, generation) ) {
                stopped = true;
                break;
            }
            {
                std::lock_guard<std::mutex> l(_lock);
                _currentPart = size > 0 ? (double)done / size : 1.;
            }
            tell(false);
        }
        ok = ok && !stopped && (done == size) && out.flush() && out.setFileTime(date, QFileDevice::FileModificationTime);
    }
    in.close();
    out.close();
    if (ok) {
        // written while it was copied?
        const QFileInfo again(source);
        ok = ( again.size() == size ) && ( again.lastModified() == date );
    }
    quint64 before = 0;
    if (ok) {
        const QFileInfo old(target);
        before = old.exists() ? (quint64)old.size() : 0;
        ok = ( !old.exists() || QFile::remove(target) ) && QFile::rename(part, target);
    }
    if (!ok) {
        QFile::remove(part);
        if (!stopped) {
            later(10000);
        }

        return;
    }
    Folder& f = _folders[ QFileInfo( QFileInfo(target).path() ).fileName() ];
    f.bytes += (quint64)size;
    f.bytes -= std::min(f.bytes, before);
    set(file, generation, eReady, (quint64)size);
}

void
SolvfxLocalCopies::run()
{
    bool busy = false;
    for (;;) {
        std::string file;
        bool isCopy = false, rescan = false, wipe = false;
        {
            std::unique_lock<std::mutex> l(_lock);
            _current.clear();
            qint64 wait = 3600000;
            while ( !_quit && !_rescan && !_delete && !next(&file, &isCopy, &wait) ) {
                if (busy) {
                    // all done: the nodes show the final state
                    busy = false;
                    l.unlock();
                    tell(true);
                    l.lock();
                    wait = 3600000;
                    continue;
                }
                _wake.wait_for( l, std::chrono::milliseconds(wait) );
                wait = 3600000;
            }
            if (_quit) {
                return;
            }
            rescan = _rescan;
            wipe = _delete;
            _rescan = _delete = false;
            if (rescan) {
                _folder = _root;
            }
        }
        busy = true;
        if (rescan) {
            _network.clear();
            scan();
        }
        if (wipe) {
            removeAll();
        }
        if ( rescan || wipe || file.empty() || _folder.isEmpty() ) {
            if ( _folder.isEmpty() && !rescan && !wipe ) {
                // nowhere to put them
                std::lock_guard<std::mutex> l(_lock);
                for (Entries::iterator it = _files.begin(); it != _files.end(); ++it) {
                    it->second.state = eLocal;
                }
            }
            continue;
        }
        if (isCopy) {
            copy(file);
        } else {
            check(file);
        }
        tell(false);
    }
}

NATRON_NAMESPACE_EXIT
