#include "save_container.hpp"

#include <QCoreApplication>
#include <QHash>
#include <QStringDecoder>
#include <QVector>

#include <zlib.h>

#include <cstdint>
#include <vector>

namespace mmod::app {

namespace {

// ---- LZString ---------------------------------------------------------------------------------
// Bits go into 16-bit units, the first bit at the top; each value is written lowest bit first.

class BitWriter {
public:
    void write(std::uint32_t value, int count) {
        for (int i = 0; i < count; ++i) {
            value_ = static_cast<std::uint16_t>((value_ << 1) | (value & 1));
            value >>= 1;
            if (position_ == 15) {
                position_ = 0;
                units_.push_back(value_);
                value_ = 0;
            } else {
                ++position_;
            }
        }
    }
    // As LZString ends: the last unit filled with zeros.
    std::vector<std::uint16_t> finish() {
        for (;;) {
            value_ = static_cast<std::uint16_t>(value_ << 1);
            if (position_ == 15) {
                units_.push_back(value_);
                break;
            }
            ++position_;
        }
        return std::move(units_);
    }

private:
    std::vector<std::uint16_t> units_;
    std::uint16_t value_ = 0;
    int position_ = 0;
};

class BitReader {
public:
    explicit BitReader(std::vector<std::uint16_t> units) : units_(std::move(units)) { value_ = unit(0); }
    std::uint32_t read(int count) {
        std::uint32_t result = 0;
        for (int i = 0; i < count; ++i) {
            const bool bit = (value_ & position_) != 0;
            position_ >>= 1;
            if (position_ == 0) {
                position_ = 0x8000;
                value_ = unit(index_++);
            }
            if (bit) result |= 1u << i;
        }
        return result;
    }
    bool past() const { return index_ > units_.size(); }

private:
    std::uint16_t unit(std::size_t i) const { return i < units_.size() ? units_[i] : 0; }
    std::vector<std::uint16_t> units_;
    std::uint16_t value_ = 0;
    std::uint32_t position_ = 0x8000;
    std::size_t index_ = 1;
};

std::vector<std::uint16_t> lzCompress(const QString& text) {
    BitWriter out;
    if (text.isEmpty()) return {};
    QHash<QString, std::uint32_t> dictionary;
    QHash<QString, bool> toCreate;  // single characters not written yet
    QString w;
    std::uint32_t enlargeIn = 2, dictSize = 3;
    int numBits = 2;
    auto enlarge = [&] {
        if (--enlargeIn == 0) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }
    };
    auto writeW = [&] {
        if (toCreate.contains(w)) {
            const std::uint16_t c = w.at(0).unicode();
            if (c < 256) {
                out.write(0, numBits);
                out.write(c, 8);
            } else {
                out.write(1, numBits);
                out.write(c, 16);
            }
            enlarge();
            toCreate.remove(w);
        } else {
            out.write(dictionary.value(w), numBits);
        }
        enlarge();
    };
    for (const QChar ch : text) {
        const QString c(ch);
        if (!dictionary.contains(c)) {
            dictionary.insert(c, dictSize++);
            toCreate.insert(c, true);
        }
        const QString wc = w + c;
        if (dictionary.contains(wc)) {
            w = wc;
        } else {
            writeW();
            dictionary.insert(wc, dictSize++);
            w = c;
        }
    }
    if (!w.isEmpty()) writeW();
    out.write(2, numBits);
    return out.finish();
}

std::optional<QString> lzDecompress(std::vector<std::uint16_t> units) {
    if (units.empty()) return std::nullopt;
    BitReader in(std::move(units));
    QVector<QString> dictionary{QString(), QString(), QString()};
    std::uint32_t enlargeIn = 4;
    int numBits = 3;
    QString entry, result, w;
    switch (in.read(2)) {
    case 0: entry = QChar(static_cast<char16_t>(in.read(8))); break;
    case 1: entry = QChar(static_cast<char16_t>(in.read(16))); break;
    default: return QString();
    }
    dictionary.append(entry);
    w = result = entry;
    for (;;) {
        if (in.past()) return std::nullopt;  // ran out before the end mark
        std::uint32_t c = in.read(numBits);
        switch (c) {
        case 0:
        case 1:
            dictionary.append(QChar(static_cast<char16_t>(in.read(c == 0 ? 8 : 16))));
            c = static_cast<std::uint32_t>(dictionary.size() - 1);
            --enlargeIn;
            break;
        case 2:
            return result;
        default:
            break;
        }
        if (enlargeIn == 0) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }
        if (c < static_cast<std::uint32_t>(dictionary.size()) && c > 2) {
            entry = dictionary[static_cast<int>(c)];
        } else if (c == static_cast<std::uint32_t>(dictionary.size())) {
            entry = w + w.at(0);
        } else {
            return std::nullopt;
        }
        result += entry;
        dictionary.append(w + entry.at(0));
        --enlargeIn;
        w = entry;
        if (enlargeIn == 0) {
            enlargeIn = 1u << numBits;
            ++numBits;
        }
        if (result.size() > 512 * 1024 * 1024) return std::nullopt;
    }
}

// ---- zlib -------------------------------------------------------------------------------------

std::optional<QByteArray> inflateZlib(const QByteArray& data) {
    if (data.size() < 2 || static_cast<unsigned char>(data[0]) != 0x78) return std::nullopt;
    z_stream s{};
    if (inflateInit(&s) != Z_OK) return std::nullopt;
    s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(data.constData()));
    s.avail_in = static_cast<uInt>(data.size());
    QByteArray out;
    char buffer[65536];
    int r = Z_OK;
    while (r == Z_OK) {
        s.next_out = reinterpret_cast<Bytef*>(buffer);
        s.avail_out = sizeof buffer;
        r = inflate(&s, Z_NO_FLUSH);
        out.append(buffer, static_cast<qsizetype>(sizeof buffer - s.avail_out));
        if (out.size() > 512 * 1024 * 1024) r = Z_MEM_ERROR;
    }
    inflateEnd(&s);
    if (r != Z_STREAM_END) return std::nullopt;
    return out;
}

QByteArray deflateZlib(const QByteArray& data) {
    uLongf size = compressBound(static_cast<uLong>(data.size()));
    QByteArray out(static_cast<qsizetype>(size), Qt::Uninitialized);
    if (compress2(reinterpret_cast<Bytef*>(out.data()), &size, reinterpret_cast<const Bytef*>(data.constData()),
                  static_cast<uLong>(data.size()), 6) != Z_OK) {
        return {};
    }
    out.resize(static_cast<qsizetype>(size));
    return out;
}

bool looksLikeJson(const QByteArray& text) {
    for (const char c : text) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        return c == '{' || c == '[';
    }
    return false;
}

bool isBase64Text(const QByteArray& data) {
    if (data.isEmpty()) return false;
    for (const char c : data) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' ||
                        c == '/' || c == '=' || c == '\r' || c == '\n';
        if (!ok) return false;
    }
    return true;
}

std::optional<QString> strictUtf8(const QByteArray& data) {
    QStringDecoder decoder(QStringDecoder::Utf8);
    QString text = decoder.decode(data);
    if (decoder.hasError()) return std::nullopt;
    return text;
}

}  // namespace

QString lzstring_compress_base64(const QString& text) {
    const auto units = lzCompress(text);
    QByteArray bytes;
    bytes.reserve(static_cast<qsizetype>(units.size() * 2));
    for (const auto u : units) {
        bytes.append(static_cast<char>(u >> 8));
        bytes.append(static_cast<char>(u & 0xFF));
    }
    return QString::fromLatin1(bytes.toBase64());
}

std::optional<QString> lzstring_decompress_base64(const QByteArray& base64) {
    const QByteArray bytes = QByteArray::fromBase64(base64);
    std::vector<std::uint16_t> units;
    units.reserve(static_cast<std::size_t>(bytes.size() / 2));
    for (qsizetype i = 0; i + 1 < bytes.size(); i += 2) {
        units.push_back(static_cast<std::uint16_t>((static_cast<unsigned char>(bytes[i]) << 8) |
                                                   static_cast<unsigned char>(bytes[i + 1])));
    }
    return lzDecompress(std::move(units));
}

std::optional<UnpackedSave> unpack_save(const QByteArray& file) {
    if (isBase64Text(file) && file.size() >= 8) {
        if (const auto text = lzstring_decompress_base64(file); text && looksLikeJson(text->toUtf8())) {
            return UnpackedSave{SavePacking::LzString, text->toUtf8()};
        }
    }
    if (const auto inside = inflateZlib(file); inside && looksLikeJson(*inside)) {
        return UnpackedSave{SavePacking::Zlib, *inside};
    }
    // Each compressed byte as a character: zlib's first byte (0x78, "x") is the file's first byte too.
    if (file.isEmpty() || static_cast<unsigned char>(file[0]) != 0x78) return std::nullopt;
    if (const auto text = strictUtf8(file)) {
        QByteArray bytes;
        bytes.reserve(text->size());
        for (const QChar c : *text) {
            if (c.unicode() > 0xFF) return std::nullopt;
            bytes.append(static_cast<char>(c.unicode()));
        }
        if (const auto inside = inflateZlib(bytes); inside && looksLikeJson(*inside)) {
            return UnpackedSave{SavePacking::ZlibText, *inside};
        }
    }
    return std::nullopt;
}

std::optional<QByteArray> pack_save(const QByteArray& inside, SavePacking packing) {
    switch (packing) {
    case SavePacking::None:
        return inside;
    case SavePacking::LzString: {
        const auto text = strictUtf8(inside);
        if (!text) return std::nullopt;
        return lzstring_compress_base64(*text).toLatin1();
    }
    case SavePacking::Zlib: {
        QByteArray out = deflateZlib(inside);
        if (out.isEmpty()) return std::nullopt;
        return out;
    }
    case SavePacking::ZlibText: {
        const QByteArray zipped = deflateZlib(inside);
        if (zipped.isEmpty()) return std::nullopt;
        return QString::fromLatin1(zipped).toUtf8();
    }
    }
    return std::nullopt;
}

QString save_packing_name(SavePacking packing) {
    switch (packing) {
    case SavePacking::None: return {};
    case SavePacking::LzString: return QCoreApplication::translate("SaveFields", "JSON compressed with LZString (as RPG Maker MV saves)");
    case SavePacking::Zlib:
    case SavePacking::ZlibText: return QCoreApplication::translate("SaveFields", "JSON compressed with zlib (as RPG Maker MZ saves)");
    }
    return {};
}

}  // namespace mmod::app
