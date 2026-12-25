// Checks of Engine/SolvfxLocalCopies (tools/localcopy_test/run.sh)
#include "Engine/SolvfxLocalCopies.h"
#include <QtCore/QtCore>
#include <cstdio>
#include <thread>
NATRON_NAMESPACE_USING
static int bad = 0;
static void check(const char* n, bool ok) { printf("%s %s\n", ok ? "ok    " : "FAILED", n); bad += !ok; }
static void put(const QString& p, const QByteArray& d, int age = 100) { QDir().mkpath(QFileInfo(p).path()); QFile f(p); f.open(QIODevice::WriteOnly); f.write(d); f.flush(); f.setFileTime(QDateTime::currentDateTime().addSecs(-age), QFileDevice::FileModificationTime); }
static QByteArray get(const std::string& p) { QFile f(QString::fromStdString(p)); f.open(QIODevice::ReadOnly); return f.readAll(); }
template <class F> static bool until(F f, int ms = 8000) { for (int i = 0; i < ms / 10; ++i) { if (f()) return true; QThread::msleep(10); } return f(); }
int main(int c, char** v)
{
    QCoreApplication app(c, v); QTemporaryDir T; const QString S = T.path() + "/plates é/sh010", S2 = T.path() + "/plates/sh020", L = T.path() + "/local";
    std::vector<std::string> a, b; for (int i = 0; i < 40; ++i) { a.push_back(QString(S + "/p.%1.exr").arg(i, 4, 10, QChar('0')).toStdString()); if (i != 7) put(QString::fromStdString(a.back()), QByteArray(300000 + i, 'a' + i % 20)); }
    for (int i = 0; i < 20; ++i) { b.push_back(QString(S2 + "/q.%1.exr").arg(i).toStdString()); put(QString::fromStdString(b.back()), QByteArray(300000, 'z')); }
    typedef SolvfxLocalCopies C; std::atomic<int> told(0);
    { C m; m.setMinimumFree(0); m.configure(true, L, 1ull << 30); check("nothing asked: the same path", m.resolve(a[0]) == a[0]);
      m.setFiles(&a, a, C::ePolicyAuto, [&]() { ++told; }); m.start(); check("local disk: no copies", until([&]() { return m.status(&a).onLocalDisk == 40; }) && m.resolve(a[3]) == a[3]);
      m.setFiles(&a, a, C::ePolicyAlways, [&]() { ++told; }); check("all copied", until([&]() { return m.status(&a).ready == 39; })); const C::Status s = m.status(&a); check("missing frame, sizes, messages", s.missing == 1 && s.waiting == 0 && s.bytes > 39 * 300000u && told > 0 && m.resolve(a[7]) == a[7]);
      bool same = true; for (int i = 0; i < 40; ++i) if (i != 7) { const std::string r = m.resolve(a[i]); same = same && r != a[i] && get(r) == get(a[i]) && QFileInfo(QString::fromStdString(r)).fileName() == QFileInfo(QString::fromStdString(a[i])).fileName(); } check("copies are the same files, same names", same);
      const std::string r = m.resolve(a[5]); put(QString::fromStdString(a[5]), "new render", 50); m.recheck(&a); check("reload: the original at once, or the new copy", get(m.resolve(a[5])) == "new render"); check("reload: new copy", until([&]() { return m.status(&a).ready == 39; }) && m.resolve(a[5]) == r && get(r) == "new render");
      QFile::remove(QString::fromStdString(r)); check("copy deleted by somebody: original, then copied again", m.resolve(a[5]) == a[5] && until([&]() { return m.resolve(a[5]) == r; }));
      put(QString::fromStdString(a[7]), "late", 0); m.recheck(&a); QThread::msleep(300); check("fresh file waits", m.status(&a).waiting >= 1 && m.resolve(a[7]) == a[7]); check("fresh file copied later", until([&]() { return m.status(&a).ready == 40; }, 12000)); }
    { C m; m.setMinimumFree(0); m.configure(true, L, 1ull << 30); m.setFiles(&a, a, C::ePolicyAlways, nullptr); const qint64 t = QDateTime::currentMSecsSinceEpoch(); m.start(); check("next session: used without copying", until([&]() { return m.status(&a).ready == 40; })); printf("       %lld ms\n", (long long)(QDateTime::currentMSecsSinceEpoch() - t));
      QDir().rename(S, S + "_off"); m.recheck(&a); check("network down: the copies are used", until([&]() { return m.status(&a).ready == 40; }) && get(m.resolve(a[3])).size() == 300003); QDir().rename(S + "_off", S);
      put(L + "/my things/keep.txt", "mine"); m.deleteCopies(); check("delete copies", until([&]() { return QDir(L).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() == 1; }) && m.resolve(a[3]) == a[3] && QFile::exists(L + "/my things/keep.txt")); QThread::msleep(200); check("not made again by themselves", m.status(&a).ready == 0); m.recheck(&a); check("made again after a reload", until([&]() { return m.status(&a).ready == 40; })); }
    { C m; m.setMinimumFree(0); m.configure(true, L, 14000000); m.setFiles(&b, b, C::ePolicyAlways, nullptr); m.start(); check("limit: the old shot goes", until([&]() { return m.status(&b).ready == 20; }) && QDir(L).entryList(QDir::Dirs | QDir::NoDotAndDotDot).size() == 2);
      m.setFiles(&a, a, C::ePolicyAlways, nullptr); check("limit: stops when everything is in use", until([&]() { return m.status(&a).waiting == 0; }) && m.status(&a).full && m.status(&b).ready == 20); quint64 n = 0; QDirIterator it(L, QDir::Files, QDirIterator::Subdirectories); while (it.hasNext()) { it.next(); n += it.fileInfo().size(); } check("limit kept", n < 14001000);
      m.configure(true, L, 1ull << 30); check("more room: goes on", until([&]() { return m.status(&a).ready == 40; })); }
    { const std::string big = (S2 + "/movie.mov").toStdString(); put(QString::fromStdString(big), QByteArray(200 << 20, 'm')); C m; m.setMinimumFree(0); m.configure(true, L, 1ull << 30); m.setFiles(&b, { big }, C::ePolicyAlways, nullptr); m.start(); until([&]() { return m.status(&b).part > 0; }); check("movie: not used before it is complete", m.resolve(big) == big); m.removeClient(&b); m.stop(); QDirIterator it(L, { "*.part" }, QDir::Files, QDirIterator::Subdirectories); check("stopped: nothing half done stays", !it.hasNext()); }
    { C m; m.setMinimumFree(0); m.configure(true, L, 1ull << 30); m.start(); std::atomic<bool> go(true); std::vector<std::thread> t; for (int k = 0; k < 4; ++k) t.emplace_back([&, k]() { while (go) { const std::string r = m.resolve(a[(k * 7) % 40]); if (get(r).isEmpty() && k) {} m.status(&a); } }); for (int i = 0; i < 60; ++i) { m.setFiles(&a, a, i % 2 ? C::ePolicyAlways : C::ePolicyAuto, nullptr); m.setFiles(&b, b, C::ePolicyAlways, nullptr); if (i % 5 == 0) m.recheck(&b); if (i % 11 == 0) m.deleteCopies(); if (i % 13 == 0) m.configure(i % 2, L, 1ull << (24 + i % 6)); QThread::msleep(5); m.removeClient(&b); } go = false; for (auto& x : t) x.join(); check("many things at the same time", true); }
    printf(bad ? "%d failed\n" : "all passed\n", bad); return bad;
}
