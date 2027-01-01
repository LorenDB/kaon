//
// Copyright 2020-2024 Andon "Kaldaien" Coleman
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to
// deal in the Software without restriction, including without limitation the
// rights to use, copy, modify, merge, publish, distribute, sublicense, and/or
// sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
// FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
// DEALINGS IN THE SOFTWARE.
//

// This file was originally part of the Special K Injection Frontend (https://github.com/SpecialKO/SKIF).
// It has been modified to work in Kaon. These modifications include, but are not limited to, deleting
// parts that are irrelevant to Kaon's operation, migrating code to use modern C++ idioms, using Qt
// functionality where possible, adding support for sharded v42 appinfo caches, and targeting Linux
// instead of Windows.

#include "VDF.h"

#include <cstring>
#include <vector>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QMutexLocker>
#include <QRecursiveMutex>
#include <QStandardPaths>
#include <QTextStream>
#include <QtEndian>

#include "stores/Steam.h"

Q_LOGGING_CATEGORY(VDFLog, "vdf")

namespace
{
    constexpr uint32_t AppInfoMagicPrefix = 0x075644u;
    constexpr uint32_t Version39 = 0x27u;
    constexpr uint32_t Version40 = 0x28u;
    constexpr uint32_t Version41 = 0x29u;
    constexpr uint32_t Version42 = 0x2Au;
    constexpr uint32_t LastSteamApp = 0;

    // One app's binary KV. Larger than this is a corrupt size field; scanning it walks off the record
    // and looks like a hang on that app id.
    constexpr size_t MaxAppKvBytes = 64 * 1024 * 1024;

    // Header sizes in bytes for legacy appinfo.vdf app records (including appid and size).
    constexpr size_t AppInfo27HeaderSize = 48; // 4+4+4+4+8+20+4
    constexpr size_t AppInfo28HeaderSize = 68; // AppInfo27 + 20-byte binary SHA-1

    // Header size in bytes for v42 shard files (11 uint32_t fields).
    constexpr size_t ShardHeaderSize = 44;
    // Fixed preamble of each v42 index entry (appid, data_offset, data_size, summary_size).
    constexpr size_t ShardIndexEntryHeaderSize = 16;
    // Leading binary VDF SHA-1 hash inside each v42 data entry.
    constexpr size_t BinarySha1Size = 20;

    enum class TokenOp : uint8_t
    {
        SectionBegin = 0x00,
        String = 0x01,
        Int32 = 0x02,
        Float32 = 0x03,
        Pointer = 0x04,
        WideString = 0x05,
        Color = 0x06,
        UInt64 = 0x07,
        SectionEnd = 0x08,
        Int64 = 0x0A,
        AlternateEnd = 0x0B,
    };

    constexpr size_t MaxSectionDepth = 64;

    template<typename T>
    T readLe(const uint8_t *ptr)
    {
        T raw{};
        std::memcpy(&raw, ptr, sizeof(T));
        return qFromLittleEndian(raw);
    }

    // Steam assigns each app to a v42 shard using the low bits of the MurmurHash3 32-bit finalizer.
    uint32_t shardIndexForApp(AppId_t appId, uint32_t shardCount)
    {
        uint32_t h = appId;
        h ^= h >> 16;
        h *= 0x85EBCA6Bu;
        h ^= h >> 13;
        h *= 0xC2B2AE35u;
        h ^= h >> 16;
        return shardCount > 0 ? (h % shardCount) : (h & 0xFFu);
    }

    int shardHexWidth(uint32_t shardCount)
    {
        int width = 2;
        uint32_t maxIdx = shardCount > 0 ? shardCount - 1 : 0xFFu;
        while (maxIdx > 0xFFu)
        {
            maxIdx >>= 4;
            ++width;
        }
        return width;
    }

    QRecursiveMutex &appInfoMutex()
    {
        static QRecursiveMutex mutex;
        return mutex;
    }

    QList<AppInfoVDF *> g_libraries;

    QDateTime latestDirMtime(const QString &shardedDir, bool *hasShards = nullptr)
    {
        const QFileInfo dirInfo{shardedDir};
        if (!dirInfo.isDir())
        {
            if (hasShards != nullptr)
                *hasShards = false;
            return {};
        }

        QDateTime newest = dirInfo.lastModified();
        const auto entries = QDir{shardedDir}.entryInfoList({"appinfo_*.vdf"_L1}, QDir::Files);
        if (hasShards != nullptr)
            *hasShards = !entries.isEmpty();
        for (const auto &entry : entries)
        {
            if (const auto modified = entry.lastModified(); modified > newest)
                newest = modified;
        }
        return newest;
    }

    void writeAppDump(const QString &dumpDir, AppId_t appId, const QList<AppInfoVDF::SectionData> &sections)
    {
        QFile f{dumpDir + QString::number(appId)};
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return;

        QTextStream s{&f};
        for (const auto &section : sections)
        {
            s << section.name << '\n';
            for (const auto &kv : section.keys)
            {
                switch (kv.type)
                {
                case AppInfoVDF::ValueType::Int32:
                    s << "\ti32: "_L1 << kv.key << " = "_L1 << kv.intValue;
                    break;
                case AppInfoVDF::ValueType::Int64:
                    s << "\ti64: "_L1 << kv.key << " = "_L1 << kv.intValue;
                    break;
                case AppInfoVDF::ValueType::String:
                    s << "\tstr: "_L1 << kv.key << " = "_L1 << kv.stringValue;
                    break;
                }
                s << '\n';
            }
        }
    }
} // namespace

QList<AppInfoVDF::SectionData> AppInfoVDF::parseBinaryVdf(
    const uint8_t *blob, size_t blobSize, bool useStringTable, const char *stringBase, const QList<StringSpan> &strings)
{
    QList<SectionData> finished;
    if (blob == nullptr || blobSize == 0)
        return finished;

    const auto *cur = blob;
    const auto *const end = blob + blobSize;
    std::vector<SectionData> stack;

    while (cur < end)
    {
        const auto op = static_cast<TokenOp>(*cur++);
        if (op == TokenOp::SectionEnd || op == TokenOp::AlternateEnd)
        {
            if (!stack.empty())
            {
                finished.push_back(std::move(stack.back()));
                stack.pop_back();
            }
            continue;
        }

        QString name;
        if (useStringTable)
        {
            if (cur + sizeof(uint32_t) > end)
                return finished;
            const auto strIdx = readLe<uint32_t>(cur);
            cur += sizeof(uint32_t);
            if (strIdx < static_cast<uint32_t>(strings.size()))
            {
                const auto &span = strings.at(static_cast<qsizetype>(strIdx));
                name = QString::fromUtf8(stringBase + span.offset, static_cast<qsizetype>(span.length));
            }
            else
                qCWarning(VDFLog) << "String table index" << strIdx << "out of range (" << strings.size() << ")";
        }
        else
        {
            const auto *nul = static_cast<const uint8_t *>(std::memchr(cur, '\0', static_cast<size_t>(end - cur)));
            if (nul == nullptr)
                return finished;
            name = QString::fromUtf8(reinterpret_cast<const char *>(cur), static_cast<qsizetype>(nul - cur));
            cur = nul + 1;
        }

        switch (op)
        {
        case TokenOp::SectionBegin:
            if (stack.size() >= MaxSectionDepth)
            {
                qCWarning(VDFLog) << "VDF section nesting exceeded limit (" << MaxSectionDepth << ")";
                return finished;
            }
            if (!stack.empty())
                stack.push_back({stack.back().name + '.'_L1 + name, {}});
            else
                stack.push_back({std::move(name), {}});
            break;

        case TokenOp::String:
        {
            const auto *nul = static_cast<const uint8_t *>(std::memchr(cur, '\0', static_cast<size_t>(end - cur)));
            if (nul == nullptr)
                return finished;
            if (!stack.empty())
            {
                auto value = QString::fromUtf8(reinterpret_cast<const char *>(cur), static_cast<qsizetype>(nul - cur));
                stack.back().keys.push_back({std::move(name), ValueType::String, std::move(value), 0});
            }
            cur = nul + 1;
            break;
        }

        case TokenOp::Int32:
        {
            if (cur + sizeof(int32_t) > end)
                return finished;
            const auto value = readLe<int32_t>(cur);
            cur += sizeof(int32_t);
            if (!stack.empty())
                stack.back().keys.push_back({std::move(name), ValueType::Int32, {}, value});
            break;
        }

        case TokenOp::UInt64:
        case TokenOp::Int64:
        {
            if (cur + sizeof(int64_t) > end)
                return finished;
            const auto value = readLe<int64_t>(cur);
            cur += sizeof(int64_t);
            if (!stack.empty())
                stack.back().keys.push_back({std::move(name), ValueType::Int64, {}, value});
            break;
        }

        case TokenOp::Float32:
        case TokenOp::Pointer:
        case TokenOp::Color:
            if (cur + sizeof(uint32_t) > end)
                return finished;
            cur += sizeof(uint32_t);
            break;

        case TokenOp::WideString:
        {
            bool terminated = false;
            while (cur + sizeof(uint16_t) <= end)
            {
                const auto ch = readLe<uint16_t>(cur);
                cur += sizeof(uint16_t);
                if (ch == 0)
                {
                    terminated = true;
                    break;
                }
            }
            if (!terminated)
                return finished;
            break;
        }

        default:
            qCWarning(VDFLog) << "Unknown VDF token operator:" << static_cast<int>(op);
            return finished;
        }
    }

    return finished;
}

int64_t AppInfoVDF::KeyValue::asInt() const
{
    if (type == ValueType::Int32 || type == ValueType::Int64)
        return intValue;
    bool ok = false;
    const auto parsed = stringValue.toLongLong(&ok);
    return ok ? parsed : 0;
}

double AppInfoVDF::KeyValue::asDouble() const
{
    if (type == ValueType::Int32 || type == ValueType::Int64)
        return static_cast<double>(intValue);
    bool ok = false;
    const auto parsed = stringValue.toDouble(&ok);
    return ok ? parsed : 0.0;
}

AppInfoVDF::AppInfoVDF(const QString &path)
    : m_appInfoPath{path}
{
    if (path.isEmpty())
        return;

    const QFileInfo fi{m_appInfoPath};
    if (!fi.exists())
        return;

    if (fi.isDir())
    {
        m_isSharded = true;
        m_fileVersion = Version42;
        const auto entries = QDir{m_appInfoPath}.entryInfoList({"appinfo_*.vdf"_L1}, QDir::Files);
        for (const auto &entry : entries)
        {
            QFile f{entry.absoluteFilePath()};
            if (!f.open(QIODevice::ReadOnly))
                continue;
            const auto header = f.read(16);
            if (header.size() < 16)
                continue;
            const auto *bytes = reinterpret_cast<const uint8_t *>(header.constData());
            const uint32_t magic = readLe<uint32_t>(bytes);
            const uint32_t count = readLe<uint32_t>(bytes + 12);
            if ((magic >> 8) == AppInfoMagicPrefix && (magic & 0xFFu) == Version42 && count > 0)
            {
                m_shardCount = count;
                break;
            }
        }
        return;
    }

    refresh();
}

bool AppInfoVDF::isValid() const
{
    if (m_isSharded)
    {
        bool hasShards = false;
        latestDirMtime(m_appInfoPath, &hasShards);
        return hasShards;
    }
    return m_singleFileValid;
}

void AppInfoVDF::refresh()
{
    if (m_isSharded)
        return;

    const QFileInfo fi{m_appInfoPath};
    if (!fi.exists() || !fi.isFile())
        return;
    // Same size and mtime means Steam has not replaced the cache since we read it.
    if (m_singleFileValid && fi.size() == m_loadedSize && fi.lastModified() == m_loadedMtime)
        return;

    QFile dataFile{m_appInfoPath};
    if (!dataFile.open(QIODevice::ReadOnly))
        return;
    QByteArray data = dataFile.readAll();
    if (data.isEmpty())
        return;

    const bool hadCopy = m_singleFileValid;
    if (!adoptSingleFileBuffer(data))
    {
        if (hadCopy)
            qCWarning(VDFLog) << "appinfo.vdf changed but could not be parsed; keeping the previous copy:" << m_appInfoPath;
        else
            qCWarning(VDFLog) << "appinfo.vdf could not be parsed:" << m_appInfoPath;
        return;
    }

    m_loadedSize = m_data.size();
    m_loadedMtime = fi.lastModified();
    if (hadCopy)
        qCInfo(VDFLog) << "Reloaded appinfo" << m_appInfoPath << "version" << m_fileVersion;
}

bool AppInfoVDF::adoptSingleFileBuffer(const QByteArray &data)
{
    const auto dataSize = static_cast<size_t>(data.size());
    if (dataSize < 8)
        return false;

    const auto *bytes = reinterpret_cast<const uint8_t *>(data.constData());
    const uint32_t magic = readLe<uint32_t>(bytes);
    const uint32_t version = magic & 0xFFu;
    if ((magic >> 8) != AppInfoMagicPrefix)
        return false;

    if (version == Version42)
    {
        Shard shard;
        if (!parseShardBuffer(data, shard))
            return false;
        m_data = std::move(shard.data);
        m_strings = std::move(shard.strings);
        m_legacyApps = std::move(shard.apps);
        m_fileVersion = Version42;
        m_singleFileValid = true;
        return true;
    }

    if (version < Version39 || version > Version41)
    {
        qCWarning(VDFLog) << "appinfo.vdf version:" << version << "(unknown/unsupported)";
        return false;
    }

    size_t appsOffset = 8;
    size_t appsEnd = dataSize;
    QList<StringSpan> strings;

    // A string table was added in June of 2024 (v41 / 0x29).
    if (version >= Version41)
    {
        if (dataSize < 16)
            return false;
        const uint64_t strTablePos = readLe<uint64_t>(bytes + 8);
        if (strTablePos < 16 || strTablePos > dataSize || dataSize - strTablePos < sizeof(uint32_t))
            return false;

        const uint32_t numStrings = readLe<uint32_t>(bytes + strTablePos);
        const size_t strTableStart = static_cast<size_t>(strTablePos) + sizeof(uint32_t);
        const size_t strTableBytes = dataSize - strTableStart;
        if (numStrings > strTableBytes)
            return false;

        strings.reserve(static_cast<qsizetype>(numStrings));
        size_t pos = strTableStart;
        for (uint32_t i = 0; i < numStrings; ++i)
        {
            if (pos >= dataSize)
            {
                qCWarning(VDFLog) << "Malformed string table in" << m_appInfoPath;
                return false;
            }
            const auto *nul = static_cast<const uint8_t *>(std::memchr(bytes + pos, '\0', dataSize - pos));
            if (nul == nullptr)
            {
                qCWarning(VDFLog) << "Unterminated string table entry in" << m_appInfoPath;
                return false;
            }
            const auto nulOffset = static_cast<size_t>(nul - bytes);
            strings.push_back({pos, nulOffset - pos});
            pos = nulOffset + 1;
        }

        appsOffset = 16;
        appsEnd = static_cast<size_t>(strTablePos);
    }

    // Index every app record once so per-game lookups stay O(1).
    QHash<AppId_t, BlobSlice> apps;
    const size_t headerSize = version > Version39 ? AppInfo28HeaderSize : AppInfo27HeaderSize;
    size_t pos = appsOffset;
    while (pos + sizeof(uint32_t) <= appsEnd)
    {
        const auto appId = readLe<uint32_t>(bytes + pos);
        if (appId == LastSteamApp)
            break;
        if (pos + sizeof(uint32_t) * 2 > appsEnd)
            break;

        const auto entrySize = readLe<uint32_t>(bytes + pos + sizeof(uint32_t));
        // `entrySize` counts the bytes after appid and size, so the full record is entrySize + 8 bytes.
        const uint64_t recordSize = static_cast<uint64_t>(entrySize) + 8;
        if (recordSize < headerSize || recordSize > headerSize + MaxAppKvBytes || pos + recordSize > appsEnd)
        {
            qCWarning(VDFLog) << "Stopped reading appinfo at app" << appId << "in" << m_appInfoPath
                              << "- that record is truncated or larger than expected. Later apps in this file "
                                 "are skipped.";
            break;
        }

        if (!apps.contains(appId))
            apps.insert(appId, {pos + headerSize, static_cast<size_t>(recordSize - headerSize)});
        pos += static_cast<size_t>(recordSize);
    }

    m_data = data;
    m_strings = std::move(strings);
    m_legacyApps = std::move(apps);
    m_fileVersion = version;
    m_singleFileValid = true;
    return true;
}

bool AppInfoVDF::parseShardBuffer(const QByteArray &data, Shard &out)
{
    const auto dataSize = static_cast<size_t>(data.size());
    if (dataSize < ShardHeaderSize)
        return false;

    const auto *bytes = reinterpret_cast<const uint8_t *>(data.constData());
    const uint32_t magic = readLe<uint32_t>(bytes);
    if ((magic >> 8) != AppInfoMagicPrefix || (magic & 0xFFu) != Version42)
        return false;

    // Header layout (44 bytes):
    // magic (0), universe (4), shard_index (8), shard_count (12), app_count (16),
    // index_size (20), string_count (24), string_table_size (28), data_size (32),
    // index_crc (36), header_crc (40).
    const uint32_t shardCount = readLe<uint32_t>(bytes + 12);
    const uint32_t appCount = readLe<uint32_t>(bytes + 16);
    const uint32_t indexSize = readLe<uint32_t>(bytes + 20);
    const uint32_t stringCount = readLe<uint32_t>(bytes + 24);
    const uint32_t stringTableSize = readLe<uint32_t>(bytes + 28);
    const uint32_t payloadSize = readLe<uint32_t>(bytes + 32);

    const uint64_t indexStart = ShardHeaderSize;
    const uint64_t stringStart = indexStart + indexSize;
    const uint64_t payloadStart = stringStart + stringTableSize;
    const uint64_t totalExpected = payloadStart + payloadSize;
    if (totalExpected > dataSize)
        return false;

    if (stringCount > stringTableSize)
        return false;
    if (static_cast<uint64_t>(appCount) * ShardIndexEntryHeaderSize > indexSize)
        return false;

    QList<StringSpan> strings;
    strings.reserve(static_cast<qsizetype>(stringCount));
    size_t pos = static_cast<size_t>(stringStart);
    const size_t stringEnd = static_cast<size_t>(payloadStart);
    for (uint32_t i = 0; i < stringCount; ++i)
    {
        if (pos >= stringEnd)
            return false;
        const auto *nul = static_cast<const uint8_t *>(std::memchr(bytes + pos, '\0', stringEnd - pos));
        if (nul == nullptr)
            return false;
        const auto nulOffset = static_cast<size_t>(nul - bytes);
        strings.push_back({pos, nulOffset - pos});
        pos = nulOffset + 1;
    }

    QHash<AppId_t, BlobSlice> apps;
    apps.reserve(static_cast<qsizetype>(appCount));
    pos = static_cast<size_t>(indexStart);
    const size_t indexEnd = static_cast<size_t>(stringStart);
    for (uint32_t i = 0; i < appCount; ++i)
    {
        if (pos + ShardIndexEntryHeaderSize > indexEnd)
            return false;
        const uint32_t appId = readLe<uint32_t>(bytes + pos);
        const uint32_t entryOffset = readLe<uint32_t>(bytes + pos + 4);
        const uint32_t entrySize = readLe<uint32_t>(bytes + pos + 8);
        const uint32_t summarySize = readLe<uint32_t>(bytes + pos + 12);

        const uint64_t nextPos = static_cast<uint64_t>(pos) + ShardIndexEntryHeaderSize + summarySize;
        if (nextPos > indexEnd)
            return false;

        if (entrySize >= BinarySha1Size)
        {
            const uint64_t blobOffset = payloadStart + entryOffset + BinarySha1Size;
            const uint64_t blobSize = entrySize - BinarySha1Size;
            if (blobSize <= MaxAppKvBytes && blobOffset + blobSize <= totalExpected && !apps.contains(appId))
                apps.insert(appId, {static_cast<size_t>(blobOffset), static_cast<size_t>(blobSize)});
        }

        pos = static_cast<size_t>(nextPos);
    }

    out.data = data;
    out.shardCount = shardCount > 0 ? shardCount : 256;
    out.strings = std::move(strings);
    out.apps = std::move(apps);
    out.valid = true;
    return true;
}

QString AppInfoVDF::shardFilePath(uint32_t shardIdx) const
{
    return m_appInfoPath + u"/appinfo_%1.vdf"_s.arg(shardIdx, shardHexWidth(m_shardCount), 16, u'0');
}

AppInfoVDF::Shard *AppInfoVDF::loadOrRefreshShard(uint32_t shardIdx)
{
    auto &shard = m_shards[shardIdx];
    const auto path = shardFilePath(shardIdx);
    const QFileInfo fi{path};
    if (!fi.exists() || !fi.isFile())
    {
        shard.valid = false;
        shard.data.clear();
        shard.strings.clear();
        shard.apps.clear();
        shard.loadedSize = -1;
        shard.loadedMtime = {};
        return nullptr;
    }

    if (shard.valid && shard.path == path && fi.size() == shard.loadedSize && fi.lastModified() == shard.loadedMtime)
        return &shard;

    QFile file{path};
    if (!file.open(QIODevice::ReadOnly))
        return shard.valid ? &shard : nullptr;
    const QByteArray bytes = file.readAll();
    if (bytes.isEmpty())
        return shard.valid ? &shard : nullptr;

    Shard parsed;
    if (!parseShardBuffer(bytes, parsed))
    {
        if (shard.valid)
            qCWarning(VDFLog) << "appinfo shard changed but could not be parsed; keeping the previous copy:" << path;
        else
            qCWarning(VDFLog) << "appinfo shard could not be parsed:" << path;
        return shard.valid ? &shard : nullptr;
    }

    parsed.path = path;
    parsed.loadedSize = bytes.size();
    parsed.loadedMtime = fi.lastModified();
    shard = std::move(parsed);
    return &shard;
}

std::optional<QList<AppInfoVDF::SectionData>> AppInfoVDF::parseApp(AppId_t appId)
{
    QMutexLocker lock{&appInfoMutex()};

    if (m_isSharded)
    {
        uint32_t shardIdx = shardIndexForApp(appId, m_shardCount);
        Shard *shard = loadOrRefreshShard(shardIdx);
        if (shard != nullptr && shard->shardCount != m_shardCount)
        {
            m_shardCount = shard->shardCount;
            const uint32_t correctedIdx = shardIndexForApp(appId, m_shardCount);
            if (correctedIdx != shardIdx)
                shard = loadOrRefreshShard(correctedIdx);
        }
        if (shard == nullptr || !shard->valid)
            return std::nullopt;

        const auto it = shard->apps.constFind(appId);
        if (it == shard->apps.cend())
            return std::nullopt;

        const auto *bytes = reinterpret_cast<const uint8_t *>(shard->data.constData());
        return parseBinaryVdf(bytes + it->offset, it->size, true, shard->data.constData(), shard->strings);
    }

    // Read again after release()
    if (!m_singleFileValid)
        refresh();
    if (!m_singleFileValid)
        return std::nullopt;

    const auto it = m_legacyApps.constFind(appId);
    if (it == m_legacyApps.cend())
        return std::nullopt;

    const auto *bytes = reinterpret_cast<const uint8_t *>(m_data.constData());
    return parseBinaryVdf(bytes + it->offset, it->size, m_fileVersion >= Version41, m_data.constData(), m_strings);
}

void AppInfoVDF::hold()
{
    QMutexLocker lock{&appInfoMutex()};
    ++m_holds;
}

void AppInfoVDF::release()
{
    QMutexLocker lock{&appInfoMutex()};
    if (m_holds > 0 && --m_holds > 0)
        return;
    m_data = {};
    m_strings = {};
    m_legacyApps = {};
    m_singleFileValid = false;
    m_loadedSize = -1;
    m_loadedMtime = {};
    m_shards = {};
}

void AppInfoVDF::dumpAppInfo()
{
    QMutexLocker lock{&appInfoMutex()};

    const auto dumpDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/appinfo/"_L1;
    qCInfo(VDFLog) << "Dumping app info to" << dumpDir;

    QDir d{dumpDir};
    if (d.exists())
        d.removeRecursively();
    QDir{QStandardPaths::writableLocation(QStandardPaths::CacheLocation)}.mkdir("appinfo"_L1);

    if (m_isSharded)
    {
        const auto files = QDir{m_appInfoPath}.entryInfoList({"appinfo_*.vdf"_L1}, QDir::Files);
        for (const auto &fi : files)
        {
            QFile f{fi.absoluteFilePath()};
            if (!f.open(QIODevice::ReadOnly))
                continue;
            Shard shard;
            if (!parseShardBuffer(f.readAll(), shard))
                continue;
            const auto *bytes = reinterpret_cast<const uint8_t *>(shard.data.constData());
            for (auto it = shard.apps.cbegin(); it != shard.apps.cend(); ++it)
            {
                const auto sections =
                    parseBinaryVdf(bytes + it->offset, it->size, true, shard.data.constData(), shard.strings);
                writeAppDump(dumpDir, it.key(), sections);
            }
        }
        return;
    }

    refresh();
    if (!m_singleFileValid)
        return;

    const auto *bytes = reinterpret_cast<const uint8_t *>(m_data.constData());
    const bool useStringTable = m_fileVersion >= Version41;
    for (auto it = m_legacyApps.cbegin(); it != m_legacyApps.cend(); ++it)
    {
        const auto sections = parseBinaryVdf(bytes + it->offset, it->size, useStringTable, m_data.constData(), m_strings);
        writeAppDump(dumpDir, it.key(), sections);
    }
}

QDateTime AppInfoVDF::latestModified(const QString &steamRoot)
{
    if (steamRoot.isEmpty())
        return {};

    QDateTime newest;
    const QFileInfo legacy{steamRoot + "/appcache/appinfo.vdf"_L1};
    if (legacy.isFile())
        newest = legacy.lastModified();

    bool hasShards = false;
    const auto shardedMtime = latestDirMtime(steamRoot + "/appcache/appinfo"_L1, &hasShards);
    if (hasShards && shardedMtime > newest)
        newest = shardedMtime;

    return newest;
}

AppInfoVDF *AppInfoVDF::loadForSteamRoot(const QString &steamRoot, bool hold)
{
    if (steamRoot.isEmpty())
        return nullptr;

    const auto legacyPath = steamRoot + "/appcache/appinfo.vdf"_L1;
    const auto shardedPath = steamRoot + "/appcache/appinfo"_L1;

    const QFileInfo legacyInfo{legacyPath};
    const bool hasLegacy = legacyInfo.isFile();

    bool hasSharded = false;
    const auto shardedMtime = latestDirMtime(shardedPath, &hasSharded);

    if (hasSharded && hasLegacy)
    {
        // Both can coexist when switching between Steam Beta and Stable; prefer whichever Steam wrote last.
        const bool preferSharded = shardedMtime >= legacyInfo.lastModified();
        if (auto *primary = load(preferSharded ? shardedPath : legacyPath, hold))
            return primary;
        return load(preferSharded ? legacyPath : shardedPath, hold);
    }
    if (hasSharded)
        return load(shardedPath, hold);
    if (hasLegacy)
        return load(legacyPath, hold);
    return nullptr;
}

AppInfoVDF *AppInfoVDF::load(const QString &path, bool hold)
{
    QMutexLocker lock{&appInfoMutex()};
    if (path.isEmpty() || !QFileInfo::exists(path))
        return nullptr;

    const auto canonical = QFileInfo{path}.canonicalFilePath();
    if (canonical.isEmpty())
        return nullptr;

    for (auto *library : g_libraries)
    {
        if (library->m_appInfoPath == canonical)
        {
            library->refresh();
            if (!library->isValid())
                return nullptr;
            if (hold)
                ++library->m_holds;
            return library;
        }
    }

    auto *library = new AppInfoVDF{canonical};
    if (!library->isValid())
    {
        delete library;
        return nullptr;
    }

    g_libraries.push_back(library);
    if (library->m_isSharded)
        qCInfo(VDFLog) << "Loaded sharded appinfo" << canonical << "version" << library->m_fileVersion;
    else
        qCInfo(VDFLog) << "Loaded appinfo" << canonical << "version" << library->m_fileVersion;
    if (hold)
        ++library->m_holds;
    return library;
}

AppInfoVDF *AppInfoVDF::instance()
{
    if (const auto rootPath = Steam::instance()->storeRoot(); !rootPath.isEmpty())
        if (auto *library = loadForSteamRoot(rootPath))
            return library;
    {
        QMutexLocker lock{&appInfoMutex()};
        if (!g_libraries.isEmpty())
            return g_libraries.constFirst();
    }

    static auto *empty = new AppInfoVDF{QString{}};
    return empty;
}
