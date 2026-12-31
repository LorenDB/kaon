#include "Game.h"

#include <algorithm>
#include <functional>

#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMutex>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QtEndian>

#include "Aptabase.h"
#include "GameStatus.h"
#include "GamesFilterModel.h"
#include "LaunchOptions.h"
#include "Steam.h"
#include "Wine.h"

Q_LOGGING_CATEGORY(GameLaunchLog, "game.launch")
Q_LOGGING_CATEGORY(GameSettingsLog, "game.settings")

namespace
{
    // What settingsId() puts before a game's id. Empty for Steam, whose ids stay bare.
    QLatin1StringView settingsIdStore(Game::Store store)
    {
        switch (store)
        {
        case Game::Store::Steam:
            return {};
        case Game::Store::Itch:
            return "itch"_L1;
        case Game::Store::Heroic:
            return "heroic"_L1;
        case Game::Store::Custom:
            return "custom"_L1;
        case Game::Store::Epic:
            return "epic"_L1;
        }
        return {};
    }

    // Every key below path, relative to it, and an empty name when path is a key itself
    QStringList keysUnder(QSettings &settings, const QString &path)
    {
        QStringList keys;
        if (settings.contains(path))
            keys << QString{};
        settings.beginGroup(path);
        keys += settings.allKeys();
        settings.endGroup();
        return keys;
    }

    QString keyBelow(const QString &path, const QString &key)
    {
        return key.isEmpty() ? path : path + '/' + key;
    }

    // Moves the records one game kept at from in settings to to, when they can only be its own. roots are the folders
    // its files are in. Only a number can be a Steam app id: unless every file listed is inside roots, those records
    // stay when Steam has a game with that id, and wait while Steam's games aren't known. Returns false when they wait.
    bool moveLegacyRecords(QSettings &settings,
                           const QString &from,
                           const QString &to,
                           const QString &oldId,
                           const QStringList &roots,
                           const std::optional<QSet<QString>> &steamIds)
    {
        const auto keys = keysUnder(settings, from);
        if (keys.isEmpty())
            return true;
        if (!keysUnder(settings, to).isEmpty())
        {
            qCInfo(GameSettingsLog) << "Left" << from << "alone:" << to << "already has records";
            return true;
        }

        QStringList paths;
        for (const auto &key : keys)
            for (const auto &value : settings.value(keyBelow(from, key)).toStringList())
                if (value.startsWith('/'_L1))
                    paths << QDir::cleanPath(value);
        const auto inside = [&roots](const QString &path) {
            return std::any_of(roots.cbegin(), roots.cend(), [&path](const QString &root) {
                return path == root || path.startsWith(root + '/');
            });
        };

        // Steam's ids are all digits, so only a numeric id can hold another game's records. Files inside this game's
        // folders or prefix show they are this game's; otherwise the id is this game's alone when Steam doesn't use it.
        const bool numeric = std::all_of(oldId.cbegin(), oldId.cend(), [](QChar c) { return c.isDigit(); });
        if (numeric && (paths.isEmpty() || !std::all_of(paths.cbegin(), paths.cend(), inside)))
        {
            if (!steamIds)
                return false;
            if (steamIds->contains(oldId))
            {
                qCInfo(GameSettingsLog) << "Left" << from << "where it is: Steam has a game with that id too";
                return true;
            }
        }

        for (const auto &key : keys)
            settings.setValue(keyBelow(to, key), settings.value(keyBelow(from, key)));
        settings.remove(from);
        qCInfo(GameSettingsLog) << "Moved" << from << "to" << to;
        return true;
    }

    // e_machine from the header of an ELF file, or 0 if it isn't one
    quint16 elfMachine(QFile &raw)
    {
        QDataStream ds(&raw);
        ds.setByteOrder(QDataStream::LittleEndian); // Initial read is fixed

        // Verify ELF magic number
        raw.seek(0);
        quint32 magic;
        ds >> magic;
        if (magic != 0x464C457F)
            return 0;

        // Read class (32/64 bit)
        raw.seek(4);
        quint8 elfClass;
        ds >> elfClass;
        if (elfClass != 1 && elfClass != 2)
            return 0;

        // Read data encoding (endianness)
        quint8 data;
        ds >> data;
        if (data == 1)
            ds.setByteOrder(QDataStream::LittleEndian);
        else if (data == 2)
            ds.setByteOrder(QDataStream::BigEndian);
        else
            return 0; // invalid encoding

        // Skip to e_machine (offset 18)
        raw.seek(18);
        quint16 machine;
        ds >> machine;
        return machine;
    }

    // Some games (e.g. Portal 2) ship a shell script as their Linux launch option, which then starts a binary next to
    // it. Returns the files the script names, or nothing if this isn't a script.
    QStringList filesNamedByScript(QFile &raw)
    {
        raw.seek(0);
        const auto script = raw.read(64 * 1024);
        if (!script.startsWith("#!"_ba))
            return {};

        // Variables are dropped, so "$DIR/bin/game" leaves /bin/game. Every name is then tried relative to the script.
        static const QRegularExpression variable{R"(\$\{[^}]*\}|\$\w+)"_L1};
        static const QRegularExpression pathLike{R"([\w.+\-/]+)"_L1};
        const auto text = QString::fromLatin1(script).replace(variable, " "_L1);
        const auto dir = QFileInfo{raw}.absolutePath();
        QSet<QString> seen;
        QStringList files;
        for (const auto &match : pathLike.globalMatch(text))
        {
            const auto name = match.captured();
            if (seen.contains(name))
                continue;
            seen.insert(name);

            if (const auto path = dir + '/' + name; QFileInfo{path}.isFile())
                files << path;
        }
        return files;
    }

    // The e_machine the ELF files named in a launch script agree on, or 0 if this isn't a script, it names none, or they
    // differ.
    quint16 elfMachineStartedByScript(QFile &raw)
    {
        quint16 machine = 0;
        for (const auto &path : filesNamedByScript(raw))
        {
            QFile candidate{path};
            if (!candidate.open(QFile::ReadOnly))
                continue;
            const auto found = elfMachine(candidate);
            if (found == 0)
                continue;
            if (machine != 0 && found != machine)
                return 0;
            machine = found;
        }
        return machine;
    }

    // Folders that can hold an engine, anticheat, or upscaler sign. Content, paks, and movies are not in
    // this list: descending into those is what made a large game on a slow drive stall the library scan.
    bool descendForProbe(const QString &name)
    {
        const auto lower = name.toLower();
        static const QStringList exact{"bin"_L1,
                                       "binaries"_L1,
                                       "win64"_L1,
                                       "win32"_L1,
                                       "x64"_L1,
                                       "x64_retail"_L1,
                                       "linux"_L1,
                                       "linux32"_L1,
                                       "linux64"_L1,
                                       "osx64"_L1,
                                       "server"_L1,
                                       "engine"_L1,
                                       "plugins"_L1,
                                       "runtime"_L1,
                                       "thirdparty"_L1,
                                       "easyanticheat"_L1,
                                       "eaanticheat"_L1,
                                       "battleye"_L1,
                                       "blackcipher"_L1,
                                       "anticheatexpert"_L1,
                                       "aceantibotclient"_L1,
                                       "fredaikisanticheat"_L1,
                                       "hshield"_L1,
                                       "punkbuster"_L1,
                                       "gameguard"_L1,
                                       "xigncode"_L1,
                                       "dlss"_L1,
                                       "ngx"_L1,
                                       "streamline"_L1,
                                       "fidelityfx"_L1,
                                       "xess"_L1,
                                       "nvidia"_L1,
                                       "nvngx"_L1};
        if (exact.contains(lower))
            return true;
        return lower == "nvdlss"_L1 || lower.startsWith("fsr"_L1) || lower.contains("fidelityfx"_L1) ||
               lower.startsWith("xess"_L1);
    }

    bool walkDirAncestors(const QString &installDir,
                          const QString &startDir,
                          const std::function<bool(const QString &dir)> &visit)
    {
        const auto rooted = QDir::cleanPath(installDir);
        for (auto dir = QDir::cleanPath(startDir); !dir.isEmpty();)
        {
            if (visit(dir))
                return true;
            if (!rooted.isEmpty() && dir == rooted)
                break;
            const auto parent = QFileInfo{dir}.absolutePath();
            if (parent == dir)
                break;
            dir = QDir::cleanPath(parent);
            if (!rooted.isEmpty() && dir != rooted && !dir.startsWith(rooted + '/'_L1))
                break;
        }
        return false;
    }

    bool walkDirsFromExecutables(const QString &installDir,
                                 const QMap<int, Game::LaunchOption> &executables,
                                 bool alsoWalkInstallDir,
                                 const std::function<bool(const QString &dir)> &visit)
    {
        const auto rooted = QDir::cleanPath(installDir);
        QSet<QString> starts;
        for (const auto &exe : std::as_const(executables))
        {
            if (!exe.executable.isEmpty())
                starts.insert(QDir::cleanPath(QFileInfo{exe.executable}.absolutePath()));
        }
        if (alsoWalkInstallDir && !rooted.isEmpty())
            starts.insert(rooted);

        QSet<QString> visited;
        for (const auto &start : std::as_const(starts))
        {
            if (walkDirAncestors(installDir, start, [&](const QString &dir) {
                    if (visited.contains(dir))
                        return false;
                    visited.insert(dir);
                    return visit(dir);
                }))
                return true;
        }
        return false;
    }

    bool dirHasUnrealEngineTree(const QString &dir)
    {
        const auto engineDir = Game::resolveWindowsPath(dir, "Engine"_L1);
        if (QFileInfo fi{engineDir}; !fi.exists() || !fi.isDir())
            return false;

        const auto binariesDir = Game::resolveWindowsPath(engineDir, "Binaries"_L1);
        if (QFileInfo fi{binariesDir}; fi.exists() && fi.isDir())
        {
            for (const auto &platform : {"Win64"_L1, "Win32"_L1, "Linux"_L1, "ThirdParty"_L1})
            {
                if (QFileInfo sub{Game::resolveWindowsPath(binariesDir, platform)}; sub.exists() && sub.isDir())
                    return true;
            }
        }

        const auto shadersBinaries = Game::resolveWindowsPath(engineDir, "Shaders/Binaries"_L1);
        if (QFileInfo fi{shadersBinaries}; fi.exists() && fi.isDir())
            return true;
        return false;
    }

    bool detectUnrealEngine(const QString &installDir, const QMap<int, Game::LaunchOption> &executables)
    {
        return walkDirsFromExecutables(
            installDir, executables, true, [](const QString &dir) { return dirHasUnrealEngineTree(dir); });
    }

    bool isSourceEngineFile(const QString &name)
    {
        const auto lower = name.toLower();
        return lower == "vphysics.dll"_L1 || lower == "vphysics.so"_L1 || lower == "vphysics.dylib"_L1 ||
               lower == "bsppack.dll"_L1 || lower == "bsppack.so"_L1 || lower == "bsppack.dylib"_L1;
    }

    bool dirHasSourceEngineFiles(const QString &dir)
    {
        const auto files = QDir{dir}.entryList(QDir::Files);
        return std::any_of(files.cbegin(), files.cend(), isSourceEngineFile);
    }

    bool detectSourceEngine(const QString &installDir, const QMap<int, Game::LaunchOption> &executables)
    {
        return walkDirsFromExecutables(
            installDir, executables, true, [](const QString &dir) { return dirHasSourceEngineFiles(dir); });
    }

    bool isGodotEntry(const QString &name, bool isDir)
    {
        const auto lower = name.toLower();
        if (lower.startsWith("godotsteam"_L1) || lower.startsWith("libgodotsteam"_L1) ||
            lower.startsWith("steamsdk-godot"_L1) || lower.startsWith("libsteamsdk-godot"_L1))
            return true;
        if (isDir)
            return false;
        return lower == "project.godot"_L1 || lower == "godotsharp.dll"_L1;
    }

    bool dirHasGodotMarkers(const QString &dir)
    {
        for (const auto &fi : QDir{dir}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot))
        {
            const auto name = fi.fileName();
            if (isGodotEntry(name, fi.isDir()))
                return true;
            // Godot 4 C#/.NET exports place GodotSharp.dll in data_<Project>_<os>_<arch>/ next to the executable.
            if (fi.isDir() && name.startsWith("data_"_L1, Qt::CaseInsensitive) &&
                QFileInfo{Game::resolveWindowsPath(fi.absoluteFilePath(), "GodotSharp.dll"_L1)}.isFile())
                return true;
        }
        return false;
    }

    bool dirHasGodotPck(const QString &dir, const QString &pckName)
    {
        for (const auto &fi : QDir{dir}.entryInfoList(QDir::Files))
        {
            if (fi.fileName().compare(pckName, Qt::CaseInsensitive) == 0)
                return true;
        }
        return false;
    }

    // Unity writes its version near the start of these files, e.g. "2019.4.30f1". The same files Rai Pal reads:
    // https://github.com/Raicuparta/rai-pal/blob/51157fdae6b1d87760580d85082ccd5026bb0320/backend/core/src/game_engines/unity.rs
    QVersionNumber unityVersion(const QString &dataDir)
    {
        static const QRegularExpression version{R"((\d+)\.(\d+)\.(\d+)[abfp]\d+)"_L1};
        for (const auto name : {"globalgamemanagers"_L1, "mainData"_L1, "data.unity3d"_L1})
        {
            QFile file{Game::resolveWindowsPath(dataDir, name)};
            if (!file.open(QFile::ReadOnly))
                continue;
            const auto match = version.match(QString::fromLatin1(file.read(4096)));
            if (match.hasMatch())
                return {match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt()};
        }
        return {};
    }

    bool isUnityFile(const QString &name)
    {
        const auto lower = name.toLower();
        return lower == "unityplayer.dll"_L1 || lower == "unityplayer.dylib"_L1 || lower == "unityplayer.so"_L1 ||
               lower == "unityengine.dll"_L1 || lower == "unityengine.dylib"_L1 || lower == "globalgamemanagers.assets"_L1 ||
               lower == "unitycrashhandler64.exe"_L1 || lower == "unitycrashhandler32.exe"_L1;
    }

    bool isUnityDataDir(const QString &dataDir)
    {
        for (const auto &rel : {"globalgamemanagers.assets"_L1,
                                "Managed/UnityEngine.dll"_L1,
                                "Managed/UnityEngine.CoreModule.dll"_L1,
                                "il2cpp_data/Metadata/global-metadata.dat"_L1})
        {
            if (QFileInfo{Game::resolveWindowsPath(dataDir, rel)}.isFile())
                return true;
        }
        return false;
    }

    // Godot's "Embed PCK" export appends the game's data to the executable, so there is no .pck file. The file then
    // ends with the size of that data and "GDPC", the magic the data itself starts with. Signing a Windows build adds
    // the signature after that, and there the PE section named "pck" points at the data instead. Godot's loader looks
    // in the same two places:
    // https://github.com/godotengine/godot/blob/1b16fd14e4ce73de1113ea04479fd09b227e9cd7/core/io/file_access_pack.cpp#L233-L280
    bool hasEmbeddedGodotPck(QFile &raw)
    {
        static const auto magic = "GDPC"_ba;

        // The size counts from the start of the data up to the size itself
        const auto end = raw.size();
        if (end >= 16 && raw.seek(end - 12))
        {
            if (const auto trailer = raw.read(12); trailer.size() == 12 && trailer.endsWith(magic))
            {
                const auto dataSize = qFromLittleEndian<quint64>(trailer.constData());
                if (dataSize <= quint64(end - 12) && raw.seek(end - 12 - qint64(dataSize)) && raw.read(4) == magic)
                    return true;
            }
        }

        if (!raw.seek(0))
            return false;
        const auto dos = raw.read(0x40);
        if (dos.size() != 0x40 || !dos.startsWith("MZ"_ba))
            return false;
        const auto peOffset = qFromLittleEndian<quint32>(dos.constData() + 0x3C);
        if (!raw.seek(peOffset))
            return false;
        // Signature, then the file header: NumberOfSections at 6, SizeOfOptionalHeader at 20
        const auto pe = raw.read(24);
        if (pe.size() != 24 || !pe.startsWith(QByteArrayView{"PE\0\0", 4}))
            return false;
        const auto sections = qMin<quint16>(qFromLittleEndian<quint16>(pe.constData() + 6), 96);
        if (!raw.seek(qint64(peOffset) + 24 + qFromLittleEndian<quint16>(pe.constData() + 20)))
            return false;

        // Section headers are 40 bytes: the name, then PointerToRawData at 20
        const auto table = raw.read(sections * 40);
        for (qsizetype at = 0; at + 40 <= table.size(); at += 40)
        {
            if (qstrncmp(table.constData() + at, "pck", 4) != 0)
                continue;
            // The data can start up to 7 bytes in when its alignment differs from the section's
            const auto data = qFromLittleEndian<quint32>(table.constData() + at + 20);
            return data != 0 && raw.seek(data) && raw.read(11).contains(magic);
        }
        return false;
    }

    // A Linux launch option is often a script that starts the game binary, so the files it names count too
    bool executableEmbedsGodotPck(const QString &executable)
    {
        QFile raw{executable};
        if (!raw.open(QFile::ReadOnly))
            return false;
        if (hasEmbeddedGodotPck(raw))
            return true;
        const auto started = filesNamedByScript(raw);
        return std::any_of(started.cbegin(), started.cend(), [](const QString &path) {
            QFile file{path};
            return file.open(QFile::ReadOnly) && hasEmbeddedGodotPck(file);
        });
    }

    bool detectGodotEngine(const QString &installDir, const QMap<int, Game::LaunchOption> &executables)
    {
        if (walkDirsFromExecutables(
                installDir, executables, true, [](const QString &dir) { return dirHasGodotMarkers(dir); }))
            return true;
        for (const auto &opt : std::as_const(executables))
        {
            if (opt.executable.isEmpty())
                continue;
            const QFileInfo exe{opt.executable};
            const auto pck = exe.completeBaseName() + ".pck"_L1;
            if (walkDirAncestors(
                    installDir, exe.absolutePath(), [&](const QString &dir) { return dirHasGodotPck(dir, pck); }))
                return true;
        }
        return std::any_of(executables.cbegin(), executables.cend(), [](const Game::LaunchOption &opt) {
            return !opt.executable.isEmpty() && executableEmbedsGodotPck(opt.executable);
        });
    }

    bool detectUnityEngine(const QString &installDir,
                           const QMap<int, Game::LaunchOption> &executables,
                           QVersionNumber *versionOut)
    {
        const auto unityInDir = [&](const QString &dir, const QStringList &dataNames) {
            const auto entries = QDir{dir}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
            QStringList otherDataDirs;
            bool hasUnityFile = false;
            for (const auto &fi : entries)
            {
                const auto fileName = fi.fileName();
                if (fi.isDir())
                {
                    const bool matchesExe = std::any_of(dataNames.cbegin(), dataNames.cend(), [&](const QString &name) {
                        return fileName.compare(name + "_Data"_L1, Qt::CaseInsensitive) == 0;
                    });
                    if (matchesExe)
                    {
                        if (versionOut != nullptr)
                            *versionOut = unityVersion(fi.absoluteFilePath());
                        return true;
                    }
                    if (fileName.endsWith("_Data"_L1, Qt::CaseInsensitive))
                        otherDataDirs << fi.absoluteFilePath();
                }
                else if (!hasUnityFile && isUnityFile(fileName))
                {
                    hasUnityFile = true;
                }
            }
            for (const auto &dataPath : std::as_const(otherDataDirs))
            {
                if (hasUnityFile || isUnityDataDir(dataPath))
                {
                    if (versionOut != nullptr)
                        *versionOut = unityVersion(dataPath);
                    return true;
                }
            }
            return hasUnityFile;
        };

        for (const auto &opt : std::as_const(executables))
        {
            if (opt.executable.isEmpty())
                continue;
            const QFileInfo exe{opt.executable};
            const QStringList names{exe.completeBaseName(), exe.baseName()};
            if (walkDirAncestors(installDir, exe.absolutePath(), [&](const QString &dir) { return unityInDir(dir, names); }))
                return true;
        }

        const auto rooted = QDir::cleanPath(installDir);
        if (!rooted.isEmpty())
            return walkDirAncestors(installDir, rooted, [&](const QString &dir) { return unityInDir(dir, {}); });
        return false;
    }

    bool anticheatHit(const QString &name, const QString &path, bool isDir)
    {
        const auto lower = name.toLower();
        if (isDir)
            return lower == "anticheatexpert"_L1 || lower == "aceantibotclient"_L1 || lower == "fredaikisanticheat"_L1 ||
                   lower == "punkbuster"_L1;
        static const QStringList files{"anybrainsdk.dll"_L1,
                                       "cerebro.dll"_L1,
                                       "beservice.exe"_L1,
                                       "beservice_x64.exe"_L1,
                                       "blackcall.aes"_L1,
                                       "blackcall64.aes"_L1,
                                       "blackcat64.sys"_L1,
                                       "easyanticheat_setup.exe"_L1,
                                       "easyanticheat_eos_setup.exe"_L1,
                                       "easyanticheat.dll"_L1,
                                       "easyanticheat_x64.dll"_L1,
                                       "eac_server64.dll"_L1,
                                       "eaanticheat.installer.exe"_L1,
                                       "equ8_conf.json"_L1,
                                       "gameguard.des"_L1,
                                       "neacsafe64.sys"_L1,
                                       "neacsafe64_ex.sys"_L1,
                                       "nep2.dll"_L1,
                                       "pnkbstra.exe"_L1,
                                       "pbsvc.exe"_L1,
                                       "pbsv.dll"_L1,
                                       "randgrid.sys"_L1,
                                       "tp3helper.exe"_L1};
        return files.contains(lower) || lower.endsWith(".xem"_L1) ||
               path.endsWith("/HShield/HSInst.dll"_L1, Qt::CaseInsensitive);
    }

    void noteUpscaler(bool &dlss, bool &fsr, bool &xess, const QString &name, bool isDir)
    {
        if (dlss && fsr && xess)
            return;
        const auto lower = name.toLower();
        if (!isDir && lower.endsWith(".dll"_L1))
        {
            if (!dlss)
                dlss = lower.contains("dlss"_L1) || lower == "sl.dll"_L1;
            if (!xess)
                xess = lower.contains("xess"_L1);
            if (!fsr)
                fsr = lower.contains("fidelityfx"_L1) || lower.startsWith("ffx_"_L1) || lower.contains("amd_fsr"_L1) ||
                      lower.contains("fsr"_L1);
        }
        if (isDir)
        {
            if (!dlss)
                dlss = lower == "dlss"_L1 || lower == "ngx"_L1 || lower == "streamline"_L1 || lower == "nvdlss"_L1;
            if (!fsr)
                fsr = lower.startsWith("fsr"_L1) || lower == "fidelityfx"_L1 || lower.contains("fidelityfx"_L1);
            if (!xess)
                xess = lower.startsWith("xess"_L1);
        }
    }

    bool dirHasUnrealShippingExecutable(const QString &dir)
    {
        const auto exes = QDir{dir}.entryList({"*.exe"_L1}, QDir::Files);
        return std::any_of(exes.cbegin(), exes.cend(), [](const QString &name) {
            return !Game::isUnrealHelperExecutable(name) && name.contains("Shipping"_L1, Qt::CaseInsensitive);
        });
    }

    bool dirHasUnrealGameExecutable(const QString &dir)
    {
        const auto exes = QDir{dir}.entryList({"*.exe"_L1}, QDir::Files);
        return std::any_of(
            exes.cbegin(), exes.cend(), [](const QString &name) { return !Game::isUnrealHelperExecutable(name); });
    }
} // namespace

Game::Game(QObject *parent)
    : QObject{parent}
{}

QString Game::settingsId() const
{
    // A Flatpak app id already belongs to one store
    if (!m_flatpakAppId.isEmpty())
        return legacySettingsId();
    const auto prefix = settingsIdStore(store());
    return prefix.isEmpty() ? m_id : QString{prefix} + '/' + m_id;
}

bool Game::migrateSettingsIds(Store store,
                              const QList<Game *> &games,
                              const std::optional<QSet<QString>> &steamIds,
                              bool complete)
{
    if (store == Store::Steam || games.isEmpty())
        return true;

    // Stores scan side by side. Each one's QSettings has to see what the last one moved.
    static QMutex mutex;
    QMutexLocker lock{&mutex};
    QSettings settings;
    const auto storeName = QString::fromLatin1(QMetaEnum::fromType<Store>().valueToKey(static_cast<quint64>(store)));
    const auto marker = "settingsIdMigration/"_L1 + storeName;
    if (settings.value(marker).toBool())
        return true;

    // Mod groups, and uevrConfigOwner, which holds a key per game. preferredMod and overrideNativeVr are keyed by store
    // as well.
    auto groups = settings.childGroups();
    groups.removeAll("preferredMod"_L1);
    groups.removeAll("overrideNativeVr"_L1);
    groups.removeAll("settingsIdMigration"_L1);

    // An id spelled like one of these would take that store's new records along with its own
    const auto spelledLikeStore = [](const QString &id) {
        for (const auto other : {Store::Itch, Store::Heroic, Store::Custom, Store::Epic})
            if (id == settingsIdStore(other))
                return true;
        return false;
    };

    bool waiting = false;
    for (const auto *game : games)
    {
        const auto oldId = game->legacySettingsId();
        const auto newId = game->settingsId();
        if (game->m_id.isEmpty() || oldId == newId || spelledLikeStore(oldId))
            continue;

        QStringList roots;
        for (const auto &root : game->layoutRoots())
            if (root.size() > 1)
                roots << root;
        // .NET and UEVR keep their records in the prefix
        if (const auto prefix = QDir::cleanPath(game->winePrefix()); prefix.size() > 1)
            roots << prefix;
        for (const auto &group : std::as_const(groups))
            if (!moveLegacyRecords(settings, group + '/' + oldId, group + '/' + newId, oldId, roots, steamIds))
                waiting = true;
        // The store is part of this key, so it can't be anyone else's
        moveLegacyRecords(settings,
                          "preferredMod/%1/%2"_L1.arg(storeName, oldId),
                          "preferredMod/%1/%2"_L1.arg(storeName, newId),
                          oldId,
                          {},
                          QSet<QString>{});

        // UEVR profile backups are kept in a folder named after the game and its settingsId, as UevrProfiles'
        // backupDirFor() spells it
        const auto backups = [game](const QString &id) {
            static const QRegularExpression unsafe{R"([^A-Za-z0-9 ._()+-])"_L1};
            auto name = game->name() + " ("_L1 + id + ')'_L1;
            name.replace(unsafe, "_"_L1);
            return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/uevr-profile-backups/"_L1 + name;
        };
        if (const auto from = backups(oldId), to = backups(newId); QFileInfo{from}.isDir() && !QFileInfo::exists(to))
        {
            if (QDir{}.rename(from, to))
                qCInfo(GameSettingsLog) << "Moved" << from << "to" << to;
            else
                qCWarning(GameSettingsLog) << "Could not move" << from << "to" << to;
        }
    }

    // A scan that missed some of the store's games tries again next time for them
    if (!waiting && complete)
        settings.setValue(marker, true);
    settings.sync();
    return !waiting;
}

std::optional<QSet<QString>> Game::steamIdsForMigration()
{
    const auto steam = Steam::instance();
    QSet<QString> ids;
    for (const auto *game : steam->games())
        ids.insert(game->id());
    // Only an answer once a scan has read the library, which waits for a Rescan when autoscan is off. Games shown from the
    // last session don't make one: a game installed since then would be missing.
    if (steam->storeRoot().isEmpty() || steam->hasPublishedScan())
        return ids;
    return std::nullopt;
}

void Game::whenSteamIdsKnown(QObject *context, const std::function<void()> &then)
{
    if (steamIdsForMigration())
    {
        then();
        return;
    }
    // Every rescan of a waiting store asks again. One callback each is enough: it rescans the store.
    static QSet<QObject *> waiting;
    if (waiting.contains(context))
        return;
    waiting.insert(context);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(Steam::instance(), &::Store::scanningChanged, context, [connection, context, then] {
        if (!steamIdsForMigration())
            return;
        QObject::disconnect(*connection);
        waiting.remove(context);
        then();
    });
}

QString Game::resolveWindowsPath(const QString &root, const QString &relative)
{
    auto path = root;
    for (const auto &part : QString{relative}.replace('\\'_L1, '/'_L1).split('/'_L1, Qt::SkipEmptyParts))
    {
        // Only look for another spelling when this one isn't there
        if (!QFileInfo::exists(path + '/' + part))
        {
            const auto entries = QDir{path}.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
            const auto match = std::find_if(entries.cbegin(), entries.cend(), [&part](const QString &entry) {
                return entry.compare(part, Qt::CaseInsensitive) == 0;
            });
            if (match != entries.cend())
            {
                path += '/' + *match;
                continue;
            }
        }
        path += '/' + part;
    }
    return path;
}

bool Game::hasArm64Wine() const
{
    QFile wine{m_wineBinary};
    return wine.open(QFile::ReadOnly) && elfMachine(wine) == 183; // EM_AARCH64
}

bool Game::hasValidWine() const
{
    if (m_wineBinary.isEmpty() || m_winePrefix.isEmpty())
        return false;
    if (QFileInfo wb{m_wineBinary}; !wb.exists() || !wb.isFile())
        return false;
    if (QFileInfo wp{m_winePrefix}; !wp.exists() || !wp.isDir())
        return false;

    return true;
}

bool Game::hasMultiplePlatforms() const
{
    if (m_executables.isEmpty())
        return false;

    Platform prev = m_executables.first().platform;
    for (const auto &exe : m_executables)
    {
        if (exe.platform != prev)
            return true;
        prev = exe.platform;
    }
    return false;
}

bool Game::hasLinuxBuild() const
{
    return std::any_of(
        m_executables.begin(), m_executables.end(), [](const auto &exe) { return exe.platform == Platform::Linux; });
}

Game::Platforms Game::platforms() const
{
    Platforms platforms;
    for (const auto &exe : m_executables)
        platforms |= exe.platform;
    return platforms;
}

Game::Platforms Game::installedPlatforms() const
{
    Platforms platforms;
    for (const auto &exe : m_executables)
        if (QFileInfo::exists(exe.executable))
            platforms |= exe.platform;
    return platforms;
}

QStringList Game::platformNames(Platforms platforms)
{
    QStringList names;
    if (platforms.testFlag(Platform::Windows))
        names << "Windows"_L1;
    if (platforms.testFlag(Platform::Linux))
        names << "Linux"_L1;
    if (platforms.testFlag(Platform::MacOS))
        names << "macOS"_L1;
    return names;
}

bool Game::runsWindowsBuild() const
{
    if (noWindowsSupport())
        return false;
    return !hasLinuxBuild() || !m_windowsBuildReason.isEmpty();
}

const Game::LaunchOption *Game::defaultExecutable() const
{
    const auto wanted = runsWindowsBuild() ? Platform::Windows : Platform::Linux;
    for (const auto &exe : m_executables)
        if (exe.platform == wanted && !exe.executable.isEmpty())
            return &exe;
    return nullptr;
}

void Game::setFromLastSession(bool state)
{
    if (m_fromLastSession == state)
        return;
    m_fromLastSession = state;
    emit fromLastSessionChanged();
}

bool Game::awaitingLibraryCheck() const
{
    return m_fromLastSession && GamesFilterModel::instance()->scanning();
}

void Game::launchExecutable(const LaunchOption &lo) const
{
    if (awaitingLibraryCheck())
    {
        qCInfo(GameLaunchLog) << "Not launching" << m_name << "until the library scan finishes";
        return;
    }
    qCInfo(GameLaunchLog) << "Launching" << lo.executable;

    const auto options = LaunchOptions::parse(GameStatus::instance()->launchOptions(this));
    if (lo.platform == Platform::Windows)
    {
        Wine::instance()->runInWine(m_name, this, lo.executable, options.arguments, [] {}, [] {}, false, {}, options.env);
        return;
    }
    if (lo.platform != Platform::Linux)
    {
        qCWarning(GameLaunchLog) << "Kaon can't start" << lo.executable << "on Linux";
        return;
    }

    auto process = new QProcess;
    const auto workDir = !m_installDir.isEmpty() ? m_installDir : QFileInfo{lo.executable}.absolutePath();
    process->setWorkingDirectory(workDir);
    // Nothing reads what the game prints, and QProcess would keep all of it in memory for as long as it runs
    process->setStandardOutputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    if (!options.env.isEmpty())
    {
        auto env = QProcessEnvironment::systemEnvironment();
        for (auto it = options.env.cbegin(); it != options.env.cend(); ++it)
            env.insert(it.key(), it.value());
        process->setProcessEnvironment(env);
    }
    connect(process, &QProcess::finished, process, &QObject::deleteLater);
    connect(process, &QProcess::finished, this, [process, exe = lo.executable] {
        if (process->exitCode() != 0)
            qCWarning(GameLaunchLog) << "Running" << exe << "failed with exit code" << process->exitCode() << "and error"
                                     << process->error();
    });
    connect(process, &QProcess::errorOccurred, process, [process, exe = lo.executable](QProcess::ProcessError err) {
        qCWarning(GameLaunchLog) << "Running" << exe << "encountered error" << err << process->errorString();
        if (err == QProcess::FailedToStart)
            process->deleteLater();
    });
    process->start(lo.executable, options.arguments);
}

bool Game::noWindowsSupport() const
{
    return std::all_of(
        m_executables.begin(), m_executables.end(), [](const auto &exe) { return exe.platform != Platform::Windows; });
}

QStringList Game::layoutRoots() const
{
    const auto installDir = QDir::cleanPath(m_installDir);
    QStringList roots{installDir};
    for (const auto &exe : std::as_const(m_executables))
    {
        if (exe.executable.isEmpty())
            continue;
        for (auto dir = QFileInfo{exe.executable}.absolutePath(); !roots.contains(dir); dir = QFileInfo{dir}.absolutePath())
        {
            roots << dir;
            // An executable outside the install directory has no path back up to it
            if (!dir.startsWith(installDir + '/'))
                break;
        }
    }
    return roots;
}

bool Game::isUnrealHelperExecutable(const QString &fileName)
{
    const auto lower = fileName.toLower();
    return lower.contains("crashreport"_L1) || lower.contains("crashsender"_L1) || lower.contains("prereq"_L1) ||
           lower.contains("cefsubprocess"_L1) || lower.contains("epicwebhelper"_L1) ||
           lower.contains("shadercompileworker"_L1) || lower.contains("unrealpak"_L1) ||
           lower.contains("bootstrappackagedgame"_L1);
}

QStringList Game::unrealBinaryDirs() const
{
    QStringList found;
    if (engine() != Engine::Unreal)
        return found;

    // A game that has both builds is started from the 64-bit one
    for (const auto platform : {"Binaries/Win64"_L1, "Binaries/Win32"_L1})
    {
        QStringList engineDirs;
        for (const auto &root : layoutRoots())
        {
            for (const auto &project : QDir{root}.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot))
            {
                const QDir binaries{resolveWindowsPath(project.absoluteFilePath(), platform)};
                if (!binaries.exists())
                    continue;
                const auto path = binaries.absolutePath();
                // Engine/Binaries usually holds only CrashReportClient and helpers, so ignore it unless it ships an
                // actual Shipping game binary (modular UE builds like Satisfactory, or Blueprint-only projects).
                if (project.fileName().compare("Engine"_L1, Qt::CaseInsensitive) == 0)
                {
                    if (dirHasUnrealShippingExecutable(path) && !engineDirs.contains(path))
                        engineDirs << path;
                    continue;
                }
                if (dirHasUnrealGameExecutable(path) && !found.contains(path))
                    found << path;
            }
        }
        const bool projectHasShipping = std::any_of(found.cbegin(), found.cend(), dirHasUnrealShippingExecutable);
        if (!projectHasShipping)
        {
            for (const auto &dir : std::as_const(engineDirs))
                if (!found.contains(dir))
                    found << dir;
        }
        if (!found.isEmpty())
            break;
    }
    return found;
}

QString Game::windowsBinaryDir(const LaunchOption &exe) const
{
    const QFileInfo launcher{exe.executable};
    const auto own = launcher.absolutePath();
    if (engine() != Engine::Unreal || own.contains("/Binaries/Win"_L1, Qt::CaseInsensitive))
        return own;

    const auto found = unrealBinaryDirs();

    // The launcher is named after the project, so that settles it when a game ships more than one
    if (found.size() > 1)
    {
        const auto named = found.filter('/'_L1 + launcher.completeBaseName() + "/Binaries/"_L1, Qt::CaseInsensitive);
        if (named.size() == 1)
            return named.constFirst();

        // A stub at the install root is not where UEVR or a dxgi hook has to go.
        QStringList shipping;
        for (const auto &dir : found)
        {
            if (dirHasUnrealShippingExecutable(dir))
                shipping << dir;
        }
        if (shipping.size() == 1)
            return shipping.constFirst();
    }
    return found.size() == 1 ? found.constFirst() : own;
}

const Game::InstallScan &Game::installScan() const
{
    // Listing the install root, each executable directory, and a few known child folders. .pck files count
    // only in those starting directories: the Godot fallback used to require the single data.pck in the
    // whole tree, and counting every .pck we happen to pass while descending would change that.
    if (!m_installScan)
    {
        InstallScan scan;
        if (!m_installDir.isEmpty() && QFileInfo{m_installDir}.isDir())
        {
            struct Frame
            {
                QString dir;
                int depth = 0;
                bool atRoot = false;
            };
            QSet<QString> seen;
            QList<Frame> pending;
            for (const auto &root : layoutRoots())
                pending.append({root, 8, true});

            while (!pending.isEmpty())
            {
                const auto frame = pending.takeLast();
                const auto clean = QDir::cleanPath(frame.dir);
                if (clean.isEmpty() || seen.contains(clean))
                    continue;
                seen.insert(clean);
                if (QFileInfo info{clean}; !info.exists() || !info.isDir())
                    continue;

                const auto settled = [&scan] {
                    return scan.anticheat && scan.source && scan.hasDlssFile && scan.hasFsrFile && scan.hasXessFile;
                };

                const auto entries = QDir{clean}.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot);
                for (const auto &fi : entries)
                {
                    const auto name = fi.fileName();
                    const auto path = fi.filePath();
                    const bool isDir = fi.isDir();

                    if (!scan.source && !isDir)
                        scan.source = isSourceEngineFile(name);
                    if (!scan.unity && !isDir)
                        scan.unity = isUnityFile(name);
                    if (!scan.godot)
                        scan.godot = isGodotEntry(name, isDir);
                    if (frame.atRoot && !isDir && name.endsWith(".pck"_L1, Qt::CaseInsensitive))
                    {
                        if (name.compare("data.pck"_L1, Qt::CaseInsensitive) == 0)
                            scan.hasDataPck = true;
                        else
                            scan.hasOtherPck = true;
                    }
                    if (!scan.anticheat)
                        scan.anticheat = anticheatHit(name, path, isDir);
                    noteUpscaler(scan.hasDlssFile, scan.hasFsrFile, scan.hasXessFile, name, isDir);

                    if (isDir && frame.depth > 0 && descendForProbe(name))
                        pending.append({path, frame.depth - 1, false});
                    if (settled())
                        break;
                }
                if (settled())
                    break;
            }
        }
        m_installScan = std::move(scan);
    }
    return *m_installScan;
}

void Game::save(QDataStream &out) const
{
    out << m_id << m_name << m_installDir << m_lastPlayed << m_winePrefix << m_wineBinary << m_flatpakAppId
        << m_sandboxWinePrefix << m_sandboxWineBinary << m_windowsBuildReason << m_type << m_features << m_cardImage
        << m_heroImage << m_logoImage << m_icon << m_logoWidth << m_logoHeight << m_logoHPosition << m_logoVPosition
        << m_canLaunch << m_canOpenSettings << m_valid << m_engine << m_engineVersion;

    out << qint32(m_executables.size());
    for (auto it = m_executables.cbegin(); it != m_executables.cend(); ++it)
        out << qint32(it.key()) << it->platform << it->arch << it->executable;

    // Left out, a question about anticheat or upscalers would walk the folder on whichever thread asks
    const auto &scan = installScan();
    out << scan.source << scan.unity << scan.godot << scan.hasDataPck << scan.hasOtherPck << scan.anticheat
        << scan.hasDlssFile << scan.hasFsrFile << scan.hasXessFile;
}

void Game::load(QDataStream &in)
{
    in >> m_id >> m_name >> m_installDir >> m_lastPlayed >> m_winePrefix >> m_wineBinary >> m_flatpakAppId >>
        m_sandboxWinePrefix >> m_sandboxWineBinary >> m_windowsBuildReason >> m_type >> m_features >> m_cardImage >>
        m_heroImage >> m_logoImage >> m_icon >> m_logoWidth >> m_logoHeight >> m_logoHPosition >> m_logoVPosition >>
        m_canLaunch >> m_canOpenSettings >> m_valid >> m_engine >> m_engineVersion;

    qint32 executables = 0;
    in >> executables;
    for (qint32 i = 0; i < executables && in.status() == QDataStream::Ok; ++i)
    {
        qint32 id = 0;
        LaunchOption lo;
        in >> id >> lo.platform >> lo.arch >> lo.executable;
        m_executables.insert(id, lo);
    }

    InstallScan scan;
    in >> scan.source >> scan.unity >> scan.godot >> scan.hasDataPck >> scan.hasOtherPck >> scan.anticheat >>
        scan.hasDlssFile >> scan.hasFsrFile >> scan.hasXessFile;
    m_installScan = scan;
}

QStringList Game::upscalerInputs() const
{
    const auto &scan = installScan();
    QStringList out;
    if (scan.hasDlssFile)
        out << "DLSS"_L1;
    if (scan.hasFsrFile)
        out << "FSR"_L1;
    if (scan.hasXessFile)
        out << "XeSS"_L1;
    return out;
}

void Game::detectGameEngine()
{
    // =======================================
    // Unreal detection
    //
    // Walk up from each launch executable (and the install dir) looking for Engine/Binaries or
    // Engine/Shaders/Binaries (UE4/UE5 only; older UE1-3 signatures like .upk/.u/UnrealEd are omitted
    // because Unreal mods like UEVR target UE4/UE5).
    // UE4 WindowsNoEditor builds put that tree next to the launcher, not at the Steam install root.
    // https://github.com/Raicuparta/rai-pal/blob/51157fdae6b1d87760580d85082ccd5026bb0320/backend/core/src/game_engines/unreal.rs
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/main/rules.ini
    if (detectUnrealEngine(m_installDir, m_executables))
    {
        m_engine = Engine::Unreal;
        return;
    }

    // =======================================
    // Source detection
    //
    // File names sourced from SteamDB
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/ac27c7cfc0a63dc07cc9e65157841857d82f347b/rules.ini#L191
    if (detectSourceEngine(m_installDir, m_executables) || installScan().source)
    {
        m_engine = Engine::Source;
        return;
    }

    // =======================================
    // Unity detection
    //
    // Detection methods sourced from Rai Pal and SteamDB
    // https://github.com/Raicuparta/rai-pal/blob/51157fdae6b1d87760580d85082ccd5026bb0320/backend/core/src/game_engines/unity.rs
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/main/rules.ini
    if (detectUnityEngine(m_installDir, m_executables, &m_engineVersion) || installScan().unity)
    {
        m_engine = Engine::Unity;
        return;
    }

    // =======================================
    // Godot detection
    //
    // Detection methods sourced from SteamDB
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/main/rules.ini
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/main/tests/FileDetector.php
    if (detectGodotEngine(m_installDir, m_executables))
    {
        m_engine = Engine::Godot;
        return;
    }

    const auto &scan = installScan();
    if (scan.godot || (scan.hasDataPck && !scan.hasOtherPck))
    {
        m_engine = Engine::Godot;
        return;
    }
}

void Game::detectArchitectures()
{
    for (auto &exe : m_executables)
    {
        QFile raw{exe.executable};
        if (raw.open(QFile::ReadOnly))
        {
            if (exe.platform == Platform::Windows)
            {
                QDataStream ds(&raw);
                ds.setByteOrder(QDataStream::LittleEndian);

                // Verify DOS header (MZ signature)
                if (!raw.seek(0))
                    continue;
                quint16 dosSig = 0;
                ds >> dosSig;
                if (ds.status() != QDataStream::Ok || dosSig != 0x5A4D)
                    continue;

                // Read PE header offset
                if (!raw.seek(0x3C))
                    continue;
                quint32 peOffset = 0;
                ds >> peOffset;
                if (ds.status() != QDataStream::Ok || !raw.seek(peOffset))
                    continue;

                // Verify PE signature and read Machine field (architecture)
                quint32 peSig = 0;
                quint16 machine = 0;
                ds >> peSig >> machine;
                if (ds.status() != QDataStream::Ok || peSig != 0x00004550)
                    continue;

                // Determine architecture
                switch (machine)
                {
                case 0x014C:
                    exe.arch = Architecture::x86;
                    break;
                case 0x8664:
                    exe.arch = Architecture::x64;
                    break;
                // ARM64 and ARM64X. An ARM64EC build says 0x8664 here, which is right: it loads x64 DLLs.
                case 0xAA64:
                    exe.arch = Architecture::Arm64;
                    break;
                // 32-bit Arm, which nothing Kaon installs supports:
                // case 0x01C0:
                // case 0x01C4:
                //     // ARM
                //     break;
                default:
                    Aptabase::instance()->track(
                        "unknown-pe-architecture-bug"_L1,
                        {{"pe-arch"_L1, machine},
                         {"game-id", m_id},
                         {"executable", QFileInfo{exe.executable}.fileName()},
                         {"store", QMetaEnum::fromType<Store>().valueToKey(static_cast<quint64>(store()))}});
                    break;
                }
            }
            else if (exe.platform == Platform::Linux)
            {
                auto machine = elfMachine(raw);
                if (machine == 0)
                    machine = elfMachineStartedByScript(raw);
                if (machine == 0)
                    continue;

                // Determine architecture
                switch (machine)
                {
                case 3: // EM_386
                    exe.arch = Architecture::x86;
                    break;
                case 62: // EM_X86_64
                    exe.arch = Architecture::x64;
                    break;
                case 183: // EM_AARCH64, e.g. a linuxarm64 build for the Steam Frame
                    exe.arch = Architecture::Arm64;
                    break;
                // 32-bit Arm, which nothing Kaon installs supports:
                // case 40: // EM_ARM
                //     // ARM
                //     break;
                default:
                    Aptabase::instance()->track(
                        "unknown-elf-architecture-bug"_L1,
                        {{"elf-arch"_L1, machine},
                         {"game-id", m_id},
                         {"executable", QFileInfo{exe.executable}.fileName()},
                         {"store", QMetaEnum::fromType<Store>().valueToKey(static_cast<quint64>(store()))}});
                    break;
                }
            }
        }
    }
}

void Game::detectAnticheat()
{
    // Rules from
    // https://github.com/SteamDatabase/FileDetectionRuleSets/blob/main/rules.ini
    // The file names and path fragments are checked by installScan(); this only applies its result.
    if (installScan().anticheat)
        m_features.setFlag(Feature::Anticheat);
}
