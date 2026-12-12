#pragma once

#include <QMainWindow>
#include <QSystemTrayIcon>

#include "farm.h"

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTextBrowser;
class QTimer;
class QToolButton;
class HostCard;
class StatusServer;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(Farm *farm, const QString &configWarning, QWidget *parent = nullptr);

protected:
    void changeEvent(QEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *e) override;

private:
    void refresh();
    void clearRunSelection();
    QWidget *detailsPane_ = nullptr;
    void onHostUpdated(int i);
    void onPcUpdated();
    void onRunEvent(const QString &title, const QString &message);
    void selectRun(int host, const QString &label);
    void showDetails();
    void fetchLog();
    void purgeRuns();
    void updateTray();
    void tick();
    void showFromTray();

    Farm *farm_;
    QVector<HostCard *> cards_;
    QTimer *pollTimer_, *tickTimer_;
    QSpinBox *interval_;
    QCheckBox *allRuns_;
    QLabel *next_;
    QTableWidget *wtTable_, *jobTable_;
    QLabel *pcNote_;
    QLabel *detTitle_;
    QTextBrowser *detInfo_;
    QPushButton *logBtn_;
    QPlainTextEdit *log_;
    QSystemTrayIcon *tray_ = nullptr;
    StatusServer *http_ = nullptr;
    int selHost_ = -1;
    QString selLabel_;
    bool quitting_ = false, trayHintShown_ = false;
    QString lastTrayColor_;
};
