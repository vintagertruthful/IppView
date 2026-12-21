#include "local_ocr.h"
#include "win_handle.h"
#include <algorithm>
#include <array>
#include <cstring>

namespace ippview {
namespace {
constexpr size_t resultLimit = 4 << 20;
constexpr size_t header = 32;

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

int recognize(const VisionRequest& request, HANDLE mapping, size_t bytes, void* context, OcrCancel cancel) {
    Inheritance inherit;
    if (!inherit.initialize(mapping)) return 1;
    const auto& exe = request.external;
    auto args = L"\"" + exe.native() + L"\" --local-v1 " +
                std::to_wstring(reinterpret_cast<uintptr_t>(mapping)) + L" " + std::to_wstring(bytes);
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof(start);
    start.lpAttributeList = inherit.attributes;
    PROCESS_INFORMATION pi{};
    if (cancel(context)) return 2;
    if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW,
                        nullptr, exe.parent_path().c_str(), &start.StartupInfo, &pi)) return 1;
    auto process = takeHandle(pi.hProcess);
    auto thread = takeHandle(pi.hThread);
    const auto begin = GetTickCount64();
    for (;;) {
        const auto wait = WaitForSingleObject(process.get(), 25);
        if (wait == WAIT_OBJECT_0) break;
        const bool stopped = cancel(context);
        if (wait != WAIT_TIMEOUT || stopped || GetTickCount64() - begin > 120000) {
            TerminateProcess(process.get(), 2);
            WaitForSingleObject(process.get(), 2000);
            return stopped ? 2 : 1;
        }
    }
    DWORD code{};
    return GetExitCodeProcess(process.get(), &code) && code == 0 ? 0 : 1;
}
} // namespace

bool localOcrAvailable(const std::filesystem::path& exe) {
    const auto& path = exe.native();
    if (path.size() < 4 || path[1] != L':' || !exe.is_absolute()) return false;
    const auto name = exe.filename();
    if (_wcsicmp(name.c_str(), L"IppOCR.exe") && _wcsicmp(name.c_str(), L"LocalOCR.exe")) return false;
    const auto flags = GetFileAttributesW(path.c_str());
    return flags != INVALID_FILE_ATTRIBUTES && !(flags & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
}

int runLocalOcr(const VisionRequest& request, const PixelBuffer& input, void* context, OcrEmit emit, OcrCancel cancel) {
    const size_t pixels = size_t(input.width) * input.height;
    if (!pixels || pixels > 32ull << 20 || input.bgra.size() != pixels * 4) return 1;
    const auto bytes = std::max(resultLimit, header + pixels * 4);
    SECURITY_ATTRIBUTES attr{sizeof(attr), nullptr, TRUE};
    auto section = takeHandle(CreateFileMappingW(INVALID_HANDLE_VALUE, &attr, PAGE_READWRITE, 0, DWORD(bytes), nullptr));
    if (!section) return 1;
    std::unique_ptr<void, decltype(&UnmapViewOfFile)> view(
        MapViewOfFile(section.get(), FILE_MAP_WRITE, 0, 0, bytes), UnmapViewOfFile);
    if (!view) return 1;
    auto* base = static_cast<BYTE*>(view.get());
    auto* words = reinterpret_cast<uint32_t*>(base);
    words[0] = 0x3152434c;
    words[1] = input.width;
    words[2] = input.height;
    for (size_t i = 0; i < pixels; ++i) {
        if (!(i % 65536) && cancel(context)) return 2;
        const auto* src = input.bgra.data() + i * 4;
        auto* dst = base + header + i * 4;
        for (int c = 0; c < 3; ++c) dst[c] = BYTE(std::min(255, src[c] + 255 - src[3]));
        dst[3] = 255;
    }
    const int status = recognize(request, section.get(), bytes, context, cancel);
    if (status) return status;
    const size_t count = words[4], end = words[5];
    if (words[0] != 0x31534c52 || count > 4096 || end < header || end > resultLimit) return 1;
    size_t pos = header;
    for (size_t i = 0; i < count; ++i) {
        if (cancel(context)) return 2;
        std::array<uint32_t, 5> record{};
        if (sizeof(record) > end - pos) return 1;
        std::memcpy(record.data(), base + pos, sizeof(record));
        pos += sizeof(record);
        const auto [l,t,r,b,n] = record;
        if (l >= r || t >= b || r > input.width || b > input.height || !n || n > end - pos) return 1;
        std::string text(reinterpret_cast<const char*>(base + pos), n);
        if (text.find('\0') != text.npos || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), int(n), nullptr, 0)) return 1;
        if (!emit(context, {text.c_str(), int(l), int(t), int(r), int(b), true})) return 2;
        pos += n;
    }
    return pos == end ? 0 : 1;
}
} // namespace ippview
