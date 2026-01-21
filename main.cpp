#include "mainwindow.h"
#include <QApplication>
#include <QIcon>
#include <QCoreApplication>
#include <QDebug>

int main(int argc, char *argv[])
{
    // Must be set BEFORE QApplication is created

    QApplication a(argc, argv);

    // Don't force a theme - let Qt detect the system theme automatically
    // This will use whatever your desktop environment is configured to use
    qDebug() << "Icon theme detected:" << QIcon::themeName();

    // Ensure hicolor is available as fallback
    QIcon::setFallbackThemeName("hicolor");

    // Test that theme icons work
    QIcon testIcon = QIcon::fromTheme("folder");
    qDebug() << "Folder icon available:" << !testIcon.isNull();

    // App icon (your existing one)
    QIcon appIcon(":/resources/cat.png");
    a.setWindowIcon(appIcon);

    MainWindow w;
    w.show();
    return a.exec();
}
