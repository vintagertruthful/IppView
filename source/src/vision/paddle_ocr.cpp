#include "paddle_ocr.h"
#include "model_session.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ippview {
namespace {
struct Box {
    int left, top, right, bottom;
    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

struct Page {
    std::span<const std::uint8_t> gray;
    int width, height;

    // Sample pixel centres once for all three planes. Recognition uses [-1, 1],
    // detection uses the channel means and standard deviations of PP-OCRv5.
    std::vector<float> input(Box box, int w, int h, bool detection) const {
        constexpr float mean[]{0.485f, 0.456f, 0.406f}, sigma[]{0.229f, 0.224f, 0.225f};
        const auto sample = [&](int x, int y) { return gray[y * width + x]; };
        std::vector<float> planes(3 * w * h);
        for (int y = 0; y < h; ++y) {
            const float sy = box.top + std::max(0.f, (y + .5f) * box.height() / h - .5f);
            const int y0 = static_cast<int>(sy), y1 = std::min(y0 + 1, box.bottom - 1);
            for (int x = 0; x < w; ++x) {
                const float sx = box.left + std::max(0.f, (x + .5f) * box.width() / w - .5f);
                const int x0 = static_cast<int>(sx), x1 = std::min(x0 + 1, box.right - 1);
                const auto row = [&](int j) {
                    return sample(x0, j) + (sample(x1, j) - sample(x0, j)) * (sx - x0);
                };
                const float value = std::lerp(row(y0), row(y1), sy - y0) / 255;
                for (int c = 0; c < 3; ++c)
                    planes[(c * h + y) * w + x] = detection ? (value - mean[c]) / sigma[c] : value * 2 - 1;
            }
        }
        return planes;
    }
};

std::vector<Box> detect(const Page& page, std::span<const char> model) {
    const double scale = std::min(3., 1152. / std::max(page.width, page.height));
    const auto aligned = [scale](int n) { return 32 * std::max(1, static_cast<int>(std::lround(n * scale / 32))); };
    const int w = aligned(page.width), h = aligned(page.height);
    const auto input = page.input({0, 0, page.width, page.height}, w, h, true);
    auto mask = ModelSession(model).evaluate(input, h, w);
    if (mask.shape != std::vector<std::int64_t>{1, 1, h, w} || mask.values.size() != input.size() / 3)
        throw std::runtime_error("Unexpected detection output");

    // Flood-fill the text cores in place. Restore the margin removed by the
    // detector before mapping each box back to the oriented source image.
    std::vector<Box> lines;
    std::vector<int> stack;
    for (int i = 0; i < w * h; ++i) {
        if (!(mask.values[i] >= .3f)) continue;
        Box core{w, h, 0, 0};
        float sum{};
        int count{};
        const auto push = [&](int index) {
            auto& score = mask.values[index];
            if (!(score >= .3f)) return;
            stack.push_back(index);
            sum += score;
            score = 0;
            ++count;
        };
        push(i);
        while (!stack.empty()) {
            const int p = stack.back();
            stack.pop_back();
            const int x = p % w, y = p / w;
            core.left = std::min(core.left, x);
            core.top = std::min(core.top, y);
            core.right = std::max(core.right, x + 1);
            core.bottom = std::max(core.bottom, y + 1);
            if (x) push(p - 1);
            if (x + 1 < w) push(p + 1);
            if (y) push(p - w);
            if (y + 1 < h) push(p + w);
        }
        if (core.width() < 3 || core.height() < 3 || sum < .55f * count) continue;
        const int pad = std::max(2, 3 * core.width() * core.height() / (4 * (core.width() + core.height())));
        lines.push_back({std::max(core.left - pad, 0) * page.width / w,
                         std::max(core.top - pad, 0) * page.height / h,
                         (std::min(w, core.right + pad) * page.width + w - 1) / w,
                         (std::min(h, core.bottom + pad) * page.height + h - 1) / h});
        if (lines.size() == 256) break;
    }
    std::ranges::sort(lines, {}, &Box::top);
    for (auto it = lines.begin(); it != lines.end();) {
        const auto end = std::find_if(it, lines.end(), [&](Box b) { return b.top - it->top > it->height() / 2; });
        std::sort(it, end, [](Box a, Box b) { return a.left < b.left; });
        it = end;
    }
    return lines;
}

std::vector<std::string_view> dictionary(std::span<const char> bytes) {
    std::vector<std::string_view> tokens(1); // CTC blank
    std::string_view text(bytes.data(), bytes.size());
    while (!text.empty()) {
        const auto next = text.find('\n');
        tokens.push_back(text.substr(0, next));
        if (next == text.npos) break;
        text.remove_prefix(next + 1);
    }
    tokens.emplace_back(" ");
    return tokens;
}

std::string decodeLine(const ModelOutput& result, const std::vector<std::string_view>& tokens) {
    const auto classes = tokens.size();
    const auto& shape = result.shape;
    if (shape.size() != 3 || shape[0] != 1 || shape[1] <= 0 || shape[2] != static_cast<std::int64_t>(classes) ||
        result.values.size() != classes * shape[1]) throw std::runtime_error("Unexpected recognition output");

    std::string text;
    size_t previous{};
    float confidence{};
    int count{};
    for (auto it = result.values.begin(); it != result.values.end(); it += classes) {
        const auto best = std::max_element(it, it + classes);
        const auto index = static_cast<size_t>(best - it);
        if (index && index != previous) {
            text += tokens[index];
            confidence += *best;
            ++count;
        }
        previous = index;
    }
    if (confidence < .5f * count) text.clear();
    return text;
}
} // namespace

int runPaddleOcr(const OcrPackage& models, std::span<const std::uint8_t> gray, int width, int height,
                 void* context, OcrEmit emit, OcrCancel cancel) try {
    if (models.size() != 3 || width <= 0 || height <= 0 || width > 2600 || height > 2600 ||
        gray.size() != static_cast<size_t>(width * height) || !emit || !cancel) return 1;
    const Page page{gray, width, height};
    const auto lines = detect(page, models[0]);
    if (lines.empty()) return 0;
    if (cancel(context)) return 2;
    ModelSession recognizer(models[1]);
    const auto tokens = dictionary(models[2]);
    for (const auto box : lines) {
        if (cancel(context)) return 2;
        const int w = std::clamp(8 * ((6 * box.width() + box.height() - 1) / box.height()), 48, 1024);
        const auto result = recognizer.evaluate(page.input(box, w, 48, false), 48, w);
        const auto text = decodeLine(result, tokens);
        if (!text.empty() && !emit(context, {text.c_str(), box.left, box.top, box.right, box.bottom, true})) return 2;
    }
    return 0;
} catch (const std::bad_alloc&) {
    return 1;
} catch (...) {
    return 3;
}
} // namespace ippview
