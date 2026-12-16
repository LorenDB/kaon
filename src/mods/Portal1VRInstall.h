#pragma once

#include <QString>
#include <QStringList>

// What Portal 1 VR installs have changed in one game, as kept in settings
struct Portal1VRRecord
{
    // Every file and directory the mod wrote. Directories end with '/'.
    QStringList installedFiles;
    // Installed files that replaced one the game or the player had. That original waits beside it as .kaon-bak.
    QStringList backedUpFiles;
    // Pairs: an older release's file moved out of portal/custom, then where it went under bin/VR/InstallBackups
    QStringList retiredContent;
};

// Installs an extracted LorenDB/portal1vr release the way Install.ps1 and
// L4D2VR/copy-to-portal.ps1 do. Dropping the zip into the game folder leaves the
// runtime, materials, and bindings in the package layout, where Portal never loads them.
//
// portalDir is the folder that contains hl2.exe. packageRoot is the extracted zip.
// record holds what earlier installs did; a file it lists is the mod's own and is
// replaced without a backup. On success this run's changes are added to it, and on
// failure everything is put back and record is left as it was. An existing config.txt
// is updated in place and left off the list, so uninstall does not delete settings the
// player already had.
bool installPortal1VRPackage(const QString &portalDir, const QString &packageRoot, Portal1VRRecord &record, QString &error);

// Undoes what record lists: originals come back from their .kaon-bak, retired content
// returns to portal/custom unless an earlier install had put it there, other installed
// files are deleted, and folders left empty inside gameDir go too. On failure record
// keeps whatever couldn't be undone, for another try, and failed names the first such file.
bool uninstallPortal1VRPackage(const QString &gameDir, Portal1VRRecord &record, QString &failed);
