#include "farm.h"
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTimeZone>

// ---------------------------------------------------------------- configuration

QJsonObject AppConfig::defaults()
{
    auto host = [](const QString &name, const QString &target, const QString &cmd, const QString &kind,
                   bool optional) {
        QJsonObject o;
        o["name"] = name;
        o["ssh"] = QJsonArray{target};
        o["command"] = cmd;
        o["kind"] = kind;
        o["optional"] = optional;
        o["timeout_s"] = 30;
        return o;
    };
    QJsonObject o;
    o["interval_s"] = 60;
    o["ssh_exe"] = "";
    o["recent_hours"] = 24;
    o["pc_min_clock_ghz"] = 0;
    o["pc_repos"] = QJsonArray();
    o["pc_status_file"] = "";
    o["http_port"] = 0;          // e.g. 8787 to serve the phone status page
    o["http_bind"] = "0.0.0.0";  // "127.0.0.1": this PC only
    o["http_token"] = "";
    o["hosts"] = QJsonArray{   // examples: edit them
        host("host1", "builder@192.0.2.10", "~/farm/bin/crun json", "crun", false),
        host("host2", "host2", "su builder -s /bin/sh -c '~/farm/bin/crun json'", "crun", false),
        host("spare", "192.0.2.12", "", "basic", true),
    };
    return o;
}

AppConfig AppConfig::load(const QString &path, QString *warning)
{
    QJsonObject o = defaults();
    QFile f(path);
    if (f.exists()) {
        if (f.open(QIODevice::ReadOnly)) {
            QJsonParseError pe;
            QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
            if (d.isObject()) {
                QJsonObject u = d.object();
                for (auto it = u.begin(); it != u.end(); ++it) o[it.key()] = it.value();
            } else if (warning) {
                *warning = QString("%1: %2 (using the default hosts)").arg(path, pe.errorString());
            }
        }
    } else if (f.open(QIODevice::WriteOnly)) {   // first start: write the defaults for editing
        f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    }
    AppConfig c;
    c.path = path;
    c.intervalS = qBound(15, o["interval_s"].toInt(60), 600);
    c.sshExe = o["ssh_exe"].toString();
    c.recentHours = o["recent_hours"].toInt(24);
    c.pcMinClockGHz = o["pc_min_clock_ghz"].toDouble(0);
    if (o["pc_repos"].isArray()) {
        for (const QJsonValue &v : o["pc_repos"].toArray())
            if (!v.toString().isEmpty()) c.pcRepos << v.toString();
    } else if (!o["pc_repos"].toString().isEmpty()) {
        c.pcRepos << o["pc_repos"].toString();
    }
    c.pcStatusFile = o["pc_status_file"].toString();
    c.httpPort = o["http_port"].toInt(0);
    c.httpBind = o["http_bind"].toString("0.0.0.0").trimmed();
    c.httpToken = o["http_token"].toString();
    for (const QJsonValue &v : o["hosts"].toArray()) {
        QJsonObject h = v.toObject();
        HostConfig hc;
        hc.name = h["name"].toString();
        if (h["ssh"].isArray()) {
            for (const QJsonValue &a : h["ssh"].toArray()) hc.ssh << a.toString();
        } else {
            hc.ssh = h["ssh"].toString().split(' ', Qt::SkipEmptyParts);
        }
        hc.kind = h["kind"].toString("crun");
        hc.command = h["command"].toString();
        if (hc.command.isEmpty() && hc.kind == "crun") hc.command = "~/farm/bin/crun json";
        // "os": "windows", or automatic: a command that runs a .exe
        const QString os = h["os"].toString();
        hc.windows = os.isEmpty() ? hc.command.contains(".exe", Qt::CaseInsensitive) : os.compare("windows", Qt::CaseInsensitive) == 0;
        hc.crun = hc.command.endsWith(" json") ? hc.command.chopped(5).trimmed() : hc.command;
        hc.optional = h["optional"].toBool(false);
        hc.timeoutS = qBound(5, h["timeout_s"].toInt(30), 300);
        if (!hc.name.isEmpty() && !hc.ssh.isEmpty()) c.hosts << hc;
    }
    return c;
}

bool AppConfig::saveInterval(int seconds, QString *err)
{
    intervalS = seconds;
    QJsonObject o;
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        QJsonDocument d = QJsonDocument::fromJson(f.readAll());
        if (d.isObject()) o = d.object();
        f.close();
    }
    if (o.isEmpty()) o = defaults();
    o["interval_s"] = seconds;
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (err) *err = f.errorString();
        return false;
    }
    f.write(QJsonDocument(o).toJson(QJsonDocument::Indented));
    return true;
}

// ---------------------------------------------------------------- parsing

static qint64 jInt(const QJsonValue &v, qint64 dflt = -1)
{
    return v.isDouble() ? qint64(v.toDouble()) : dflt;
}

bool parseCrunJson(const QByteArray &out, HostSnapshot &s, QString *err)
{
    // tolerate anything printed before the object (motd, warnings)
    int b = out.indexOf('{');
    QJsonParseError pe;
    QJsonDocument d = QJsonDocument::fromJson(b >= 0 ? out.mid(b) : out, &pe);
    if (!d.isObject()) {
        if (err) *err = "bad JSON: " + pe.errorString() + ": " + QString::fromUtf8(out.left(160)).simplified();
        return false;
    }
    QJsonObject o = d.object();
    s.hostname = o["host"].toString();
    s.time = o["time"].toString();
    s.runsDir = o["runs_dir"].toString();
    s.uptimeS = jInt(o["uptime_s"]);
    QJsonArray l = o["load"].toArray();
    for (int i = 0; i < 3; ++i) s.load[i] = i < l.size() && l[i].isDouble() ? l[i].toDouble() : -1;
    s.threads = int(jInt(o["cpu_threads"]));
    s.memTotalKb = jInt(o["mem_total_kb"]);
    s.memAvailKb = jInt(o["mem_available_kb"]);
    s.tempC = o["temp_c"].isDouble() ? o["temp_c"].toDouble() : -1000;
    const QJsonObject bj = o["bench"].toObject();   // crun bench, if it has been run
    s.benchSingle = bj["single"].toDouble(-1);
    s.benchMulti = bj["multi"].toDouble(-1);
    s.benchCpm = bj["compiles_per_min"].toDouble(-1);
    s.benchTime = bj["time"].toString();
    s.runs.clear();
    for (const QJsonValue &v : o["runs"].toArray()) {
        QJsonObject r = v.toObject();
        RunInfo ri;
        ri.label = r["label"].toString();
        ri.state = r["state"].toString().trimmed();
        ri.mode = r["mode"].toString();
        ri.commit = r["commit"].toString();
        ri.after = r["after"].toString();
        ri.src = r["src"].toString();
        ri.args = r["args"].toString();
        ri.start = r["start"].toString();
        ri.attempt = r["attempt"].toString();
        ri.lastTest = r["last_test"].toString();
        ri.jobs = int(jInt(r["jobs"]));
        ri.nice = int(jInt(r["nice"]));
        ri.total = int(jInt(r["tests_total"]));
        ri.done = int(jInt(r["tests_done"], 0));
        ri.passed = int(jInt(r["passed"], 0));
        ri.failedCount = int(jInt(r["failed_count"], 0));
        ri.elapsedS = jInt(r["elapsed_s"]);
        ri.etaS = jInt(r["eta_s"]);
        for (const QJsonValue &f : r["failed"].toArray()) ri.failed << f.toString();
        s.runs << ri;
    }
    s.untracked.clear();
    for (const QJsonValue &v : o["untracked"].toArray()) {
        QJsonObject u = v.toObject();
        s.untracked << QString("%1 (%2%)").arg(u["cmd"].toString()).arg(jInt(u["cpu"], 0));
    }
    return true;
}

// Output of: uname -n; date -u +%s; sysctl -n hw.ncpu hw.memsize vm.loadavg kern.boottime; vm_stat
bool parseBasic(const QByteArray &out, HostSnapshot &s, QString *err)
{
    QStringList lines = QString::fromUtf8(out).split('\n');
    for (QString &l : lines) l = l.trimmed();
    if (lines.size() < 6) {
        if (err) *err = "unexpected output: " + QString::fromUtf8(out.left(160)).simplified();
        return false;
    }
    s.hostname = lines[0];
    qint64 now = lines[1].toLongLong();
    s.time = QDateTime::fromSecsSinceEpoch(now, QTimeZone::UTC).toString(Qt::ISODate);
    s.threads = lines[2].toInt();
    s.memTotalKb = lines[3].toLongLong() / 1024;
    QStringList la = QString(lines[4]).remove('{').remove('}').split(' ', Qt::SkipEmptyParts);
    for (int i = 0; i < 3; ++i) s.load[i] = i < la.size() ? la[i].toDouble() : -1;
    QRegularExpressionMatch m = QRegularExpression(R"(sec = (\d+))").match(lines[5]);
    s.uptimeS = m.hasMatch() && now > 0 ? now - m.captured(1).toLongLong() : -1;
    qint64 page = 4096, avail = 0;
    bool any = false;
    for (const QString &l : lines) {
        QRegularExpressionMatch pm = QRegularExpression(R"(page size of (\d+) bytes)").match(l);
        if (pm.hasMatch()) page = pm.captured(1).toLongLong();
        QRegularExpressionMatch vm = QRegularExpression(R"(^Pages (free|inactive|speculative):\s+(\d+))").match(l);
        if (vm.hasMatch()) { avail += vm.captured(2).toLongLong(); any = true; }
    }
    s.memAvailKb = any ? avail * page / 1024 : -1;
    s.tempC = -1000;
    s.runsDir.clear();
    s.runs.clear();
    return true;
}

QString shortCommit(const QString &commit)
{
    const QString dirty = "+dirty";
    if (commit.endsWith(dirty)) return commit.left(qMin(12, int(commit.size() - dirty.size()))) + dirty;
    return commit.left(12);
}

QString fmtDuration(qint64 s)
{
    if (s < 0) return QString();
    if (s < 60) return QString("%1s").arg(s);
    if (s < 3600) return QString("%1m").arg(s / 60);
    if (s < 86400) return QString("%1h %2m").arg(s / 3600).arg(s % 3600 / 60);
    return QString("%1d %2h").arg(s / 86400).arg(s % 86400 / 3600);
}

QString stateColor(const QString &st)
{
    if (st == "RUNNING") return "#4a9eff";
    if (st == "DONE PASSED") return "#4caf50";
    if (st.startsWith("DONE FAILED")) return "#ef5350";
    if (st == "QUEUED" || st == "PREEMPTED") return "#e0a030";
    return "#9e9e9e";   // DONE STOPPED, DIED, unknown
}

// ---------------------------------------------------------------- Job

Job::Job(QObject *parent) : QObject(parent)
{
    timer_.setSingleShot(true);
}

Job *Job::run(const QString &program, const QStringList &args, int timeoutMs, QObject *parent,
              const QString &workDir)
{
    Job *j = new Job(parent);
    connect(&j->timer_, &QTimer::timeout, j, [j, timeoutMs] {
        j->proc_.kill();
        j->finish(false, QString("timed out after %1 s").arg(timeoutMs / 1000));
    });
    connect(&j->proc_, &QProcess::errorOccurred, j, [j](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) j->finish(false, "cannot start " + j->proc_.program() + ": " + j->proc_.errorString());
    });
    connect(&j->proc_, &QProcess::finished, j, [j](int code, QProcess::ExitStatus st) {
        QString err = QString::fromLocal8Bit(j->proc_.readAllStandardError()).trimmed();
        bool ok = st == QProcess::NormalExit && code == 0;
        if (!ok && err.isEmpty()) err = st == QProcess::NormalExit ? QString("exit code %1").arg(code) : "crashed";
        j->finish(ok, err);
    });
    if (!workDir.isEmpty()) j->proc_.setWorkingDirectory(workDir);
    j->proc_.setProgram(program);
    j->proc_.setArguments(args);
    j->proc_.setStandardInputFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
    // ssh and git are console programs: without this each poll flashes a console window.
    j->proc_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
        a->flags |= CREATE_NO_WINDOW;
    });
#endif
    j->timer_.start(timeoutMs);
    j->proc_.start();
    return j;
}

void Job::finish(bool ok, const QString &err)
{
    if (finished_) return;
    finished_ = true;
    timer_.stop();
    QByteArray out = proc_.readAllStandardOutput();
    // keep only the last few stderr lines (ssh can be chatty)
    QStringList el = err.split('\n', Qt::SkipEmptyParts);
    while (el.size() > 3) el.removeFirst();
    emit done(ok, out, el.join(" | "));
    if (proc_.state() != QProcess::NotRunning) {
        proc_.kill();
        // the process object must outlive the child; delete once it has really ended
        connect(&proc_, &QProcess::finished, this, &QObject::deleteLater);
        QTimer::singleShot(5000, this, &QObject::deleteLater);
    } else {
        deleteLater();
    }
}

// ---------------------------------------------------------------- Farm

static QString findSsh(const QString &configured)
{
    if (!configured.isEmpty()) return configured;
    const QStringList c = {"C:/Windows/System32/OpenSSH/ssh.exe", "C:/Program Files/Git/usr/bin/ssh.exe"};
    for (const QString &p : c)
        if (QFileInfo::exists(p)) return p;
    QString p = QStandardPaths::findExecutable("ssh");
    return p.isEmpty() ? QString("ssh") : p;
}

static QString findGit()
{
    QString p = QStandardPaths::findExecutable("git");
    if (!p.isEmpty()) return p;
    if (QFileInfo::exists("C:/Program Files/Git/cmd/git.exe")) return "C:/Program Files/Git/cmd/git.exe";
    return "git";
}

Farm::Farm(const AppConfig &cfg, QObject *parent) : QObject(parent), cfg_(cfg)
{
    ssh_ = findSsh(cfg_.sshExe);
    git_ = findGit();
    for (const HostConfig &h : cfg_.hosts) {
        HostSnapshot s;
        s.name = h.name;
        hosts_ << s;
        seeded_ << false;
    }
}

QStringList Farm::sshArgs(const HostConfig &h, const QString &remote) const
{
    QStringList a = {"-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-o", "ServerAliveInterval=5",
                     "-o", "ServerAliveCountMax=2"};
    a << h.ssh << remote;
    return a;
}

void Farm::pollAll()
{
    for (int i = 0; i < hosts_.size(); ++i) pollHost(i);
    pollPc();
    if (pending_ == 0) emit pollFinished();   // nothing to wait for (no hosts, no repositories)
}

void Farm::oneDone()
{
    if (--pending_ == 0) emit pollFinished();
}

void Farm::pollHost(int i)
{
    if (hosts_[i].busy) return;   // the previous poll of this host is still out
    const HostConfig &h = cfg_.hosts[i];
    hosts_[i].busy = true;
    hosts_[i].lastTry = QDateTime::currentDateTime();
    ++pending_;
    QString remote = h.kind == "basic"
        ? QString("uname -n; date -u +%s; sysctl -n hw.ncpu hw.memsize vm.loadavg kern.boottime; vm_stat")
        : h.command;
    Job *j = Job::run(ssh_, sshArgs(h, remote), h.timeoutS * 1000, this);
    emit hostUpdated(i);
    connect(j, &Job::done, this, [this, i](bool ok, const QByteArray &out, const QString &err) {
        HostSnapshot &s = hosts_[i];
        s.busy = false;
        QString perr;
        HostSnapshot parsed = s;
        bool good = ok && (cfg_.hosts[i].kind == "basic" ? parseBasic(out, parsed, &perr)
                                                         : parseCrunJson(out, parsed, &perr));
        if (good) {
            s = parsed;
            s.ok = true;
            s.everOk = true;
            s.error.clear();
            s.lastOk = QDateTime::currentDateTime();
            checkEvents(i);
        } else {
            s.ok = false;
            s.error = !ok ? (err.isEmpty() ? QString("ssh failed") : err) : perr;
        }
        emit hostUpdated(i);
        oneDone();
    });
}

void Farm::checkEvents(int i)
{
    const HostSnapshot &s = hosts_[i];
    for (const RunInfo &r : s.runs) {
        QString key = s.name + "/" + r.label;
        QSet<QString> failed(r.failed.begin(), r.failed.end());
        auto it = memo_.find(key);
        if (seeded_[i]) {
            if (it != memo_.end()) {
                if (r.state != it->state && (r.state.startsWith("DONE") || r.state == "DIED")) {
                    QString msg = QString("%1 on %2: %3/%4 tests, %5 failed")
                                      .arg(r.label, s.name).arg(r.done).arg(r.total < 0 ? 0 : r.total).arg(r.failedCount);
                    emit runEvent(QString("%1 %2").arg(r.label, r.state), msg);
                }
                QSet<QString> fresh = failed - it->failed;
                if (!fresh.isEmpty() && r.state != "QUEUED") {
                    QStringList n(fresh.begin(), fresh.end());
                    n.sort();
                    emit runEvent(QString("%1: new failed test%2").arg(r.label, n.size() > 1 ? "s" : ""),
                                  QString("%1 on %2: %3").arg(r.label, s.name, n.join(", ")));
                }
            } else if (r.state.startsWith("DONE")) {   // started and finished between two polls
                emit runEvent(QString("%1 %2").arg(r.label, r.state),
                              QString("%1 on %2: %3 failed").arg(r.label, s.name).arg(r.failedCount));
            }
        }
        memo_[key] = Memo{r.state, failed};
    }
    seeded_[i] = true;
}

Job *Farm::fetchLogTail(int i, const QString &label)
{
    const HostSnapshot &s = hosts_[i];
    static const QRegularExpression okLabel("^[A-Za-z0-9_.-]+$");
    if (s.runsDir.isEmpty() || s.runsDir.contains('\'') || !okLabel.match(label).hasMatch()) return nullptr;
    if (cfg_.hosts[i].windows)   // crun.exe prints the same as the shell command below
        return Job::run(ssh_, sshArgs(cfg_.hosts[i], cfg_.hosts[i].crun + " tail " + label + " 200"), 60000, this);
    QString f = s.runsDir + "/" + label;
    QString remote = QString("f='%1'; echo \"======== $f.status\"; cat \"$f.status\" 2>/dev/null; "
                             "echo; echo \"======== $f.log (last 200 lines)\"; "
                             "if [ -r \"$f.log\" ]; then tail -n 200 \"$f.log\"; else echo '(no test log yet)'; fi").arg(f);
    return Job::run(ssh_, sshArgs(cfg_.hosts[i], remote), 60000, this);
}

Job *Farm::archiveRuns(int i, const QStringList &labels)
{
    const HostSnapshot &s = hosts_[i];
    static const QRegularExpression okLabel("^[A-Za-z0-9_.-]+$");
    if (s.runsDir.isEmpty() || s.runsDir.contains('\'') || labels.isEmpty()) return nullptr;
    for (const QString &l : labels)
        if (!okLabel.match(l).hasMatch()) return nullptr;
    if (cfg_.hosts[i].windows)   // crun.exe archive: the same as the shell command below
        return Job::run(ssh_, sshArgs(cfg_.hosts[i], cfg_.hosts[i].crun + " archive " + labels.join(' ')), 60000, this);
    QString remote = QString("d='%1'; mkdir -p \"$d/archive\" || exit 1; n=0; for l in %2; do "
                             "tail -n 1 \"$d/$l.status\" 2>/dev/null | grep -q '^DONE' || continue; "
                             "for e in all args build.log build_cmd fin log meta pid status test_cmd; do "
                             "[ -e \"$d/$l.$e\" ] && mv -f \"$d/$l.$e\" \"$d/archive/\"; done; n=$((n+1)); done; "
                             "echo \"archived $n\"").arg(s.runsDir, labels.join(' '));
    return Job::run(ssh_, sshArgs(cfg_.hosts[i], remote), 60000, this);
}

// ---------------------------------------------------------------- PC section

void Farm::readPcStatus()
{
    pcJobs_.clear();
    pcStatusNote_.clear();
    if (cfg_.pcStatusFile.isEmpty()) return;
    QFile f(cfg_.pcStatusFile);
    if (!f.exists()) {
        pcStatusNote_ = "no status file yet (" + QDir::toNativeSeparators(cfg_.pcStatusFile) + ")";
        return;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        pcStatusNote_ = f.errorString();
        return;
    }
    QJsonParseError pe;
    QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    QJsonArray a;
    if (d.isArray()) a = d.array();
    else if (d.isObject() && d.object()["jobs"].isArray()) a = d.object()["jobs"].toArray();
    else {
        pcStatusNote_ = "pc-status.json: " + (d.isNull() ? pe.errorString() : QString("expected an array"));
        return;
    }
    auto str = [](const QJsonValue &v) {
        if (v.isString()) return v.toString();
        if (v.isDouble()) return QString::number(v.toDouble());
        if (v.isBool()) return QString(v.toBool() ? "true" : "false");
        if (v.isNull() || v.isUndefined()) return QString();
        QJsonDocument d2 = v.isObject() ? QJsonDocument(v.toObject()) : QJsonDocument(v.toArray());
        return QString::fromUtf8(d2.toJson(QJsonDocument::Compact));
    };
    for (const QJsonValue &v : a) {
        QJsonObject o = v.toObject();
        pcJobs_ << PcJob{str(o["job"]), str(o["state"]), str(o["detail"]), str(o["updated"])};
    }
    pcStatusNote_ = QString("%1, modified %2").arg(QDir::toNativeSeparators(cfg_.pcStatusFile),
                                                    QFileInfo(f).lastModified().toString("yyyy-MM-dd HH:mm:ss"));
}

void Farm::pollPc()
{
    readPcStatus();
    if (pcBusy_ || cfg_.pcRepos.isEmpty()) {
        emit pcUpdated();
        return;
    }
    pcBusy_ = true;
    ++pending_;
    wtPending_.clear();
    pcErrPending_.clear();
    wtLeft_ = cfg_.pcRepos.size();   // outstanding git calls; the poll ends when it reaches 0
    auto oneGitDone = [this] {
        if (--wtLeft_ > 0) return;
        worktrees_ = wtPending_;
        pcError_ = pcErrPending_.join("; ");
        pcBusy_ = false;
        emit pcUpdated();
        oneDone();
    };
    for (const QString &repo : cfg_.pcRepos) {
        Job *j = Job::run(git_, {"-C", repo, "worktree", "list", "--porcelain"}, 20000, this);
        connect(j, &Job::done, this, [this, repo, oneGitDone](bool ok, const QByteArray &out, const QString &err) {
            if (!ok) {
                pcErrPending_ << "git worktree list " + repo + ": " + err;
                Worktree w;
                w.repo = repo;
                w.path = repo;
                w.changed = -1;
                wtPending_ << w;
                oneGitDone();
                return;
            }
            Worktree w;
            bool prunable = false;
            QVector<int> added;
            auto flush = [&] {
                if (!w.path.isEmpty()) {
                    w.repo = repo;
                    if (prunable) w.changed = -2;
                    added << wtPending_.size();
                    wtPending_ << w;
                }
                w = Worktree();
                prunable = false;
            };
            for (const QString &l : QString::fromUtf8(out).split('\n')) {
                QString t = l.trimmed();
                if (t.isEmpty()) flush();
                else if (t.startsWith("worktree ")) { flush(); w.path = t.mid(9); }
                else if (t.startsWith("HEAD ")) w.head = t.mid(5, 9);
                else if (t.startsWith("branch ")) w.branch = t.mid(7).replace("refs/heads/", "");
                else if (t == "detached") w.branch = "(detached)";
                else if (t.startsWith("prunable")) prunable = true;
            }
            flush();
            for (int k : added) {
                if (wtPending_[k].changed == -2 || !QFileInfo::exists(wtPending_[k].path)) {
                    wtPending_[k].changed = -2;
                    continue;
                }
                ++wtLeft_;
                Job *s = Job::run(git_, {"-C", wtPending_[k].path, "status", "--porcelain"}, 30000, this);
                connect(s, &Job::done, this, [this, k, oneGitDone](bool ok2, const QByteArray &o2, const QString &) {
                    if (k < wtPending_.size()) wtPending_[k].changed = ok2 ? int(o2.count('\n')) : -1;
                    oneGitDone();
                });
            }
            oneGitDone();
        });
    }
}
