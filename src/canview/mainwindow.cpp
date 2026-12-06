#include "mainwindow.h"

#include "qcustomplot.h"

#include <QAction>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHostAddress>
#include <QLabel>
#include <QMessageBox>
#include <QPen>
#include <QStatusBar>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QToolBar>
#include <QVector>

#include <cstring>
#include <string>
#include <vector>

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(tr("canview · CAN 日志曲线"));
    resize(1000, 600);

    QToolBar *tb = addToolBar(tr("工具"));
    tb->setMovable(false);

    QAction *actOpen = tb->addAction(tr("打开日志…"));
    connect(actOpen, &QAction::triggered, this, &MainWindow::openLog);

    tb->addSeparator();
    tb->addWidget(new QLabel(tr(" ID "), this));
    m_idBox = new QComboBox(this);
    m_idBox->setMinimumWidth(110);
    tb->addWidget(m_idBox);

    tb->addWidget(new QLabel(tr(" 字节 "), this));
    m_byteBox = new QComboBox(this);
    for (int i = 0; i < 8; ++i)
        m_byteBox->addItem(QStringLiteral("data[%1]").arg(i));
    tb->addWidget(m_byteBox);

    m_plot = new QCustomPlot(this);
    m_plot->setInteractions(QCP::iRangeDrag | QCP::iRangeZoom);
    m_plot->xAxis->setLabel(tr("时间 (ms)"));
    m_plot->yAxis->setLabel(tr("字节值"));
    m_plot->yAxis->setRange(0, 255);
    setCentralWidget(m_plot);

    m_status = new QLabel(tr("未打开文件"), this);
    statusBar()->addWidget(m_status);

    connect(m_idBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::refreshCurve);
    connect(m_byteBox, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::refreshCurve);
}

void MainWindow::openLog()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("打开 CAN 日志"), QString(),
        tr("CAN 日志 (*.log *.canlog);;所有文件 (*)"));
    if (!path.isEmpty())
        loadFile(path);
}

void MainWindow::loadFile(const QString &path)
{
    std::string err;

    if (!m_log.open(QFile::encodeName(path).toStdString(), &err)) {
        QMessageBox::warning(this, tr("打不开"),
                             QString::fromStdString(err) + "\n\n" + path);
        return;
    }

    setWindowTitle(tr("canview · %1").arg(QFileInfo(path).fileName()));
    fillIdBox();
}

void MainWindow::savePlot(const QString &path)
{
    /* savePng 内部会临时按给定尺寸 render，不依赖窗口真实大小，
       所以 QT_QPA_PLATFORM=offscreen 下也能用 —— 没有桌面时靠它验证 */
    m_plot->savePng(path, 1200, 700);
}

void MainWindow::fillIdBox()
{
    m_idBox->blockSignals(true);
    m_idBox->clear();

    const std::vector<uint32_t> idList = m_log.ids();
    for (uint32_t id : idList) {
        m_idBox->addItem(QStringLiteral("0x") + QString::number(id, 16).toUpper(),
                         QVariant::fromValue<uint>(id));
    }

    m_idBox->blockSignals(false);

    m_status->setText(tr("%1 帧 · %2 个 ID · 时长 %3 ms")
                          .arg(m_log.count())
                          .arg(idList.size())
                          .arg(m_log.durationMs(), 0, 'f', 1));

    if (m_idBox->count() > 0)
        refreshCurve();
    else
        m_plot->replot();
}

void MainWindow::refreshCurve()
{
    if (!m_log.isOpen() || m_idBox->count() == 0)
        return;

    bool ok = false;
    const uint32_t id = m_idBox->currentData().toUInt(&ok);
    if (!ok)
        return;

    const int byteIdx = m_byteBox->currentIndex();
    const std::vector<cv_sample_t> samples = m_log.samples(id);
    if (samples.empty()) {
        m_plot->clearGraphs();
        m_plot->replot();
        return;
    }

    QVector<double> xs, ys;
    xs.reserve(static_cast<int>(samples.size()));
    ys.reserve(static_cast<int>(samples.size()));
    for (const cv_sample_t &s : samples) {
        xs.append(s.t_ms);
        /* dlc 之外的字节是缓冲区残留，画出来是假数据 */
        ys.append(static_cast<double>(byteIdx < s.dlc ? s.data[byteIdx] : 0));
    }

    m_plot->clearGraphs();
    QCPGraph *g = m_plot->addGraph();
    g->setPen(QPen(QColor(0, 120, 215), 1.4));
    g->setLineStyle(QCPGraph::lsLine);
    if (xs.size() <= 5000)
        g->setScatterStyle(QCPScatterStyle(QCPScatterStyle::ssDisc, 3));
    g->setData(xs, ys);

    m_plot->yAxis->setRange(0, 255);
    if (xs.size() == 1 || xs.first() == xs.last()) {
        m_plot->xAxis->setRange(xs.first(), xs.first() + 1.0);
    } else if (m_streamMode) {
        /* 实时模式下点会无限增长，全范围铺开的话曲线越压越扁。
         * 只看最近 10 秒，数据不足 10 秒就按实际起点。 */
        const double win = 10000.0;
        const double hi  = xs.last();
        const double lo  = (hi - win > xs.first()) ? (hi - win) : xs.first();
        m_plot->xAxis->setRange(lo, hi);
    } else {
        m_plot->xAxis->setRange(xs.first(), xs.last());
    }
    m_plot->replot();

    m_status->setText(tr("%1 帧 · %2 个 ID · 时长 %3 ms · 当前 0x%4 共 %5 点")
                          .arg(m_log.count())
                          .arg(m_idBox->count())
                          .arg(m_log.durationMs(), 0, 'f', 1)
                          .arg(id, 0, 16)
                          .arg(samples.size()));
}

/* ======================= 流式（实时）模式 ======================= */

void MainWindow::startListen(quint16 port)
{
    m_server = new QTcpServer(this);
    if (!m_server->listen(QHostAddress::Any, port)) {
        QMessageBox::critical(this, tr("监听失败"),
                              tr("端口 %1 绑定不上：%2")
                                  .arg(port)
                                  .arg(m_server->errorString()));
        return;
    }
    connect(m_server, &QTcpServer::newConnection,
            this, &MainWindow::onNewConnection);

    m_tick = new QTimer(this);
    m_tick->setInterval(200);        /* 5 Hz 重画：看着顺，又不至于吃满 CPU */
    connect(m_tick, &QTimer::timeout, this, &MainWindow::onTick);
    m_tick->start();

    m_streamMode = true;
    m_log.beginStream(0);

    setWindowTitle(tr("canview · 实时 :%1").arg(port));
    m_status->setText(tr("监听 %1 端口，等着板子连上来…").arg(port));
}

void MainWindow::onNewConnection()
{
    while (m_server->hasPendingConnections()) {
        QTcpSocket *s = m_server->nextPendingConnection();

        if (m_client != nullptr) {
            /* 同时只服务一个发送端，多余的直接踢掉，
             * 否则两个流交错着切帧，数据必然错位 */
            s->abort();
            s->deleteLater();
            continue;
        }

        m_client     = s;
        m_headerDone = false;
        m_dirty      = false;
        m_buf.clear();

        /* 新连接 = 新一段数据，清干净从头开始 */
        m_log.beginStream(0);
        m_idBox->blockSignals(true);
        m_idBox->clear();
        m_idBox->blockSignals(false);
        m_plot->clearGraphs();
        m_plot->replot();

        connect(m_client, &QTcpSocket::readyRead,
                this, &MainWindow::onReadyRead);
        connect(m_client, &QTcpSocket::disconnected,
                this, &MainWindow::onClientGone);

        m_status->setText(tr("已连接 %1:%2，等待数据…")
                              .arg(m_client->peerAddress().toString())
                              .arg(m_client->peerPort()));
    }
}

void MainWindow::onReadyRead()
{
    if (m_client == nullptr)
        return;

    m_buf.append(m_client->readAll());

    /* 板子上如果把 canlog 写到 /dev/stdout，流开头会有 32 字节文件头。
     * 靠 magic "CANHUBLG" 认出来并跳过；对不上就当纯记录流。
     * 必须攒够 32 字节再判断，否则头被拆成两个 TCP 包时会切错位置。 */
    if (!m_headerDone) {
        if (m_buf.size() < 32)
            return;
        m_headerDone = true;
        if (m_buf.startsWith("CANHUBLG"))
            m_buf.remove(0, 32);
    }

    /* 定长 24 字节切帧；不足一条的尾巴留到下次 readyRead。
     * TCP 是字节流，不保证一次收到整数条 —— 这步不能省。 */
    int off = 0;
    while (m_buf.size() - off >= static_cast<int>(sizeof(canlog_rec_t))) {
        canlog_rec_t rec;
        std::memcpy(&rec, m_buf.constData() + off, sizeof(rec));
        off += static_cast<int>(sizeof(rec));
        m_log.appendRecord(rec);
    }
    if (off > 0)
        m_buf.remove(0, off);

    m_dirty = true;
}

void MainWindow::onClientGone()
{
    if (m_client != nullptr) {
        m_client->deleteLater();
        m_client = nullptr;
    }
    m_buf.clear();
    m_status->setText(tr("连接已断开，本轮共收 %1 帧").arg(m_log.count()));
}

void MainWindow::onTick()
{
    if (!m_streamMode || !m_log.isOpen() || !m_dirty)
        return;
    m_dirty = false;

    /* 内存上限：超过 20 万条裁到 10 万。
     * 3800 帧/秒时 20 万条约 53 秒，裁掉一半后接着跑，曲线永远只看最近的。 */
    if (m_log.count() > 200000)
        m_log.trimTo(100000);

    rebuildIdBoxKeepingSelection(m_log.ids());
    refreshCurve();
}

void MainWindow::rebuildIdBoxKeepingSelection(const std::vector<uint32_t> &idList)
{
    /* ID 个数没变就完全不碰下拉框：
     * clear + 重填会让它闪，用户正在选的项也会跳掉。 */
    if (static_cast<size_t>(m_idBox->count()) == idList.size())
        return;

    const uint32_t keep = m_idBox->currentData().toUInt();

    m_idBox->blockSignals(true);
    m_idBox->clear();
    for (uint32_t id : idList) {
        m_idBox->addItem(QStringLiteral("0x") + QString::number(id, 16).toUpper(),
                         QVariant::fromValue<uint>(id));
    }
    const int idx = m_idBox->findData(QVariant::fromValue<uint>(keep));
    if (idx >= 0)
        m_idBox->setCurrentIndex(idx);
    m_idBox->blockSignals(false);
}

void MainWindow::setAutoSnapshot(const QString &path, int afterMs)
{
    QTimer::singleShot(afterMs, this, [this, path]() {
        savePlot(path);
        QCoreApplication::quit();
    });
}
