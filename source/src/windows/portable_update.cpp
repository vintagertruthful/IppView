#include "portable_update.h"
#include "win_handle.h"

#ifdef IPPVIEW_ZIP
#include <bcrypt.h>
#include <tlhelp32.h>
#include <winver.h>
#include <mz.h>
#include <mz_strm.h>
#include <mz_strm_mem.h>
#include <mz_zip.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include <vector>
#endif

namespace ippview {
namespace {
namespace fs = std::filesystem;
using Text = std::wstring_view;
constexpr Text applyOption = L"--ippview-portable-update=";
constexpr Text cleanupOption = L"--ippview-update-cleanup=";

#ifdef IPPVIEW_ZIP
constexpr Text stagePrefix = L".ippview-update-";
constexpr wchar_t helperName[] = L"apply.exe";
constexpr wchar_t viewerName[] = L"ippview.exe";
constexpr wchar_t hex[] = L"0123456789abcdef";

bool normalUser() {
    HANDLE raw{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw)) return false;
    WinHandle token(raw);
    TOKEN_ELEVATION elevation{};
    DWORD size{};
    return GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &size) &&
           !elevation.TokenIsElevated;
}

fs::path imagePath(HANDLE process) {
    std::wstring path(32768, L'\0');
    DWORD count = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(process, 0, path.data(), &count)) return {};
    path.resize(count);
    return path;
}

bool fromParent(HANDLE process) {
    const auto id = GetProcessId(process);
    if (!id || WaitForSingleObject(process, 0) != WAIT_TIMEOUT) return false;
    const auto snapshot = takeHandle(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{sizeof(entry)};
    if (!snapshot || !Process32FirstW(snapshot.get(), &entry)) return false;
    do {
        if (entry.th32ProcessID == GetCurrentProcessId()) return id == entry.th32ParentProcessID;
    } while (Process32NextW(snapshot.get(), &entry));
    return false;
}

bool regular(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    return file && GetFileType(file) == FILE_TYPE_DISK && GetFileInformationByHandle(file, &info) &&
           !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
           info.nNumberOfLinks == 1;
}

WinHandle pinDirectory(const fs::path& path) {
    auto handle = takeHandle(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!handle || !GetFileInformationByHandle(handle.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != FILE_ATTRIBUTE_DIRECTORY)
        return {};
    return handle;
}

bool resolved(HANDLE file, const fs::path& path) {
    std::wstring actual(32768, L'\0');
    const auto count = GetFinalPathNameByHandleW(file, actual.data(), static_cast<DWORD>(actual.size()), 0);
    if (!count || count >= actual.size()) return false;
    actual.resize(count);
    Text normalized(actual);
    if (normalized.starts_with(L"\\\\?\\") && !path.native().starts_with(L"\\\\?\\")) normalized.remove_prefix(4);
    return normalized.size() == path.native().size() &&
        CompareStringOrdinal(normalized.data(), static_cast<int>(normalized.size()), path.c_str(),
                             static_cast<int>(path.native().size()), TRUE) == CSTR_EQUAL;
}

bool portable(const fs::path& app) {
    if (!normalUser() || GetFileAttributesW((app / L"portable.flag").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    for (auto name : {L"uninstall.exe", L"unins???.exe", L"unins???.dat"}) {
        WIN32_FIND_DATAW data{};
        const auto match = FindFirstFileW((app / name).c_str(), &data);
        if (match != INVALID_HANDLE_VALUE) {
            FindClose(match);
            return false;
        }
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
    }
    return true;
}

bool helperPath(const fs::path& path, const fs::path& app) {
    const auto name = path.parent_path().filename().native();
    return path.filename() == helperName && path.parent_path().parent_path() == app &&
           name.starts_with(stagePrefix) && name.size() == stagePrefix.size() + 32 &&
           name.find_first_not_of(hex, stagePrefix.size()) == name.npos;
}

// Only inherited handles cross the process boundary. Neither command accepts a
// source or destination path. The second event prevents a late commit on timeout.
WinHandle nextHandle(Text& fields) {
    const auto comma = fields.find(L',');
    const auto value = fields.substr(0, comma);
    if (value.empty() || value.size() > 10) return {};
    uintptr_t number{};
    for (auto c : value) {
        if (c < L'0' || c > L'9') return {};
        number = number * 10 + (c - L'0');
    }
    fields.remove_prefix(comma == Text::npos ? fields.size() : comma + 1);
    HANDLE handle = reinterpret_cast<HANDLE>(number);
    DWORD flags{};
    if (number > MAXDWORD || !GetHandleInformation(handle, &flags) || !(flags & HANDLE_FLAG_INHERIT)) return {};
    return takeHandle(handle);
}

struct AttributeList {
    std::vector<std::byte> buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
    bool init(HANDLE* handles, size_t bytes) {
        SIZE_T length{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &length);
        if (!length) return false;
        buffer.resize(length);
        auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
        if (!InitializeProcThreadAttributeList(attrs, 1, 0, &length)) return false;
        list = attrs;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, bytes, nullptr, nullptr);
    }
    ~AttributeList() { if (list) DeleteProcThreadAttributeList(list); }
};

bool launch(const fs::path& exe, const fs::path& app, HANDLE zip = nullptr, Text version = {}) try {
    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    auto parent = takeHandle(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, GetCurrentProcessId()));
    WinHandle ready(CreateEventW(&security, TRUE, FALSE, nullptr));
    WinHandle proceed(CreateEventW(&security, TRUE, FALSE, nullptr));
    HANDLE handles[] = {parent.get(), ready.get(), proceed.get(), zip};
    const size_t count = zip ? 4 : 3;
    AttributeList attrs;
    if (!parent || !ready || !proceed || !attrs.init(handles, count * sizeof(HANDLE))) return false;
    auto command = L"\"" + exe.native() + L"\" ";
    command += zip ? applyOption : cleanupOption;
    for (size_t i = 0; i < count; ++i) {
        if (i) command += L',';
        command += std::to_wstring(reinterpret_cast<uintptr_t>(handles[i]));
    }
    if (zip) {
        command += L',';
        command += version;
    }
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attrs.list;
    PROCESS_INFORMATION result{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, app.c_str(), &startup.StartupInfo, &result)) return false;
    WinHandle process(result.hProcess), thread(result.hThread);
    HANDLE wait[] = {process.get(), ready.get()};
    return WaitForMultipleObjects(2, wait, FALSE, 60000) == WAIT_OBJECT_0 + 1 && SetEvent(proceed.get());
} catch (...) { return false; }

bool waitForExit(HANDLE parent, HANDLE ready, HANDLE proceed) {
    return SetEvent(ready) && WaitForSingleObject(proceed, 10000) == WAIT_OBJECT_0 &&
           WaitForSingleObject(parent, 120000) == WAIT_OBJECT_0;
}

// installer/package.ps1 publishes flat application files and a license tree.
// Only allow its known executable names and documentation patterns.
bool licensePath(std::string_view path) {
    using namespace std::literals;
    if (!path.starts_with("licenses/") || path.size() > 140 ||
        path.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-/") != path.npos ||
        path.find("..") != path.npos) return false;
    path.remove_prefix("licenses/"sv.size());
    if (path.starts_with("resvg/")) {
        path.remove_prefix("resvg/"sv.size());
        if (path == "DEPENDENCIES.txt" || path == "rust-std/COPYRIGHT.zip") return true;
        if (path.starts_with("rust-std/licenses/")) {
            path.remove_prefix("rust-std/licenses/"sv.size());
            for (auto name : {"Apache-2.0", "BSD-2-Clause", "CC-BY-SA-4.0", "GCC-exception-3.1",
                              "GPL-2.0-only", "GPL-3.0-or-later", "ISC", "LLVM-exception", "MIT", "NCSA",
                              "OFL-1.1", "Unicode-3.0"})
                if (path.ends_with(".txt") && path.substr(0, path.size() - 4) == name) return true;
            return false;
        }
        const auto slash = path.find('/');
        if (!slash || slash == path.npos) return false;
        const auto crate = path.substr(0, slash), file = path.substr(slash + 1);
        const auto dash = crate.rfind('-');
        if (!dash || dash == crate.npos || dash + 1 == crate.size() ||
            crate.substr(0, dash).find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != crate.npos ||
            crate.find_first_not_of("0123456789.", dash + 1) != crate.npos || crate.back() == '.') return false;
        for (auto name : {"LICENSE", "LICENSE-0BSD", "LICENSE-APACHE", "LICENSE-MIT", "LICENSE-ZLIB",
                          "LICENSE-UNICODE", "LICENSE.txt", "LICENSE.md", "LICENSE-APACHE.md",
                          "LICENSE-MIT.md", "LICENSE-ZLIB.md", "COPYING", "COPYRIGHT"})
            if (file == name) return true;
        return false;
    }
    if (path.find('/') != path.npos) return false;
    if (path.starts_with("LibRaw-") && path.ends_with(".tar.gz")) {
        path.remove_prefix("LibRaw-"sv.size());
        path.remove_suffix(".tar.gz"sv.size());
        const auto mark = path.find("-Snapshot");
        const auto release = path.substr(0, mark);
        if (release.empty() || release.front() == '.' || release.back() == '.' ||
            std::count(release.begin(), release.end(), '.') != 2 ||
            release.find_first_not_of("0123456789.") != release.npos) return false;
        if (mark == path.npos) return true;
        const auto revision = path.substr(mark + "-Snapshot"sv.size());
        return revision.size() >= 14 && revision[6] == '-' &&
               revision.substr(0, 6).find_first_not_of("0123456789") == revision.npos &&
               revision.substr(7).find_first_not_of("0123456789abcdef") == revision.npos;
    }
    for (auto name : {"AOMedia-AV1-PATENTS.txt", "Brotli-LICENSE.txt", "DirectXTex-LICENSE.txt", "Go-LICENSE.txt",
                      "Highway-BSD3.txt", "Highway-LICENSE.txt", "IppStill-MIT.txt", "libarchive-compress-NOTICES.txt",
                      "libarchive-COPYING.txt", "libarchive-file-NOTICES.txt", "libjpeg-turbo-LICENSE.md",
                      "libjpeg-turbo-README.ijg", "libjxl-AUTHORS.txt", "libjxl-LICENSE.txt", "libjxl-PATENTS.txt",
                      "libpng-LICENSE.txt", "LibRaw-CDDL.txt", "LibRaw-COPYRIGHT.txt", "LibRaw-NOTICES.txt",
                      "LibRaw-SOURCE.txt", "libtiff-LICENSE.md", "libwebp-LICENSE.txt", "libwebp-PATENTS.txt",
                      "libzueci-NOTICES.txt", "Little-CMS-LICENSE.txt", "LunaSVG-LICENSE.txt", "minizip-ng-LICENSE.txt",
                      "OpenJPEG-LICENSE.txt", "PlutoVG-LICENSE.txt", "rardecode-LICENSE.txt", "skcms-LICENSE.txt",
                      "stb-image-LICENSE.txt", "stb-LICENSE.txt", "TinyEXR-LICENSE.txt", "xz-0BSD.txt",
                      "xz-COPYING.txt", "zlib-LICENSE.txt", "zlib-ng-LICENSE.md", "ZXing-LICENSE.txt"})
        if (path == name) return true;
    return false;
}

constexpr std::string_view required[] = {
    "ippview.exe", "codecs/ippview-archive-reader.exe", "codecs/ippview-codecs.dll", "codecs/ippview-raw.dll",
    "LICENSE", "THIRD-PARTY-NOTICES.md", "portable.flag", "licenses/LibRaw-CDDL.txt",
    "licenses/LibRaw-COPYRIGHT.txt", "licenses/LibRaw-NOTICES.txt", "licenses/LibRaw-SOURCE.txt"
};

bool x64Image(const std::vector<char>& data, bool dll) {
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (data.size() < sizeof(dos) + sizeof(nt)) return false;
    std::memcpy(&dos, data.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos)) ||
        static_cast<size_t>(dos.e_lfanew) > data.size() - sizeof(nt)) return false;
    std::memcpy(&nt, data.data() + dos.e_lfanew, sizeof(nt));
    const auto& header = nt.FileHeader;
    const auto first = static_cast<size_t>(dos.e_lfanew) + sizeof(nt);
    if (nt.Signature != IMAGE_NT_SIGNATURE || header.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || header.SizeOfOptionalHeader != sizeof(nt.OptionalHeader) ||
        !(header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) || bool(header.Characteristics & IMAGE_FILE_DLL) != dll ||
        !header.NumberOfSections || header.NumberOfSections > 96 ||
        header.NumberOfSections > (data.size() - first) / sizeof(IMAGE_SECTION_HEADER)) return false;
    for (unsigned i = 0; i < header.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER section{};
        std::memcpy(&section, data.data() + first + i * sizeof(section), sizeof(section));
        if (section.PointerToRawData > data.size() || section.SizeOfRawData > data.size() - section.PointerToRawData)
            return false;
    }
    return true;
}

std::uint64_t viewerVersion(const fs::path& path, Text expected = {}) {
    const auto bytes = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!bytes || bytes > (1 << 20)) return 0;
    std::vector<char> data(bytes);
    if (!GetFileVersionInfoW(path.c_str(), 0, bytes, data.data())) return 0;
    void* item{};
    UINT size{};
    if (!VerQueryValueW(data.data(), L"\\", &item, &size) || size < sizeof(VS_FIXEDFILEINFO)) return 0;
    const auto& v = *static_cast<VS_FIXEDFILEINFO*>(item);
    if (v.dwSignature != VS_FFI_SIGNATURE || v.dwFileType != VFT_APP || LOWORD(v.dwFileVersionLS) ||
        v.dwProductVersionMS != v.dwFileVersionMS || v.dwProductVersionLS != v.dwFileVersionLS) return 0;
    const auto version = std::to_wstring(HIWORD(v.dwFileVersionMS)) + L"." +
        std::to_wstring(LOWORD(v.dwFileVersionMS)) + L"." + std::to_wstring(HIWORD(v.dwFileVersionLS));
    auto matches = [&](const wchar_t* key, Text value) {
        const auto name = std::wstring(L"\\StringFileInfo\\040904B0\\") + key;
        return VerQueryValueW(data.data(), name.c_str(), &item, &size) && size == value.size() + 1 &&
               Text(static_cast<wchar_t*>(item), size - 1) == value;
    };
    if ((!expected.empty() && version != expected) || !matches(L"ProductVersion", version) ||
        !matches(L"IppViewEdition", IPPVIEW_EDITION_NAME) || !matches(L"ProductName", L"IppView") ||
        !matches(L"OriginalFilename", viewerName)) return 0;
    return (std::uint64_t{v.dwFileVersionMS} << 32) | v.dwFileVersionLS;
}

bool renameFile(HANDLE file, const fs::path& destination) noexcept {
    alignas(FILE_RENAME_INFO) std::byte storage[sizeof(FILE_RENAME_INFO) + sizeof(wchar_t) * 1024];
    const auto bytes = destination.native().size() * sizeof(wchar_t);
    if (bytes > sizeof(storage) - sizeof(FILE_RENAME_INFO)) return false;
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(storage);
    *info = {};
    info->FileNameLength = static_cast<DWORD>(bytes);
    std::memcpy(info->FileName, destination.c_str(), bytes + sizeof(wchar_t));
    return SetFileInformationByHandle(file, FileRenameInfo, info,
                                      static_cast<DWORD>(sizeof(FILE_RENAME_INFO) + bytes)) != FALSE;
}

struct Change {
    fs::path target, pending, backup;
    WinHandle incoming, original;
    bool created{}, saved{}, published{};

    bool save() {
        for (unsigned retry = 0; ; ++retry) {
            original = takeHandle(CreateFileW(target.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ, nullptr,
                                             OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            if (original) break;
            const auto error = GetLastError();
            if (retry == 5 || error != ERROR_SHARING_VIOLATION) return error == ERROR_FILE_NOT_FOUND;
            Sleep(50);
        }
        if (!regular(original.get())) return false;
        saved = renameFile(original.get(), backup);
        return saved;
    }

    bool publish() {
        published = renameFile(incoming.get(), target);
        return published;
    }

    bool restore() noexcept {
        if (published) {
            if (incoming ? !renameFile(incoming.get(), pending) : !MoveFileW(target.c_str(), pending.c_str()))
                return false;
            published = false;
        }
        if (saved && !renameFile(original.get(), target)) return false;
        saved = false;
        original.reset();
        return true;
    }
};

struct Folder {
    WinHandle lock;
    bool created{};
};

// The staging tree is flat. We remove only files created by this transaction.
// Keep originals open under their backup names until the restarted child is ready.
struct Transaction {
    const fs::path& app;
    const fs::path& stage;
    std::vector<Change> files;
    std::map<fs::path, Folder> directories;
    bool committed{};

    bool prepareFolders(bool create) {
        for (auto& [path, folder] : directories) {
            if (folder.lock) continue;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                const auto error = GetLastError();
                if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return false;
                if (!create) continue;
                if (!CreateDirectoryW(path.c_str(), nullptr)) return false;
                folder.created = true;
            }
            folder.lock = pinDirectory(path);
            if (!folder.lock) return false;
        }
        return true;
    }

    bool add(std::string name, const std::vector<char>& data, Text version) {
        const fs::path to = app / fs::path(name);
        for (auto parent = to.parent_path(); parent != app; parent = parent.parent_path())
            directories.try_emplace(parent);
        std::replace(name.begin(), name.end(), '/', '+');
        auto& entry = files.emplace_back(to, stage / ("new-" + name), stage / ("old-" + name));
        entry.incoming = takeHandle(CreateFileW(entry.pending.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ,
            nullptr, CREATE_NEW, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!entry.incoming) return false;
        entry.created = true;
        DWORD count{};
        if (!WriteFile(entry.incoming.get(), data.data(), static_cast<DWORD>(data.size()), &count, nullptr) ||
            count != data.size()) return false;
        if (name != "ippview.exe") return true;

        // The version API opens the image separately. Reacquire the read/delete
        // handle and compare the complete file before retaining it for publication.
        entry.incoming.reset();
        entry.incoming = takeHandle(CreateFileW(entry.pending.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (!regular(entry.incoming.get())) return false;
        std::vector<char> copy(data.size() + 1);
        if (!ReadFile(entry.incoming.get(), copy.data(), static_cast<DWORD>(copy.size()), &count, nullptr) ||
            count != data.size() || std::memcmp(copy.data(), data.data(), count)) return false;
        const auto current = viewerVersion(to);
        return current && viewerVersion(entry.pending, version) > current;
    }

    bool replace() {
        if (!prepareFolders(true)) return false;
        // Withhold the entry point until every dependent file has been replaced.
        auto& viewer = files.front();
        if (!viewer.save()) return false;
        for (size_t i = 1; i < files.size(); ++i)
            if (!files[i].save() || !files[i].publish()) return false;
        if (!viewer.publish()) return false;
        for (auto& file : files) file.incoming.reset();
        committed = launch(viewer.target, app);
        return committed;
    }

    bool restore() noexcept {
        bool complete = true;
        for (auto it = files.rbegin(); it != files.rend(); ++it)
            if (!it->restore()) complete = false;
        return complete;
    }

    ~Transaction() {
        if (!committed) restore();
        for (auto& file : files) {
            file.original.reset();
            file.incoming.reset();
            if (committed && file.saved) DeleteFileW(file.backup.c_str());
            if (file.created && !file.published) DeleteFileW(file.pending.c_str());
        }
        for (auto it = directories.rbegin(); it != directories.rend(); ++it) {
            it->second.lock.reset();
            if (!committed && it->second.created) RemoveDirectoryW(it->first.c_str());
        }
    }
};

struct Archive {
    void* memory{mz_stream_mem_create()};
    void* zip{mz_zip_create()};
    bool opened{};

    bool open(std::vector<char>& bytes) {
        if (!memory || !zip) return false;
        mz_stream_mem_set_buffer(memory, bytes.data(), static_cast<int32_t>(bytes.size()));
        if (mz_stream_mem_open(memory, nullptr, MZ_OPEN_MODE_READ) != MZ_OK) return false;
        opened = mz_zip_open(zip, memory, MZ_OPEN_MODE_READ) == MZ_OK;
        return opened;
    }

    bool read(std::vector<char>& data) {
        if (mz_zip_entry_read_open(zip, 0, nullptr) != MZ_OK) return false;
        size_t pos{};
        while (pos < data.size()) {
            const auto count = mz_zip_entry_read(zip, data.data() + pos, static_cast<int32_t>(data.size() - pos));
            if (count <= 0) return false;
            pos += count;
        }
        char extra{};
        return mz_zip_entry_read(zip, &extra, 1) == 0 && mz_zip_entry_read_close(zip, nullptr, nullptr, nullptr) == MZ_OK;
    }

    ~Archive() {
        if (opened) {
            if (mz_zip_entry_is_open(zip) == MZ_OK) mz_zip_entry_read_close(zip, nullptr, nullptr, nullptr);
            mz_zip_close(zip);
        }
        if (zip) mz_zip_delete(&zip);
        if (memory) mz_stream_mem_delete(&memory);
    }
};

bool extract(HANDLE file, Transaction& tx, Text version) {
    LARGE_INTEGER size{};
    if (!regular(file) || !GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > (256 << 20)) return false;
    std::vector<char> bytes(static_cast<size_t>(size.QuadPart));
    DWORD count{};
    if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) || count != bytes.size()) return false;
    Archive archive;
    if (!archive.open(bytes)) return false;
    void* zip = archive.zip;
    std::set<std::string, std::less<>> names;
    std::int64_t remaining = 256 << 20;
    unsigned rawSources{};
    auto status = mz_zip_goto_first_entry(zip);
    while (status == MZ_OK) {
        mz_zip_file* item{};
        if (names.size() >= 512 || mz_zip_entry_get_info(zip, &item) != MZ_OK || !item || !item->filename ||
            !item->filename_size || item->filename_size > 140 || item->disk_number || item->aes_version ||
            (item->flag & MZ_ZIP_FLAG_ENCRYPTED) || (item->linkname && *item->linkname) ||
            (item->external_fa & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            mz_zip_entry_is_dir(zip) == MZ_OK || mz_zip_entry_is_symlink(zip) == MZ_OK ||
            (item->compression_method != MZ_COMPRESS_METHOD_STORE && item->compression_method != MZ_COMPRESS_METHOD_DEFLATE) ||
            item->uncompressed_size < 0 || item->uncompressed_size > remaining || item->uncompressed_size > (64 << 20))
            return false;
        const std::string name(item->filename, item->filename_size);
        if ((std::find(std::begin(required), std::end(required), name) == std::end(required) && !licensePath(name)) ||
            !names.emplace(name).second || (name == "portable.flag") != (item->uncompressed_size == 0)) return false;
        remaining -= item->uncompressed_size;
        if (name.starts_with("licenses/LibRaw-") && name.ends_with(".tar.gz")) ++rawSources;
        std::vector<char> data(static_cast<size_t>(item->uncompressed_size));
        if (!archive.read(data)) return false;
        if ((name.ends_with(".exe") || name.ends_with(".dll")) && !x64Image(data, name.ends_with(".dll"))) return false;
        if (name != "portable.flag" && !tx.add(name, data, version)) return false;
        status = mz_zip_goto_next_entry(zip);
    }
    if (status != MZ_END_OF_LIST || rawSources != 1) return false;
    for (const auto name : required) if (!names.contains(name)) return false;
    auto main = std::find_if(tx.files.begin(), tx.files.end(), [](const Change& c) { return c.target.filename() == viewerName; });
    std::iter_swap(tx.files.begin(), main);
    return tx.prepareFolders(false);
}

bool runHelper(const fs::path& app, const fs::path& stage, HANDLE parent, HANDLE ready, HANDLE proceed,
               WinHandle zip, Text version) {
    const auto lock = takeHandle(CreateFileW((app / L"portable.flag").c_str(), GENERIC_READ, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!regular(lock.get()) || !portable(app)) return false;
    Transaction tx{app, stage};
    if (!extract(zip.get(), tx, version)) return false;
    zip.reset();
    if (!waitForExit(parent, ready, proceed)) return false;
    if (tx.replace()) return true;
    if (tx.restore()) {
        MessageBoxW(nullptr, L"便携版更新失败，已保留原版本。请关闭其他 IppView 窗口并检查文件权限后重试。",
                    L"IppView", MB_OK | MB_ICONWARNING);
        if (launch(app / viewerName, app)) return false;
    }
    MessageBoxW(nullptr, (L"无法自动恢复启动。请检查便携目录和备份文件。\n" + stage.native()).c_str(),
                L"IppView", MB_OK | MB_ICONERROR);
    return false;
}

struct Staging {
    fs::path path, helper;
    bool copied{}, transferred{};
    ~Staging() {
        if (transferred) return;
        if (copied) DeleteFileW(helper.c_str());
        if (!path.empty()) RemoveDirectoryW(path.c_str());
    }
};

bool sameBytes(HANDLE left, HANDLE right) {
    std::array<char, 32768> a, b;
    DWORD n{}, m{};
    do {
        if (!ReadFile(left, a.data(), static_cast<DWORD>(a.size()), &n, nullptr) ||
            !ReadFile(right, b.data(), static_cast<DWORD>(b.size()), &m, nullptr) ||
            n != m || std::memcmp(a.data(), b.data(), n)) return false;
    } while (n);
    return true;
}

bool stageHelper(const fs::path& exe, const fs::path& app, HANDLE package, Text version) {
    std::wstring name(stagePrefix);
    unsigned char nonce[16];
    if (BCryptGenRandom(nullptr, nonce, sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return false;
    for (auto byte : nonce) {
        name += hex[byte >> 4];
        name += hex[byte & 15];
    }
    auto path = app / name;
    if (!CreateDirectoryW(path.c_str(), nullptr)) return false;
    Staging stage{std::move(path)};
    const auto directory = pinDirectory(stage.path);
    stage.helper = stage.path / helperName;
    if (!directory || !CopyFileW(exe.c_str(), stage.helper.c_str(), TRUE)) return false;
    stage.copied = true;
    auto lock = [](const fs::path& path) {
        return takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    };
    const auto source = lock(exe), copy = lock(stage.helper);
    if (!regular(source.get()) || !regular(copy.get()) || !sameBytes(source.get(), copy.get())) return false;
    if (!SetHandleInformation(package, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)) return false;
    stage.transferred = launch(stage.helper, app, package, version);
    return stage.transferred;
}
#endif
} // namespace

UpdateError startPortableUpdate(const fs::path& zip, const ReleaseUpdate& release) try {
#ifdef IPPVIEW_ZIP
    // Keep the download pinned through the handshake. The child inherits this
    // exact file object, including the position left by the digest check.
    const auto download = pinDirectory(zip.parent_path());
    const auto package = takeHandle(CreateFileW(zip.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!package) {
        const auto error = GetLastError();
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION) return UpdateError::Busy;
        return UpdateError::Integrity;
    }
    if (!verifyAndRewindUpdateFile(package.get(), release)) return UpdateError::Integrity;
    if (!download || !regular(package.get()) || !resolved(package.get(), zip)) return UpdateError::Busy;

    const auto& version = release.version;
    if (version.empty() || version.size() > 17 || version.find_first_not_of(L"0123456789.") != Text::npos)
        return UpdateError::Busy;
    const auto exe = imagePath(GetCurrentProcess()), app = exe.parent_path();
    const auto root = pinDirectory(app);
    if (!root || !resolved(root.get(), app) || exe.filename() != viewerName || !portable(app))
        return UpdateError::Busy;
    return stageHelper(exe, app, package.get(), version) ? UpdateError::None : UpdateError::Busy;
#else
    return UpdateError::Busy;
#endif
} catch (...) { return UpdateError::Busy; }

std::optional<int> portableUpdateCommand(Text command) try {
    const bool apply = command.starts_with(applyOption);
    if (!apply && !command.starts_with(cleanupOption)) {
        if (command == L"--ippview-portable-update" || command == L"--ippview-update-cleanup") return 2;
        return {};
    }
#ifdef IPPVIEW_ZIP
    command.remove_prefix((apply ? applyOption : cleanupOption).size());
    const auto parent = nextHandle(command), ready = nextHandle(command), proceed = nextHandle(command);
    if (!parent || !ready || !proceed || !fromParent(parent.get())) return 2;
    const auto self = imagePath(GetCurrentProcess()), caller = imagePath(parent.get());
    const auto& helper = apply ? self : caller;
    const auto& viewer = apply ? caller : self;
    const auto app = viewer.parent_path(), stage = helper.parent_path();
    if (viewer.filename() != viewerName || !helperPath(helper, app) || !normalUser()) return 2;
    const auto root = pinDirectory(app);
    auto directory = pinDirectory(stage);
    if (!root || !resolved(root.get(), app) || !directory) return 2;
    if (apply) {
        auto file = nextHandle(command);
        if (!file || command.empty() || command.size() > 17) return 2;
        return runHelper(app, stage, parent.get(), ready.get(), proceed.get(), std::move(file), command) ? 0 : 1;
    }
    if (!command.empty() || !waitForExit(parent.get(), ready.get(), proceed.get())) return 2;
    DeleteFileW(helper.c_str());
    directory.reset();
    RemoveDirectoryW(stage.c_str());
    return {};
#else
    return 2;
#endif
} catch (...) { return 2; }

} // namespace ippview
