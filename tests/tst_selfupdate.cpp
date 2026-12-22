#include <QtTest>

#include "BuildManager.h"
#include "ProcessManager.h"
#include "SelfUpdateManager.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QTemporaryDir>

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

using namespace RepUpdater;

namespace {

QString writeExec(const QDir &dir, const QString &name, const QByteArray &script)
{
    const QString p = dir.filePath(name);
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(script);
        f.close();
    }
#ifdef Q_OS_UNIX
    ::chmod(QFile::encodeName(p).constData(), 0755);
#endif
    return p;
}

QString runOutput(const QString &bin, const QStringList &args)
{
    QProcess p;
    p.start(bin, args);
    p.waitForFinished(3000);
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

} // namespace

class TestSelfUpdate : public QObject
{
    Q_OBJECT

private slots:
    // 1. Actualización controlada de rep-launcher en ejecución: espera cierre verificado + activa + conserva .prev
    void actualizacionControladaDeLauncherEnEjecucion()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString targetLauncher = writeExec(
            root, QStringLiteral("bin/rep-launcher"),
            "#!/usr/bin/env bash\n"
            "if [[ \"${1:-}\" == \"--version\" ]]; then echo \"launcher v1\"; exit 0; fi\n"
            "if [[ \"${1:-}\" == \"info\" ]]; then echo \"info v1\"; exit 0; fi\n"
            "trap 'exit 0' TERM INT\n"
            "sleep 30 & wait $!\n");

        const QString candidateV2 = writeExec(
            root, QStringLiteral("staging/rep-launcher"),
            "#!/usr/bin/env bash\n"
            "if [[ \"${1:-}\" == \"--version\" ]]; then echo \"launcher v2\"; exit 0; fi\n"
            "if [[ \"${1:-}\" == \"info\" ]]; then echo \"info v2\"; exit 0; fi\n"
            "exit 0\n");

        // Simular rep-launcher v1 actualmente corriendo
        QProcess runningV1;
        runningV1.start(targetLauncher, {QStringLiteral("start")});
        QVERIFY(runningV1.waitForStarted(3000));
        const qint64 pid = runningV1.processId();
        const quint64 ticks = RepLauncher::ProcessManager::readProcessStartTimeTicks(pid);
        QVERIFY(ticks > 0);

        SelfUpdateRequest req;
        req.componentName = QStringLiteral("rep-launcher");
        req.candidateBinaryPath = candidateV2;
        req.targetBinaryPath = targetLauncher;
        req.expectedSha256 = BuildManager::computeFileSha256(candidateV2);
        req.runningPid = pid;
        req.runningStartTicks = ticks;
        req.requestControlledStop = true;

        SelfUpdateManager mgr;
        const SelfUpdateResult res = mgr.applySelfUpdate(req);
        QVERIFY2(res.ok, qPrintable(res.errorMessage));
        QCOMPARE(res.rolledBack, false);
        QVERIFY(runningV1.waitForFinished(3000));
        QCOMPARE(runOutput(targetLauncher, {QStringLiteral("--version")}), QStringLiteral("launcher v2"));
        QVERIFY(QFileInfo::exists(targetLauncher + QStringLiteral(".prev")));
        QCOMPARE(runOutput(targetLauncher + QStringLiteral(".prev"), {QStringLiteral("--version")}), QStringLiteral("launcher v1"));
    }

    // 2. Rollback automático si el nuevo launcher falla la verificación post-activación
    void rollbackAutomaticoSiNuevoLauncherFalla()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString targetLauncher = writeExec(
            root, QStringLiteral("bin/rep-launcher"),
            "#!/usr/bin/env bash\necho \"v1-estable\"\nexit 0\n");

        // Pasa --version, pero falla en "info" (verificación post-activación)
        const QString faultyV2 = writeExec(
            root, QStringLiteral("staging/rep-launcher-bad"),
            "#!/usr/bin/env bash\n"
            "if [[ \"${1:-}\" == \"--version\" ]]; then echo \"v2-roto\"; exit 0; fi\n"
            "echo \"fallo de arranque\" >&2\nexit 1\n");

        SelfUpdateRequest req;
        req.componentName = QStringLiteral("rep-launcher");
        req.candidateBinaryPath = faultyV2;
        req.targetBinaryPath = targetLauncher;

        SelfUpdateManager mgr;
        const SelfUpdateResult res = mgr.applySelfUpdate(req);
        QCOMPARE(res.ok, false);
        QCOMPARE(res.rolledBack, true);
        // La versión v1-estable debe haber sido restaurada automáticamente
        QCOMPARE(runOutput(targetLauncher, {QStringLiteral("info")}), QStringLiteral("v1-estable"));
    }

    // 3. Actualización independiente de rep-updater y rechazo previo de SHA-256 inválido
    void actualizacionUpdaterYRechazoShaInvalido()
    {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QDir root(tmp.path());

        const QString targetUpdater = writeExec(
            root, QStringLiteral("updater/rep-updater"),
            "#!/usr/bin/env bash\necho \"updater v1\"\nexit 0\n");
        const QString candUpdater = writeExec(
            root, QStringLiteral("staging/rep-updater"),
            "#!/usr/bin/env bash\necho \"updater v2\"\nexit 0\n");

        SelfUpdateManager mgr;

        // SHA-256 incorrecto rechazado ANTES de modificar el binario activo
        SelfUpdateRequest badSha;
        badSha.componentName = QStringLiteral("rep-updater");
        badSha.candidateBinaryPath = candUpdater;
        badSha.targetBinaryPath = targetUpdater;
        badSha.expectedSha256 = QStringLiteral("0000000000000000000000000000000000000000000000000000000000000000");
        const SelfUpdateResult rBad = mgr.applySelfUpdate(badSha);
        QCOMPARE(rBad.ok, false);
        QCOMPARE(runOutput(targetUpdater, {QStringLiteral("--version")}), QStringLiteral("updater v1"));

        // Actualización válida de rep-updater
        SelfUpdateRequest good = badSha;
        good.expectedSha256 = BuildManager::computeFileSha256(candUpdater);
        const SelfUpdateResult rGood = mgr.applySelfUpdate(good);
        QVERIFY2(rGood.ok, qPrintable(rGood.errorMessage));
        QCOMPARE(runOutput(targetUpdater, {QStringLiteral("--version")}), QStringLiteral("updater v2"));
    }
};

QTEST_MAIN(TestSelfUpdate)
#include "tst_selfupdate.moc"
