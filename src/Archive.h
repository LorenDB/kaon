#pragma once

#include <QString>
#include <QStringList>

// Unpacks the archives mods are shipped as (zip, and 7z for OptiScaler). Kaon has no unpacking code of its own: it
// runs unzip/bsdtar/python3 for zip, and 7z, 7za, 7zz or 7zzs for 7z. It writes zips itself, for exported profiles. Tools
// shipped next to the executable (the AppImage bundles unzip and 7z) are preferred over the host's PATH. Everything here is
// safe on any thread, and a big archive takes a while, so keep a big one off the UI thread.
namespace Archive
{
    // Extracts into dest, replacing files that are already there. An empty member list extracts everything; members
    // may use * as a wildcard. On failure, error is a sentence meant for the user.
    bool extract(const QString &archive, const QString &dest, const QStringList &members, QString *error);
    inline bool extract(const QString &archive, const QString &dest, QString *error)
    {
        return extract(archive, dest, {}, error);
    }

    // Unpacks a whole archive into dir by way of a scratch folder beside it, so a failure never leaves half a release
    // behind that looks complete. Whatever dir held before is replaced. mustContain names a file the archive has to
    // provide.
    bool extractFresh(const QString &archive, const QString &dir, const QString &mustContain, QString *error);

    // File and directory names inside the archive. Directories end in '/'.
    bool list(const QString &archive, QStringList *names, QString *error);

    // Writes a zip at dest holding files, given relative to root with forward slashes. Meant for a folder of small
    // settings files: everything is read into memory, and there is no zip64. On failure, error is a sentence meant for
    // the user and dest is left as it was.
    bool writeZip(const QString &dest, const QString &root, const QStringList &files, QString *error);
} // namespace Archive
