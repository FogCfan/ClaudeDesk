#pragma once
// Archives .zip (lecture et écriture), pour l'export / import de projets (workspace/ProjectTransfer).
// Compression « deflate » par zlib, ou « stockée » pour les fichiers déjà compressés (images, archives…).
// Pas de ZIP64 : une archive ou un fichier de plus de 4 Gio est refusé avec un message clair.
// Les noms sont en UTF-8 (drapeau 11), séparateur « / ». Les archives produites s'ouvrent dans l'Explorateur.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace util {

namespace fs = std::filesystem;

uint32_t crc32Of(const void* data, size_t size, uint32_t crc = 0);
// CRC-32 d'un fichier entier (faux si illisible).
bool crc32File(const fs::path& p, uint32_t& crc, uint64_t* size = nullptr);

class ZipWriter {
public:
    ~ZipWriter();
    bool open(const fs::path& p, std::string* error = nullptr);
    // Ajoute un fichier du disque, lu par morceaux (pas de copie en mémoire). `onBytes` reçoit les octets lus.
    bool addFile(const std::string& name, const fs::path& source, std::string* error = nullptr,
                 const std::function<void(uint64_t)>& onBytes = {}, const std::atomic<bool>* cancel = nullptr);
    bool addData(const std::string& name, const std::string& data, std::string* error = nullptr);
    // Écrit le répertoire central et ferme. Sans finish(), l'archive est inutilisable.
    bool finish(std::string* error = nullptr);
    uint64_t bytesWritten() const { return offset_; }
    int count() const { return (int)entries_.size(); }

private:
    struct Entry {
        std::string name;
        uint32_t crc = 0, csize = 0, size = 0, offset = 0;
        uint16_t method = 0, time = 0, date = 0;
    };
    bool add(const std::string& name, std::istream& in, uint64_t size, uint16_t dosTime, uint16_t dosDate,
             std::string* error, const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel);
    std::ofstream out_;
    uint64_t offset_ = 0;
    std::vector<Entry> entries_;
    bool finished_ = false;
};

class ZipReader {
public:
    struct Item {
        std::string name;
        uint64_t size = 0, csize = 0, offset = 0;  // offset = en-tête local
        uint32_t crc = 0;
        uint16_t method = 0;
        bool isDir() const { return !name.empty() && name.back() == '/'; }
    };
    bool open(const fs::path& p, std::string* error = nullptr);
    const std::vector<Item>& items() const { return items_; }
    const Item* find(const std::string& name) const;
    bool read(const Item& it, std::string& out, std::string* error = nullptr) const;
    // Décompresse vers un fichier (dossiers parents créés), CRC vérifié. Écrit d'abord « <dest>.part ».
    bool extract(const Item& it, const fs::path& dest, std::string* error = nullptr,
                 const std::function<void(uint64_t)>& onBytes = {}, const std::atomic<bool>* cancel = nullptr) const;

private:
    bool stream(const Item& it, const std::function<bool(const char*, size_t)>& sink, std::string* error,
                const std::function<void(uint64_t)>& onBytes, const std::atomic<bool>* cancel) const;
    fs::path path_;
    std::vector<Item> items_;
};

// Nom d'entrée sûr à l'extraction : relatif, sans « .. », ni lettre de lecteur, ni « \ ».
bool safeZipName(const std::string& name);

}  // namespace util
