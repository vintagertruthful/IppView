#include "photoshop_layers.h"
#include <cstring>
#include "check.h"
#include <iostream>

using namespace ippview;
std::atomic<std::uint64_t> latest{7};
using Layers = std::shared_ptr<const PhotoshopLayers>;
Layers load(const std::string& file, bool renderable = true) {
    auto app = PhotoshopLayers::open(file + ".psd", latest, 7);
    CHECK(app && app->canRender == renderable);
    return app;
}
std::vector<std::uint8_t> vis(const Layers& doc) {
    std::vector<std::uint8_t> result;
    for (auto& item : doc->layers) result.push_back(item.visible);
    return result;
}
std::uint32_t pixel(const PixelBuffer& p, size_t at = 0) {
    CHECK(p.alpha == PixelAlpha::Straight && !p.bgra.empty() && 4 * at + 4 <= p.bgra.size());
    std::uint32_t out;
    std::memcpy(&out, p.bgra.data() + 4 * at, 4);
    return out;
}
PixelBuffer draw(const Layers& doc, std::optional<size_t> solo = {}, unsigned w = 0, unsigned h = 0) {
    auto flags = vis(doc);
    return doc->render(flags, solo, w, h, latest, 7);
}
void check(const PixelBuffer& p, std::initializer_list<std::uint32_t> expected) {
    CHECK(p.bgra.size() == 4 * expected.size());
    size_t i = 0;
    for (auto c : expected) {
        if (pixel(p, i) != c)
            std::cerr << "bad pixel at " << i << ": " << std::hex << pixel(p, i) << " expected " << c << '\n';
        CHECK(pixel(p, i) == c);
        ++i;
    }
}
int main() {
    int n = 0;
    for (int v : {1, 2})
        for (int c : {0, 1, 2, 3}) {
            auto app = load("v" + std::to_string(v) + "c" + std::to_string(c));
            CHECK(app->layers.size() == 8);
            auto& l = app->layers;
            CHECK(l[0].name == L"Adjustment" && l[0].unsupported);
            CHECK(l[1].name == L"隐藏画笔" && !l[1].visible);
            CHECK(l[2].name == L"组👓" && l[2].group && l[2].depth == 0 && l[2].opacity == 128);
            CHECK(l[3].name == L"Inside" && l[3].group && l[3].depth == 1 && !l[3].visible);
            CHECK(l[4].depth == 2 && l[4].name == L"Masked" && l[4].visible);
            CHECK(l[5].depth == 1 && l[5].name == L"Clip" && l[5].clipped);
            CHECK(l[6].depth == 1 && l[6].name == L"Base" && !l[6].clipped);
            CHECK(l[7].name == L"Backdrop" && l[7].depth == 0);
            CHECK(draw(app, 0).bgra.empty());
            check(draw(app), {0xff80007f, 0xff0040bf, 0xff0000ff, 0xff00807f, 0xff80007f, 0xff0040bf, 0xff0000ff,
                              0xff00807f});
            check(draw(app, 1), {0, 0, 0, 0, 0xff0a141e, 0xff0a141e, 0, 0});
            check(draw(app, 2), {0x80ff0000, 0x4000ff00, 0, 0x8000ff00, 0x80ff0000, 0x4000ff00, 0, 0x8000ff00});
            check(draw(app, 3), {0xfff01428, 0, 0x7ff01428, 0, 0x80f01428, 0x01f01428, 0, 0});
            check(draw(app, 4), {0xfff01428, 0, 0x7ff01428, 0, 0x80f01428, 0x01f01428, 0, 0});
            check(draw(app, 5), {0, 0xff00ff00, 0xff00ff00, 0xff00ff00, 0, 0xff00ff00, 0xff00ff00, 0xff00ff00});
            check(draw(app, 6), {0xffff0000, 0x80ff0000, 0, 0xffff0000, 0xffff0000, 0x80ff0000, 0, 0xffff0000});
            check(draw(app, 7), {0xff0000ff, 0xff0000ff, 0xff0000ff, 0xff0000ff, 0xff0000ff, 0xff0000ff,
                                 0xff0000ff, 0xff0000ff});
            auto flags = vis(app);
            flags[2] = 0;
            auto off = app->render(flags, {}, 0, 0, latest, 7);
            CHECK(off.bgra == draw(app, 7).bgra);
            flags[1] = 1;
            CHECK(pixel(app->render(flags, {}, 0, 0, latest, 7), 4) == 0xff0a141e);
            flags[7] = 0;
            CHECK(pixel(app->render(flags, {}, 0, 0, latest, 7), 0) == 0);
            auto fit = draw(app, {}, 2, 10);
            CHECK(fit.width == 2 && fit.height == 1 && pixel(fit) == 0xff0040bf);
            CHECK(draw(app, 10).bgra.empty());
            CHECK(draw(app, 1, 0, 2).bgra.empty());
            CHECK(app->render({}, 1, 0, 0, latest, 7).bgra.empty());
            CHECK(app->render(flags, 1, 0, 0, latest, 8).bgra.empty());
            auto shape = load("shape-v" + std::to_string(v) + "c" + std::to_string(c));
            CHECK(shape->layers.size() == 2 && !shape->layers[0].unsupported && !shape->layers[1].unsupported);
            check(draw(shape), {0x80f01423, 0x40f01423, 0, 0xfff01423, 0x80f01423, 0x40f01423, 0, 0xfff01423});
            CHECK(draw(shape, 0).bgra == draw(shape).bgra);
            ++n;
        }
    std::cout << n << " PSD/PSB compression variants passed\n";
    CHECK(!PhotoshopLayers::open("v1c0.psd", latest, 8));
    for (auto p : {"deep.psd", "excess.psd", "groupstart.psd", "groupend.psd", "does_not_exist.psd"})
        CHECK(!PhotoshopLayers::open(p, latest, 7));
    CHECK(load("nogroup", false)->layers.empty());
    CHECK(load("noname")->layers[0].name.empty());
    CHECK(load("badname")->layers[0].name == L"oldname");
    auto big = load("xlarge");
    CHECK(draw(big).bgra.empty());
    auto small = draw(big, {}, 1024, 800);
    CHECK(small.width == 1024 && small.height == 319 && small.bgra.size() == 1024 * 319 * 4);
    CHECK(draw(load("16", false)).bgra.empty());
    CHECK(draw(load("badchannel")).bgra.empty());
    CHECK(pixel(draw(load("empty"))) == 0);
    CHECK(pixel(draw(load("hidden"), 1)) == 0xff4000f0);
    CHECK(pixel(draw(load("orphan"))) == 0xff281400);
    CHECK(pixel(draw(load("mixed"))) == 0xff00ff00);
    CHECK(load("pass")->layers[0].unsupported);
    CHECK(pixel(draw(load("pass"))) == 0xff144682);
    CHECK(pixel(draw(load("pass"), 1)) == 0xff3278e6);
    CHECK(pixel(draw(load("blend"))) == 0xffc1b1cc);
    for (auto p : {"lnk", "lnk2", "lnk64"}) CHECK(pixel(draw(load(p))) == 0xff785a03);
    CHECK(pixel(draw(load("pxsd"))) == 0xff0a141e);
    auto skipped = load("shape-skip");
    CHECK(skipped->layers.size() == 10 && pixel(draw(skipped)) == 0xff0a141e);
    for (size_t i = 0; i + 1 < skipped->layers.size(); ++i) CHECK(skipped->layers[i].unsupported);
    std::cout << "limits, cancellation, malformed records, unsupported layers passed\n";
}
