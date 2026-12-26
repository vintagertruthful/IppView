#include "preview_cache.h"
#include "check.h"

using namespace ippview;

int main() {
    PreviewCache cache;
    const DecodeRequest a{.path = L"A.jpg"}, b{.path = L"B.jpg"}, c{.path = L"C.jpg"};
    cache.remember(a, {}, {}, false);
    cache.remember(b, {}, {}, false);

    // With C displayed, walk back through B to A. Validating B pins
    // its resources, so parking C must not evict the other neighbour.
    auto current = c;
    for (const auto& next : {b, a, b, c, b, a}) {
        const auto candidate = cache.beginValidation(next);
        CHECK(candidate);
        cache.remember(current, {}, {}, false);
        (void)cache.finishValidation(next, true);
        CHECK(!cache.contains(next) && cache.contains(current));
        current = next;
    }

    // A changed file fails validation, and comparison still caps the slots.
    const auto candidate = cache.beginValidation(b);
    CHECK(candidate);
    cache.remember(a, {}, {}, false);
    (void)cache.finishValidation(b, false);
    CHECK(!cache.contains(b) && cache.contains(a) && cache.contains(c));
    cache.reserveReference(1);
    CHECK(cache.contains(a) && !cache.contains(c));
    cache.reserveReference(previewByteLimit + 1);
    CHECK(!cache.contains(a));
}
