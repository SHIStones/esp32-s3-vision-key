#include <QApplication>
#include <QCoreApplication>
#include <QIcon>
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
#include <QGuiApplication>
#endif

#include "AppStyle.h"
#include "MainWindow.h"

int main(int argc, char *argv[]) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif

    QApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("VisionLink"));
    QCoreApplication::setApplicationName(QStringLiteral("VisionConfigurator"));
    application.setWindowIcon(QIcon(QStringLiteral(":/app.ico")));

    AppStyle::apply(&application);

    MainWindow window;
    window.show();
    return application.exec();
}
