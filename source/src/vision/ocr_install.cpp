#include "ocr_install.h"
#include "win_handle.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <map>

#ifdef IPPVIEW_ZIP
#include <mz.h>
#include <mz_strm.h>
#include <mz_strm_mem.h>
#include <mz_zip.h>
#endif

namespace ippview {
namespace {
namespace fs = std::filesystem;
constexpr auto writeError = L"无法安装到 IppView 目录。请检查写入权限和可用空间。";
constexpr auto conflict = L"OCR 目录已有其他内容。请先移走该目录，或直接选择已安装的程序。";
constexpr auto invalid = L"便携包校验失败，请选择已验证的 IppOCR x64 ZIP。";

#ifdef IPPVIEW_ZIP
struct Reader {
    void* memory{mz_stream_mem_create()};
    void* zip{mz_zip_create()};
    bool opened{};

    bool open(std::vector<char>& bytes) {
        if (!memory || !zip || bytes.empty()) return false;
        mz_stream_mem_set_buffer(memory, bytes.data(), static_cast<int32_t>(bytes.size()));
        if (mz_stream_mem_open(memory, nullptr, MZ_OPEN_MODE_READ) != MZ_OK) return false;
        opened = mz_zip_open(zip, memory, MZ_OPEN_MODE_READ) == MZ_OK;
        return opened;
    }
    ~Reader() {
        if (opened) {
            if (mz_zip_entry_is_open(zip) == MZ_OK) mz_zip_entry_read_close(zip, nullptr, nullptr, nullptr);
            mz_zip_close(zip);
        }
        if (zip) mz_zip_delete(&zip);
        if (memory) mz_stream_mem_delete(&memory);
    }
};

WinHandle pinDirectory(const fs::path& path) {
    auto handle = takeHandle(CreateFileW(path.c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle || !GetFileInformationByHandle(handle.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != FILE_ATTRIBUTE_DIRECTORY)
        return {};
    return handle;
}

struct Entry {
    int64_t position, size;
    bool optional, wanted;
    bool present{}, created{}, removing{};
    WinHandle file;
    fs::path output;
};
using Inventory = std::map<fs::path, Entry>;

// Only the recognition models in the pinned 0.2.1 package can be omitted.
bool inventory(void* zip, OcrVersion version, const OcrReaders& readers, Inventory& files) {
    const bool legacy = version == OcrVersion::V010;
    const size_t expected = legacy ? 17 : 29;
    std::map<fs::path, bool> models;
    if (version == OcrVersion::V021)
        for (const auto& id : allOcrReaders())
            models.emplace(fs::path(L"models") / ocrModelFile(id), readers.contains(id));

    constexpr std::string_view prefix = "IppOCR-x64/";
    int64_t remaining = legacy ? 64 << 20 : 160 << 20;
    auto status = mz_zip_goto_first_entry(zip);
    while (status == MZ_OK) {
        mz_zip_file* entry{};
        if (files.size() >= expected || mz_zip_entry_get_info(zip, &entry) != MZ_OK || !entry || !entry->filename ||
            entry->uncompressed_size <= 0 || entry->uncompressed_size > remaining) return false;
        remaining -= entry->uncompressed_size;
        std::string_view name(entry->filename, entry->filename_size);
        if (!name.starts_with(prefix)) return false;
        name.remove_prefix(prefix.size());
        if (name.empty() || name.find_first_of("\\:") != name.npos || name.find("..") != name.npos ||
            name.find('\0') != name.npos) return false;
        const fs::path relative(name);
        const auto parent = relative.parent_path();
        if (relative.is_absolute() || relative.has_root_path() ||
            (!parent.empty() && parent != L"models" && parent != L"licenses")) return false;
        const auto model = models.extract(relative);
        if (!files.emplace(relative, Entry{mz_zip_get_entry(zip), entry->uncompressed_size,
                                           !model.empty(), model.empty() || model.mapped()}).second) return false;
        status = mz_zip_goto_next_entry(zip);
    }
    return files.size() == expected && status == MZ_END_OF_LIST && models.empty();
}

bool transfer(void* zip, const Entry& entry, bool compare) {
    if (mz_zip_goto_entry(zip, entry.position) != MZ_OK ||
        mz_zip_entry_read_open(zip, 0, nullptr) != MZ_OK) return false;
    auto size = entry.size;
    const auto& file = entry.file;
    std::array<char, 32768> buffer, existing;
    while (size > 0) {
        const auto count = mz_zip_entry_read(zip, buffer.data(), static_cast<int32_t>(buffer.size()));
        if (count <= 0 || count > size) return false;
        const auto n = static_cast<DWORD>(count);
        DWORD done{};
        if (compare) {
            if (!ReadFile(file.get(), existing.data(), n, &done, nullptr) || done != n ||
                std::memcmp(buffer.data(), existing.data(), n)) return false;
        } else if (!WriteFile(file.get(), buffer.data(), n, &done, nullptr) || done != n) return false;
        size -= count;
    }
    return mz_zip_entry_read(zip, buffer.data(), 1) == 0 &&
           mz_zip_entry_read_close(zip, nullptr, nullptr, nullptr) == MZ_OK;
}

// An alternate stream can contain user data even when the model bytes match.
bool singleStream(HANDLE file) {
    alignas(FILE_STREAM_INFO) std::byte storage[sizeof(FILE_STREAM_INFO) + 64]{};
    if (!GetFileInformationByHandleEx(file, FileStreamInfo, storage, sizeof(storage))) {
        DWORD flags{};
        return GetVolumeInformationByHandleW(file, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) &&
               !(flags & FILE_NAMED_STREAMS);
    }
    return reinterpret_cast<const FILE_STREAM_INFO*>(storage)->NextEntryOffset == 0;
}

bool verify(void* zip, const fs::path& root, Inventory& files, OcrVersion version) {
    bool hasReader = version != OcrVersion::V021;
    for (const auto& folder : {root, root / L"models", root / L"licenses"}) {
        for (const auto& item : fs::directory_iterator(folder)) {
            const auto name = item.path().lexically_relative(root);
            if (name == L"models" || name == L"licenses") continue;
            const auto it = files.find(name);
            if (it == files.end() || it->second.present) return false;
            auto& entry = it->second;
            entry.present = true;
            if (entry.optional) hasReader = true;
            entry.file = takeHandle(CreateFileW(item.path().c_str(), GENERIC_READ | (entry.wanted ? 0 : DELETE),
                entry.wanted ? FILE_SHARE_READ : 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            LARGE_INTEGER length{};
            if (!entry.file || !GetFileInformationByHandle(entry.file.get(), &info) || info.nNumberOfLinks != 1 ||
                (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
                (!entry.wanted && ((info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) || !singleStream(entry.file.get()))) ||
                !GetFileSizeEx(entry.file.get(), &length) || length.QuadPart != entry.size ||
                !transfer(zip, entry, true)) return false;
        }
    }
    for (const auto& [name, entry] : files)
        if (!entry.present && !entry.optional) return false;
    return hasReader;
}

bool deleteOnClose(HANDLE file, bool remove) {
    FILE_DISPOSITION_INFO disposition{remove};
    return SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
}

// For a language change, keep every verified file locked. Mark obsolete models
// for deletion only after all writes succeed. A failed batch cancels the marks
// before closing any handle and discards only files created with CREATE_NEW.
struct Installation {
    fs::path root;
    Inventory& files;
    fs::path modelsPath{root / L"models"}, licensesPath{root / L"licenses"};
    WinHandle directory, models, licenses;
    bool staged{}, madeModels{}, madeLicenses{}, committed{};

    bool prepare(bool fresh) {
        if (fresh) {
            staged = CreateDirectoryW(root.c_str(), nullptr) != FALSE;
            if (!staged) return false;
            directory = pinDirectory(root);
            if (!directory) return false;
            madeModels = CreateDirectoryW(modelsPath.c_str(), nullptr) != FALSE;
            if (!madeModels) return false;
            madeLicenses = CreateDirectoryW(licensesPath.c_str(), nullptr) != FALSE;
            if (!madeLicenses) return false;
        }
        models = pinDirectory(modelsPath);
        licenses = pinDirectory(licensesPath);
        return models && licenses;
    }

    bool write(void* zip) {
        for (auto& [name, entry] : files) {
            if (!entry.wanted || entry.present) continue;
            entry.output = root / name;
            entry.file = takeHandle(CreateFileW(entry.output.c_str(), GENERIC_WRITE | DELETE,
                0, nullptr, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (!entry.file) return false;
            entry.created = true;
            if (!transfer(zip, entry, false) || !FlushFileBuffers(entry.file.get())) return false;
        }
        for (auto& [name, entry] : files) {
            if (entry.wanted || !entry.present) continue;
            if (!deleteOnClose(entry.file.get(), true)) return false;
            entry.removing = true;
        }
        return true;
    }

    ~Installation() {
        if (committed) return;
        // Publication releases the directory locks for MoveFileW. If it failed,
        // never clean through a substituted junction.
        if (staged && !directory) {
            directory = pinDirectory(root);
            if (!directory || (madeModels && !(models = pinDirectory(modelsPath))) ||
                (madeLicenses && !(licenses = pinDirectory(licensesPath)))) return;
        }
        for (auto& [name, entry] : files) {
            if (entry.removing) deleteOnClose(entry.file.get(), false);
            if (entry.created) {
                if (entry.file) deleteOnClose(entry.file.get(), true);
                else DeleteFileW(entry.output.c_str());
            }
            entry.file.reset();
        }
        if (staged) {
            licenses.reset();
            models.reset();
            if (madeLicenses) RemoveDirectoryW(licensesPath.c_str());
            if (madeModels) RemoveDirectoryW(modelsPath.c_str());
            directory.reset();
            RemoveDirectoryW(root.c_str());
        }
    }
};
#endif
} // namespace

fs::path ocrInstallationFolder(OcrVersion version) try {
    std::wstring module(32768, L'\0');
    const auto n = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!n || n >= module.size()) return {};
    module.resize(n);
    const auto app = fs::path(module).parent_path();
    if (!app.is_absolute()) return {};
    switch (version) {
    case OcrVersion::V010: return app / L"OCR";
    case OcrVersion::V020: return app / L"OCR-0.2.0";
    case OcrVersion::V021: return app / L"OCR-0.2.1";
    default: return {};
    }
} catch (...) {
    return {};
}

const wchar_t* installOcrPackage(const fs::path& zip, fs::path& installed, const OcrReaders& readers) try {
#ifdef IPPVIEW_ZIP
    auto package = verifiedOcrPackage(zip);
    Reader reader;
    if (package.version == OcrVersion::Invalid || !reader.open(package.bytes)) return invalid;
    const auto all = allOcrReaders();
    if (readers.empty() || !std::ranges::includes(all, readers))
        return L"请至少选择一种有效的 OCR 识别语言。";
    if (package.version != OcrVersion::V021 && readers != all)
        return L"按语言安装需使用 IppOCR v0.2.1 便携包。请更换 ZIP 或选择全部语言。";
    Inventory files;
    if (!inventory(reader.zip, package.version, readers, files)) return invalid;

    const auto target = ocrInstallationFolder(package.version);
    if (target.empty()) return writeError;
    const auto app = target.parent_path();
    auto exe = target / L"IppOCR.exe";
    const bool exists = GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
    auto current = exists ? pinDirectory(target) : WinHandle{};
    if (exists && !current) return conflict;
    const bool fresh = !exists || fs::is_empty(target);
    Installation tx{fresh ? app / (L".ippocr-" + std::to_wstring(GetCurrentProcessId()) +
                                   L"-" + std::to_wstring(GetTickCount64())) : target, files};
    if (!fresh) tx.directory = std::move(current);
    if (!tx.prepare(fresh)) return fresh ? writeError : conflict;
    if (!fresh && (!localOcrAvailable(exe) || !verify(reader.zip, target, files, package.version))) return conflict;
    if (!tx.write(reader.zip)) return writeError;
    if (fresh) {
        for (auto& [name, entry] : files) entry.file.reset();
        if (!localOcrAvailable(tx.root / L"IppOCR.exe")) return writeError;
        tx.licenses.reset();
        tx.models.reset();
        tx.directory.reset();
        current.reset();
        if (exists && !RemoveDirectoryW(target.c_str())) return conflict;
        if (!MoveFileW(tx.root.c_str(), target.c_str())) {
            if (exists) CreateDirectoryW(target.c_str(), nullptr);
            return writeError;
        }
    }
    tx.committed = true;
    installed = std::move(exe);
    return nullptr;
#else
    return L"此构建未包含 ZIP 组件。";
#endif
} catch (...) {
    return writeError;
}
} // namespace ippview
