// Farm Monitor: a desktop view of the build/test farm hosts, their crun runs and the PC's worktrees.
//
//   FarmMonitor                 the window (and a tray icon)
//   FarmMonitor --once          poll every host and the PC once, print the parsed state, exit
//                               (exit code 1 if a non-optional host did not answer)
//   --config PATH               hosts file (default: hosts.json next to the program)

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QPalette>
#include <QStyleFactory>
#include <QTimer>

#include <cstdio>

#include "farm.h"
#include "httpserver.h"
#include "mainwindow.h"

#ifdef Q_OS_WIN
#include <windows.h>
// A GUI program has no console; for --once, write to the parent's console unless stdout is redirected.
static void useParentConsole()
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if ((h == nullptr || h == INVALID_HANDLE_VALUE || GetFileType(h) == FILE_TYPE_UNKNOWN) &&
        AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
}
#else
static void useParentConsole() {}
#endif

static void out(const QString &s)
{
    QByteArray b = s.toUtf8();
    fwrite(b.constData(), 1, size_t(b.size()), stdout);
    fputc('\n', stdout);
}

static int printOnce(Farm &farm)
{
    int bad = 0;
    for (int i = 0; i < farm.hostCount(); ++i) {
        const HostSnapshot &s = farm.host(i);
        const HostConfig &hc = farm.hostConfig(i);
        if (!s.ok && !hc.optional) ++bad;
        out(QString("== %1 (%2): %3").arg(s.name, hc.ssh.join(' '),
                                          s.ok ? QString("OK") : QString("NOT REACHABLE: ") + s.error));
        if (!s.ok) continue;
        out(QString("   host %1, up %2, load %3 %4 %5 / %6 threads, mem %7 of %8 GB available, temp %9")
                .arg(s.hostname, fmtDuration(s.uptimeS))
                .arg(s.load[0]).arg(s.load[1]).arg(s.load[2]).arg(s.threads)
                .arg(s.memAvailKb >= 0 ? QString::number(s.memAvailKb / 1048576.0, 'f', 1) : QString("?"))
                .arg(s.memTotalKb / 1048576.0, 0, 'f', 1)
                .arg(s.tempC > -273 ? QString::number(s.tempC, 'f', 1) + " C" : QString("n/a")));
        if (s.benchSingle > 0)
            out(QString("   bench: 1-core %1, all-core %2, %3 compiles/min (%4)")
                    .arg(s.benchSingle, 0, 'f', 0).arg(s.benchMulti, 0, 'f', 0)
                    .arg(s.benchCpm > 0 ? QString::number(s.benchCpm, 'f', 0) : QString("-"), s.benchTime.left(10)));
        if (!s.untracked.isEmpty()) out("   busy outside any run: " + s.untracked.join(", "));
        for (const RunInfo &r : s.runs) {
            out(QString("   %1 %2 %3/%4 passed %5 failed %6%7 elapsed %8%9  %10%11")
                    .arg(r.label, -22).arg(r.state, -13)
                    .arg(r.done).arg(r.total).arg(r.passed).arg(r.failedCount)
                    .arg(r.failed.isEmpty() ? QString() : " [" + r.failed.join(',') + "]")
                    .arg(fmtDuration(r.elapsedS))
                    .arg(r.etaS >= 0 ? ", left ~" + fmtDuration(r.etaS) : QString())
                    .arg(r.commit.isEmpty() ? r.src : "commit " + shortCommit(r.commit))
                    .arg(r.after.isEmpty() ? QString() : " after " + r.after));
        }
    }
    if (!farm.config().pcRepos.isEmpty())
        out("== PC worktrees of " + farm.config().pcRepos.join(", ") +
            (farm.pcError().isEmpty() ? "" : ": " + farm.pcError()));
    for (const Worktree &w : farm.worktrees())
        out(QString("   %1  %2  %3  changed %4").arg(w.path, w.branch, w.head)
                .arg(w.changed >= 0 ? QString::number(w.changed) : w.changed == -2 ? QString("missing") : QString("?")));
    if (!farm.config().pcStatusFile.isEmpty()) out("== PC jobs: " + farm.pcStatusNote());
    for (const PcJob &j : farm.pcJobs())
        out(QString("   %1 | %2 | %3 | %4").arg(j.job, j.state, j.detail, j.updated));
    fflush(stdout);
    return bad ? 1 : 0;
}

static void darkPalette(QApplication &app)
{
    app.setStyle(QStyleFactory::create("Fusion"));
    QPalette p;
    p.setColor(QPalette::Window, QColor(37, 37, 38));
    p.setColor(QPalette::WindowText, QColor(220, 220, 220));
    p.setColor(QPalette::Base, QColor(28, 28, 30));
    p.setColor(QPalette::AlternateBase, QColor(36, 36, 40));
    p.setColor(QPalette::ToolTipBase, QColor(50, 50, 52));
    p.setColor(QPalette::ToolTipText, QColor(230, 230, 230));
    p.setColor(QPalette::Text, QColor(220, 220, 220));
    p.setColor(QPalette::Button, QColor(48, 48, 50));
    p.setColor(QPalette::ButtonText, QColor(220, 220, 220));
    p.setColor(QPalette::BrightText, Qt::red);
    p.setColor(QPalette::Link, QColor(74, 158, 255));
    p.setColor(QPalette::Highlight, QColor(52, 96, 160));
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::PlaceholderText, QColor(130, 130, 130));
    p.setColor(QPalette::Disabled, QPalette::Text, QColor(120, 120, 120));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(120, 120, 120));
    p.setColor(QPalette::Disabled, QPalette::WindowText, QColor(120, 120, 120));
    app.setPalette(p);
}

int main(int argc, char **argv)
{
    bool once = false;
    QString configPath;
    for (int i = 1; i < argc; ++i) {
        QString a = QString::fromLocal8Bit(argv[i]);
        if (a == "--once") once = true;
        else if (a == "--config" && i + 1 < argc) configPath = QString::fromLocal8Bit(argv[++i]);
    }

    if (once) {
        useParentConsole();
        QCoreApplication app(argc, argv);
        if (configPath.isEmpty()) configPath = QCoreApplication::applicationDirPath() + "/hosts.json";
        QString warning;
        AppConfig cfg = AppConfig::load(configPath, &warning);
        if (!warning.isEmpty()) out("warning: " + warning);
        out("== status page (http): " + StatusServer::describe(cfg));
        Farm farm(cfg);
        int rc = 0;
        QObject::connect(&farm, &Farm::pollFinished, &app, [&] {
            rc = printOnce(farm);
            app.exit(rc);
        });
        QObject::connect(&farm, &Farm::runEvent, &app, [](const QString &t, const QString &m) {
            out("event: " + t + ": " + m);
        });
        QTimer::singleShot(0, &farm, &Farm::pollAll);
        QTimer::singleShot(10 * 60 * 1000, &app, [&] { out("gave up waiting"); app.exit(2); });
        app.exec();
        return rc;
    }

    QApplication app(argc, argv);
    QApplication::setApplicationName("FarmMonitor");
    QApplication::setQuitOnLastWindowClosed(false);
    darkPalette(app);
    if (configPath.isEmpty()) configPath = QCoreApplication::applicationDirPath() + "/hosts.json";
    QString warning;
    AppConfig cfg = AppConfig::load(configPath, &warning);
    Farm farm(cfg);
    MainWindow w(&farm, warning);
    w.show();
    return app.exec();
}
