#include "LibraryCache.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLoggingCategory>
#include <QMutex>
#include <QSaveFile>
#include <QStandardPaths>

Q_LOGGING_CATEGORY(LibraryCacheLog, "library.cache")

namespace
{
    constexpr quint32 Magic = 0x4B4C4942; // "KLIB"
    // Bump when what Game::save(), a store or GameStatus writes changes
    constexpr quint32 Format = 1;
    constexpr auto StreamVersion = QDataStream::Qt_6_10;

    QString pathFor(const QString &name)
    {
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/library/"_L1 + name;
    }

    // The version alone doesn't tell two builds from git apart
    QByteArray thisBuild()
    {
        static const auto build = [] {
            const QFileInfo program{QCoreApplication::applicationFilePath()};
            return QCoreApplication::applicationVersion().toUtf8() + ' ' + QByteArray::number(program.size()) + ' ' +
                   QByteArray::number(program.lastModified().toSecsSinceEpoch());
        }();
        return build;
    }

    QByteArray checksum(const QByteArray &content)
    {
        return QCryptographicHash::hash(content, QCryptographicHash::Blake2b_160);
    }

    // The checksum of what each file holds now, by name. Stores write theirs from the thread pool.
    QMutex writtenMutex;
    QHash<QString, QByteArray> written;
} // namespace

std::optional<LibraryCache::Saved> LibraryCache::read(const QString &name)
{
    // Worked out now, at startup: by the time something is written, an update may have replaced the program file
    const auto current = thisBuild();
    QFile file{pathFor(name)};
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;

    QDataStream in{&file};
    in.setVersion(StreamVersion);
    quint32 magic = 0;
    quint32 format = 0;
    in >> magic >> format;
    if (in.status() != QDataStream::Ok || magic != Magic || format != Format)
    {
        qCInfo(LibraryCacheLog) << "Ignoring" << file.fileName() << "- it isn't in this version's format";
        return std::nullopt;
    }

    QByteArray build;
    QByteArray sum;
    Saved saved;
    in >> build >> sum >> saved.content;
    if (in.status() != QDataStream::Ok || sum != checksum(saved.content))
    {
        qCWarning(LibraryCacheLog) << "Ignoring" << file.fileName() << "- it is damaged";
        return std::nullopt;
    }

    saved.sameBuild = build == current;
    if (saved.sameBuild)
    {
        QMutexLocker lock{&writtenMutex};
        written.insert(name, sum);
    }
    return saved;
}

void LibraryCache::write(const QString &name, const QByteArray &content)
{
    const auto sum = checksum(content);
    QMutexLocker lock{&writtenMutex};
    if (written.value(name) == sum)
        return;

    const auto path = pathFor(name);
    QDir{}.mkpath(QFileInfo{path}.absolutePath());
    QSaveFile file{path};
    if (!file.open(QIODevice::WriteOnly))
    {
        qCWarning(LibraryCacheLog) << "Could not write" << path << file.errorString();
        return;
    }
    QDataStream out{&file};
    out.setVersion(StreamVersion);
    out << Magic << Format << thisBuild() << sum << content;
    if (out.status() != QDataStream::Ok || !file.commit())
    {
        qCWarning(LibraryCacheLog) << "Could not write" << path << file.errorString();
        return;
    }
    written.insert(name, sum);
    qCDebug(LibraryCacheLog) << "Wrote" << path << "with" << content.size() << "bytes";
}
