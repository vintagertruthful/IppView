#pragma once

#include <string_view>

namespace ippview {

enum class Language { Chinese, English };
void setUiLanguage(Language language);
Language uiLanguage();
std::wstring_view translate(std::wstring_view text);

inline const wchar_t* tr(const wchar_t* text) { return translate(text).data(); }

template <size_t N>
std::wstring_view translateLiteral(const wchar_t (&text)[N]) { return translate({text, N - 1}); }

} // namespace ippview
