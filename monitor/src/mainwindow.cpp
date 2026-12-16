#include "mainwindow.h"
#include "httpserver.h"
#include "pcstats.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QSettings>
#include <QSplitter>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QToolBar>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <functional>

static QIcon dotIcon(const QString &color)
{
    QPixmap pm(64, 64);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor("#202020"), 4));
    p.setBrush(QColor(color));
    p.drawEllipse(6, 6, 52, 52);
    p.setPen(QPen(Qt::white, 6, Qt::SolidLine, Qt::RoundCap));
    p.drawLine(20, 40, 28, 28);   // a small "pulse" mark
    p.drawLine(28, 28, 36, 38);
    p.drawLine(36, 38, 44, 22);
    return QIcon(pm);
}

static QString esc(const QString &s) { return s.toHtmlEscaped(); }

enum { RoleDone = Qt::UserRole + 1, RoleTotal, RoleColor, RoleLabel };

// Column 2: a progress bar drawn from RoleDone / RoleTotal.
class ProgressDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &ix) const override
    {
        int total = ix.data(RoleTotal).toInt(), done = ix.data(RoleDone).toInt();
        QStyleOptionProgressBar pb;
        pb.rect = o.rect.adjusted(2, 3, -2, -3);
        pb.minimum = 0;
        pb.maximum = total > 0 ? total : 1;
        pb.progress = total > 0 ? qMin(done, total) : 0;
        pb.text = total > 0 ? QString("%1 / %2").arg(done).arg(total) : (done ? QString::number(done) : QString("-"));
        pb.textVisible = true;
        pb.textAlignment = Qt::AlignCenter;
        pb.state = QStyle::State_Enabled | QStyle::State_Horizontal;
        pb.palette = o.palette;
        pb.palette.setColor(QPalette::Highlight, QColor(ix.data(RoleColor).toString()));
        if (o.state & QStyle::State_Selected) p->fillRect(o.rect, o.palette.highlight());
        QWidget *w = const_cast<QWidget *>(o.widget);
        (w ? w->style() : QApplication::style())->drawControl(QStyle::CE_ProgressBar, &pb, p, w);
    }
    QSize sizeHint(const QStyleOptionViewItem &o, const QModelIndex &ix) const override
    {
        QSize s = QStyledItemDelegate::sizeHint(o, ix);
        return QSize(qMax(s.width(), 120), qMax(s.height(), 22));
    }
};

// ---------------------------------------------------------------- one card per host

class HostCard : public QFrame {
public:
    HostCard(Farm *farm, int idx, std::function<void(int, const QString &)> onRun) : farm_(farm), idx_(idx)
    {
        setFrameShape(QFrame::StyledPanel);
        setObjectName("hostCard");
        setStyleSheet("#hostCard { border: 1px solid #3a3a3a; border-radius: 6px; }");
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(10, 8, 10, 8);
        auto *top = new QHBoxLayout;
        name_ = new QLabel(farm->hostConfig(idx).name);
        QFont f = name_->font();
        f.setPointSizeF(f.pointSizeF() * 1.35);
        f.setBold(true);
        name_->setFont(f);
        status_ = new QLabel;
        status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        meta_ = new QLabel;
        meta_->setStyleSheet("color: #9a9a9a;");
        top->addWidget(name_);
        top->addSpacing(12);
        top->addWidget(status_, 1);
        top->addWidget(meta_);
        v->addLayout(top);

        auto *m = new QHBoxLayout;
        load_ = new QProgressBar;
        mem_ = new QProgressBar;
        for (QProgressBar *b : {load_, mem_}) {
            b->setTextVisible(true);
            b->setFixedHeight(18);
            b->setMinimumWidth(180);
        }
        temp_ = new QLabel;
        m->addWidget(new QLabel("Load"));
        m->addWidget(load_, 2);
        m->addSpacing(10);
        m->addWidget(new QLabel("Memory"));
        m->addWidget(mem_, 2);
        m->addSpacing(10);
        m->addWidget(temp_);
        m->addStretch(1);
        v->addLayout(m);

        tree_ = new QTreeWidget;
        tree_->setColumnCount(8);
        tree_->setHeaderLabels({"Run", "State", "Tests with a result", "Failed", "Elapsed", "Left (est.)",
                                "Commit / source", "Test args"});
        tree_->setRootIsDecorated(false);
        tree_->setUniformRowHeights(true);
        tree_->setAlternatingRowColors(true);
        tree_->setItemDelegateForColumn(2, new ProgressDelegate(tree_));
        tree_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        tree_->header()->setStretchLastSection(true);
        int widths[] = {130, 110, 150, 220, 70, 80, 220};
        for (int c = 0; c < 7; ++c) tree_->setColumnWidth(c, widths[c]);
        QObject::connect(tree_, &QTreeWidget::itemSelectionChanged, tree_, [this, onRun] {
            if (filling_) return;
            QList<QTreeWidgetItem *> s = tree_->selectedItems();
            if (!s.isEmpty()) onRun(idx_, s.first()->data(0, RoleLabel).toString());
        });
        v->addWidget(tree_);
        empty_ = new QLabel;
        empty_->setStyleSheet("color: #8a8a8a;");
        v->addWidget(empty_);
    }

    void clearSelection()
    {
        filling_ = true;
        tree_->clearSelection();
        filling_ = false;
    }

    void update(bool showAll, int recentHours, const QString &selected)
    {
        const HostSnapshot &s = farm_->host(idx_);
        const HostConfig &hc = farm_->hostConfig(idx_);
        QString when = s.lastOk.isValid() ? s.lastOk.toString("HH:mm:ss") : QString("never");
        if (s.ok) {
            status_->setText(QString("<span style='color:#4caf50'>&#9679; reachable</span> &nbsp; updated %1%2")
                                 .arg(when, s.busy ? " &nbsp;(polling...)" : ""));
        } else if (s.lastTry.isValid() && !s.busy) {
            QString col = hc.optional ? "#9e9e9e" : "#ef5350";
            status_->setText(QString("<span style='color:%1'>&#9679; %2</span> &nbsp; last data %3 &nbsp; "
                                     "<span style='color:#c08080'>%4</span>")
                                 .arg(col, hc.optional ? "not answering (optional)" : "UNREACHABLE", when,
                                      esc(s.error.left(200))));
        } else {
            status_->setText("<span style='color:#9e9e9e'>&#9679; polling...</span>");
        }
        status_->setToolTip(s.error);
        QStringList meta;
        if (!s.hostname.isEmpty()) meta << s.hostname;
        if (s.uptimeS >= 0) meta << "up " + fmtDuration(s.uptimeS);
        if (s.benchSingle > 0) {   // crun bench: higher is faster
            QString b = QString("bench: 1-core %1, all-core %2").arg(s.benchSingle, 0, 'f', 0).arg(s.benchMulti, 0, 'f', 0);
            if (s.benchCpm > 0) b += QString(", %1 compiles/min").arg(s.benchCpm, 0, 'f', 0);
            meta << b + " (" + s.benchTime.left(10) + ")";
        }
        meta_->setText(meta.join("  |  "));

        if (s.threads > 0 && s.load[0] >= 0) {
            load_->setRange(0, s.threads * 100);
            load_->setValue(qMin(int(s.load[0] * 100), s.threads * 100));
            load_->setFormat(QString("%1 / %2 threads   (5m %3, 15m %4)")
                                 .arg(s.load[0], 0, 'f', 2).arg(s.threads)
                                 .arg(s.load[1], 0, 'f', 1).arg(s.load[2], 0, 'f', 1));
        } else {
            load_->setRange(0, 1);
            load_->setValue(0);
            load_->setFormat("-");
        }
        if (s.memTotalKb > 0) {
            qint64 used = s.memAvailKb >= 0 ? s.memTotalKb - s.memAvailKb : -1;
            mem_->setRange(0, 1000);
            mem_->setValue(used >= 0 ? int(used * 1000 / s.memTotalKb) : 0);
            mem_->setFormat(used >= 0 ? QString("%1 / %2 GB used").arg(used / 1048576.0, 0, 'f', 1)
                                                .arg(s.memTotalKb / 1048576.0, 0, 'f', 1)
                                      : QString("%1 GB").arg(s.memTotalKb / 1048576.0, 0, 'f', 1));
        } else {
            mem_->setRange(0, 1);
            mem_->setValue(0);
            mem_->setFormat("-");
        }
        if (s.tempC > -273) {
            QString c = s.tempC >= 85 ? "#ef5350" : s.tempC >= 70 ? "#e0a030" : "#c8c8c8";
            temp_->setText(QString("CPU <b style='color:%1'>%2 &deg;C</b>").arg(c).arg(s.tempC, 0, 'f', 1));
        } else {
            temp_->setText("CPU temp -");
        }

        filling_ = true;
        tree_->clear();
        QDateTime now = QDateTime::currentDateTimeUtc();
        int hidden = 0;
        for (const RunInfo &r : s.runs) {
            if (!showAll && r.state.startsWith("DONE") && !r.start.isEmpty()) {
                QDateTime st = QDateTime::fromString(r.start, Qt::ISODate);
                QDateTime end = st.addSecs(qMax<qint64>(0, r.elapsedS));
                if (st.isValid() && end.secsTo(now) > qint64(recentHours) * 3600) {
                    ++hidden;
                    continue;
                }
            }
            auto *it = new QTreeWidgetItem(tree_);
            QString col = stateColor(r.state);
            it->setData(0, RoleLabel, r.label);
            it->setText(0, r.label);
            it->setText(1, r.state);
            it->setToolTip(1, r.state);
            it->setForeground(1, QColor(col));
            QFont bf = it->font(1);
            bf.setBold(true);
            it->setFont(1, bf);
            it->setData(2, RoleDone, r.done);
            it->setData(2, RoleTotal, r.total);
            it->setData(2, RoleColor, col);
            if (r.failedCount > 0) {
                it->setText(3, QString("%1: %2").arg(r.failedCount).arg(r.failed.join(", ")));
                it->setForeground(3, QColor("#ef5350"));
                it->setToolTip(3, r.failed.join("\n"));
            } else {
                it->setText(3, r.state == "QUEUED" ? QString() : QString("0"));
            }
            it->setText(4, fmtDuration(r.elapsedS));
            it->setText(5, r.state == "RUNNING" ? (r.etaS >= 0 ? "~" + fmtDuration(r.etaS) : QString("?")) : QString());
            it->setText(6, r.commit.isEmpty() ? r.src : shortCommit(r.commit));
            it->setToolTip(6, r.commit.isEmpty() ? r.src : r.commit + "\n" + r.src);
            if (r.state == "QUEUED" && !r.after.isEmpty()) it->setText(5, "after " + r.after);
            it->setText(7, r.args);
            it->setToolTip(0, r.lastTest.isEmpty() ? r.label : "last: " + r.lastTest);
            if (r.label == selected) it->setSelected(true);
        }
        filling_ = false;
        int rows = tree_->topLevelItemCount();
        if (rows > 0) {
            int rh = tree_->sizeHintForRow(0);
            if (rh <= 0) rh = 24;
            int sb = tree_->horizontalScrollBar()->sizeHint().height();
            tree_->setFixedHeight(tree_->header()->sizeHint().height() + rows * rh + 2 * tree_->frameWidth() + sb + 2);
        }
        tree_->setVisible(rows > 0);
        QString e;
        if (hc.kind == "basic") e = "load and uptime only (no crun on this host)";
        else if (rows == 0 && s.everOk) e = "no runs";
        if (hidden > 0) e += QString(e.isEmpty() ? "" : "; ") + QString("%1 older finished run%2 hidden (tick All runs)")
                                                                      .arg(hidden).arg(hidden > 1 ? "s" : "");
        empty_->setTextFormat(Qt::RichText);
        e = e.toHtmlEscaped();
        if (!s.untracked.isEmpty())   // work started outside crun (crun json "untracked")
            e += QString(e.isEmpty() ? "" : "<br>") + "<span style='color:#e0a030'>Busy outside any run: <b>" +
                 s.untracked.join(", ").toHtmlEscaped() + "</b></span>";
        empty_->setText(e);
        empty_->setVisible(!e.isEmpty());
    }

private:
    Farm *farm_;
    int idx_;
    bool filling_ = false;
    QLabel *name_, *status_, *meta_, *temp_, *empty_;
    QProgressBar *load_, *mem_;
    QTreeWidget *tree_;
};

// ---------------------------------------------------------------- main window

MainWindow::MainWindow(Farm *farm, const QString &configWarning, QWidget *parent)
    : QMainWindow(parent), farm_(farm)
{
    setWindowTitle("Farm Monitor");
    setWindowIcon(dotIcon("#4a9eff"));
    resize(1500, 950);

    QToolBar *tb = addToolBar("Main");
    tb->setMovable(false);
    QAction *refresh = tb->addAction("Refresh");
    refresh->setShortcut(QKeySequence::Refresh);
    connect(refresh, &QAction::triggered, this, &MainWindow::refresh);
    tb->addSeparator();
    tb->addWidget(new QLabel(" Poll every "));
    interval_ = new QSpinBox;
    interval_->setRange(15, 600);
    interval_->setSingleStep(15);
    interval_->setSuffix(" s");
    interval_->setValue(farm_->config().intervalS);
    tb->addWidget(interval_);
    tb->addSeparator();
    allRuns_ = new QCheckBox("All runs");
    allRuns_->setToolTip(QString("Also show finished runs older than %1 h").arg(farm_->config().recentHours));
    tb->addWidget(allRuns_);
    QAction *purge = tb->addAction("Purge...");
    purge->setToolTip("Archive finished runs on the hosts (moved to runs/archive, not deleted)");
    connect(purge, &QAction::triggered, this, &MainWindow::purgeRuns);
    tb->addSeparator();
    next_ = new QLabel;
    tb->addWidget(next_);
    auto *spacer = new QWidget;
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    tb->addWidget(spacer);
    auto *cfgLabel = new QLabel(QString("config: %1 &nbsp; ssh: %2 ")
                                    .arg(esc(QDir::toNativeSeparators(farm_->config().path)),
                                         esc(QDir::toNativeSeparators(farm_->sshExe()))));
    cfgLabel->setTextFormat(Qt::RichText);
    cfgLabel->setStyleSheet("color: #8a8a8a;");
    tb->addWidget(cfgLabel);

    // left: host cards and the PC section
    auto *left = new QWidget;
    auto *lv = new QVBoxLayout(left);
    lv->setSpacing(10);
    if (!configWarning.isEmpty()) {
        auto *w = new QLabel(esc(configWarning));
        w->setStyleSheet("color: #ef5350;");
        w->setWordWrap(true);
        lv->addWidget(w);
    }
    for (int i = 0; i < farm_->hostCount(); ++i) {
        auto *c = new HostCard(farm_, i, [this](int h, const QString &l) { selectRun(h, l); });
        cards_ << c;
        lv->addWidget(c);
    }

    auto *pc = new QFrame;
    pc->setObjectName("hostCard");
    pc->setStyleSheet("#hostCard { border: 1px solid #3a3a3a; border-radius: 6px; }");
    auto *pv = new QVBoxLayout(pc);
    auto *pcTitle = new QLabel("PC");
    QFont f = pcTitle->font();
    f.setPointSizeF(f.pointSizeF() * 1.35);
    f.setBold(true);
    pcTitle->setFont(f);
    pv->addWidget(pcTitle);
    // this PC's resources, sampled every 2 s
    auto *pcRes = new QLabel("sampling...");
    pcRes->setTextFormat(Qt::RichText);
    pv->addWidget(pcRes);
    http_ = new StatusServer(farm_, this);   // the phone page (http_port in hosts.json); fed below
    auto *sampler = new PcSampler;
    auto *pcTimer = new QTimer(this);
    connect(this, &QObject::destroyed, [sampler] { delete sampler; });
    const double minGHz = farm_->config().pcMinClockGHz;
    connect(pcTimer, &QTimer::timeout, this, [this, sampler, pcRes, minGHz] {
        const PcStats s = sampler->sample();
        http_->setPcStats(s);
        if (!s.ok) { pcRes->setText("resources: not available on this system"); return; }
        auto num = [](double v, int prec) { return v < 0 ? QString("n/a") : QString::number(v, 'f', prec); };
        const qint64 d = s.uptimeS / 86400, h = s.uptimeS % 86400 / 3600, mi = s.uptimeS % 3600 / 60;
        const QString clock = s.clockMHz < 0 ? QString("n/a")
            : QString("<span style='color:%1'>%2 GHz</span>").arg(minGHz <= 0 ? "inherit" : s.clockMHz < minGHz * 1000 ? "#ff5a5a" : "#5ad15a")
                  .arg(s.clockMHz / 1000.0, 0, 'f', 2);
        pcRes->setText(QString("CPU <b>%1 %</b> of %2 threads (about %3 busy) &nbsp;|&nbsp; clock %4 "
                               "(base %5 GHz) &nbsp;|&nbsp; memory %6 of %7 GB free "
                               "&nbsp;|&nbsp; temp %8 &deg;C <span style='color:#8a8a8a'>(ACPI zone)</span> "
                               "&nbsp;|&nbsp; up %9d %10h %11m")
                           .arg(num(s.cpuPercent, 0)).arg(s.threads)
                           .arg(s.cpuPercent < 0 ? QString("?") : QString::number(s.cpuPercent * s.threads / 100.0, 'f', 1))
                           .arg(clock).arg(num(s.baseMHz / 1000.0, 2))
                           .arg(num(s.memAvailGB, 1)).arg(num(s.memTotalGB, 1)).arg(num(s.tempC, 0))
                           .arg(d).arg(h).arg(mi));
    });
    pcTimer->start(2000);
    auto *ph = new QHBoxLayout;
    auto *wtW = new QWidget, *jobW = new QWidget;
    auto *wtBox = new QVBoxLayout(wtW);
    wtBox->setContentsMargins(0, 0, 0, 0);
    wtBox->addWidget(new QLabel("Worktrees"));
    wtTable_ = new QTableWidget(0, 4);
    wtTable_->setHorizontalHeaderLabels({"Worktree", "Branch", "HEAD", "Changed files"});
    auto *jobBox = new QVBoxLayout(jobW);
    jobBox->setContentsMargins(0, 0, 0, 0);
    pcNote_ = new QLabel;
    pcNote_->setStyleSheet("color: #8a8a8a;");
    pcNote_->setWordWrap(true);
    pcNote_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    jobBox->addWidget(pcNote_);
    jobTable_ = new QTableWidget(0, 4);
    jobTable_->setHorizontalHeaderLabels({"Job", "State", "Detail", "Updated"});
    for (QTableWidget *t : {wtTable_, jobTable_}) {
        t->verticalHeader()->setVisible(false);
        t->setEditTriggers(QAbstractItemView::NoEditTriggers);
        t->setSelectionBehavior(QAbstractItemView::SelectRows);
        t->horizontalHeader()->setStretchLastSection(true);
        t->setMinimumHeight(170);
        t->setAlternatingRowColors(true);
    }
    wtTable_->setMinimumWidth(560);
    wtTable_->setColumnWidth(0, 230);
    wtTable_->setColumnWidth(1, 150);
    wtTable_->setColumnWidth(2, 90);
    jobTable_->setColumnWidth(0, 160);
    jobTable_->setColumnWidth(1, 90);
    jobTable_->setColumnWidth(2, 300);
    wtBox->addWidget(wtTable_);
    jobBox->addWidget(jobTable_);
    ph->addWidget(wtW, 1);
    ph->addWidget(jobW, 1);
    pv->addLayout(ph);
    lv->addWidget(pc);
    // the PC section is optional: repositories (pc_repos) and/or a job table (pc_status_file)
    bool showWt = !farm_->config().pcRepos.isEmpty(), showJobs = !farm_->config().pcStatusFile.isEmpty();
    wtW->setVisible(showWt);
    jobW->setVisible(showJobs);
    pc->setVisible(showWt || showJobs);
    lv->addStretch(1);

    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(left);

    // right: run details
    auto *right = new QWidget;
    detailsPane_ = right;
    auto *rv = new QVBoxLayout(right);
    detTitle_ = new QLabel("Click a run for details");
    QFont tf = detTitle_->font();
    tf.setBold(true);
    tf.setPointSizeF(tf.pointSizeF() * 1.2);
    detTitle_->setFont(tf);
    rv->addWidget(detTitle_);
    detInfo_ = new QTextBrowser;
    detInfo_->setMinimumHeight(160);
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setLineWrapMode(QPlainTextEdit::NoWrap);
    log_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    log_->hide();   // shown by "Show log tail"; until then the details get the whole pane
    // details over log, with a handle between them to share the height
    auto *detSplit = new QSplitter(Qt::Vertical);
    detSplit->addWidget(detInfo_);
    detSplit->addWidget(log_);
    detSplit->setChildrenCollapsible(false);
    detSplit->setStretchFactor(0, 1);
    detSplit->setStretchFactor(1, 2);
    rv->addWidget(detSplit, 1);
    logBtn_ = new QPushButton("Show log tail");
    logBtn_->setEnabled(false);
    connect(logBtn_, &QPushButton::clicked, this, [this] {
        if (log_->isVisible()) {   // an open log: the button hides it
            log_->hide();
            logBtn_->setText("Show log tail");
        } else {
            fetchLog();
        }
    });
    rv->addWidget(logBtn_);

    auto *split = new QSplitter(Qt::Horizontal);
    split->addWidget(scroll);
    split->addWidget(right);
    split->setStretchFactor(0, 3);
    split->setStretchFactor(1, 1);
    split->setSizes({1050, 450});
    split->setCollapsible(0, false);
    setCentralWidget(split);

    // the details pane can be hidden (toolbar button or F9) or dragged shut; the choice is kept
    QAction *details = new QAction("Details", this);
    details->setCheckable(true);
    details->setShortcut(Qt::Key_F9);
    details->setToolTip("Show or hide the run details pane (F9)");
    QSettings settings("farmhand", "FarmMonitor");
    const bool shown = settings.value("detailsShown", true).toBool();
    details->setChecked(shown);
    right->setVisible(shown);
    connect(details, &QAction::toggled, this, [right, split](bool on) {
        right->setVisible(on);
        if (on && split->sizes().value(1) == 0) split->setSizes({split->width() * 3 / 4, split->width() / 4});
        QSettings("farmhand", "FarmMonitor").setValue("detailsShown", on);
    });
    connect(split, &QSplitter::splitterMoved, this, [split, details] {
        const bool open = split->sizes().value(1) > 0;
        if (details->isChecked() != open) details->setChecked(open);
    });
    tb->insertAction(tb->actions().value(1), details);

    // polling
    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(farm_->config().intervalS * 1000);
    connect(pollTimer_, &QTimer::timeout, this, [this] { farm_->pollAll(); });
    tickTimer_ = new QTimer(this);
    tickTimer_->setInterval(1000);
    connect(tickTimer_, &QTimer::timeout, this, &MainWindow::tick);
    connect(interval_, &QSpinBox::valueChanged, this, [this](int v) {
        pollTimer_->start(v * 1000);
        QString err;
        if (!farm_->config().saveInterval(v, &err)) statusBar()->showMessage("cannot save the interval: " + err, 8000);
    });
    connect(allRuns_, &QCheckBox::toggled, this, [this] {
        for (int i = 0; i < cards_.size(); ++i) onHostUpdated(i);
    });
    connect(farm_, &Farm::hostUpdated, this, &MainWindow::onHostUpdated);
    connect(farm_, &Farm::pcUpdated, this, &MainWindow::onPcUpdated);
    connect(farm_, &Farm::runEvent, this, &MainWindow::onRunEvent);
    connect(farm_, &Farm::pollFinished, this, &MainWindow::updateTray);

    // tray
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        tray_ = new QSystemTrayIcon(dotIcon("#4a9eff"), this);
        auto *menu = new QMenu(this);
        menu->addAction("Show", this, &MainWindow::showFromTray);
        menu->addAction("Refresh", this, &MainWindow::refresh);
        menu->addSeparator();
        menu->addAction("Quit", this, [this] {
            quitting_ = true;
            qApp->quit();
        });
        tray_->setContextMenu(menu);
        tray_->setToolTip("Farm Monitor");
        connect(tray_, &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick) showFromTray();
        });
        connect(tray_, &QSystemTrayIcon::messageClicked, this, &MainWindow::showFromTray);
        tray_->show();
    }

    statusBar()->showMessage("Starting...", 3000);
    // the phone status page: a permanent status bar entry with the address to type on the phone
    if (farm_->config().httpPort > 0) {
        auto *web = new QLabel;
        web->setTextInteractionFlags(Qt::TextSelectableByMouse);
        QString err;
        if (http_->start(&err)) {
            const QStringList urls = http_->urls();
            web->setText("Phone: " + urls.value(0));
            web->setToolTip("Status page (read-only), open on a phone on the same network:\n" + urls.join("\n"));
            QTimer::singleShot(0, this, [this, urls] {
                statusBar()->showMessage("Status page at " + urls.join("  "), 20000);
            });
        } else {
            web->setText("<span style='color:#ef5350'>status page off</span>");
            web->setToolTip(err);
            QTimer::singleShot(0, this, [this, err] { statusBar()->showMessage("Status page: " + err, 30000); });
        }
        statusBar()->addPermanentWidget(web);
    }
    for (int i = 0; i < cards_.size(); ++i) onHostUpdated(i);
    QTimer::singleShot(0, this, &MainWindow::refresh);
    tickTimer_->start();
    qApp->installEventFilter(this);   // a click away from the runs clears the selection
}

bool MainWindow::eventFilter(QObject *obj, QEvent *e)
{
    if (e->type() != QEvent::MouseButtonPress || selHost_ < 0) return false;
    auto *w = qobject_cast<QWidget *>(obj);
    if (!w || w->window() != this) return false;
    // clicks in the details pane, the toolbar or the status bar keep the selection
    for (QWidget *p = w; p; p = p->parentWidget())
        if (p == detailsPane_ || qobject_cast<QToolBar *>(p) || qobject_cast<QStatusBar *>(p)) return false;
    // a click on a run row selects it as usual; on a tree's empty space it clears
    if (auto *tree = qobject_cast<QTreeWidget *>(w->parentWidget()); tree && w == tree->viewport()) {
        auto *me = static_cast<QMouseEvent *>(e);
        if (tree->itemAt(me->position().toPoint())) return false;
    }
    clearRunSelection();
    return false;
}

void MainWindow::clearRunSelection()
{
    selHost_ = -1;
    selLabel_.clear();
    for (HostCard *c : cards_) c->clearSelection();
    detTitle_->setText("Click a run for details");
    detInfo_->clear();
    log_->clear();
    log_->hide();
    logBtn_->setText("Show log tail");
    logBtn_->setEnabled(false);
}

void MainWindow::refresh()
{
    farm_->pollAll();
    pollTimer_->start(interval_->value() * 1000);
}

void MainWindow::tick()
{
    int left = pollTimer_->remainingTime() / 1000;
    next_->setText(QString(" %1next poll in %2 s ").arg(farm_->busy() ? "polling...  " : "").arg(qMax(0, left)));
}

void MainWindow::onHostUpdated(int i)
{
    if (i < 0 || i >= cards_.size()) return;
    cards_[i]->update(allRuns_->isChecked(), farm_->config().recentHours, i == selHost_ ? selLabel_ : QString());
    if (i == selHost_) showDetails();
}

void MainWindow::onPcUpdated()
{
    const QVector<Worktree> &w = farm_->worktrees();
    wtTable_->setRowCount(w.size());
    for (int r = 0; r < w.size(); ++r) {
        QString changed = w[r].changed >= 0 ? QString::number(w[r].changed) : w[r].changed == -2 ? "missing" : "?";
        QStringList cells = {QDir::toNativeSeparators(w[r].path), w[r].branch, w[r].head, changed};
        for (int c = 0; c < 4; ++c) {
            auto *it = new QTableWidgetItem(cells[c]);
            it->setToolTip(cells[c]);
            if (c == 3 && w[r].changed > 0) it->setForeground(QColor("#e0a030"));
            wtTable_->setItem(r, c, it);
        }
    }
    if (!farm_->pcError().isEmpty()) statusBar()->showMessage(farm_->pcError(), 10000);
    const QVector<PcJob> &j = farm_->pcJobs();
    pcNote_->setText("Jobs: " + esc(farm_->pcStatusNote()));
    jobTable_->setRowCount(j.size());
    for (int r = 0; r < j.size(); ++r) {
        QStringList cells = {j[r].job, j[r].state, j[r].detail, j[r].updated};
        for (int c = 0; c < 4; ++c) {
            auto *it = new QTableWidgetItem(cells[c]);
            it->setToolTip(cells[c]);
            if (c == 1) {
                QString s = cells[c].toLower();
                QString col = s.contains("fail") || s.contains("error") ? "#ef5350"
                            : s.contains("run") || s.contains("busy") ? "#4a9eff"
                            : s.contains("pass") || s.contains("done") || s.contains("ok") ? "#4caf50"
                            : "";
                if (!col.isEmpty()) it->setForeground(QColor(col));
            }
            jobTable_->setItem(r, c, it);
        }
    }
}

void MainWindow::selectRun(int host, const QString &label)
{
    if (host != selHost_ || label != selLabel_) {
        log_->clear();
        log_->hide();
        logBtn_->setText("Show log tail");
    }
    selHost_ = host;
    selLabel_ = label;
    for (int i = 0; i < cards_.size(); ++i)
        if (i != host) cards_[i]->clearSelection();
    showDetails();
}

void MainWindow::showDetails()
{
    if (selHost_ < 0) return;
    const HostSnapshot &s = farm_->host(selHost_);
    const RunInfo *r = nullptr;
    for (const RunInfo &x : s.runs)
        if (x.label == selLabel_) r = &x;
    detTitle_->setText(QString("%1  /  %2").arg(s.name, selLabel_));
    if (!r) {
        detInfo_->setHtml("<i>This run is no longer in the host's list.</i>");
        logBtn_->setEnabled(false);
        return;
    }
    QString h;
    auto row = [&h](const QString &k, const QString &v) {
        h += QString("<tr><td style='color:#9a9a9a; padding-right:10px'>%1</td><td>%2</td></tr>").arg(k, v);
    };
    h += "<table>";
    row("State", QString("<b style='color:%1'>%2</b>").arg(stateColor(r->state), esc(r->state)));
    row("Tests", QString("%1 with a result of %2, %3 passed, %4 failed")
                     .arg(r->done).arg(r->total >= 0 ? QString::number(r->total) : QString("?"))
                     .arg(r->passed).arg(r->failedCount));
    row("Elapsed", esc(fmtDuration(r->elapsedS)));
    if (r->state == "RUNNING") row("Left (estimate)", r->etaS >= 0 ? esc("~" + fmtDuration(r->etaS)) : QString("?"));
    row("Started", esc(r->start));
    if (r->attempt != r->start) row("This attempt", esc(r->attempt));
    if (!r->commit.isEmpty()) row("Commit", "<span style='font-family:monospace'>" + esc(r->commit) + "</span>");
    row("Source", esc(r->src));
    row("Test command", esc(r->mode == "cmd" ? QString("test command") : QString("ctest")) +
                     (r->args.isEmpty() ? QString() : " " + esc(r->args)));
    row("Jobs / nice", QString("%1 / %2").arg(r->jobs).arg(r->nice));
    if (!r->after.isEmpty()) row("Starts after", esc(r->after));
    row("Last test", "<span style='font-family:monospace'>" + esc(r->lastTest) + "</span>");
    h += "</table>";
    if (!r->failed.isEmpty()) {
        h += "<p><b style='color:#ef5350'>Failed tests</b></p><ul>";
        for (const QString &f : r->failed) h += "<li>" + esc(f) + "</li>";
        h += "</ul>";
    }
    detInfo_->setHtml(h);
    logBtn_->setEnabled(!s.runsDir.isEmpty() && r->state != "QUEUED");
}

void MainWindow::purgeRuns()
{
    QMessageBox box(this);
    box.setWindowTitle("Purge runs");
    box.setIcon(QMessageBox::Question);
    const int hrs = farm_->config().recentHours;
    box.setText(QString("Archive finished runs on all hosts?\n\nTheir files move to runs/archive on each host "
                        "(nothing is deleted). Running and queued runs are never touched."));
    QPushButton *old = box.addButton(QString("Finished over %1 h ago").arg(hrs), QMessageBox::AcceptRole);
    QPushButton *all = box.addButton("All finished", QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() != old && box.clickedButton() != all) return;
    const bool onlyOld = box.clickedButton() == old;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    int total = 0;
    for (int i = 0; i < farm_->hostCount(); ++i) {
        const HostSnapshot &s = farm_->host(i);
        if (!s.everOk) continue;
        QStringList labels;
        for (const RunInfo &r : s.runs) {
            if (!r.state.startsWith("DONE")) continue;
            if (onlyOld) {
                QDateTime st = QDateTime::fromString(r.start, Qt::ISODate);
                if (!st.isValid() || st.addSecs(qMax<qint64>(0, r.elapsedS)).secsTo(now) <= qint64(hrs) * 3600) continue;
            }
            labels << r.label;
        }
        if (labels.isEmpty()) continue;
        total += int(labels.size());
        Job *j = farm_->archiveRuns(i, labels);
        if (!j) continue;
        const QString name = s.name;
        connect(j, &Job::done, this, [this, name](bool ok, const QByteArray &out, const QString &err) {
            statusBar()->showMessage(name + ": " + QString::fromUtf8(out).trimmed() + (ok ? QString() : "  (" + err + ")"),
                                     10000);
            farm_->pollAll();
        });
    }
    if (total == 0) statusBar()->showMessage("No finished runs to archive", 6000);
}

void MainWindow::fetchLog()
{
    if (selHost_ < 0) return;
    Job *j = farm_->fetchLogTail(selHost_, selLabel_);
    if (!j) {
        log_->setPlainText("No log for this run.");
        log_->show();
        logBtn_->setText("Hide log");
        return;
    }
    logBtn_->setEnabled(false);
    logBtn_->setText("Fetching...");
    int host = selHost_;
    QString label = selLabel_;
    connect(j, &Job::done, this, [this, host, label](bool ok, const QByteArray &out, const QString &err) {
        logBtn_->setEnabled(true);
        if (host != selHost_ || label != selLabel_) {   // the user moved on
            logBtn_->setText("Show log tail");
            return;
        }
        logBtn_->setText("Hide log");
        log_->show();
        log_->setPlainText(ok ? QString::fromUtf8(out) : "Failed: " + err + "\n" + QString::fromUtf8(out));
        log_->verticalScrollBar()->setValue(log_->verticalScrollBar()->maximum());
    });
}

void MainWindow::onRunEvent(const QString &title, const QString &message)
{
    statusBar()->showMessage(title + ": " + message, 30000);
    if (tray_) {
        bool bad = title.contains("FAILED") || title.contains("failed") || title.contains("DIED");
        tray_->showMessage(title, message, bad ? QSystemTrayIcon::Warning : QSystemTrayIcon::Information, 15000);
    }
}

void MainWindow::updateTray()
{
    int running = 0, down = 0, failingLive = 0;
    QStringList tip;
    for (int i = 0; i < farm_->hostCount(); ++i) {
        const HostSnapshot &s = farm_->host(i);
        const HostConfig &hc = farm_->hostConfig(i);
        if (!s.ok && !hc.optional) ++down;
        int hr = 0;
        for (const RunInfo &r : s.runs) {
            if (r.state == "RUNNING") {
                ++hr;
                if (r.failedCount) ++failingLive;
                tip << QString("%1 %2 %3/%4").arg(s.name, r.label).arg(r.done).arg(r.total);
            }
        }
        running += hr;
        if (!s.ok && !hc.optional) tip << s.name + " unreachable";
    }
    QString color = down ? "#ef5350" : failingLive ? "#e0a030" : running ? "#4a9eff" : "#4caf50";
    if (color != lastTrayColor_) {
        lastTrayColor_ = color;
        QIcon ic = dotIcon(color);
        setWindowIcon(ic);
        if (tray_) tray_->setIcon(ic);
    }
    if (tray_) tray_->setToolTip(("Farm Monitor\n" + (tip.isEmpty() ? QString("idle") : tip.join("\n"))).left(120));
}

void MainWindow::showFromTray()
{
    showNormal();
    raise();
    activateWindow();
}

void MainWindow::changeEvent(QEvent *e)
{
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange && isMinimized() && tray_) QTimer::singleShot(0, this, &QWidget::hide);
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    if (tray_ && !quitting_) {
        hide();
        e->ignore();
        if (!trayHintShown_) {
            trayHintShown_ = true;
            tray_->showMessage("Farm Monitor", "Still running in the tray. Right-click the tray icon to quit.",
                               QSystemTrayIcon::Information, 5000);
        }
        return;
    }
    e->accept();
    qApp->quit();
}
