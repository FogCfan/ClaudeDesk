#include "util/Zip.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <ctime>
#include <sstream>

#include <zlib.h>

#include "util/Paths.h"
#include "util/Strings.h"

namespace util {

namespace {

constexpr uint32_t kLocalSig = 0x04034b50, kCentralSig = 0x02014b50, kEndSig = 0x06054b50;
constexpr uint16_t kUtf8Flag = 0x0800;
constexpr size_t kChunk = 256 * 1024;

void put16(std::string& s, uint16_t v) {
    s += (char)(v & 0xff);
    s += (char)(v >> 8);
}
void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s += (char)((v >> (8 * i)) & 0xff);
}
uint16_t get16(const unsigned char* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const unsigned char* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void dosDateTime(int64_t unix, uint16_t& time, uint16_t& date) {
    std::time_t t = (std::time_t)unix;
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    if (tm.tm_year < 80) tm.tm_year = 80, tm.tm_mon = 0, tm.tm_mday = 1, tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
    time = (uint16_t)((tm.tm_hour << 11) | (tm.tm_min << 5) | (tm.tm_sec / 2));
    date = (uint16_t)(((tm.tm_year - 80) << 9) | ((tm.tm_mon + 1) << 5) | tm.tm_mday);
}

int64_t fileUnixTime(const fs::path& p) {
    std::error_code ec;
    auto ft = fs::last_write_time(p, ec);
    if (ec) return nowUnix();
    auto sys = std::chrono::system_clock::now() +
               std::chrono::duration_cast<std::chrono::system_clock::duration>(ft - fs::file_time_type::clock::now());
    return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

// Fichiers déjà compressés : les recompresser ne gagne rien et coûte du temps.
bool storeOnly(const std::string& name) {
    static const char* exts[] = {".png", ".jpg", ".jpeg", ".gif", ".webp", ".zip", ".gz",  ".7z",   ".xz",
                                 ".bz2", ".zst", ".mp4",  ".mp3", ".ogg",  ".woff", ".woff2", ".bundle", ".pack"};
    std::string low = toLower(name);
    for (const char* e : exts)
        if (endsWith(low, e)) return true;
    return false;
}

void setError(std::string* error, const std::string& msg) {
    if (error) *error = msg;
}

}  // namespace

uint32_t crc32Of(const void* data, size_t size, uint32_t crc) {
    const auto* p = static_cast<const Bytef*>(data);
    uLong c = crc;
    while (size > 0) {
        uInt n = (uInt)std::min<size_t>(size, 1u << 30);
        c = ::crc32(c, p, n);
        p += n;
        size -= n;
    }
    return (uint32_t)c;
}

bool crc32File(const fs::path& p, uint32_t& crc, uint64_t* size) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    std::vector<char> buf(kChunk);
    crc = 0;
    uint64_t total = 0;
    while (in) {
        in.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = in.gcount();
        if (n <= 0) break;
        crc = crc32Of(buf.data(), (size_t)n, crc);
        total += (uint64_t)n;
    }
    if (size) *size = total;
    return true;
}

bool safeZipName(const std::string& name) {
    if (name.empty() || name.size() > 4096) return false;
    if (name.find('\\') != std::string::npos || name.find(':') != std::string::npos) return false;
    if (name.front() == '/') return false;
    for (const auto& part : split(name, '/'))
        if (part == "..") return false;
    return true;
}

// --- Écriture ------------------------------------------------------------------------------------------------------

ZipWriter::~ZipWriter() {
    if (out_.is_open() && !finished_) out_.close();
}

bool ZipWriter::open(const fs::path& p, std::string* error) {
    out_.open(p, std::ios::binary | std::ios::trunc);
    if (!out_) {
        setError(error, "impossible de créer " + pathToUtf8(p));
        return false;
    }
    offset_ = 0;
    entries_.clear();
    finished_ = false;
    return true;
}

bool ZipWriter::addFile(const std::string& name, const fs::path& source, std::string* error,
                        const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel) {
    std::error_code ec;
    uint64_t size = fs::file_size(source, ec);
    if (ec) {
        setError(error, "illisible : " + pathToUtf8(source));
        return false;
    }
    std::ifstream in(source, std::ios::binary);
    if (!in) {
        setError(error, "illisible : " + pathToUtf8(source));
        return false;
    }
    uint16_t t, d;
    dosDateTime(fileUnixTime(source), t, d);
    return add(name, in, size, t, d, error, onBytes, cancel);
}

bool ZipWriter::addData(const std::string& name, const std::string& data, std::string* error) {
    std::istringstream in(data);
    uint16_t t, d;
    dosDateTime(nowUnix(), t, d);
    return add(name, in, data.size(), t, d, error, {}, nullptr);
}

bool ZipWriter::add(const std::string& name, std::istream& in, uint64_t size, uint16_t dosTime, uint16_t dosDate,
                    std::string* error, const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel) {
    if (!out_ || finished_) {
        setError(error, "archive fermée");
        return false;
    }
    if (size >= 0xFFFFFFFFull || offset_ >= 0xFFFFFFFFull) {
        setError(error, "archive trop grosse (plus de 4 Gio) : " + name);
        return false;
    }
    if (entries_.size() >= 0xFFFF) {
        setError(error, "trop de fichiers pour une archive (65 535 au plus)");
        return false;
    }
    Entry e;
    e.name = name;
    e.offset = (uint32_t)offset_;
    e.method = storeOnly(name) ? 0 : 8;
    e.time = dosTime;
    e.date = dosDate;

    std::string hdr;
    put32(hdr, kLocalSig);
    put16(hdr, 20);
    put16(hdr, kUtf8Flag);
    put16(hdr, e.method);
    put16(hdr, e.time);
    put16(hdr, e.date);
    put32(hdr, 0);  // CRC, tailles : complétés après les données
    put32(hdr, 0);
    put32(hdr, 0);
    put16(hdr, (uint16_t)name.size());
    put16(hdr, 0);
    hdr += name;
    out_.write(hdr.data(), (std::streamsize)hdr.size());

    std::vector<char> buf(kChunk), zbuf(kChunk);
    uint64_t csize = 0, read = 0;
    uint32_t crc = 0;
    z_stream z{};
    if (e.method == 8 && deflateInit2(&z, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        setError(error, "zlib : initialisation impossible");
        return false;
    }
    bool ok = true;
    for (;;) {
        if (cancel && cancel->load()) {
            setError(error, "annulé");
            ok = false;
            break;
        }
        in.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = in.gcount();
        const bool last = n <= 0 || !in;
        if (n > 0) {
            crc = crc32Of(buf.data(), (size_t)n, crc);
            read += (uint64_t)n;
            if (onBytes) onBytes((uint64_t)n);
        }
        if (e.method == 0) {
            if (n > 0) out_.write(buf.data(), n), csize += (uint64_t)n;
        } else {
            z.next_in = reinterpret_cast<Bytef*>(buf.data());
            z.avail_in = (uInt)std::max<std::streamsize>(n, 0);
            int flush = last ? Z_FINISH : Z_NO_FLUSH;
            int r;
            do {
                z.next_out = reinterpret_cast<Bytef*>(zbuf.data());
                z.avail_out = (uInt)zbuf.size();
                r = deflate(&z, flush);
                size_t have = zbuf.size() - z.avail_out;
                if (have) out_.write(zbuf.data(), (std::streamsize)have), csize += have;
            } while (z.avail_out == 0 || (flush == Z_FINISH && r != Z_STREAM_END && r != Z_STREAM_ERROR));
            if (r == Z_STREAM_ERROR) {
                setError(error, "zlib : erreur de compression");
                ok = false;
                break;
            }
        }
        if (last) break;
    }
    if (e.method == 8) deflateEnd(&z);
    // Un fichier qui grandit pendant la lecture (session Claude Code en cours) est pris tel qu'il a été lu.
    if (ok && csize >= 0xFFFFFFFFull) {
        setError(error, "archive trop grosse (plus de 4 Gio) : " + name);
        ok = false;
    }
    if (!ok) {
        out_.close();
        return false;
    }
    e.crc = crc;
    e.csize = (uint32_t)csize;
    e.size = (uint32_t)read;
    // Retour sur l'en-tête local pour y écrire le CRC et les tailles.
    const uint64_t end = offset_ + hdr.size() + csize;
    std::string fix;
    put32(fix, e.crc);
    put32(fix, e.csize);
    put32(fix, e.size);
    out_.seekp((std::streamoff)(offset_ + 14));
    out_.write(fix.data(), (std::streamsize)fix.size());
    out_.seekp((std::streamoff)end);
    offset_ = end;
    if (!out_) {
        setError(error, "écriture impossible (disque plein ?)");
        return false;
    }
    entries_.push_back(std::move(e));
    return true;
}

bool ZipWriter::finish(std::string* error) {
    if (!out_.is_open() || finished_) {
        setError(error, "archive fermée");
        return false;
    }
    std::string cd;
    for (const auto& e : entries_) {
        put32(cd, kCentralSig);
        put16(cd, 20);
        put16(cd, 20);
        put16(cd, kUtf8Flag);
        put16(cd, e.method);
        put16(cd, e.time);
        put16(cd, e.date);
        put32(cd, e.crc);
        put32(cd, e.csize);
        put32(cd, e.size);
        put16(cd, (uint16_t)e.name.size());
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, 0);
        put32(cd, 0);
        put32(cd, e.offset);
        cd += e.name;
    }
    if (offset_ + cd.size() >= 0xFFFFFFFFull) {
        setError(error, "archive trop grosse (plus de 4 Gio)");
        return false;
    }
    std::string end;
    put32(end, kEndSig);
    put16(end, 0);
    put16(end, 0);
    put16(end, (uint16_t)entries_.size());
    put16(end, (uint16_t)entries_.size());
    put32(end, (uint32_t)cd.size());
    put32(end, (uint32_t)offset_);
    put16(end, 0);
    out_.write(cd.data(), (std::streamsize)cd.size());
    out_.write(end.data(), (std::streamsize)end.size());
    offset_ += cd.size() + end.size();
    out_.close();
    finished_ = true;
    if (out_.fail()) {
        setError(error, "écriture impossible (disque plein ?)");
        return false;
    }
    return true;
}

// --- Lecture -------------------------------------------------------------------------------------------------------

bool ZipReader::open(const fs::path& p, std::string* error) {
    path_ = p;
    items_.clear();
    std::ifstream in(p, std::ios::binary);
    if (!in) {
        setError(error, "impossible d'ouvrir " + pathToUtf8(p));
        return false;
    }
    in.seekg(0, std::ios::end);
    const uint64_t size = (uint64_t)in.tellg();
    if (size < 22) {
        setError(error, "ce fichier n'est pas une archive .zip");
        return false;
    }
    const uint64_t tail = std::min<uint64_t>(size, 22 + 65535);
    std::vector<unsigned char> buf((size_t)tail);
    in.seekg((std::streamoff)(size - tail));
    in.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)tail);
    long pos = -1;
    for (long i = (long)tail - 22; i >= 0; --i)
        if (get32(&buf[(size_t)i]) == kEndSig) {
            pos = i;
            break;
        }
    if (pos < 0) {
        setError(error, "ce fichier n'est pas une archive .zip");
        return false;
    }
    const unsigned char* end = &buf[(size_t)pos];
    const uint16_t count = get16(end + 10);
    const uint32_t cdSize = get32(end + 12), cdOffset = get32(end + 16);
    if (cdOffset == 0xFFFFFFFFu || count == 0xFFFF) {
        setError(error, "archive ZIP64 non prise en charge");
        return false;
    }
    if ((uint64_t)cdOffset + cdSize > size) {
        setError(error, "archive abîmée (répertoire central hors du fichier)");
        return false;
    }
    std::vector<unsigned char> cd(cdSize);
    in.seekg(cdOffset);
    in.read(reinterpret_cast<char*>(cd.data()), cdSize);
    if (!in) {
        setError(error, "archive abîmée");
        return false;
    }
    size_t o = 0;
    for (uint16_t i = 0; i < count; ++i) {
        if (o + 46 > cd.size() || get32(&cd[o]) != kCentralSig) {
            setError(error, "archive abîmée (répertoire central)");
            items_.clear();
            return false;
        }
        Item it;
        it.method = get16(&cd[o + 10]);
        it.crc = get32(&cd[o + 16]);
        it.csize = get32(&cd[o + 20]);
        it.size = get32(&cd[o + 24]);
        const uint16_t nameLen = get16(&cd[o + 28]), extraLen = get16(&cd[o + 30]), commentLen = get16(&cd[o + 32]);
        it.offset = get32(&cd[o + 42]);
        if (o + 46 + nameLen > cd.size()) {
            setError(error, "archive abîmée (nom)");
            items_.clear();
            return false;
        }
        it.name.assign(reinterpret_cast<const char*>(&cd[o + 46]), nameLen);
        std::replace(it.name.begin(), it.name.end(), '\\', '/');
        o += 46 + (size_t)nameLen + extraLen + commentLen;
        items_.push_back(std::move(it));
    }
    return true;
}

const ZipReader::Item* ZipReader::find(const std::string& name) const {
    for (const auto& it : items_)
        if (it.name == name) return &it;
    return nullptr;
}

bool ZipReader::stream(const Item& it, const std::function<bool(const char*, size_t)>& sink, std::string* error,
                       const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel) const {
    if (it.method != 0 && it.method != 8) {
        setError(error, "méthode de compression non prise en charge : " + it.name);
        return false;
    }
    std::ifstream in(path_, std::ios::binary);
    unsigned char lh[30];
    in.seekg((std::streamoff)it.offset);
    in.read(reinterpret_cast<char*>(lh), 30);
    if (!in || get32(lh) != kLocalSig) {
        setError(error, "archive abîmée (en-tête de " + it.name + ")");
        return false;
    }
    in.seekg((std::streamoff)(it.offset + 30 + get16(lh + 26) + get16(lh + 28)));
    std::vector<char> buf(kChunk), out(kChunk);
    uint64_t left = it.csize, produced = 0;
    uint32_t crc = 0;
    z_stream z{};
    if (it.method == 8 && inflateInit2(&z, -15) != Z_OK) {
        setError(error, "zlib : initialisation impossible");
        return false;
    }
    bool ok = true, done = it.method == 8 ? false : true;
    while (left > 0 || (it.method == 8 && !done)) {
        if (cancel && cancel->load()) {
            setError(error, "annulé");
            ok = false;
            break;
        }
        size_t n = (size_t)std::min<uint64_t>(left, buf.size());
        if (n > 0) {
            in.read(buf.data(), (std::streamsize)n);
            if ((size_t)in.gcount() != n) {
                setError(error, "archive tronquée : " + it.name);
                ok = false;
                break;
            }
            left -= n;
        }
        if (it.method == 0) {
            crc = crc32Of(buf.data(), n, crc);
            produced += n;
            if (onBytes) onBytes(n);
            if (!sink(buf.data(), n)) {
                ok = false;
                break;
            }
            continue;
        }
        z.next_in = reinterpret_cast<Bytef*>(buf.data());
        z.avail_in = (uInt)n;
        do {
            z.next_out = reinterpret_cast<Bytef*>(out.data());
            z.avail_out = (uInt)out.size();
            int r = inflate(&z, Z_NO_FLUSH);
            if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) {
                setError(error, "données compressées invalides : " + it.name);
                ok = false;
                break;
            }
            size_t have = out.size() - z.avail_out;
            if (have) {
                crc = crc32Of(out.data(), have, crc);
                produced += have;
                if (onBytes) onBytes(have);
                if (!sink(out.data(), have)) {
                    ok = false;
                    break;
                }
            }
            if (r == Z_STREAM_END) {
                done = true;
                break;
            }
            if (r == Z_BUF_ERROR && n == 0) {  // plus rien à lire, flux incomplet
                setError(error, "archive tronquée : " + it.name);
                ok = false;
                break;
            }
        } while (z.avail_out == 0 || z.avail_in > 0);
        if (!ok) break;
    }
    if (it.method == 8) inflateEnd(&z);
    if (ok && (produced != it.size || crc != it.crc)) {
        setError(error, "contenu abîmé (CRC) : " + it.name);
        ok = false;
    }
    return ok;
}

bool ZipReader::read(const Item& it, std::string& out, std::string* error) const {
    out.clear();
    out.reserve((size_t)it.size);
    return stream(
        it,
        [&](const char* d, size_t n) {
            out.append(d, n);
            return true;
        },
        error, {}, nullptr);
}

bool ZipReader::extract(const Item& it, const fs::path& dest, std::string* error,
                        const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel) const {
    std::error_code ec;
    if (dest.has_parent_path()) fs::create_directories(dest.parent_path(), ec);
    fs::path part = dest;
    part += ".part";
    bool ok;
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        if (!out) {
            setError(error, "impossible d'écrire " + pathToUtf8(dest));
            return false;
        }
        ok = stream(
            it,
            [&](const char* d, size_t n) {
                out.write(d, (std::streamsize)n);
                return (bool)out;
            },
            error, onBytes, cancel);
        out.close();
        if (ok && out.fail()) {
            setError(error, "écriture impossible (disque plein ?) : " + pathToUtf8(dest));
            ok = false;
        }
    }
    if (ok) {
        fs::rename(part, dest, ec);
        if (ec) {
            // Fichier cible verrouillé ou existant sur certains systèmes : remplacement en deux temps.
            fs::remove(dest, ec);
            fs::rename(part, dest, ec);
            if (ec) {
                setError(error, "impossible de remplacer " + pathToUtf8(dest) + " (ouvert ailleurs ?)");
                ok = false;
            }
        }
    }
    if (!ok) fs::remove(part, ec);
    return ok;
}

}  // namespace util
