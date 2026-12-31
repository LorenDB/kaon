#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

// What Kaon worked out about the library, kept on disk so the next start can show it before reading every game again. Only
// ever a head start: a file that is missing, damaged or in an older format is ignored, and the scan does without it.
namespace LibraryCache
{
    struct Saved
    {
        QByteArray content;
        // False when another build of Kaon wrote it. That one may have told engines and anticheat apart by other rules.
        bool sameBuild = false;
    };

    std::optional<Saved> read(const QString &name);
    // Replaces the file in one step, so quitting halfway leaves the old one. Does nothing when content is what it holds.
    void write(const QString &name, const QByteArray &content);
} // namespace LibraryCache
