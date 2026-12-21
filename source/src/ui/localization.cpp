#include "localization.h"

#include <algorithm>
#include <atomic>

namespace ippview {
namespace {

using namespace std::literals;
struct Translation { std::wstring_view chinese, english; };
constexpr Translation strings[]{
#include "ui_strings.inc"
};
static_assert(std::ranges::is_sorted(strings, {}, &Translation::chinese));
std::atomic<Language> current{Language::Chinese};

} // namespace

void setUiLanguage(Language language) { current.store(language, std::memory_order_relaxed); }
Language uiLanguage() { return current.load(std::memory_order_relaxed); }

std::wstring_view translate(std::wstring_view text) {
    if (uiLanguage() == Language::Chinese) return text;
    const auto entry = std::ranges::lower_bound(strings, text, {}, &Translation::chinese);
    return entry != std::end(strings) && entry->chinese == text ? entry->english : text;
}

} // namespace ippview
