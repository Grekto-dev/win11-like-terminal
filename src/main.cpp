#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QLoggingCategory>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QTranslator>
#include "languagemanager.h"

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace
{
// SIGTERM / SIGHUP / SIGINT: the handler only writes the signal's number to a pipe (all it may
// do in a handler); the event loop reads it and quits, so the windows, their terminals and the
// QML engine go the normal way (the programs hear SIGHUP) instead of the process vanishing.
int g_signalPipe[2] = {-1, -1};
volatile sig_atomic_t g_quitSignal = 0;

void onQuitSignal(int sig)
{
    const int saved = errno;
    const unsigned char byte = static_cast<unsigned char>(sig);
    [[maybe_unused]] const ssize_t n = ::write(g_signalPipe[1], &byte, 1);
    errno = saved;
}

void catchQuitSignals(QCoreApplication *app)
{
    if (::pipe2(g_signalPipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        return; // the default actions stay
    }
    auto *notifier = new QSocketNotifier(g_signalPipe[0], QSocketNotifier::Read, app);
    QObject::connect(notifier, &QSocketNotifier::activated, app, [] {
        unsigned char byte = 0;
        while (::read(g_signalPipe[0], &byte, 1) == 1) {
            if (!g_quitSignal) {
                g_quitSignal = byte;
            }
        }
        // exit(), not quit(): quit() would ask each window to close (and "close all tabs?" waits).
        QCoreApplication::exit(128 + g_quitSignal);
    });
    for (int sig : {SIGTERM, SIGHUP, SIGINT}) {
        struct sigaction old = {};
        ::sigaction(sig, nullptr, &old);
        if (old.sa_handler == SIG_IGN) {
            continue; // started with it ignored (nohup): leave it so
        }
        struct sigaction action = {};
        action.sa_handler = onQuitSignal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = SA_RESTART;
        ::sigaction(sig, &action, nullptr);
    }
}

/** The folder the app was started in, when it still is a folder we can enter; else empty. */
QString startedIn()
{
    const QString cwd = QDir::currentPath(); // empty when the folder was removed
    const QFileInfo info(cwd);
    return !cwd.isEmpty() && info.isDir() && info.isExecutable() ? cwd : QString();
}

/** Cascadia Mono ships with us (SIL OFL): from the install, or the source tree in development. */
void loadFonts()
{
    QStringList dirs = QStandardPaths::locateAll(QStandardPaths::GenericDataLocation,
                                                 QStringLiteral("win11terminal/fonts"),
                                                 QStandardPaths::LocateDirectory);
    dirs << QGuiApplication::applicationDirPath() + QStringLiteral("/../share/win11terminal/fonts")
         << QStringLiteral(WIN11TERMINAL_SOURCE_DATA_DIR "/fonts");
    for (const QString &dir : std::as_const(dirs)) {
        const QDir d(dir);
        if (!d.exists()) {
            continue;
        }
        for (const QString &file : d.entryList({QStringLiteral("*.ttf"), QStringLiteral("*.otf")}, QDir::Files)) {
            QFontDatabase::addApplicationFont(d.filePath(file));
        }
        return;
    }
    qWarning("win11terminal: fonts folder not found; using the system's monospace font");
}
}

int main(int argc, char *argv[])
{
    // The look is all ours: never a platform style or theme.
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qunsetenv("QT_QPA_PLATFORMTHEME");

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("win11terminal"));
    app.setOrganizationName(QStringLiteral("pedro"));
    app.setDesktopFileName(QStringLiteral("org.pedro.win11terminal"));
    app.setApplicationVersion(QStringLiteral("0.9.1"));
    app.setWindowIcon(QIcon(QStringLiteral(":/data/icons/org.pedro.win11terminal.svg")));

    // The command line: options first, then `-e` or `--` and the program to run (the
    // convention of terminal emulators, so x-terminal-emulator style calls work).
    QStringList args = app.arguments();
    args.removeFirst();
    QStringList command;
    for (int i = 0; i < args.size(); ++i) {
        if (args[i] == QLatin1String("-e") || args[i] == QLatin1String("--command") || args[i] == QLatin1String("--")) {
            command = args.mid(i + 1);
            args = args.mid(0, i);
            break;
        }
    }
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Terminal emulator for Linux"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption directory({QStringLiteral("d"), QStringLiteral("working-directory")},
                                       QStringLiteral("Start in this folder."), QStringLiteral("folder"));
    const QCommandLineOption profile({QStringLiteral("p"), QStringLiteral("profile")},
                                     QStringLiteral("Open this profile (its name or guid)."), QStringLiteral("profile"));
    const QCommandLineOption maximized({QStringLiteral("M"), QStringLiteral("maximized")}, QStringLiteral("Start maximized."));
    const QCommandLineOption fullscreen({QStringLiteral("F"), QStringLiteral("fullscreen")}, QStringLiteral("Start in full screen."));
    const QCommandLineOption hold(QStringLiteral("hold"),
                                  QStringLiteral("Keep the terminal open when its program ends (the default with -e)."));
    const QCommandLineOption noHold(QStringLiteral("no-hold"),
                                    QStringLiteral("Close the terminal when its program ends well, also with -e."));
    parser.addOptions({directory, profile, maximized, fullscreen, hold, noHold});
    parser.addPositionalArgument(QStringLiteral("command"), QStringLiteral("Program to run instead of the shell (after -e or --)."),
                                 QStringLiteral("[-e command [args...]]"));
    parser.process(QStringList{app.arguments().first()} + args);
    if (command.isEmpty()) {
        command = parser.positionalArguments();
    }
    loadFonts();

    const QString program = command.isEmpty() ? QString() : command.takeFirst();
    // What the first terminal does when its program ends: a program named here stays on screen
    // with its last words (a script run from a file manager), a plain shell closes as before.
    const QString endMode = parser.isSet(hold)     ? QStringLiteral("hold")
                          : parser.isSet(noHold)   ? QStringLiteral("nohold")
                          : !program.isEmpty()     ? QStringLiteral("command")
                                                   : QString();

    catchQuitSignals(&app);
    int code = 0;
    {
        QQmlApplicationEngine engine;
        LanguageManager::instance()->init(&engine);
        engine.addImportPath(QStringLiteral("qrc:/"));
        engine.setInitialProperties({
            {QStringLiteral("program"), program},
            {QStringLiteral("arguments"), command},
            {QStringLiteral("workingDirectory"), parser.value(directory)},
            {QStringLiteral("inheritedDirectory"), startedIn()},
            {QStringLiteral("endMode"), endMode},
            {QStringLiteral("profileName"), parser.value(profile)},
            {QStringLiteral("startMaximized"), parser.isSet(maximized)},
            {QStringLiteral("startFullscreen"), parser.isSet(fullscreen)},
        });
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        engine.loadFromModule("Win11Terminal", "Main");
#else
        engine.load(QUrl(QStringLiteral("qrc:/Win11Terminal/qml/Main.qml")));
#endif
        if (engine.rootObjects().isEmpty()) {
            return 1;
        }
        for (auto *o : engine.rootObjects()) {
            if (auto *w = qobject_cast<QQuickWindow*>(o)) {
                w->show();
                w->raise();
                w->requestActivate();
            }
        }
        code = app.exec();
    } // the engine goes here: windows, terminals (their programs get SIGHUP), singletons
    if (g_quitSignal) {
        // Ended by a signal: say so to whoever started us, the way a shell does (status 128 + n).
        const int sig = g_quitSignal;
        ::signal(sig, SIG_DFL);
        ::raise(sig);
    }
    return code;
}
