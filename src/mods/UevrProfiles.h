#pragma once

#include <QString>
#include <QStringList>
#include <QUrl>

class Game;

// Per-game UEVR settings ("profiles"): the contents of %APPDATA%/UnrealVRMod/<exe-stem> in the game's Wine
// prefix (config.txt, bindings, scripts...). Authors share one as a zip named after the exe, either with the
// files at its root or under one top-level folder of that name. Importing one is extracting it into each of
// the game's profile folders, the way UEVR's own Import config button does.
//
// https://github.com/praydog/uevr-frontend/blob/main/UEVR/GameConfig.cs
namespace UevrProfiles
{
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
    // plugins/ or sdkdump/. Returns an error in words meant for the user, or empty on success.
    QString exportProfile(const Game *game, const QString &destination);

    // Where Kaon keeps the profiles an import or a removal replaced, as zips that import again. Empty when it has kept
    // none for this game.
    QString backupFolder(const Game *game);

    // True when the zip at localPath holds a DLL anywhere inside it. Exported profiles never do; UEVR's own
    // import warns about them because they run as code. False when the zip can't be read at all.
    bool zipContainsDll(const QString &localPath);

    // Copies the profile zip at source into each of the game's profile folders, for variant (the settings group of
    // the UEVR build it is imported with). Returns an error message in words meant for the user, or empty on success.
    // Overwrites the profile files already there, after saving a copy of them in backupFolder().
    QString importProfile(Game *game, const QUrl &source, const QString &variant);

    // Deletes the profile files from each of the game's profile folders, leaving plugins/ and sdkdump/ alone. A copy
    // goes to backupFolder() first. Returns an error message in words meant for the user, or empty on success.
    QString removeProfile(Game *game);

    // Why profiles can't be managed for this game right now, as a sentence for the user. Empty when
    // importing a profile makes sense: the game has a prefix and a Windows executable.
    QString manageHoldReason(const Game *game);

    // UEVR and its forks keep a game's settings in the same profile folder, but don't all read them the same way:
    // AFW's VR_RenderingMethod=3 means nothing to the others. Before variant (a mod's settings group) starts, or
    // writes the game's config.txt, this puts the config.txt the previous one left aside for that one, and brings
    // back variant's own. A variant with nothing put aside carries on with the previous one's settings, less any it
    // can't read.
    void switchConfigTo(const Game *game, const QString &variant);
    // Forgets what was put aside for each variant, because the profile itself changed: an imported profile is where
    // every variant starts from, and a removed one leaves nothing to go back to. variant, if given, has the folder now.
    void forgetOtherConfigs(const Game *game, const QString &variant = {});
} // namespace UevrProfiles
