#include "vision_http.h"

#include <windows.h>
#include <winhttp.h>

namespace ippview {
bool browserLink(std::wstring_view text) {
    if (text.empty() || text.size() > 8192 || text.find_first_of(L"\\\r\n\t ") != text.npos) return false;
    for (const auto c : text) if (c < 32 || c == 127) return false;
    URL_COMPONENTSW parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = DWORD(-1);
    return WinHttpCrackUrl(text.data(), static_cast<DWORD>(text.size()), 0, &parts) &&
        parts.dwHostNameLength && !parts.dwUserNameLength && !parts.dwPasswordLength &&
        (parts.nScheme == INTERNET_SCHEME_HTTPS || parts.nScheme == INTERNET_SCHEME_HTTP);
}

} // namespace ippview
