#include <QApplication>
#include <QTimer>

#include "mainwindow.h"

/*
 * 四种用法：
 *
 *   ./canview log.canlog                     离线：打开文件，交互看曲线
 *   ./canview --png out.png log.canlog       离线：无界面渲染一张图（验证 / 出图）
 *   ./canview --listen 9000                  实时：监听端口，等板子推流过来
 *   ./canview --listen 9000 --after 5 --png out.png
 *                                            实时 + 5 秒后自动存图退出（无人值守验证）
 *
 * 后两种是为了接真实 CAN 数据：板子把 canlog 记录通过 TCP 推过来，
 * 电脑这边边收边画，不用再拔插 U 盘。
 */
int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("canview"));
    app.setApplicationVersion(QStringLiteral("0.2"));

    MainWindow w;

    /* ---- 参数解析：--listen / --png / --after，剩下的当文件路径 ---- */
    int     listenPort = 0;
    int     afterMs    = -1;
    QString pngPath;
    QString logFile;

    for (int i = 1; i < argc; ++i) {
        const QString a = QString::fromLocal8Bit(argv[i]);

        if (a == QLatin1String("--listen") && i + 1 < argc) {
            listenPort = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (a == QLatin1String("--png") && i + 1 < argc) {
            pngPath = QString::fromLocal8Bit(argv[++i]);
        } else if (a == QLatin1String("--after") && i + 1 < argc) {
            afterMs = QString::fromLocal8Bit(argv[++i]).toInt() * 1000;
        } else if (!a.startsWith(QLatin1Char('-'))) {
            logFile = a;
        }
    }

    /* ---- 实时模式 ---- */
    if (listenPort > 0) {
        w.show();
        w.startListen(static_cast<quint16>(listenPort));
        if (!pngPath.isEmpty() && afterMs > 0)
            w.setAutoSnapshot(pngPath, afterMs);
        return app.exec();
    }

    /* ---- 离线出图模式 ---- */
    if (!pngPath.isEmpty()) {
        if (logFile.isEmpty())
            return 1;
        w.loadFile(logFile);
        /* 等布局稳定再渲染，否则图是空的 */
        QTimer::singleShot(300, &app, [&w, pngPath]() {
            w.savePlot(pngPath);
            QCoreApplication::quit();
        });
        return app.exec();
    }

    /* ---- 普通交互模式 ---- */
    w.show();
    if (!logFile.isEmpty())
        w.loadFile(logFile);

    return app.exec();
}
