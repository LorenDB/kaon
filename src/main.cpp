#include <QApplication>
#include <QByteArray>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QMutex>
#include <QMutexLocker>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>

#include "Aptabase.h"
#include "AvowedUEVR.h"
#include "BepInExConfigManager.h"
#include "Bepinex.h"
#include "CustomGames.h"
#include "CustomUEVR.h"
#include "CyberpunkVR.h"
#include "Dotnet.h"
#include "Epic.h"
#include "GameStatus.h"
#include "Gamepad.h"
#include "GamesFilterModel.h"
#include "GitHub.h"
#include "Heroic.h"
#include "Itch.h"
#include "L4D2VR.h"
#include "Lana2VR.h"
#include "LanaVR.h"
#include "OpenXrCas.h"
#include "OptiScaler.h"
#include "Portal1VR.h"
#include "Portal2VR.h"
#include "Steam.h"
#include "UEVR.h"
#include "UEVRAFW.h"
#include "UEVRJoeyhodge.h"
#include "UUVR.h"
#include "UevrProfileCatalog.h"
#include "Uni2VR.h"
#include "UpdateChecker.h"
#include "VrEnvironment.h"
#include "VrOverlay.h"
#include "VrPerfKit.h"
#include "Wine.h"
#include "WivrnLauncher.h"

namespace
{
    QtMessageHandler ORIGINAL_HANDLER = nullptr;

#if defined(_DEBUG) || !defined(NDEBUG)
    bool DEBUG_TO_STDOUT = true;
#else
    bool DEBUG_TO_STDOUT = false;
#endif
} // namespace

// adapted from https://doc.qt.io/qt-6/qtlogging.html#qInstallMessageHandler
void logToFile(QtMsgType type, const QMessageLogContext &context, const QString &msg)
{
    const QString message = qFormatLogMessage(type, context, msg);
    static const QString path = GameStatus::kaonLogPath();
    static QFile logFile{path};
    static QMutex mutex;
    {
        QMutexLocker lock{&mutex};
        if (!logFile.isOpen())
            QDir{}.mkpath(QFileInfo{path}.absolutePath());
        if (logFile.isOpen() || logFile.open(QIODevice::WriteOnly))
        {
            logFile.write(message.toUtf8() + '\n');
            logFile.flush();
        }
        else
        {
            static bool hasWarned = false;
            if (!hasWarned && ORIGINAL_HANDLER)
                ORIGINAL_HANDLER(QtMsgType::QtCriticalMsg, {}, "Failed to open the log file!"_L1);
            hasWarned = true;
        }
    }

    if (ORIGINAL_HANDLER && (DEBUG_TO_STDOUT || type != QtMsgType::QtDebugMsg))
        ORIGINAL_HANDLER(type, context, msg);
}

int main(int argc, char *argv[])
{
    QCoreApplication::setApplicationName("Kaon"_L1);
    QCoreApplication::setApplicationVersion(KAON_APP_VERSION);
    QCoreApplication::setOrganizationName("LorenDB"_L1);
    QCoreApplication::setOrganizationDomain("lorendb.dev"_L1);
    ORIGINAL_HANDLER = qInstallMessageHandler(logToFile);
    qSetMessagePattern("[%{time}] [%{category}] %{type}: %{message}"_L1);

    // Inside an AppImage, host platform theme plugins (e.g. "kde", "qt6ct") are not bundled
    // and Qt only auto-enables xdgdesktopportal for Flatpak/Snap. Route dialogs through the
    // desktop portal instead of falling back to Basic-styled QML dialogs.
    if (qEnvironmentVariableIsSet("APPIMAGE"))
    {
        const QByteArray theme = qgetenv("QT_QPA_PLATFORMTHEME");
        if (theme != "xdgdesktopportal" && theme != "gtk3")
            qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
    }

    QApplication app(argc, argv);

    // These needs to exist
    QDir dirMaker;
    dirMaker.mkpath(QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/logs"_L1);
    dirMaker.mkpath(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation));
    dirMaker.mkpath(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation));

    QCommandLineParser p;
    p.setApplicationDescription("VR mod manager"_L1);
    p.addHelpOption();
    p.addVersionOption();
    QCommandLineOption shouldLogDebug{"debug"_L1};
    p.addOption(shouldLogDebug);
    p.process(app);
    if (p.isSet(shouldLogDebug))
        DEBUG_TO_STDOUT = true;

    qInfo() << "This log only represents the most recent run of Kaon!";
    qInfo() << "Kaon" << KAON_APP_VERSION << "built for" << QSysInfo::buildCpuArchitecture() << "running on"
            << QSysInfo::prettyProductName() << QSysInfo::currentCpuArchitecture() << "kernel" << QSysInfo::kernelVersion();
    qInfo().noquote() << "System default VR runtimes:" << VrEnvironment::detect().summary();

    Aptabase::init("aptabase.lorendb.dev"_L1, "A-SH-5394792661"_L1);
    Aptabase::instance()->track("startup"_L1);

    QObject::connect(&app, &QApplication::aboutToQuit, &app, [] {
        qInfo() << "Shutting down";
        Aptabase::instance()->track("shutdown"_L1, {}, true);
    });

    // Here we will initialize all the QML singletons, because otherwise we might run into a situation where they don't get
    // initialized immediately. This is quite annoying, e.g. when a mod doesn't show up in the mod list since it hasn't been
    // referred to yet.

    // Steam, Heroic, and Epic come first. Itch and custom games can fall back to their Proton binaries, and those scans wait
    // until every launcher has published. The scans themselves run off the UI thread.
    Steam::instance();
    Heroic::instance();
    Epic::instance();

    AvowedUEVR::instance();
    BepInExConfigManager::instance();
    BepInExConfigManagerIl2Cpp::instance();
    Bepinex::instance();
    BepinexIl2Cpp::instance();
    CustomGames::instance();
    CustomUEVR::instance();
    CyberpunkVR::instance();
    Dotnet::instance();
    Gamepad::instance();
    GamesFilterModel::instance();
    GitHub::instance();
    Itch::instance();
    L4D2VR::instance();
    Lana2VR::instance();
    LanaVR::instance();
    OpenXrCas::instance();
    OptiScaler::instance();
    Portal1VR::instance();
    Portal2VR::instance();
    UEVR::instance();
    UEVRAFW::instance();
    UEVRJoeyhodge::instance();
    UevrProfileCatalog::instance();
    Uni2VR::instance();
    UUVR::instance();
    UUVRIl2Cpp::instance();
    UUVRLegacy::instance();
    UpdateChecker::instance();
    VrOverlay::instance();
    ensureWivrnLauncherEntry();
    VrPerfKit::instance();
    Wine::instance();

    QQuickStyle::setStyle("Basic"_L1);

    QQmlApplicationEngine engine;
    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreationFailed,
        &app,
        []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);
    engine.addImageProvider("itch-image"_L1, new ItchImageCache);
    engine.addImageProvider("heroic-image"_L1, new HeroicImageCache);
    engine.addImageProvider("epic-image"_L1, new EpicImageCache);
    engine.loadFromModule("dev.lorendb.kaon"_L1, "Main"_L1);

    app.setWindowIcon(QIcon::fromTheme("kaon"_L1, QIcon{":/qt/qml/dev/lorendb/kaon/qml/icons/kaon.svg"_L1}));
    const int exitCode = app.exec();
    // Uninstall before static teardown so post-main Qt logs cannot touch logToFile's destroyed statics.
    qInstallMessageHandler(ORIGINAL_HANDLER);
    return exitCode;
}
