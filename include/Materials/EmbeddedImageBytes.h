// Copyright (C) 2026 ModelViewer-Qt contributors. SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <QByteArray>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QString>

// The original PNG / JPEG bytes of embedded textures (USD packages, other formats that carry compressed images), kept under the texture's
// "embedded://" path key. The viewer holds only decoded pixels for them; an exporter that finds the bytes here writes them unchanged instead of
// encoding the pixels again (which is slow and loses quality on JPEG). Filled at import, read by the exporters; an image that is not here is
// re-encoded as before.
namespace EmbeddedImageBytes
{
struct Entry
{
    QByteArray bytes;
    bool jpeg = false;
};

inline QMutex& mutex()
{
    static QMutex m;
    return m;
}

inline QHash<QString, Entry>& store()
{
    static QHash<QString, Entry> s;
    return s;
}

inline qint64& total()
{
    static qint64 t = 0;
    return t;
}

constexpr qint64 Limit = 1024ll * 1024 * 1024; // the registry never holds more than this

// True when `data` starts like a PNG (jpeg = false) or a JPEG (jpeg = true); other formats are not kept.
inline bool recognise(const char* data, qint64 size, bool* jpeg)
{
    if (size >= 8 && static_cast<unsigned char>(data[0]) == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
    {
        *jpeg = false;
        return true;
    }
    if (size >= 3 && static_cast<unsigned char>(data[0]) == 0xFF && static_cast<unsigned char>(data[1]) == 0xD8 && static_cast<unsigned char>(data[2]) == 0xFF)
    {
        *jpeg = true;
        return true;
    }
    return false;
}

inline void add(const QString& key, const char* data, qint64 size)
{
    bool jpeg = false;
    if (key.isEmpty() || !data || size <= 0 || !recognise(data, size, &jpeg))
        return;
    QMutexLocker lock(&mutex());
    if (store().contains(key) || total() + size > Limit)
        return;
    store().insert(key, Entry{ QByteArray(data, static_cast<int>(size)), jpeg });
    total() += size;
}

inline bool find(const QString& key, Entry* out)
{
    QMutexLocker lock(&mutex());
    const auto it = store().constFind(key);
    if (it == store().constEnd())
        return false;
    *out = it.value();
    return true;
}
}
