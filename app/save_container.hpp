#pragma once

#include <QByteArray>
#include <QString>

#include <optional>

namespace mmod::app {

// Saves kept packed inside another layer: the save editor shows (and changes) what's inside, and
// packs it the same way again when saving.
enum class SavePacking {
    None,
    LzString,   // RPG Maker MV (.rpgsave): the JSON compressed with LZString, as Base64 text
    Zlib,       // RPG Maker MZ (.rmmzsave): the JSON compressed with zlib
    ZlibText,   // the same, each compressed byte written as a character in UTF-8 (how MZ writes it)
};

struct UnpackedSave {
    SavePacking packing = SavePacking::None;
    QByteArray inside;  // the JSON, UTF-8
};

// What's inside `file` if it's packed in a way MMOD knows (and holds JSON), or nullopt.
std::optional<UnpackedSave> unpack_save(const QByteArray& file);
// `inside` packed again as `packing` (nullopt if it can't be: e.g. not UTF-8 text for LZString).
std::optional<QByteArray> pack_save(const QByteArray& inside, SavePacking packing);
QString save_packing_name(SavePacking packing);

// LZString (as RPG Maker MV's js/libs/lz-string.js): compressToBase64 / decompressFromBase64.
QString lzstring_compress_base64(const QString& text);
std::optional<QString> lzstring_decompress_base64(const QByteArray& base64);

}  // namespace mmod::app
