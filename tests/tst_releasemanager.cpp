#include <QtTest>

#include "ReleaseManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

ArtifactInfo makeStagedStub(const QDir &dir, const QString &component, const QByteArray &body)
{
    const QString p = dir.filePath(component);
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(body);
        f.close();
    }
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(p).constData(), 0755);
#endif
    ArtifactInfo info;
    info.component = component;
    info.stagedPath = p;
    info.sha256 = BuildManager::computeFileSha256(p);
    info.sizeBytes = QFileInfo(p).size();
    return info;
}

} // namespace

class TestReleaseManager : public QObject
{
    Q_OBJECT

private slots:
    void creacionActivacionCarryForwardRollbackYLimpieza()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString versionsDir = root.filePath(QStringLiteral("versions"));
        const QString currentLink = root.filePath(QStringLiteral("current"));
        ReleaseManager rm(versionsDir, currentLink);

        // 1. Release 001: backend + desktop + static
        const QDir stage1(root.filePath(QStringLiteral("stage1")));
        const QString static1 = stage1.filePath(QStringLiteral("static"));
        QDir(static1).mkpath(QStringLiteral("admin"));
        QFile idx(QDir(static1).filePath(QStringLiteral("admin/index.html")));
        QVERIFY(idx.open(QIODevice::WriteOnly));
        idx.write("<html>v1</html>");
        idx.close();

        BuildResult br1;
        br1.ok = true;
        br1.artifacts = {
            makeStagedStub(stage1, QStringLiteral("rep-server"), "#!/bin/sh\necho server-v1\n"),
            makeStagedStub(stage1, QStringLiteral("appRep"), "#!/bin/sh\necho client-v1\n"),
        };
        br1.stagedStaticDir = static1;

        ReleaseManifest m1;
        QString err;
        QVERIFY2(rm.createRelease(QStringLiteral("release-001"), QStringLiteral("tx-1"),
                                  {{QStringLiteral("backend"), QStringLiteral("aaaa")},
                                   {QStringLiteral("cliente"), QStringLiteral("1111")}},
                                  br1, &m1, &err), qPrintable(err));
        QVERIFY2(rm.activateRelease(QStringLiteral("release-001"), &err), qPrintable(err));
        QCOMPARE(rm.activeReleaseId(), QStringLiteral("release-001"));

        // 2. Release 002: SOLO backend actualizado -> debe heredar (carry-forward) appRep y static de release-001
        const QDir stage2(root.filePath(QStringLiteral("stage2")));
        BuildResult br2;
        br2.ok = true;
        br2.artifacts = {
            makeStagedStub(stage2, QStringLiteral("rep-server"), "#!/bin/sh\necho server-v2\n"),
        };

        ReleaseManifest m2;
        QVERIFY2(rm.createRelease(QStringLiteral("release-002"), QStringLiteral("tx-2"),
                                  {{QStringLiteral("backend"), QStringLiteral("bbbb")}},
                                  br2, &m2, &err), qPrintable(err));
        QCOMPARE(m2.previousReleaseId, QStringLiteral("release-001"));
        QVERIFY(m2.artifactSha256.contains(QStringLiteral("rep-server")));
        QVERIFY(m2.artifactSha256.contains(QStringLiteral("appRep")));
        QCOMPARE(m2.artifactSha256.value(QStringLiteral("appRep")), m1.artifactSha256.value(QStringLiteral("appRep")));
        QCOMPARE(m2.hasStatic, true);

        // Activación atómica -> current apunta a release-002
        QVERIFY2(rm.activateRelease(QStringLiteral("release-002"), &err), qPrintable(err));
        QCOMPARE(rm.activeReleaseId(), QStringLiteral("release-002"));
        QVERIFY(QFileInfo::exists(QDir(currentLink).filePath(QStringLiteral("bin/rep-server"))));
        QVERIFY(QFileInfo::exists(QDir(currentLink).filePath(QStringLiteral("bin/appRep"))));
        QVERIFY(QFileInfo::exists(QDir(currentLink).filePath(QStringLiteral("share/rep-server/static/admin/index.html"))));

        // 3. Rollback atómico -> vuelve a release-001
        QString restored;
        QVERIFY2(rm.rollbackToPrevious(&restored, &err), qPrintable(err));
        QCOMPARE(restored, QStringLiteral("release-001"));
        QCOMPARE(rm.activeReleaseId(), QStringLiteral("release-001"));

        // 4. Detección de manipulación de artefactos (SHA-256 inválido bloquea activación)
        QFile tampered(QDir(rm.releaseDirPath(QStringLiteral("release-002"))).filePath(QStringLiteral("bin/rep-server")));
        QVERIFY(tampered.open(QIODevice::Append));
        tampered.write("# alterado\n");
        tampered.close();
        QVERIFY(!rm.validateRelease(QStringLiteral("release-002"), &err));
        QVERIFY(!rm.activateRelease(QStringLiteral("release-002"), &err));
        QCOMPARE(rm.activeReleaseId(), QStringLiteral("release-001"));

        // 5. Prune seguro: crear release-003, 004, 005 y conservar keepPreviousVersions=1 -> nunca borra activa ni previa
        for (const QString &rid : {QStringLiteral("release-003"), QStringLiteral("release-004"), QStringLiteral("release-005")}) {
            BuildResult br;
            br.ok = true;
            br.artifacts = {makeStagedStub(stage2, QStringLiteral("rep-server"), ("#!/bin/sh\necho " + rid + "\n").toUtf8())};
            QVERIFY(rm.createRelease(rid, QStringLiteral("tx-") + rid, {}, br));
            QVERIFY(rm.activateRelease(rid));
        }
        QCOMPARE(rm.activeReleaseId(), QStringLiteral("release-005"));
        const int pruned = rm.pruneOldReleases(1);
        QVERIFY(pruned >= 2);
        QVERIFY(QFileInfo::exists(rm.releaseDirPath(QStringLiteral("release-005"))));
        QVERIFY(QFileInfo::exists(rm.releaseDirPath(QStringLiteral("release-004"))));
    }
};

QTEST_MAIN(TestReleaseManager)
#include "tst_releasemanager.moc"
