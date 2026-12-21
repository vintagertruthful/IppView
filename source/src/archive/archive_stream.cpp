#include "archive_stream.h"
#include "archive_common.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>

namespace ippview {
struct StreamArchiveReadAhead {
    std::mutex mutex;
    size_t index{};
    std::weak_ptr<const ArchivePassword> password;
    std::shared_ptr<const ArchiveData> data;
};

namespace {
struct Pipe {
    WinHandle input, output;
    bool open(SECURITY_ATTRIBUTES& attributes, DWORD buffer = 0) {
        HANDLE read{}, write{};
        if (!CreatePipe(&read, &write, &attributes, buffer)) return false;
        input.reset(read);
        output.reset(write);
        return true;
    }
};

class HandleList {
public:
    ~HandleList() { if (list_) DeleteProcThreadAttributeList(list_); }
    bool init(std::span<HANDLE> handles) {
        SIZE_T size{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        if (!size) return false;
        buffer_.resize(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer_.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size)) return false;
        list_ = list;
        return UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                         handles.data(), handles.size_bytes(), nullptr, nullptr) != FALSE;
    }
    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }
private:
    std::vector<std::byte> buffer_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_{};
};

std::filesystem::path readerPath() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) return {};
    path.resize(length);
    return std::filesystem::path(path).parent_path() / L"codecs" / L"ippview-archive-reader.exe";
}

ArchiveStatus workerStatus(DWORD code) {
    switch (code) {
    case 0: return ArchiveStatus::Ok;
    case 10: return ArchiveStatus::Encrypted;
    case 11: return ArchiveStatus::WrongPassword;
    case 12: return ArchiveStatus::TooLarge;
    case 13: return ArchiveStatus::Unsupported;
    default: return ArchiveStatus::Invalid;
    }
}

template <typename Sink>
ArchiveStatus runReader(const std::filesystem::path& archive, const ArchiveSecret& password,
                        std::wstring_view command, const std::atomic<std::uint64_t>& latest,
                        std::uint64_t generation, Sink&& sink, std::wstring_view options = {}, HANDLE file = INVALID_HANDLE_VALUE) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != generation; };
    if (cancelled()) return ArchiveStatus::Cancelled;
    const auto helper = readerPath();
    if (helper.empty() || GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES)
        return ArchiveStatus::MissingArchiveReader;
    SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
    Pipe input, output;
    auto quiet = takeHandle(CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!quiet || !input.open(inheritable)) return ArchiveStatus::Invalid;
    WinHandle fileOutput;
    if (file != INVALID_HANDLE_VALUE) {
        HANDLE inherited{};
        const auto current = GetCurrentProcess();
        if (!DuplicateHandle(current, file, current, &inherited, 0, TRUE, DUPLICATE_SAME_ACCESS))
            return ArchiveStatus::TempUnavailable;
        fileOutput.reset(inherited);
    } else if (!output.open(inheritable, 1024 * 1024)) return ArchiveStatus::Invalid;
    std::array childHandles{input.input.get(), fileOutput ? fileOutput.get() : output.output.get(), quiet.get()};
    HandleList handleList;
    if (!handleList.init(childHandles)) return ArchiveStatus::Invalid;
    constexpr auto maxDictionary = 128ull << 20;
    // Archive paths have already been normalized by IppView and cannot contain quotes.
    auto arguments = L"\"" + helper.native() + L"\" " + std::wstring(command) + L" \"" +
                     archive.native() + L"\" " + std::to_wstring(maxDictionary) + std::wstring(options);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input.input.get();
    startup.StartupInfo.hStdOutput = childHandles[1];
    startup.StartupInfo.hStdError = quiet.get();
    startup.lpAttributeList = handleList.get();
    PROCESS_INFORMATION child{};
    const DWORD priority = command == L"readpair" ? BELOW_NORMAL_PRIORITY_CLASS : 0;
    if (!CreateProcessW(helper.c_str(), arguments.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | priority, nullptr, nullptr,
                        &startup.StartupInfo, &child)) return ArchiveStatus::MissingArchiveReader;
    auto process = takeHandle(child.hProcess);
    auto thread = takeHandle(child.hThread);
    fileOutput.reset();
    input.input.reset();
    output.output.reset();
    const auto stop = [&](ArchiveStatus reason) {
        TerminateProcess(process.get(), 1);
        WaitForSingleObject(process.get(), 2000);
        return reason;
    };
    if (password) {
        const auto secret = std::string_view(password->utf8());
        DWORD sent{};
        if (!WriteFile(input.output.get(), secret.data(), static_cast<DWORD>(secret.size()), &sent, nullptr) ||
            sent != secret.size()) return stop(ArchiveStatus::Invalid);
    }
    input.output.reset();

    std::array<std::uint8_t, 64 * 1024> bytes{};
    while (file == INVALID_HANDLE_VALUE) {
        if (cancelled()) return stop(ArchiveStatus::Cancelled);
        DWORD available{};
        if (!PeekNamedPipe(output.input.get(), nullptr, 0, nullptr, &available, nullptr) &&
            GetLastError() != ERROR_BROKEN_PIPE) return stop(ArchiveStatus::Invalid);
        if (!available) {
            const auto wait = WaitForSingleObject(process.get(), 10);
            if (wait == WAIT_TIMEOUT) continue;
            if (wait != WAIT_OBJECT_0) return stop(ArchiveStatus::Invalid);
            // Recheck after process exit so a final write between peek and wait is consumed.
            if (!PeekNamedPipe(output.input.get(), nullptr, 0, nullptr, &available, nullptr) || !available) break;
        }
        DWORD read{};
        if (!ReadFile(output.input.get(), bytes.data(), std::min(available, static_cast<DWORD>(bytes.size())), &read, nullptr) ||
            !read) return stop(ArchiveStatus::Invalid);
        const auto status = sink(std::span<const std::uint8_t>(bytes.data(), read));
        if (status != ArchiveStatus::Ok) return stop(status);
    }
    if (file != INVALID_HANDLE_VALUE) {
        while (!cancelled()) {
            const auto wait = WaitForSingleObject(process.get(), 10);
            if (wait == WAIT_OBJECT_0) break;
            if (wait != WAIT_TIMEOUT) return stop(ArchiveStatus::Invalid);
        }
        if (cancelled()) return stop(ArchiveStatus::Cancelled);
    }
    DWORD code{};
    if (!GetExitCodeProcess(process.get(), &code)) return ArchiveStatus::Invalid;
    return cancelled() ? ArchiveStatus::Cancelled : workerStatus(code);
}

std::wstring utf8Name(std::span<const std::uint8_t> text) {
    const auto* data = reinterpret_cast<const char*>(text.data());
    const auto bytes = static_cast<int>(text.size());
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, bytes, nullptr, 0);
    if (size <= 0) return {};
    std::wstring name(size, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, bytes, name.data(), size) != size) return {};
    std::ranges::replace(name, L'\\', L'/');
    return name;
}

} // namespace

bool usesArchiveReader(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    return _wcsicmp(extension.c_str(), L".rar") == 0 || _wcsicmp(extension.c_str(), L".cbr") == 0 ||
           _wcsicmp(extension.c_str(), L".tar") == 0;
}

ArchiveScanResult scanStreamArchive(const ArchiveScanRequest& request, const std::atomic<std::uint64_t>& latest) {
    auto result = std::make_shared<PictureArchive>();
    result->path = request.path;
    auto handle = openArchiveHandle(request.path);
    if (!handle || !GetFileInformationByHandle(handle.get(), &result->revision)) return {};
    ArchiveData records;
    constexpr size_t maxRecords = 4 * 1024 * 1024 + 60'000 * 15;
    const auto status = runReader(request.path, request.password, L"list", latest, request.generation,
        [&](std::span<const std::uint8_t> part) {
            if (part.size() > maxRecords - records.size()) return ArchiveStatus::TooLarge;
            records.insert(records.end(), part.begin(), part.end());
            return ArchiveStatus::Ok;
        });
    if (status != ArchiveStatus::Ok) return {{}, status};
    if (!archiveUnchanged(*result)) return {{}, ArchiveStatus::Changed};
    for (auto remaining = std::span<const std::uint8_t>(records); !remaining.empty();) {
        constexpr size_t prefix = 15;
        if (remaining.size() < prefix) return {};
        std::uint32_t position{};
        std::uint64_t size{};
        std::uint16_t length{};
        std::memcpy(&position, remaining.data(), 4);
        std::memcpy(&size, remaining.data() + 4, 8);
        std::memcpy(&length, remaining.data() + 12, 2);
        if (length == 0 || length > remaining.size() - prefix) return {};
        const bool encrypted = (remaining[14] & 1) != 0;
        result->solid = result->solid || (remaining[14] & 2) != 0;
        auto name = utf8Name(remaining.subspan(prefix, length));
        remaining = remaining.subspan(prefix + length);
        if (!archiveImageName(name)) continue;
        const auto itemStatus = archiveSizeStatus(name, size, encrypted);
        result->images.push_back({std::move(name), position, size, 0, itemStatus, encrypted, {}});
    }
    if (result->images.empty()) return {{}, ArchiveStatus::Empty};
    sortArchiveItems(result->images);
    if (result->solid) result->streamReadAhead = std::make_shared<StreamArchiveReadAhead>();
    return {std::move(result), ArchiveStatus::Ok};
}

bool visitStreamPrefixes(const ArchiveImage& first, const std::atomic<std::uint64_t>& latest,
                         std::uint64_t generation, const ArchivePrefixVisitor& visit) {
    const auto& archive = *first.archive;
    std::vector<size_t> sequence;
    for (size_t i = 0; i < archive.images.size(); ++i) {
        const auto& item = archive.images[i];
        if (item.size <= archiveEntryLimit && isWebtoonPath(archiveSaveName(item.name))) sequence.push_back(i);
    }
    std::ranges::sort(sequence, {}, [&](size_t i) { return archive.images[i].position; });
    auto entry = first;
    std::array<std::uint32_t, 2> header{};
    std::shared_ptr<ArchiveData> data;
    size_t offset{}, next{};
    std::int64_t previous = -1;
    // Pipe chunks can split either the record header or its payload at any byte.
    const auto status = runReader(archive.path, first.password, L"prefixes", latest, generation,
        [&](std::span<const std::uint8_t> part) {
            while (!part.empty()) {
                const size_t length = data ? data->size() : sizeof(header);
                const auto count = std::min(length - offset, part.size());
                auto* output = data ? data->data() : reinterpret_cast<std::uint8_t*>(header.data());
                std::memcpy(output + offset, part.data(), count);
                offset += count;
                part = part.subspan(count);
                if (offset != length) continue;
                offset = 0;
                if (!data) {
                    if (header[0] >= 60'000 || header[0] <= previous || !header[1] || header[1] > archivePrefixLimit)
                        return ArchiveStatus::Invalid;
                    previous = header[0];
                    data = allocateArchiveData(header[1]);
                    if (!data) return ArchiveStatus::TooLarge;
                } else {
                    ArchiveBytes prefix{std::move(data), ArchiveStatus::Ok};
                    // The browser excludes resource forks and __MACOSX directories during indexing.
                    if (next == sequence.size()) continue;
                    entry.index = sequence[next];
                    if (previous < entry.item().position) continue;
                    if (previous != entry.item().position ||
                        std::min(entry.item().size, archivePrefixLimit) != header[1]) return ArchiveStatus::Changed;
                    visit(entry, prefix);
                    ++next;
                }
            }
            return ArchiveStatus::Ok;
        });
    return status == ArchiveStatus::Ok && next == sequence.size() && archiveUnchanged(archive);
}

ArchiveBytes readStreamArchive(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                               std::uint64_t generation, std::uint64_t limit, HANDLE target, bool readAhead) {
    const auto& item = entry.item();
    if (latest.load(std::memory_order_relaxed) != generation) return {{}, ArchiveStatus::Cancelled};
    if (item.status != ArchiveStatus::Ok) return {{}, item.status};
    if (item.size > limit || !item.size) return {{}, ArchiveStatus::TooLarge};
    if (item.encrypted && !entry.password) return {{}, ArchiveStatus::Encrypted};
    if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
    const bool onDisk = target != INVALID_HANDLE_VALUE;
    const auto cache = onDisk ? nullptr : entry.archive->streamReadAhead;
    if (cache) {
        std::lock_guard lock(cache->mutex);
        if (cache->data && cache->index == entry.index && cache->password.lock() == entry.password)
            return {cache->data, ArchiveStatus::Ok};
    }
    auto destination = onDisk ? std::shared_ptr<ArchiveData>{} : allocateArchiveData(item.size);
    if (!onDisk && !destination) return {{}, ArchiveStatus::TooLarge};
    std::uint64_t written{};
    const auto options = L" " + std::to_wstring(item.position) + L" " + std::to_wstring(item.size);
    constexpr std::uint64_t pairLimit = 8 * 1024 * 1024;
    const size_t nextIndex = entry.nextIndex();
    if (readAhead && cache && item.size < pairLimit && nextIndex < entry.archive->images.size()) {
        const auto& next = entry.archive->images[nextIndex];
        if (next.status == ArchiveStatus::Ok && (!next.encrypted || entry.password) &&
            next.size && next.size <= pairLimit - item.size &&
            next.position > item.position && next.position <= item.position + 4) {
            auto following = allocateArchiveData(next.size);
            if (following) {
                size_t received{};
                bool firstVerified{};
                const auto pairStatus = runReader(entry.archive->path, entry.password, L"readpair", latest, generation,
                    [&](std::span<const std::uint8_t> part) {
                        const auto count = static_cast<size_t>(std::min<std::uint64_t>(part.size(), item.size - written));
                        if (count) {
                            std::memcpy(destination->data() + static_cast<size_t>(written), part.data(), count);
                            written += count;
                            part = part.subspan(count);
                        }
                        if (!firstVerified && !part.empty()) {
                            if (part.front() != 0xa5) return ArchiveStatus::Invalid;
                            firstVerified = true;
                            part = part.subspan(1);
                        }
                        if (part.size() > following->size() - received) return ArchiveStatus::Invalid;
                        if (!part.empty()) {
                            std::memcpy(following->data() + received, part.data(), part.size());
                            received += part.size();
                        }
                        return ArchiveStatus::Ok;
                    }, options + L" " + std::to_wstring(next.position) + L" " + std::to_wstring(next.size));
                if (pairStatus == ArchiveStatus::Cancelled) return {{}, pairStatus};
                if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
                if (firstVerified) {
                    if (pairStatus == ArchiveStatus::Ok && received == following->size()) {
                        std::lock_guard lock(cache->mutex);
                        cache->index = nextIndex;
                        cache->password = entry.password;
                        cache->data = std::move(following);
                    }
                    return {std::move(destination), ArchiveStatus::Ok};
                }
                // A single-entry read also accepts a helper built before readpair.
                written = 0;
            }
        }
    }
    const auto status = runReader(entry.archive->path, entry.password, L"read", latest, generation,
        [&](std::span<const std::uint8_t> part) {
            if (part.size() > item.size - written) return ArchiveStatus::TooLarge;
            std::memcpy(destination->data() + static_cast<size_t>(written), part.data(), part.size());
            written += part.size();
            return ArchiveStatus::Ok;
        }, options, target);
    if (status != ArchiveStatus::Ok) return {{}, status};
    if (!archiveUnchanged(*entry.archive)) return {{}, ArchiveStatus::Changed};
    if (onDisk) {
        LARGE_INTEGER fileSize{};
        if (!GetFileSizeEx(target, &fileSize) || fileSize.QuadPart < 0 ||
            static_cast<std::uint64_t>(fileSize.QuadPart) != item.size) return {};
    } else if (written != item.size) return {};
    return {std::move(destination), ArchiveStatus::Ok};
}

} // namespace ippview
