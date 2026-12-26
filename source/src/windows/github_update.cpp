#include "github_update.h"
#include "win_handle.h"

#include <bcrypt.h>
#include <shobjidl.h>
#include <winhttp.h>
#include <windows.data.json.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace ippview {
namespace {

using namespace ABI::Windows::Data::Json;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;

constexpr size_t metadataLimit = 2 * 1024 * 1024;
constexpr std::uint64_t packageLimit = 256 * 1024 * 1024;
constexpr wchar_t assetOrigin[] = L"https://github.com/vintagertruthful/IppView/releases/download/v";
constexpr wchar_t hex[] = L"0123456789abcdef";

using Version = std::array<unsigned, 3>;

std::optional<Version> parseVersion(std::wstring_view text) {
    Version result{};
    for (size_t i = 0; i < result.size(); ++i) {
        const auto end = text.find(L'.');
        const auto part = text.substr(0, end);
        if ((i == 2) != (end == text.npos) || part.empty() || part.size() > 9 ||
            (part.size() > 1 && part[0] == L'0')) return {};
        for (wchar_t c : part) {
            if (c < L'0' || c > L'9') return {};
            result[i] = result[i] * 10 + (c - L'0');
        }
        if (end != text.npos) text.remove_prefix(end + 1);
    }
    return result;
}

std::wstring packageName(const std::wstring& version, bool portable) {
    return L"IppView-" + version + L"-" IPPVIEW_EDITION_NAME +
           (portable ? L"-portable-x64.zip" : L"-setup-x64.exe");
}

bool validDigest(std::wstring_view value) {
    return value.size() == 64 && value.find_first_not_of(hex) == value.npos;
}

bool validPackage(const ReleaseUpdate& package, bool portable) {
    return parseVersion(package.version) && package.name == packageName(package.version, portable) &&
           package.url == assetOrigin + package.version + L"/" + package.name &&
           package.bytes && package.bytes <= packageLimit && validDigest(package.sha256);
}

// The short release description is plain text. Skip Markdown headings, tables and links.
std::wstring summary(std::wstring_view text) {
    std::wstring result;
    while (!text.empty()) {
        const auto end = text.find_first_of(L"\r\n");
        auto line = text.substr(0, end);
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
        const auto start = line.find_first_not_of(L" \t-*");
        if (start == line.npos) continue;
        line.remove_prefix(start);
        if (line.find_first_of(L"#|![<") == 0 || line.find(L"://") != line.npos) continue;
        for (wchar_t c : line) {
            if (c == L'*' || c == L'\x60') continue;
            if (c <= 32 || (c >= 127 && c <= 159) || (c >= 0x200b && c <= 0x200f) ||
                (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) || c == 0xfeff) {
                if (!result.empty() && result.back() != L' ') result += L' ';
            } else {
                result += c;
            }
            if (result.size() == 240) {
                if (IS_HIGH_SURROGATE(result.back())) result.pop_back();
                return result + L"…";
            }
        }
        if (!result.empty() && result.back() == L' ') result.pop_back();
        if (!result.empty()) break;
    }
    return result;
}

struct Apartment {
    HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    ~Apartment() { if (SUCCEEDED(result)) RoUninitialize(); }
};

ComPtr<IJsonArray> releaseList(std::string_view bytes) {
    if (bytes.empty() || bytes.size() > metadataLimit || bytes.find('\0') != bytes.npos) return {};
    std::wstring wide(bytes.size(), L'\0');
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
                                         static_cast<int>(bytes.size()), wide.data(), static_cast<int>(wide.size()));
    HString text;
    ComPtr<IJsonArrayStatics> factory;
    ComPtr<IJsonArray> entries;
    if (!size || FAILED(text.Set(wide.data(), size)) ||
        FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Data_Json_JsonArray).Get(),
                                      IID_PPV_ARGS(&factory))) ||
        FAILED(factory->Parse(text.Get(), &entries))) return {};
    return entries;
}

bool countItems(IJsonArray* array, UINT32& count) {
    ComPtr<ABI::Windows::Foundation::Collections::IVector<IJsonValue*>> items;
    return array && SUCCEEDED(array->QueryInterface(IID_PPV_ARGS(&items))) && SUCCEEDED(items->get_Size(&count));
}

std::wstring field(IJsonObject* item, const wchar_t* name) {
    HString value;
    if (FAILED(item->GetNamedString(HStringReference(name, static_cast<UINT32>(wcslen(name))).Get(),
                                    value.GetAddressOf()))) return {};
    UINT32 length{};
    const auto data = value.GetRawBuffer(&length);
    return {data, length};
}

UpdateError selectPackage(IJsonObject* release, bool portable, ReleaseUpdate& out) {
    ComPtr<IJsonArray> assets;
    UINT32 count{};
    if (FAILED(release->GetNamedArray(HStringReference(L"assets").Get(), &assets)) ||
        !countItems(assets.Get(), count)) return UpdateError::Invalid;
    ReleaseUpdate package;
    package.version = field(release, L"tag_name").substr(1);
    package.name = packageName(package.version, portable);
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IJsonObject> asset;
        if (FAILED(assets->GetObjectAt(i, &asset))) return UpdateError::Invalid;
        if (field(asset.Get(), L"name") != package.name) continue;
        if (package.bytes || field(asset.Get(), L"state") != L"uploaded") return UpdateError::Invalid;
        double bytes{};
        const auto digest = field(asset.Get(), L"digest");
        if (FAILED(asset->GetNamedNumber(HStringReference(L"size").Get(), &bytes)) ||
            !(bytes > 0 && bytes <= packageLimit && bytes == std::floor(bytes)) ||
            !digest.starts_with(L"sha256:")) return UpdateError::Invalid;
        package.bytes = static_cast<std::uint64_t>(bytes);
        package.sha256 = digest.substr(7);
        package.url = field(asset.Get(), L"browser_download_url");
        if (!validPackage(package, portable)) return UpdateError::Invalid;
    }
    if (!package.bytes) return UpdateError::NoPackage;
    package.notes = summary(field(release, L"body"));
    out = std::move(package);
    return UpdateError::None;
}

UpdateError selectRelease(std::string_view bytes, Version current, bool portable, ReleaseUpdate& out) {
    Apartment apartment;
    const auto entries = releaseList(bytes);
    UINT32 count{};
    if (!countItems(entries.Get(), count)) return UpdateError::Invalid;
    ComPtr<IJsonObject> latest;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IJsonObject> release;
        boolean draft{}, prerelease{};
        if (FAILED(entries->GetObjectAt(i, &release)) ||
            FAILED(release->GetNamedBoolean(HStringReference(L"draft").Get(), &draft))) return UpdateError::Invalid;
        if (draft || field(release.Get(), L"published_at").empty()) continue;
        const auto tag = field(release.Get(), L"tag_name");
        if (!tag.starts_with(L'v')) continue;
        const auto version = parseVersion(std::wstring_view(tag).substr(1));
        if (!version || *version <= current) continue;
        if (FAILED(release->GetNamedBoolean(HStringReference(L"prerelease").Get(), &prerelease)))
            return UpdateError::Invalid;
        if (prerelease && field(release.Get(), L"name") != L"IppView " + tag.substr(1) + L" Beta") continue;
        latest = release;
        current = *version;
    }
    return latest ? selectPackage(latest.Get(), portable, out) : UpdateError::None;
}

struct HttpCloser {
    void operator()(HINTERNET handle) const noexcept { WinHttpCloseHandle(handle); }
};
using HttpHandle = std::unique_ptr<void, HttpCloser>;

// WinHTTP can complete a read after cancellation. Keep both its buffer and the
// event alive until the final HANDLE_CLOSING notification, independent of the caller.
struct Reply {
    WinHandle ready = takeHandle(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    std::array<char, 64 * 1024> buffer;
    DWORD status{}, length{};

    static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD code, void*, DWORD bytes) noexcept {
        auto* owner = reinterpret_cast<std::shared_ptr<Reply>*>(context);
        if (!owner) return;
        if (code == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            delete owner;
        } else if (code != WINHTTP_CALLBACK_STATUS_HANDLE_CREATED) {
            const auto reply = *owner;
            reply->status = code;
            reply->length = bytes;
            SetEvent(reply->ready.get());
        }
    }

    UpdateError wait(BOOL started, DWORD expected, const std::atomic_bool& cancelled, ULONGLONG deadline) const {
        while (started && !cancelled && GetTickCount64() < deadline) {
            const auto state = WaitForSingleObject(ready.get(), 50);
            if (state == WAIT_OBJECT_0 && status == expected && !cancelled) return UpdateError::None;
            if (state != WAIT_TIMEOUT) break;
        }
        return cancelled ? UpdateError::Cancelled : UpdateError::Timeout;
    }
};

bool assetRedirect(std::wstring_view url) {
    return (url.starts_with(L"https://release-assets.githubusercontent.com/github-production-release-asset/") ||
            url.starts_with(L"https://objects.githubusercontent.com/github-production-release-asset-2e65be/")) &&
           std::ranges::all_of(url, [](wchar_t c) { return c > 32 && c <= 126 && c != L'\\' && c != L'#'; });
}

using Consume = std::function<UpdateError(std::string_view)>;

UpdateError fetch(std::wstring url, bool asset, const std::atomic_bool& cancelled, const Consume& consume) {
    const auto deadline = GetTickCount64() + (asset ? 300000 : 15000);
    HttpHandle session(WinHttpOpen(L"IppView-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr,
                                   WINHTTP_FLAG_ASYNC));
    if (!session || !WinHttpSetTimeouts(session.get(), 5000, 5000, 5000, 10000)) return UpdateError::Timeout;
    for (unsigned hop = 0; hop <= 2; ++hop) {
        if (cancelled) return UpdateError::Cancelled;
        // The first URL is fixed or matched exactly. Subsequent URLs are allowlisted below.
        const auto path = url.find(L'/', 8);
        if (!url.starts_with(L"https://") || path == url.npos) return UpdateError::Invalid;
        HttpHandle connection(WinHttpConnect(session.get(), url.substr(8, path - 8).c_str(),
                                              INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection) return UpdateError::Timeout;
        HttpHandle request(WinHttpOpenRequest(connection.get(), L"GET", url.c_str() + path, nullptr, nullptr,
                                              nullptr, WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE));
        if (!request) return UpdateError::Timeout;
        DWORD disabled = WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
        const auto reply = std::make_shared<Reply>();
        auto owner = std::make_unique<std::shared_ptr<Reply>>(reply);
        auto context = reinterpret_cast<DWORD_PTR>(owner.get());
        constexpr DWORD events = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE |
                                 WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR |
                                 WINHTTP_CALLBACK_FLAG_HANDLES;
        if (!reply->ready ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)) ||
            !WinHttpSetOption(request.get(), WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
            WinHttpSetStatusCallback(request.get(), Reply::notify, events, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
            return UpdateError::Timeout;
        owner.release(); // The request now owns this reference.
        auto result = reply->wait(WinHttpSendRequest(request.get(), nullptr, 0, nullptr, 0, 0, context),
                                  WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, cancelled, deadline);
        if (result != UpdateError::None) return result;
        result = reply->wait(WinHttpReceiveResponse(request.get(), nullptr), WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE,
                             cancelled, deadline);
        if (result != UpdateError::None) return result;
        DWORD status{}, size = sizeof(status);
        if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                                 &status, &size, nullptr)) return UpdateError::Server;
        if (asset && (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)) {
            wchar_t location[8192];
            size = sizeof(location);
            if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_LOCATION, nullptr, location, &size, nullptr))
                return UpdateError::Invalid;
            url.assign(location, size / sizeof(wchar_t));
            if (!assetRedirect(url)) return UpdateError::Invalid;
            continue;
        }
        if (status == 408 || status == 504) return UpdateError::Timeout;
        if (status != 200) return UpdateError::Server;
        for (;;) {
            if (cancelled) return UpdateError::Cancelled;
            result = reply->wait(WinHttpReadData(request.get(), reply->buffer.data(),
                                                 static_cast<DWORD>(reply->buffer.size()), nullptr),
                                 WINHTTP_CALLBACK_STATUS_READ_COMPLETE, cancelled, deadline);
            if (result != UpdateError::None || !reply->length) return result;
            result = consume({reply->buffer.data(), reply->length});
            if (result != UpdateError::None) return result;
        }
    }
    return UpdateError::Invalid;
}

struct Sha256 {
    BCRYPT_ALG_HANDLE provider{};
    BCRYPT_HASH_HANDLE hash{};
    ~Sha256() {
        if (hash) BCryptDestroyHash(hash);
        if (provider) BCryptCloseAlgorithmProvider(provider, 0);
    }
};

bool verify(HANDLE file, std::wstring_view digest, std::uint64_t bytes, const std::atomic_bool& cancelled) {
    LARGE_INTEGER length{};
    Sha256 sha;
    if (!bytes || bytes > packageLimit || !validDigest(digest) ||
        !GetFileSizeEx(file, &length) || length.QuadPart != static_cast<LONGLONG>(bytes) ||
        !SetFilePointerEx(file, {}, nullptr, FILE_BEGIN) ||
        BCryptOpenAlgorithmProvider(&sha.provider, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0 ||
        BCryptCreateHash(sha.provider, &sha.hash, nullptr, 0, nullptr, 0, 0) < 0) return false;
    std::array<UCHAR, 65536> buffer;
    while (bytes && !cancelled) {
        DWORD read{};
        if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) ||
            !read || read > bytes || BCryptHashData(sha.hash, buffer.data(), read, 0) < 0) return false;
        bytes -= read;
    }
    UCHAR sum[32];
    if (cancelled || BCryptFinishHash(sha.hash, sum, sizeof(sum), 0) < 0) return false;
    for (size_t i = 0; i < sizeof(sum); ++i)
        if (digest[2 * i] != hex[sum[i] >> 4] || digest[2 * i + 1] != hex[sum[i] & 15]) return false;
    return true;
}

// Preserve the origin of packages saved to Downloads. Let Attachment Manager
// run the user's Windows trust checks before reporting a successful download.
bool acceptDownload(const std::filesystem::path& path, const std::wstring& source) {
    struct Sta {
        HRESULT result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        ~Sta() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    ComPtr<IAttachmentExecute> attachment;
    return SUCCEEDED(apartment.result) &&
        SUCCEEDED(CoCreateInstance(CLSID_AttachmentServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&attachment))) &&
        SUCCEEDED(attachment->SetLocalPath(path.c_str())) && SUCCEEDED(attachment->SetSource(source.c_str())) &&
        attachment->Save() == S_OK;
}

struct PartialFile {
    WinHandle file;
    ~PartialFile() {
        if (file) {
            FILE_DISPOSITION_INFO remove{TRUE};
            SetFileInformationByHandle(file.get(), FileDispositionInfo, &remove, sizeof(remove));
        }
    }
};

template<typename Transfer>
UpdateError savePackage(const ReleaseUpdate& package, const std::filesystem::path& target,
                        const std::atomic_bool& cancelled, const std::function<void(unsigned)>& progress,
                        Transfer transfer) {
    if (cancelled) return UpdateError::Cancelled;
    if (!validPackage(package, package.name.ends_with(L".zip"))) return UpdateError::Invalid;
    PartialFile partial{takeHandle(CreateFileW(target.c_str(), GENERIC_WRITE | GENERIC_READ | DELETE, 0, nullptr,
                                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr))};
    if (!partial.file) return UpdateError::Disk;
    std::uint64_t total{};
    unsigned last{};
    if (progress) progress(0);
    const auto status = transfer([&](std::string_view chunk) {
        if (cancelled) return UpdateError::Cancelled;
        if (chunk.size() > package.bytes - total) return UpdateError::Integrity;
        DWORD written{};
        if (!WriteFile(partial.file.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &written, nullptr) ||
            written != chunk.size()) return UpdateError::Disk;
        total += written;
        const auto percent = static_cast<unsigned>(total * 99 / package.bytes);
        if (progress && percent > last) progress(last = percent);
        return UpdateError::None;
    });
    if (cancelled) return UpdateError::Cancelled;
    if (status != UpdateError::None) return status;
    if (total != package.bytes) return UpdateError::Integrity;
    if (!FlushFileBuffers(partial.file.get())) return UpdateError::Disk;
    if (!verify(partial.file.get(), package.sha256, package.bytes, cancelled))
        return cancelled ? UpdateError::Cancelled : UpdateError::Integrity;
    if (cancelled) return UpdateError::Cancelled;
    partial.file.reset();
    if (progress) progress(100);
    return UpdateError::None;
}

} // namespace

UpdateError checkGitHubUpdate(std::wstring_view currentVersion, bool portable,
                              const std::atomic_bool& cancelled, ReleaseUpdate& out) {
    out = {};
    if (cancelled) return UpdateError::Cancelled;
    const auto current = parseVersion(currentVersion);
    if (!current) return UpdateError::Invalid;
    std::string bytes;
    const auto status = fetch(L"https://api.github.com/repos/vintagertruthful/IppView/releases?per_page=30",
                              false, cancelled, [&](std::string_view chunk) {
        if (chunk.size() > metadataLimit - bytes.size()) return UpdateError::Invalid;
        bytes.append(chunk);
        return UpdateError::None;
    });
    if (cancelled) return UpdateError::Cancelled;
    if (status != UpdateError::None) return status;
    return selectRelease(bytes, *current, portable, out);
}

UpdateError downloadGitHubUpdate(const ReleaseUpdate& release, const std::filesystem::path& target,
                                 const std::atomic_bool& cancelled, const std::function<void(unsigned)>& progress) {
    const auto result = savePackage(release, target, cancelled, [&](unsigned n) {
        if (progress && n < 100) progress(n);
    }, [&](const Consume& consume) {
        return fetch(release.url, true, cancelled, consume);
    });
    if (result != UpdateError::None) return result;
    if (cancelled || !acceptDownload(target, release.url) || cancelled ||
        !verifyUpdateFile(target, release.sha256, release.bytes)) {
        DeleteFileW(target.c_str());
        return cancelled ? UpdateError::Cancelled : UpdateError::Blocked;
    }
    if (progress) progress(100);
    return UpdateError::None;
}

bool verifyUpdateFile(const std::filesystem::path& path, std::wstring_view sha256, std::uint64_t bytes) {
    const auto file = takeHandle(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                            FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    return file && verify(file.get(), sha256, bytes, std::atomic_bool{false});
}

bool verifyAndRewindUpdateFile(HANDLE file, const ReleaseUpdate& release) {
    return verify(file, release.sha256, release.bytes, std::atomic_bool{false}) &&
           SetFilePointerEx(file, {}, nullptr, FILE_BEGIN);
}

} // namespace ippview
