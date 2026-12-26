#pragma once

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>

namespace ippview {

// An installed component may have its own UI language. Persist the reader ID,
// never a translated label, a filename or arbitrary command-line arguments.
struct OcrLanguage {
    const wchar_t* id;
    const wchar_t* chinese;
    const wchar_t* english;
    const wchar_t* model{};
    std::uint32_t bytes{};
};
inline constexpr OcrLanguage ocrLanguages[] = {
    {L"auto", L"自动 · 中英日韩", L"Auto (Chinese, English, Japanese, Korean)"},
    {L"ch", L"中英日", L"Chinese, English, Japanese",
     L"ch_PP-OCRv5_rec_mobile.onnx", 16631306},
    {L"korean", L"韩语", L"Korean",
     L"korean_PP-OCRv5_rec_mobile.onnx", 13488748},
    {L"en", L"英语", L"English",
     L"en_PP-OCRv5_rec_mobile.onnx", 7872351},
    {L"latin", L"拉丁字母 · 法德西葡越等", L"Latin (French, German, Spanish, Vietnamese…)",
     L"latin_PP-OCRv5_rec_mobile.onnx", 7904513},
    {L"eslav", L"俄语、乌克兰语等", L"East Slavic (Russian, Ukrainian…)",
     L"eslav_PP-OCRv5_rec_mobile.onnx", 7911802},
    {L"cyrillic", L"西里尔字母", L"Cyrillic",
     L"cyrillic_PP-OCRv5_rec_mobile.onnx", 8074092},
    {L"el", L"希腊语", L"Greek",
     L"el_PP-OCRv5_rec_mobile.onnx", 7832350},
    {L"th", L"泰语", L"Thai",
     L"th_PP-OCRv5_rec_mobile.onnx", 7915294},
    {L"arabic", L"阿拉伯字母 · 阿拉伯语、波斯语等", L"Arabic script (Arabic, Persian…)",
     L"arabic_PP-OCRv5_rec_mobile.onnx", 8023828},
    {L"devanagari", L"天城文 · 印地语、尼泊尔语等", L"Devanagari (Hindi, Nepali…)",
     L"devanagari_PP-OCRv5_rec_mobile.onnx", 7940361},
    {L"ta", L"泰米尔语", L"Tamil",
     L"ta_PP-OCRv5_rec_mobile.onnx", 7909926},
    {L"te", L"泰卢固语", L"Telugu",
     L"te_PP-OCRv5_rec_mobile.onnx", 7923102},
    {L"ka", L"卡纳达语", L"Kannada",
     L"ka_PP-OCRv4_rec_mobile.onnx", 7681381},
};

inline const OcrLanguage* findOcrLanguage(std::wstring_view id) {
    for (const auto& entry : ocrLanguages) if (entry.id == id) return &entry;
    return nullptr;
}

// "auto" selects two real readers. Only their IDs may appear in an installation plan.
using OcrReaders = std::set<std::wstring>;

inline OcrReaders allOcrReaders() {
    OcrReaders readers;
    for (const auto& row : ocrLanguages)
        if (row.model) readers.emplace(row.id);
    return readers;
}

inline OcrReaders requiredOcrReaders(std::wstring_view id) {
    if (id == L"auto") return {L"ch", L"korean"};
    if (const auto* entry = findOcrLanguage(id)) return {entry->id};
    return {};
}

inline bool supportsOcrLanguage(const OcrReaders& readers, std::wstring_view id) {
    const auto required = requiredOcrReaders(id);
    return !required.empty() && std::ranges::includes(readers, required);
}

inline std::wstring ocrModelFile(std::wstring_view id) {
    const auto* entry = findOcrLanguage(id);
    return entry && entry->model ? entry->model : L"";
}

// Presence determines available choices. The engine verifies the hash on load.
inline OcrReaders installedOcrReaders(const std::filesystem::path& folder) {
    OcrReaders readers;
    if (folder.empty()) return readers;
    for (const auto& row : ocrLanguages) {
        if (!row.model) continue;
        std::error_code error;
        if (std::filesystem::is_regular_file(folder / L"models" / row.model, error))
            readers.emplace(row.id);
    }
    return readers;
}

inline std::wstring preferredOcrLanguage(const OcrReaders& readers, std::wstring_view current) {
    if (supportsOcrLanguage(readers, current)) return std::wstring(current);
    for (const auto& row : ocrLanguages)
        if (supportsOcrLanguage(readers, row.id)) return row.id;
    return {};
}
} // namespace ippview
