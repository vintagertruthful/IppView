#include "ocr_install.h"
#include "local_ocr.h"
#include "win_handle.h"
#include <array>
#include <cstring>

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
constexpr auto invalid = L"便携包校验失败，请重新下载 IppOCR v0.1.0 的 x64 ZIP。";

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

bool directory(const fs::path& path) {
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES &&
           (flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == FILE_ATTRIBUTE_DIRECTORY;
}

// Publish a complete directory with one same-volume rename. Never merge files into
// an existing installation. A repeat install compares each file with the release.
struct Staging {
    fs::path root;
    bool owned{};
    ~Staging() {
        if (!owned || !directory(root)) return;
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

bool transfer(void* zip, const fs::path& path, int64_t size, bool compare) {
    auto file = takeHandle(CreateFileW(path.c_str(), compare ? GENERIC_READ : GENERIC_WRITE,
        FILE_SHARE_READ, nullptr, compare ? OPEN_EXISTING : CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!file) return false;
    if (compare) {
        BY_HANDLE_FILE_INFORMATION info{};
        LARGE_INTEGER length{};
        if (!GetFileInformationByHandle(file.get(), &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            !GetFileSizeEx(file.get(), &length) || length.QuadPart != size) return false;
    }
    if (mz_zip_entry_read_open(zip, 0, nullptr) != MZ_OK) return false;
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

bool unpack(void* zip, const fs::path& root, bool compare) {
    constexpr int expected = 17;
    for (auto name : {L"models", L"licenses"}) {
        const auto subdir = root / name;
        if (compare ? !directory(subdir) : !CreateDirectoryW(subdir.c_str(), nullptr)) return false;
    }
    if (compare) {
        // Never adopt a directory with extra DLLs or unrelated user files.
        int children = 0;
        for (const auto& folder : {root, root / L"models", root / L"licenses"})
            for ([[maybe_unused]] const auto& file : fs::directory_iterator(folder))
                if (++children > expected + 2) return false;
        if (children != expected + 2) return false;
    }
    constexpr std::string_view prefix = "IppOCR-x64/";
    int64_t remaining = 64 << 20;
    int count = 0;
    auto status = mz_zip_goto_first_entry(zip);
    while (status == MZ_OK) {
        mz_zip_file* entry{};
        if (++count > expected || mz_zip_entry_get_info(zip, &entry) != MZ_OK || !entry || !entry->filename ||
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
        if (!transfer(zip, root / relative, entry->uncompressed_size, compare)) return false;
        status = mz_zip_goto_next_entry(zip);
    }
    return count == expected && status == MZ_END_OF_LIST && localOcrAvailable(root / L"IppOCR.exe");
}
#endif
} // namespace

const wchar_t* installOcrPackage(const fs::path& zip, fs::path& installed) try {
#ifdef IPPVIEW_ZIP
    auto bytes = verifiedOcrPackage(zip);
    Reader reader;
    if (!reader.open(bytes)) return invalid;
    std::wstring module(32768, L'\0');
    const auto n = GetModuleFileNameW(nullptr, module.data(), static_cast<DWORD>(module.size()));
    if (!n || n >= module.size()) return writeError;
    module.resize(n);
    const auto app = fs::path(module).parent_path();
    const auto target = app / L"OCR";
    auto exe = target / L"IppOCR.exe";
    const bool exists = GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (exists && !directory(target)) return conflict;
    if (exists && !fs::is_empty(target)) {
        if (!unpack(reader.zip, target, true)) return conflict;
    } else {
        Staging stage{app / (L".ippocr-" + std::to_wstring(GetCurrentProcessId()) +
                              L"-" + std::to_wstring(GetTickCount64()))};
        if (!CreateDirectoryW(stage.root.c_str(), nullptr)) return writeError;
        stage.owned = true;
        if (!unpack(reader.zip, stage.root, false)) return writeError;
        if (exists && !RemoveDirectoryW(target.c_str())) return conflict;
        if (!MoveFileW(stage.root.c_str(), target.c_str())) {
            if (exists) CreateDirectoryW(target.c_str(), nullptr);
            return writeError;
        }
        stage.owned = false;
    }
    installed = std::move(exe);
    return nullptr;
#else
    return L"此构建未包含 ZIP 组件。";
#endif
} catch (...) {
    return writeError;
}
} // namespace ippview
