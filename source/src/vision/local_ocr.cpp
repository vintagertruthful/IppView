#include "local_ocr.h"
#include "ocr_languages.h"
#include <cwctype>
#include <bcrypt.h>
#include "win_handle.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace ippview {
namespace {
constexpr size_t resultLimit = 4 << 20;
constexpr size_t header = 32;

constexpr DWORD executableLimit = 32 << 20;
constexpr DWORD packageLimit = 128 << 20;
constexpr auto legacyEngine = "9d7b1b9a5434ec264c993f05e8a152258488433301b85b5b5cee79d35a40b872";
struct Release {
    OcrVersion version;
    std::uintmax_t bytes;
    std::string_view zipHash, exeHash;
};
constexpr Release releases[] = {
    {OcrVersion::V021, 118064632,
     "ab3e3741c1942134d8bd0965a549cffdc1fcc57581354aa83f66f3a5b2bee7a1",
     "c5f554589308ed89d1e873e46671423fa9887485cf501c137640601e397542d9"},
    {OcrVersion::V020, 118061084,
     "afd385d8a422bacb5d74bb84b9bd3c70a1bc1de6705bf26019d97361622138ab",
     "ea1449b1296b125b2a5f688233db1dbb1742e544f2ebe81b97e9a66a0b53c1ba"},
    {OcrVersion::V010, 29804764,
     "1fa02af0a63391facc7ea7f5e0d1291c90606db1b7e156f2293007456761621d",
     "487bb2b0da055491a2fd3b908577138d2e5d91d940d51aa59407ac2b837546c8"},
};

WinHandle openComponent(const std::filesystem::path& path) {
    return takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
}

std::vector<char> componentBytes(HANDLE file, DWORD limit) {
    LARGE_INTEGER length{};
    if (!file || !GetFileSizeEx(file, &length) || length.QuadPart <= 0 || length.QuadPart > limit) return {};
    std::vector<char> bytes(static_cast<size_t>(length.QuadPart));
    DWORD read{};
    if (!ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) || read != bytes.size()) return {};
    return bytes;
}

std::string digest(std::span<const char> bytes) {
    if (bytes.empty() || bytes.size() > packageLimit) return {};
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<unsigned char, 32> hash{};
    const auto status = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                   static_cast<ULONG>(bytes.size()), hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (const auto byte : hash) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

// Only the anonymous exchange buffer is inherited. It never contains a path or archive password.
struct Inheritance {
    std::vector<std::byte> bytes;
    LPPROC_THREAD_ATTRIBUTE_LIST attributes{};
    ~Inheritance() { if (attributes) DeleteProcThreadAttributeList(attributes); }
    bool initialize(HANDLE& handle) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size) return false;
        bytes.resize(size);
        auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(bytes.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return false;
        attributes = list;
        return UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                         &handle, sizeof(handle), nullptr, nullptr) != FALSE;
    }
};

OcrStatus recognize(const OcrTask& task, HANDLE mapping, size_t bytes) {
    Inheritance inherit;
    if (!inherit.initialize(mapping)) return OcrStatus::Invalid;
    const auto& exe = task.request.external;
    const auto* reader = findOcrLanguage(task.request.ocrLanguage);
    if (!reader) return OcrStatus::Invalid;
    auto args = L"\"" + exe.native() + L"\" --local-v1 " +
                std::to_wstring(reinterpret_cast<uintptr_t>(mapping)) + L" " + std::to_wstring(bytes);
    // Auto has no switch so the original v1 command line remains valid.
    if (task.request.ocrLanguage != L"auto") {
        args += L" --lang ";
        args += reader->id;
    }
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.lpAttributeList = inherit.attributes;
    PROCESS_INFORMATION pi{};
    if (task.stopped()) return OcrStatus::Cancelled;
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                        nullptr, exe.parent_path().c_str(), &start.StartupInfo, &pi)) return OcrStatus::Invalid;
    auto process = takeHandle(pi.hProcess);
    auto thread = takeHandle(pi.hThread);
    const auto begin = GetTickCount64();
    for (;;) {
        const auto wait = WaitForSingleObject(process.get(), 25);
        if (wait == WAIT_OBJECT_0) break;
        const bool stopped = task.stopped();
        if (wait != WAIT_TIMEOUT || stopped || GetTickCount64() - begin > 120000) {
            TerminateProcess(process.get(), 2);
            WaitForSingleObject(process.get(), 2000);
            return stopped ? OcrStatus::Cancelled : OcrStatus::Invalid;
        }
    }
    DWORD code{};
    return GetExitCodeProcess(process.get(), &code) && code == 0 ? OcrStatus::Success : OcrStatus::Invalid;
}
} // namespace

OcrVersion ocrPackageHint(const std::filesystem::path& path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    for (const auto& release : releases)
        if (!error && release.bytes == size) return release.version;
    return OcrVersion::Invalid;
}

VerifiedOcrZip verifiedOcrPackage(const std::filesystem::path& path) {
    auto bytes = componentBytes(openComponent(path).get(), packageLimit);
    const auto hash = digest(bytes);
    for (const auto& release : releases)
        if (release.bytes == bytes.size() && release.zipHash == hash) return {std::move(bytes), release.version};
    return {};
}

bool localOcrAvailable(const std::filesystem::path& exe) {
    const auto& path = exe.native();
    if (path.size() < 4 || path[1] != L':' || !exe.is_absolute()) return false;
    const auto name = exe.filename();
    if (_wcsicmp(name.c_str(), L"IppOCR.exe") && _wcsicmp(name.c_str(), L"LocalOCR.exe")) return false;
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

OcrStatus OcrTask::run(const PixelBuffer& input, std::vector<VisionItem>& items) const {
    if (stopped()) return OcrStatus::Cancelled;
    if (!localOcrAvailable(request.external)) return OcrStatus::Unavailable;
    // Keep the verified executable locked until the child exits. Only the new
    // engine accepts an explicit language. Auto preserves the v1 handshake.
    const auto file = openComponent(request.external);
    const auto hash = digest(componentBytes(file.get(), executableLimit));
    const bool ipp = !_wcsicmp(request.external.filename().c_str(), L"IppOCR.exe");
    if (ipp) {
        const auto release = std::ranges::find(releases, hash, &Release::exeHash);
        if (release == std::end(releases)) return OcrStatus::Untrusted;
        if (release->version == OcrVersion::V010 && request.ocrLanguage != L"auto") return OcrStatus::RequiresUpgrade;
        if (release->version == OcrVersion::V021 &&
            !supportsOcrLanguage(installedOcrReaders(request.external.parent_path()), request.ocrLanguage))
            return OcrStatus::LanguageMissing;
    } else {
        if (hash != legacyEngine) return OcrStatus::Untrusted;
        if (request.ocrLanguage != L"auto") return OcrStatus::RequiresUpgrade;
    }
    const size_t pixels = size_t(input.width) * input.height;
    if (!pixels || pixels > 32ull << 20 || input.bgra.size() != pixels * 4) return OcrStatus::Invalid;
    const auto bytes = std::max(resultLimit, header + pixels * 4);
    SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
    auto section = takeHandle(CreateFileMappingW(INVALID_HANDLE_VALUE, &attr, PAGE_READWRITE, 0, DWORD(bytes), nullptr));
    if (!section) return OcrStatus::Invalid;
    std::unique_ptr<void, decltype(&UnmapViewOfFile)> view(
        MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, bytes), UnmapViewOfFile);
    if (!view) return OcrStatus::Invalid;
    auto* base = static_cast<BYTE*>(view.get());
    auto* words = reinterpret_cast<uint32_t*>(base);
    words[0] = 0x3152434c;
    words[1] = input.width;
    words[2] = input.height;
    for (size_t i = 0; i < pixels; ++i) {
        if (!(i % 65536) && stopped()) return OcrStatus::Cancelled;
        const auto* src = input.bgra.data() + i * 4;
        auto* dst = base + header + i * 4;
        for (int c = 0; c < 3; ++c) dst[c] = BYTE(std::min(255, src[c] + 255 - src[3]));
        dst[3] = 255;
    }
    const auto status = recognize(*this, section.get(), bytes);
    if (status != OcrStatus::Success) return status;
    return readResult({base, resultLimit}, input.width, input.height, items);
}

OcrStatus OcrTask::readResult(std::span<const std::uint8_t> buffer, unsigned width, unsigned height,
                              std::vector<VisionItem>& items) const {
    if (stopped()) return OcrStatus::Cancelled;
    if (buffer.size() < header) return OcrStatus::Invalid;
    std::array<std::uint32_t, 8> words{};
    std::memcpy(words.data(), buffer.data(), header);
    const size_t count = words[4], end = words[5];
    if (words[0] != 0x31534c52 || count > 4096 || end < header || end > resultLimit || end > buffer.size())
        return OcrStatus::Invalid;

    // Never publish a partially parsed result or a view into the mapped section.
    std::vector<VisionItem> parsed;
    parsed.reserve(count);
    auto rest = buffer.subspan(header, end - header);
    for (size_t index = 0; index < count; ++index) {
        if (stopped()) return OcrStatus::Cancelled;
        std::array<std::uint32_t, 5> record{};
        if (rest.size() < sizeof(record)) return OcrStatus::Invalid;
        std::memcpy(record.data(), rest.data(), sizeof(record));
        rest = rest.subspan(sizeof(record));
        const auto [left, top, right, bottom, bytes] = record;
        if (left >= right || top >= bottom || right > width || bottom > height || !bytes || bytes > rest.size())
            return OcrStatus::Invalid;
        const auto* utf8 = reinterpret_cast<const char*>(rest.data());
        if (std::memchr(utf8, 0, bytes)) return OcrStatus::Invalid;

        // UTF-16 code units never outnumber UTF-8 bytes. The 4 MiB limit also
        // keeps both Windows length arguments representable as signed ints.
        std::wstring text(bytes, L'\0');
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, int(bytes), text.data(), int(bytes));
        if (!length) return OcrStatus::Invalid;
        text.resize(length);
        rest = rest.subspan(bytes);

        // Tabs represent empty cells, including at either edge of a table row.
        const auto content = [](wchar_t c) { return c == L'\t' || !std::iswspace(c); };
        const auto first = std::ranges::find_if(text, content);
        if (first == text.end()) continue;
        const auto start = size_t(first - text.begin());
        text.erase(std::find_if(text.rbegin(), text.rend(), content).base(), text.end());
        text.erase(0, start);
        parsed.push_back({std::move(text), {float(left), float(top), float(right), float(bottom)}, true});
    }
    if (!rest.empty()) return OcrStatus::Invalid;
    if (stopped()) return OcrStatus::Cancelled;
    items = std::move(parsed);
    return OcrStatus::Success;
}
} // namespace ippview
