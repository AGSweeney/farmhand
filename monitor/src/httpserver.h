// A small read-only HTTP status page for a phone on the local network: GET / (the page) and
// GET /status.json (the current state). QTcpServer on the GUI thread, no actions, no request bodies.
#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTcpServer>

#include "pcstats.h"

class Farm;
struct AppConfig;
class QTcpSocket;

class StatusServer : public QObject {
    Q_OBJECT
public:
    explicit StatusServer(Farm *farm, QObject *parent = nullptr);
    bool start(QString *err);           // listens if http_port > 0; false + err if it cannot
    bool listening() const { return server_.isListening(); }
    QStringList urls() const;           // where to point a browser (LAN addresses first)
    void setPcStats(const PcStats &s);  // the PC card's latest sample
    QByteArray statusJson() const;

    // the URLs a configuration would serve (for --once and the status bar), with the token if set
    static QStringList urlsFor(const AppConfig &cfg);
    static QString describe(const AppConfig &cfg);   // one line: "off" or the URLs

private:
    struct Conn {
        QByteArray buf;
        bool answered = false;
    };
    void onNewConnection();
    void onReadyRead(QTcpSocket *s);
    void handle(QTcpSocket *s, const QByteArray &head);
    void reply(QTcpSocket *s, int code, const QByteArray &type, const QByteArray &body,
               const QByteArray &extraHeaders = QByteArray(), bool headOnly = false);

    Farm *farm_;
    QTcpServer server_;
    QHash<QTcpSocket *, Conn> conns_;
    PcStats pc_;
    QDateTime pcTime_;
    QByteArray page_;
};
