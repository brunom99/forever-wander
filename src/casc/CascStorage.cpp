#include "casc/CascStorage.hpp"

#include <CascLib.h>
#include <stdexcept>

namespace wow {

CascStorage::CascStorage(const std::string& installPath, const std::string& product) {
    std::string params = installPath;
    if (!product.empty()) params += CASC_PARAM_SEPARATOR + product;
    HANDLE handle = nullptr;
    if (!CascOpenStorage(params.c_str(), 0, &handle)) {
        throw std::runtime_error("Impossible d'ouvrir le stockage CASC '" + params +
                                 "' (erreur " + std::to_string(GetCascError()) + ")");
    }
    handle_ = handle;
}

CascStorage::~CascStorage() {
    if (handle_) CascCloseStorage(handle_);
}

std::optional<std::vector<uint8_t>> CascStorage::read(uint32_t fileDataId) const {
    if (fileDataId == 0) return std::nullopt;
    // Les blocs chiffrés (clé inconnue, ex. sections de correctifs des DB2) sont lus comme des zéros.
    return readImpl(CASC_FILE_DATA_ID(fileDataId), CASC_OPEN_BY_FILEID | CASC_OVERCOME_ENCRYPTED);
}

std::optional<std::vector<uint8_t>> CascStorage::read(const std::string& path) const {
    return readImpl(path.c_str(), CASC_OPEN_BY_NAME);
}

std::optional<std::vector<uint8_t>> CascStorage::readImpl(const void* name, uint32_t openFlags) const {
    std::lock_guard lock(mutex_);
    HANDLE file = nullptr;
    if (!CascOpenFile(handle_, name, 0, openFlags, &file)) return std::nullopt;

    std::optional<std::vector<uint8_t>> result;
    ULONGLONG size = 0;
    if (CascGetFileSize64(file, &size) && size < (1ull << 31)) {
        std::vector<uint8_t> data(static_cast<size_t>(size));
        DWORD read = 0;
        if (CascReadFile(file, data.data(), static_cast<DWORD>(data.size()), &read) && read == data.size()) {
            result = std::move(data);
        }
    }
    CascCloseFile(file);
    return result;
}

std::string CascStorage::diagnose(uint32_t fileDataId) const {
    std::lock_guard lock(mutex_);
    HANDLE file = nullptr;
    if (!CascOpenFile(handle_, CASC_FILE_DATA_ID(fileDataId), 0, CASC_OPEN_BY_FILEID, &file))
        return "ouverture : erreur " + std::to_string(GetCascError());
    std::string text = "ouvert";
    CASC_FILE_FULL_INFO info{};
    if (CascGetFileInfo(file, CascFileFullInfo, &info, sizeof(info), nullptr))
        text += ", taille " + std::to_string(info.ContentSize) + ", locale " + std::to_string(info.LocaleFlags) +
                ", contenu " + std::to_string(info.ContentFlags);
    ULONGLONG size = 0;
    if (!CascGetFileSize64(file, &size)) text += ", taille : erreur " + std::to_string(GetCascError());
    else {
        std::vector<uint8_t> data(static_cast<size_t>(size));
        DWORD read = 0;
        if (!CascReadFile(file, data.data(), DWORD(size), &read))
            text += ", lecture : erreur " + std::to_string(GetCascError());
        text += ", lu " + std::to_string(read) + "/" + std::to_string(size);
    }
    CascCloseFile(file);
    return text;
}

uint64_t CascStorage::fileCount() const {
    std::lock_guard lock(mutex_);
    DWORD count = 0;
    if (!CascGetStorageInfo(handle_, CascStorageTotalFileCount, &count, sizeof(count), nullptr)) return 0;
    return count;
}

} // namespace wow
