#include "VrEnvironment.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace
{
    QElapsedTimer &cacheTimer()
    {
        static QElapsedTimer timer;
        return timer;
    }

    QString openvrPathsFile()
    {
        return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/openvr/openvrpaths.vrpath"_L1;
    }

    QString openXrArchSuffix()
    {
#if defined(__x86_64__)
        return "x86_64"_L1;
#elif defined(__aarch64__)
        return "aarch64"_L1;
#elif defined(__i386__)
        return "i686"_L1;
#elif defined(__arm__)
        return "arm"_L1;
#else
        return {};
#endif
    }

    QStringList openXrConfigDirs()
    {
        QStringList dirs;
        if (const auto user = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation); !user.isEmpty())
            dirs << user;
        const auto xdgDirs = qEnvironmentVariable("XDG_CONFIG_DIRS");
        const auto systemDirs = xdgDirs.isEmpty() ? QStringList{"/etc/xdg"_L1} : xdgDirs.split(u':', Qt::SkipEmptyParts);
        for (const auto &dir : systemDirs)
            if (!dirs.contains(dir))
                dirs << dir;
        return dirs;
    }

    QStringList openXrActiveRuntimeCandidates()
    {
        QStringList candidates;
        const auto arch = openXrArchSuffix();
        for (const auto &base : openXrConfigDirs())
        {
            const auto dir = base + "/openxr/1"_L1;
            if (!arch.isEmpty())
                candidates << dir + "/active_runtime."_L1 + arch + ".json"_L1;
            candidates << dir + "/active_runtime.json"_L1;
        }
        return candidates;
    }

    QString openXrActiveRuntimeFile()
    {
        const auto candidates = openXrActiveRuntimeCandidates();
        for (const auto &path : candidates)
            if (QFileInfo::exists(path))
                return path;
        return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/openxr/1/active_runtime.json"_L1;
    }

    QString readText(const QString &path)
    {
        QFile file{path};
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return QString::fromUtf8(file.readAll());
    }

    bool dirExists(const QString &path)
    {
        return !path.isEmpty() && QFileInfo{path}.isDir();
    }

    bool fileExists(const QString &path)
    {
        return !path.isEmpty() && QFileInfo{path}.isFile();
    }

    // OpenXR runtime manifests store library_path relative to the manifest file.
    // WiVRn's active_runtime.json is a symlink into the Flatpak, and the library
    // walks up from that real file, not from ~/.config/openxr/1.
    QString resolveRuntimeLibrary(const QString &libraryPath, const QString &manifestPath)
    {
        if (libraryPath.isEmpty() || QFileInfo{libraryPath}.isAbsolute() || manifestPath.isEmpty())
            return libraryPath;
        const QFileInfo manifest{manifestPath};
        const QString canonical = manifest.canonicalFilePath();
        const QString base = QFileInfo{canonical.isEmpty() ? manifest.absoluteFilePath() : canonical}.absolutePath();
        return QDir::cleanPath(base + QLatin1Char('/') + libraryPath);
    }

    bool hasValidOpenXrManifest(const QString &manifestJson, const QString &manifestPath)
    {
        if (manifestJson.isEmpty())
            return false;
        const auto doc = QJsonDocument::fromJson(manifestJson.toUtf8());
        if (!doc.isObject())
            return false;
        const auto runtime = doc.object().value("runtime"_L1).toObject();
        const auto library = runtime.value("library_path"_L1).toString().trimmed();
        if (library.isEmpty())
            return false;
        // A bare filename (no '/') is resolved by the dynamic linker (dlopen) via system library paths.
        if (!library.contains(u'/'))
            return true;
        return fileExists(resolveRuntimeLibrary(library, manifestPath));
    }
} // namespace

QString VrEnvironment::Test::openVrRuntimeDirectory(const QString &vrpathJson, const QString &vrOverride)
{
    // An explicit runtime override (xrizer, OpenComposite) counts when it points
    // somewhere real. It is checked first so a stale vrpath file can't hide it.
    if (dirExists(vrOverride))
        return vrOverride;

    if (vrpathJson.isEmpty())
        return {};
    const auto doc = QJsonDocument::fromJson(vrpathJson.toUtf8());
    if (!doc.isObject())
        return {};
    const auto runtime = doc.object().value("runtime"_L1);
    // vrpathreg writes "runtime" as an array of candidate directories.
    const auto candidates = runtime.isArray() ? runtime.toArray() : QJsonArray{runtime};
    for (const auto &candidate : candidates)
    {
        if (candidate.isString() && dirExists(candidate.toString()))
            return candidate.toString();
    }
    return {};
}

bool VrEnvironment::Test::hasOpenVrRuntime(const QString &vrpathJson, const QString &vrOverride)
{
    return !openVrRuntimeDirectory(vrpathJson, vrOverride).isEmpty();
}

bool VrEnvironment::Test::hasOpenXrRuntime(const QString &activeRuntimeJson,
                                           const QString &xrRuntimeJson,
                                           const QString &activeRuntimePath)
{
    // XR_RUNTIME_JSON bypasses the active_runtime.json lookup entirely — even when it points to a
    // missing or invalid manifest, the OpenXR loader does not fall back to active_runtime.json.
    if (!xrRuntimeJson.isEmpty())
    {
        if (!fileExists(xrRuntimeJson))
            return false;
        return hasValidOpenXrManifest(readText(xrRuntimeJson), xrRuntimeJson);
    }

    return hasValidOpenXrManifest(activeRuntimeJson, activeRuntimePath);
}

QString VrEnvironment::Test::openXrRuntimeName(const QString &activeRuntimeJson)
{
    const auto doc = QJsonDocument::fromJson(activeRuntimeJson.toUtf8());
    if (!doc.isObject())
        return {};
    return doc.object().value("runtime"_L1).toObject().value("name"_L1).toString();
}

void VrEnvironment::invalidate()
{
    cacheTimer().invalidate();
}

VrEnvironment::Status VrEnvironment::detect()
{
    // GameStatus asks once per game on every status refresh; the library can hold
    // a hundred games, so answers are kept while the files stay put. Only the UI
    // thread uses this.
    static Status cached;
    auto &timer = cacheTimer();
    if (timer.isValid() && timer.elapsed() < 2000)
        return cached;
    timer.start();

    const auto vrOverride = QString::fromLocal8Bit(qgetenv("VR_OVERRIDE"));
    const auto xrRuntimeJson = QString::fromLocal8Bit(qgetenv("XR_RUNTIME_JSON"));

    const auto vrpathJson = readText(openvrPathsFile());
    const auto activePath = openXrActiveRuntimeFile();
    const auto activeJson = readText(activePath);

    cached.openVrRuntimePath = Test::openVrRuntimeDirectory(vrpathJson, vrOverride);
    cached.hasOpenVr = !cached.openVrRuntimePath.isEmpty();
    cached.openVrFromOverride = cached.hasOpenVr && dirExists(vrOverride);
    cached.hasOpenXr = Test::hasOpenXrRuntime(activeJson, xrRuntimeJson, activePath);
    // Prefer the override's manifest name when one is forced, otherwise the
    // registered runtime's own name ("SteamVR", "Monado", ...).
    cached.openXrFromOverride = cached.hasOpenXr && !xrRuntimeJson.isEmpty();
    if (cached.openXrFromOverride)
        cached.activeRuntimeName = Test::openXrRuntimeName(readText(xrRuntimeJson));
    else if (cached.hasOpenXr)
        cached.activeRuntimeName = Test::openXrRuntimeName(activeJson);
    else
        cached.activeRuntimeName.clear();
    return cached;
}

QString VrEnvironment::Status::summary() const
{
    QString openVr = "no OpenVR runtime"_L1;
    if (hasOpenVr)
    {
        const auto name = QFileInfo{openVrRuntimePath}.fileName();
        openVr = openVrFromOverride ? "OpenVR %1 (%2, VR_OVERRIDE)"_L1.arg(name, openVrRuntimePath) :
                                      "OpenVR %1 (%2)"_L1.arg(name, openVrRuntimePath);
    }

    QString openXr;
    if (!hasOpenXr)
        openXr = "no OpenXR runtime"_L1;
    else if (openXrFromOverride)
        openXr = "OpenXR %1 (XR_RUNTIME_JSON)"_L1.arg(activeRuntimeName.isEmpty() ? "installed"_L1 : activeRuntimeName);
    else
        openXr = "OpenXR "_L1 + (activeRuntimeName.isEmpty() ? "installed"_L1 : activeRuntimeName);
    return openVr + ", "_L1 + openXr;
}

bool VrEnvironment::isProtonWineBinary(const QString &wineBinary)
{
    QDir dir = QFileInfo{wineBinary}.dir();
    if (dir.dirName() != "bin"_L1 && dir.dirName() != "bin-arm64"_L1)
        return false;
    if (!dir.cdUp())
        return false;
    return dir.dirName() == "files"_L1 || dir.dirName() == "dist"_L1;
}

bool VrEnvironment::looksLikeProtonPrefix(const QString &prefix)
{
    if (prefix.isEmpty())
        return false;
    // Proton keeps <compatdata>/<id>/{pfx,config_info,version}. A plain Wine
    // prefix has neither sibling.
    const auto clean = QDir::cleanPath(prefix);
    const auto parent = QFileInfo{clean}.absolutePath();
    if (QFileInfo{clean}.fileName() == "pfx"_L1)
        return QFileInfo::exists(parent + "/config_info"_L1) || QFileInfo::exists(parent + "/version"_L1);
    return QFileInfo::exists(clean + "/config_info"_L1) || clean.contains("/compatdata/"_L1);
}

QStringList VrEnvironment::watchedFiles()
{
    QStringList files{openvrPathsFile()};
    files << QFileInfo{openvrPathsFile()}.absolutePath();
    for (const auto &candidate : openXrActiveRuntimeCandidates())
    {
        files << candidate << QFileInfo{candidate}.absolutePath();
    }
    files.removeDuplicates();
    return files;
}
