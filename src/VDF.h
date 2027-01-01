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

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>

// Steamworks API definitions
using AppId_t = uint32_t;

class AppInfoVDF
{
public:
    enum class ValueType
    {
        String,
        Int32,
        Int64,
    };

    struct KeyValue
    {
        QString key;
        ValueType type = ValueType::String;
        QString stringValue;
        int64_t intValue = 0;

        int64_t asInt() const;
        double asDouble() const;
    };

    struct SectionData
    {
        QString name;
        QList<KeyValue> keys;
    };

    static AppInfoVDF *instance();
    // Load one Steam install's appinfo cache, handling both legacy appcache/appinfo.vdf (v39-v41)
    // and sharded appcache/appinfo/ (v42). When hold is true, also acquires a hold under the same lock.
    static AppInfoVDF *loadForSteamRoot(const QString &steamRoot, bool hold = false);
    // Load a specific appinfo.vdf file or sharded appinfo directory. The same canonical path
    // returns the library already loaded.
    static AppInfoVDF *load(const QString &path, bool hold = false);
    // Latest modification time across appcache/appinfo.vdf and any v42 shard files under steamRoot.
    static QDateTime latestModified(const QString &steamRoot);

    // Parse one app's binary VDF sections. Thread-safe; returns nullopt if the app is absent.
    std::optional<QList<SectionData>> parseApp(AppId_t appId);
    // Steam's cache is several megabytes and only needed while games are read. A scan and a check of one game can both be
    // at it, so the bytes read from disk are forgotten when the last hold() is released. parseApp() reads them again.
    void hold();
    void release();

    // For debug purposes only - dump every app's info into files in the cache directory
    void dumpAppInfo();

private:
    struct BlobSlice
    {
        size_t offset = 0;
        size_t size = 0;
    };

    struct StringSpan
    {
        size_t offset = 0;
        size_t length = 0;
    };

    struct Shard
    {
        QString path;
        QByteArray data;
        qint64 loadedSize = -1;
        QDateTime loadedMtime;
        uint32_t shardCount = 256;
        QList<StringSpan> strings;
        QHash<AppId_t, BlobSlice> apps;
        bool valid = false;
    };

    explicit AppInfoVDF(const QString &path);
    ~AppInfoVDF() = default;

    // Replace the cached bytes when the file on disk has changed. Keeps the previous bytes if the
    // new file is unreadable, which happens while Steam is still writing it.
    void refresh();
    bool adoptSingleFileBuffer(const QByteArray &data);
    static bool parseShardBuffer(const QByteArray &data, Shard &out);
    static QList<SectionData> parseBinaryVdf(
        const uint8_t *blob, size_t blobSize, bool useStringTable, const char *stringBase, const QList<StringSpan> &strings);
    Shard *loadOrRefreshShard(uint32_t shardIdx);
    QString shardFilePath(uint32_t shardIdx) const;
    bool isValid() const;

    QString m_appInfoPath;
    bool m_isSharded = false;
    uint32_t m_fileVersion = 0;
    int m_holds = 0;

    // Legacy single-file cache (v39-v41, or a single v42 shard file passed directly to load()).
    QByteArray m_data;
    QList<StringSpan> m_strings;
    QHash<AppId_t, BlobSlice> m_legacyApps;
    bool m_singleFileValid = false;
    qint64 m_loadedSize = -1;
    QDateTime m_loadedMtime;

    // Sharded directory cache (v42). Shards are loaded lazily and refreshed individually when
    // their size or mtime changes on disk.
    uint32_t m_shardCount = 256;
    QHash<uint32_t, Shard> m_shards;
};
