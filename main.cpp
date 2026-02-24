#include <QApplication>
#include <QMessageBox>
#include "h/LogViewer.h"

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);

    // 设置应用程序信息
    app.setApplicationName("Log Viewer");
    app.setApplicationVersion("1.0");
    app.setOrganizationName("LogViewer");

    LogViewer viewer;
    viewer.show();

    return app.exec();
}