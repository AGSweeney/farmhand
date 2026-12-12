#include "httpserver.h"
#include "farm.h"

#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkInterface>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace {
constexpr int kMaxRequest = 8 * 1024;   // request line + headers; anything longer gets 431
constexpr int kMaxConns = 16;           // open connections; more wait in the listen backlog
constexpr int kConnTimeoutMs = 10000;   // a connection that sends no full request in time is dropped
const char kCookie[] = "farmmonitor_t";

QJsonValue num(double v, double unknownBelow = 0)   // unknown figures become null
{
    return v < unknownBelow ? QJsonValue() : QJsonValue(v);
}

QJsonArray strings(const QStringList &l)
{
    QJsonArray a;
    for (const QString &s : l) a << s;
    return a;
}

QString iso(const QDateTime &t)
{
    return t.isValid() ? t.toUTC().toString(Qt::ISODate) : QString();
}

QHostAddress bindAddress(const QString &bind)
{
    if (bind.isEmpty() || bind == "0.0.0.0") return QHostAddress(QHostAddress::AnyIPv4);
    if (bind == "::") return QHostAddress(QHostAddress::Any);
    if (bind == "localhost") return QHostAddress(QHostAddress::LocalHost);
    return QHostAddress(bind);
}

QString hostPart(const QHostAddress &a)
{
    return a.protocol() == QAbstractSocket::IPv6Protocol ? "[" + a.toString() + "]" : a.toString();
}

// IPv4 addresses a phone on the LAN could use: real adapters first, then virtual ones (Hyper-V, WSL, VPN)
QStringList lanAddresses()
{
    QStringList real, virt;
    for (const QNetworkInterface &ni : QNetworkInterface::allInterfaces()) {
        const auto f = ni.flags();
        if (!(f & QNetworkInterface::IsUp) || !(f & QNetworkInterface::IsRunning) || (f & QNetworkInterface::IsLoopBack))
            continue;
        const QString n = ni.humanReadableName().toLower();
        const bool isVirtual = ni.type() == QNetworkInterface::Virtual || n.contains("vethernet") ||
                               n.contains("virtual") || n.contains("vmware") || n.contains("wsl") ||
                               n.contains("docker") || n.contains("vpn") || n.contains("tailscale");
        for (const QNetworkAddressEntry &e : ni.addressEntries()) {
            const QHostAddress a = e.ip();
            if (a.protocol() != QAbstractSocket::IPv4Protocol || a.isLoopback() || a.isLinkLocal()) continue;
            (isVirtual ? virt : real) << a.toString();
        }
    }
    return real + virt;
}
}   // namespace

StatusServer::StatusServer(Farm *farm, QObject *parent) : QObject(parent), farm_(farm)
{
    QFile f(":/status.html");
    if (f.open(QIODevice::ReadOnly)) page_ = f.readAll();
    server_.setMaxPendingConnections(kMaxConns);
    connect(&server_, &QTcpServer::newConnection, this, &StatusServer::onNewConnection);
}

QStringList StatusServer::urlsFor(const AppConfig &cfg)
{
    QStringList hosts;
    if (cfg.httpPort <= 0) return hosts;
    const QHostAddress b = bindAddress(cfg.httpBind);
    if (b == QHostAddress(QHostAddress::AnyIPv4) || b == QHostAddress(QHostAddress::Any)) {
        hosts = lanAddresses();
        hosts << "127.0.0.1";
    } else {
        hosts << hostPart(b);
    }
    const QString q = cfg.httpToken.isEmpty() ? QString()
                                              : "?t=" + QString::fromUtf8(QUrl::toPercentEncoding(cfg.httpToken));
    QStringList urls;
    for (const QString &h : hosts) urls << QString("http://%1:%2/%3").arg(h).arg(cfg.httpPort).arg(q);
    return urls;
}

QString StatusServer::describe(const AppConfig &cfg)
{
    if (cfg.httpPort <= 0) return "off (http_port 0)";
    if (bindAddress(cfg.httpBind).isNull()) return QString("off: http_bind \"%1\" is not an address").arg(cfg.httpBind);
    return QString("port %1 on %2%3: %4")
        .arg(cfg.httpPort)
        .arg(cfg.httpBind.isEmpty() ? QString("0.0.0.0") : cfg.httpBind)
        .arg(cfg.httpToken.isEmpty() ? QString() : QString(", token required"))
        .arg(urlsFor(cfg).join("  "));
}

QStringList StatusServer::urls() const
{
    return listening() ? urlsFor(farm_->config()) : QStringList();
}

bool StatusServer::start(QString *err)
{
    const AppConfig &c = farm_->config();
    if (c.httpPort <= 0) return true;
    if (c.httpPort > 65535) {
        if (err) *err = QString("http_port %1 is out of range").arg(c.httpPort);
        return false;
    }
    const QHostAddress a = bindAddress(c.httpBind);
    if (a.isNull()) {
        if (err) *err = QString("http_bind \"%1\" is not an address").arg(c.httpBind);
        return false;
    }
    if (page_.isEmpty()) {
        if (err) *err = "the status page resource is missing";
        return false;
    }
    if (!server_.listen(a, quint16(c.httpPort))) {
        if (err) *err = QString("cannot listen on %1:%2: %3").arg(c.httpBind).arg(c.httpPort).arg(server_.errorString());
        return false;
    }
    return true;
}

void StatusServer::setPcStats(const PcStats &s)
{
    pc_ = s;
    pcTime_ = QDateTime::currentDateTime();
}

void StatusServer::onNewConnection()
{
    while (server_.hasPendingConnections()) {
        QTcpSocket *s = server_.nextPendingConnection();
        if (!s) break;
        conns_.insert(s, Conn());
        connect(s, &QTcpSocket::readyRead, this, [this, s] { onReadyRead(s); });
        auto drop = [this, s] {
            if (conns_.remove(s)) {
                s->deleteLater();
                if (conns_.size() < kMaxConns) server_.resumeAccepting();
            }
        };
        connect(s, &QTcpSocket::disconnected, this, drop);
        connect(s, &QTcpSocket::errorOccurred, this, [s](QAbstractSocket::SocketError e) {
            if (e != QAbstractSocket::RemoteHostClosedError) s->abort();
        });
        QTimer::singleShot(kConnTimeoutMs, s, [s, drop] {   // slow or idle client
            s->abort();
            drop();
        });
        if (conns_.size() >= kMaxConns) server_.pauseAccepting();
    }
}

void StatusServer::onReadyRead(QTcpSocket *s)
{
    auto it = conns_.find(s);
    if (it == conns_.end()) return;
    QByteArray in = s->readAll();
    if (it->answered) return;   // a body or a second request: ignored, the connection is closing
    it->buf += in;
    int end = it->buf.indexOf("\r\n\r\n");
    if (end < 0) end = it->buf.indexOf("\n\n");
    if ((end < 0 && it->buf.size() > kMaxRequest) || end > kMaxRequest) {
        it->answered = true;
        reply(s, 431, "text/plain; charset=utf-8", "Request too large\n");
        return;
    }
    if (end < 0) return;   // partial request: wait for more
    it->answered = true;
    const QByteArray head = it->buf.left(end);
    it->buf.clear();
    handle(s, head);
}

void StatusServer::handle(QTcpSocket *s, const QByteArray &head)
{
    QList<QByteArray> lines = head.split('\n');
    for (QByteArray &l : lines) l = l.trimmed();
    const QList<QByteArray> req = lines.value(0).split(' ');
    if (req.size() != 3 || !req[2].startsWith("HTTP/1.") || !req[1].startsWith('/')) {
        reply(s, 400, "text/plain; charset=utf-8", "Bad request\n");
        return;
    }
    const bool headOnly = req[0] == "HEAD";
    if (req[0] != "GET" && !headOnly) {
        reply(s, 405, "text/plain; charset=utf-8", "Only GET (this page is read-only)\n", "Allow: GET, HEAD\r\n");
        return;
    }
    const int q = req[1].indexOf('?');
    const QByteArray path = q < 0 ? req[1] : req[1].left(q);
    const QString query = q < 0 ? QString() : QString::fromUtf8(req[1].mid(q + 1));

    QByteArray extra;
    const QString token = farm_->config().httpToken;
    if (!token.isEmpty()) {
        const QString given = QUrlQuery(query).queryItemValue("t", QUrl::FullyDecoded);
        QString cookie;
        for (const QByteArray &l : lines) {
            if (!l.toLower().startsWith("cookie:")) continue;
            for (const QByteArray &part : l.mid(7).split(';')) {
                const QByteArray p = part.trimmed();
                if (p.startsWith(QByteArray(kCookie) + '='))
                    cookie = QUrl::fromPercentEncoding(p.mid(int(sizeof(kCookie))));
            }
        }
        if (given != token && cookie != token) {
            reply(s, 403, "text/plain; charset=utf-8",
                  "Forbidden: this status page needs its token. Open it as /?t=TOKEN (see http_token in hosts.json).\n",
                  QByteArray(), headOnly);
            return;
        }
        if (given == token)   // remember it on this phone for a year
            extra = "Set-Cookie: " + QByteArray(kCookie) + "=" + QUrl::toPercentEncoding(token) +
                    "; Max-Age=31536000; Path=/; HttpOnly; SameSite=Strict\r\n";
    }

    if (path == "/" || path == "/index.html")
        reply(s, 200, "text/html; charset=utf-8", page_, extra, headOnly);
    else if (path == "/status.json")
        reply(s, 200, "application/json; charset=utf-8", statusJson(), extra, headOnly);
    else
        reply(s, 404, "text/plain; charset=utf-8", "Not found\n", QByteArray(), headOnly);
}

void StatusServer::reply(QTcpSocket *s, int code, const QByteArray &type, const QByteArray &body,
                         const QByteArray &extraHeaders, bool headOnly)
{
    static const QHash<int, QByteArray> reasons = {{200, "OK"}, {400, "Bad Request"}, {403, "Forbidden"},
                                                   {404, "Not Found"}, {405, "Method Not Allowed"},
                                                   {431, "Request Header Fields Too Large"}};
    QByteArray r = "HTTP/1.1 " + QByteArray::number(code) + " " + reasons.value(code, "Error") + "\r\n";
    r += "Content-Type: " + type + "\r\n";
    r += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    r += "Connection: close\r\n";
    r += "Cache-Control: no-store\r\n";
    r += "X-Content-Type-Options: nosniff\r\n";
    r += "Referrer-Policy: no-referrer\r\n";
    r += "X-Frame-Options: DENY\r\n";
    r += "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
         "connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";
    r += extraHeaders;
    r += "\r\n";
    if (!headOnly) r += body;
    s->write(r);
    s->disconnectFromHost();   // sends the rest, then closes; "disconnected" deletes the socket
}

QByteArray StatusServer::statusJson() const
{
    const AppConfig &c = farm_->config();
    const QDateTime now = QDateTime::currentDateTime();
    const QDateTime nowUtc = now.toUTC();
    QJsonObject o;
    o["generated"] = iso(now);
    o["interval_s"] = c.intervalS;
    o["recent_hours"] = c.recentHours;
    o["polling"] = farm_->busy();

    QJsonArray hosts;
    qint64 newest = -1;   // age of the most recent good poll of any host
    for (int i = 0; i < farm_->hostCount(); ++i) {
        const HostSnapshot &s = farm_->host(i);
        const HostConfig &hc = farm_->hostConfig(i);
        QJsonObject h;
        h["name"] = s.name;
        h["kind"] = hc.kind;
        h["optional"] = hc.optional;
        h["ok"] = s.ok;
        h["ever_ok"] = s.everOk;
        h["busy"] = s.busy;
        h["error"] = s.error;
        h["last_ok"] = iso(s.lastOk);
        const qint64 age = s.lastOk.isValid() ? s.lastOk.secsTo(now) : -1;
        h["age_s"] = age >= 0 ? QJsonValue(age) : QJsonValue();
        if (age >= 0 && (newest < 0 || age < newest)) newest = age;
        h["last_try"] = iso(s.lastTry);
        h["hostname"] = s.hostname;
        h["uptime_s"] = num(double(s.uptimeS));
        h["load"] = QJsonArray{num(s.load[0]), num(s.load[1]), num(s.load[2])};
        h["threads"] = num(s.threads, 1);
        h["mem_total_kb"] = num(double(s.memTotalKb), 1);
        h["mem_avail_kb"] = num(double(s.memAvailKb));
        h["temp_c"] = num(s.tempC, -273);
        if (s.benchSingle > 0) {
            QJsonObject b;
            b["single"] = s.benchSingle;
            b["multi"] = num(s.benchMulti);
            b["compiles_per_min"] = num(s.benchCpm, 0.0001);
            b["time"] = s.benchTime;
            h["bench"] = b;
        } else {
            h["bench"] = QJsonValue();
        }
        h["untracked"] = strings(s.untracked);
        QJsonArray runs;
        for (const RunInfo &r : s.runs) {
            QJsonObject j;
            j["label"] = r.label;
            j["state"] = r.state;
            j["color"] = stateColor(r.state);
            j["mode"] = r.mode;
            j["commit"] = r.commit;
            j["after"] = r.after;
            j["src"] = r.src;
            j["args"] = r.args;
            j["start"] = r.start;
            j["attempt"] = r.attempt;
            j["last_test"] = r.lastTest;
            j["jobs"] = num(r.jobs);
            j["nice"] = num(r.nice, -100);
            j["total"] = num(r.total);
            j["done"] = r.done;
            j["passed"] = r.passed;
            j["failed_count"] = r.failedCount;
            j["failed"] = strings(r.failed);
            j["elapsed_s"] = num(double(r.elapsedS));
            j["eta_s"] = num(double(r.etaS));
            // how long ago a finished run ended: the page hides those older than recent_hours
            QJsonValue ended;
            if (r.state.startsWith("DONE") && !r.start.isEmpty()) {
                const QDateTime st = QDateTime::fromString(r.start, Qt::ISODate);
                if (st.isValid()) ended = double(st.addSecs(qMax<qint64>(0, r.elapsedS)).secsTo(nowUtc));
            }
            j["ended_ago_s"] = ended;
            runs << j;
        }
        h["runs"] = runs;
        hosts << h;
    }
    o["hosts"] = hosts;
    o["newest_data_age_s"] = newest >= 0 ? QJsonValue(newest) : QJsonValue();

    QJsonObject pc;
    if (pc_.ok && pcTime_.isValid()) {
        QJsonObject r;
        r["cpu_percent"] = num(pc_.cpuPercent);
        r["threads"] = pc_.threads;
        r["clock_mhz"] = num(pc_.clockMHz);
        r["base_mhz"] = num(pc_.baseMHz);
        r["min_clock_ghz"] = num(c.pcMinClockGHz, 0.0001);
        r["mem_total_gb"] = num(pc_.memTotalGB);
        r["mem_avail_gb"] = num(pc_.memAvailGB);
        r["temp_c"] = num(pc_.tempC);
        r["uptime_s"] = num(double(pc_.uptimeS));
        r["sample_age_s"] = double(pcTime_.secsTo(now));
        pc["resources"] = r;
    } else {
        pc["resources"] = QJsonValue();
    }
    pc["show_worktrees"] = !c.pcRepos.isEmpty();
    pc["show_jobs"] = !c.pcStatusFile.isEmpty();
    pc["error"] = farm_->pcError();
    pc["jobs_note"] = farm_->pcStatusNote();
    QJsonArray jobs;
    for (const PcJob &j : farm_->pcJobs())
        jobs << QJsonObject{{"job", j.job}, {"state", j.state}, {"detail", j.detail}, {"updated", j.updated}};
    pc["jobs"] = jobs;
    QJsonArray wts;
    for (const Worktree &w : farm_->worktrees()) {
        QJsonObject j{{"repo", w.repo}, {"path", w.path}, {"branch", w.branch}, {"head", w.head}};
        j["changed"] = w.changed;   // -1 unknown, -2 missing
        wts << j;
    }
    pc["worktrees"] = wts;
    o["pc"] = pc;
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}
