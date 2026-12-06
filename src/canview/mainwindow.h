#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QByteArray>
#include <QMainWindow>
#include <QString>

#include "canlog_reader.h"

class QComboBox;
class QLabel;
class QCustomPlot;
class QTcpServer;
class QTcpSocket;
class QTimer;

/*
 * canview 两种数据来源：
 *   1. 打开一份 .canlog 文件（离线回看）
 *   2. --listen 端口，等板子通过 TCP 把记录流推过来（实时）
 *
 * 两种来源最终都进同一个 CanLogFile：
 * 文件走 open()，网络走 beginStream() + appendRecord()。
 * 所以 ids() / samples() / 画图代码只有一份。
 *
 * 刻意不做：DBC 解码、DTC 面板、参数下发。那些要等 M3。
 */
class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

    /* 供命令行参数直接打开文件用（./canview xxx.log） */
    void loadFile(const QString &path);

    /* 把当前曲线渲染成 PNG，用于无界面验证和出图 */
    void savePlot(const QString &path);

    /* 开始监听端口，等板子连上来（./canview --listen 9000） */
    void startListen(quint16 port);

    /* 定时自动存图并退出，用于无人值守验证流式模式 */
    void setAutoSnapshot(const QString &path, int afterMs);

private slots:
    void openLog();
    void refreshCurve();

    void onNewConnection();
    void onReadyRead();
    void onClientGone();
    void onTick();

private:
    void fillIdBox();
    void rebuildIdBoxKeepingSelection(const std::vector<uint32_t> &idList);

    QCustomPlot *m_plot    = nullptr;
    QComboBox   *m_idBox   = nullptr;
    QComboBox   *m_byteBox = nullptr;
    QLabel      *m_status  = nullptr;

    /* 值成员：RAII，窗口析构时日志自动释放，不用手写 close */
    CanLogFile   m_log;

    /* --- 流式模式 --- */
    QTcpServer *m_server = nullptr;
    QTcpSocket *m_client = nullptr;
    QTimer     *m_tick   = nullptr;

    QByteArray  m_buf;              /* 收到的字节，攒够 24 字节切一帧 */
    bool        m_streamMode = false;
    bool        m_headerDone = false;  /* 流开头的 32 字节文件头是否已处理 */
    bool        m_dirty      = false;  /* 有新数据，等下一次 tick 重画 */
};

#endif /* MAINWINDOW_H */
