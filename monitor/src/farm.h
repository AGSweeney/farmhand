// Farm monitor core: configuration, ssh polling, parsed host state, the PC section, run events.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVector>

struct HostConfig {
    QString name;
    QStringList ssh;      // ssh arguments before the remote command, e.g. ["host1"]
    QString command;      // remote command; kind "crun": prints crun json
    QString kind;         // "crun" or "basic" (macOS load/uptime only)
    bool windows = false; // a Windows host (crun.exe): log tail and Purge use crun, not a POSIX shell
    QString crun;         // the crun program on the host (command without its trailing " json")
    bool optional = false;
    int timeoutS = 30;
};

struct AppConfig {
    QString path;
    int intervalS = 60;
    QString sshExe;       // empty: automatic
    int recentHours = 24;
    double pcMinClockGHz = 0;   // > 0: the PC clock shows red below this (e.g. a turbo floor you want kept)
    QStringList pcRepos;  // git repositories whose worktrees the PC section lists
    QString pcStatusFile;
    int httpPort = 0;     // > 0: serve the phone status page on this port (see httpserver.h)
    QString httpBind = "0.0.0.0";
    QString httpToken;    // non-empty: the page needs ?t=TOKEN (or the cookie it sets)
    QVector<HostConfig> hosts;

    static QJsonObject defaults();
    static AppConfig load(const QString &path, QString *warning);
    bool saveInterval(int seconds, QString *err);
};

struct RunInfo {
    QString label, state, mode, commit, after, src, args, start, attempt, lastTest;
    int jobs = -1, nice = -1, total = -1, done = 0, passed = 0, failedCount = 0;
    qint64 elapsedS = -1, etaS = -1;
    QStringList failed;
};

struct HostSnapshot {
    QString name;
    bool ok = false;          // the last poll succeeded
    bool everOk = false;      // data below is from a successful poll (may be stale if !ok)
    bool busy = false;
    QString error;
    QDateTime lastOk, lastTry;
    QString hostname, time, runsDir;
    qint64 uptimeS = -1;
    double load[3] = {-1, -1, -1};
    int threads = -1;
    qint64 memTotalKb = -1, memAvailKb = -1;
    double tempC = -1000;     // < -273: unknown
    double benchSingle = -1, benchMulti = -1, benchCpm = -1;   // crun bench scores; < 0: none
    QString benchTime;
    QVector<RunInfo> runs;
    QStringList untracked;    // busy processes outside any run, "cmd (cpu%)"
};

struct Worktree {
    QString repo, path, branch, head;
    int changed = -1;
};

struct PcJob {
    QString job, state, detail, updated;
};

bool parseCrunJson(const QByteArray &out, HostSnapshot &s, QString *err);
bool parseBasic(const QByteArray &out, HostSnapshot &s, QString *err);
QString fmtDuration(qint64 s);
QString shortCommit(const QString &commit);   // 12 characters, "+dirty" kept (farm-send -w)
QString stateColor(const QString &state);   // #rrggbb for a run state

// One ssh (or local) command with a hard timeout. Emits done() exactly once, then deletes itself.
class Job : public QObject {
    Q_OBJECT
public:
    static Job *run(const QString &program, const QStringList &args, int timeoutMs, QObject *parent,
                    const QString &workDir = QString());
signals:
    void done(bool ok, const QByteArray &out, const QString &err);
private:
    explicit Job(QObject *parent);
    void finish(bool ok, const QString &err);
    QProcess proc_;
    QTimer timer_;
    bool finished_ = false;
};

class Farm : public QObject {
    Q_OBJECT
public:
    explicit Farm(const AppConfig &cfg, QObject *parent = nullptr);
    AppConfig &config() { return cfg_; }
    int hostCount() const { return hosts_.size(); }
    const HostSnapshot &host(int i) const { return hosts_[i]; }
    const HostConfig &hostConfig(int i) const { return cfg_.hosts[i]; }
    const QVector<Worktree> &worktrees() const { return worktrees_; }
    const QVector<PcJob> &pcJobs() const { return pcJobs_; }
    QString pcError() const { return pcError_; }
    QString pcStatusNote() const { return pcStatusNote_; }
    QString sshExe() const { return ssh_; }
    bool busy() const { return pending_ > 0; }

    void pollAll();
    // Last 200 lines of LABEL.log and its FAIL lines; emits through the returned job.
    Job *fetchLogTail(int host, const QString &label);
    // move finished runs' files to RUNS/archive on the host (never a run that is not DONE)
    Job *archiveRuns(int host, const QStringList &labels);
    QStringList sshArgs(const HostConfig &h, const QString &remote) const;

signals:
    void hostUpdated(int i);
    void pcUpdated();
    void pollFinished();
    void runEvent(const QString &title, const QString &message);

private:
    void pollHost(int i);
    void pollPc();
    void readPcStatus();
    void checkEvents(int i);
    void oneDone();

    struct Memo { QString state; QSet<QString> failed; };
    AppConfig cfg_;
    QString ssh_, git_;
    QVector<HostSnapshot> hosts_;
    QVector<bool> seeded_;
    QHash<QString, Memo> memo_;
    QVector<Worktree> worktrees_, wtPending_;
    QVector<PcJob> pcJobs_;
    QString pcError_, pcStatusNote_;
    QStringList pcErrPending_;
    int pending_ = 0, wtLeft_ = 0;
    bool pcBusy_ = false;
};
