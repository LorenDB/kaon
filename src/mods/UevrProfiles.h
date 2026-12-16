#pragma once

#include <functional>

#include <QString>
#include <QStringList>
#include <QUrl>

class Game;
class QObject;

// Per-game UEVR settings ("profiles"): the contents of %APPDATA%/UnrealVRMod/<exe-stem> in the game's Wine
// prefix (config.txt, bindings, scripts...). Authors share one as a zip named after the exe, either with the
// files at its root or under one top-level folder of that name. Importing one is extracting it into each of
// the game's profile folders, the way UEVR's own Import config button does.
//
// https://github.com/praydog/uevr-frontend/blob/main/UEVR/GameConfig.cs
namespace UevrProfiles
{
    // Kaon's note in a profile folder about the profile it installed there (see AvowedUEVR). It isn't part of the
    // profile, so exports and backups leave it out.
    inline constexpr QLatin1StringView markerFile{"kaon-profile.txt"};

    // The profile folders for every Windows executable, e.g.
    // <prefix>/drive_c/users/steamuser/AppData/Roaming/UnrealVRMod/Stray.
    // With create=true the Roaming folder and each profile folder are made first; error says why
    // in words meant for the user when that fails. Without create, folders that don't exist yet are
    // left out.
    QStringList profileDirsForGame(const Game *game, bool create, QString *error = nullptr);

    // Name of the profile folder holding a config.txt, e.g. "Stray". Empty when no profile is installed.
    QString installedProfileName(const Game *game);

    // The config.txt in that folder, which is the one UEVR reads: profile folders come shipping executable first.
    // Empty until UEVR or an imported profile has written one.
    QString configFile(const Game *game);

    // Zips that folder at destination the way UEVR's own Export config does: its files at the zip's root, without
    // plugins/ or sdkdump/. Returns an error in words meant for the user, or empty on success. Refused while an import
    // is working on the game.
    QString exportProfile(const Game *game, const QString &destination);

    // Where Kaon keeps the profiles an import or a removal replaced, as zips that import again. Empty when it has kept
    // none for this game.
    QString backupFolder(const Game *game);

    // How an importProfile() went
    struct ImportResult
    {
        // Why the profile isn't in, in words meant for the user. Empty when it is, and when it waits for trust.
        QString error;
        // The zip holds a DLL somewhere, and trustDlls wasn't given, so nothing changed. Exported profiles never hold
        // one; UEVR's own import warns about them because they run as code.
        bool needsTrust = false;
        // A profile was there before, and a copy of it is in backupFolder() now
        bool replaced = false;
    };

    // Copies the profile zip at source into each of the game's profile folders, for variant (the settings group of
    // the UEVR build it is imported with). The profile is the shallowest folder in the zip with a config.txt, however
    // deep that is. Overwrites the profile files already there, after saving a copy of them in backupFolder(). Links in
    // those folders are replaced or removed themselves, never followed. A zip with a DLL anywhere in it is only
    // unpacked into the prefix with trustDlls.
    //
    // Unpacking a big zip takes a while, so the file work runs on Qt's thread pool. Call this from the UI thread. done
    // runs there afterwards, with the game found again by its identity (a rescan may have replaced the object, and it
    // is null once the game has left the library) and the result. Nothing is called when context is destroyed first.
    // While it runs, isImporting() is true for the game and for any other library entry that shares its profile folders,
    // and the profile can't be imported, removed, exported or edited.
    void importProfile(QObject *context,
                       Game *game,
                       const QUrl &source,
                       const QString &variant,
                       bool trustDlls,
                       std::function<void(Game *game, const ImportResult &result)> done);

    // True while an importProfile() is writing to any of this game's profile folders, whichever library entry it was
    // started for: entries that share a prefix share the folders too
    bool isImporting(const Game *game);
    // Changes each time an import into one of the game's profile folders finishes, so something that read the profile
    // earlier, like an open settings form, can tell it has been replaced since
    quint64 importStamp(const Game *game);

    // Deletes the profile files from each of the game's profile folders, leaving plugins/ and sdkdump/ alone. A copy
    // goes to backupFolder() first. A link is removed itself, never what it leads to. Returns an error message in words
    // meant for the user, or empty on success. Refused while an import is working on the game.
    QString removeProfile(Game *game);

    // Why profiles can't be managed for this game right now, as a sentence for the user. Empty when
    // importing a profile makes sense: the game has a prefix and a Windows executable, and no import is running.
    QString manageHoldReason(const Game *game);

    // UEVR and its forks keep a game's settings in the same profile folder, but don't all read them the same way:
    // AFW's VR_RenderingMethod=3 means nothing to the others. Before variant (a mod's settings group) starts, or
    // writes the game's config.txt, this puts the config.txt the previous one left aside for that one, and brings
    // back variant's own. A variant with nothing put aside carries on with the previous one's settings, less any it
    // can't read. Does nothing while an import is working on the game: it is rewriting the folder, and every variant
    // starts from the profile it brings.
    void switchConfigTo(const Game *game, const QString &variant);
    // Forgets what was put aside for each variant, because the profile itself changed: an imported profile is where
    // every variant starts from, and a removed one leaves nothing to go back to. variant, if given, has the folder now.
    void forgetOtherConfigs(const Game *game, const QString &variant = {});
} // namespace UevrProfiles
