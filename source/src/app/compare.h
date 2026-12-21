#pragma once

#include "renderer.h"
#include "file_interaction.h"

namespace ippview::viewer {

inline constexpr UINT_PTR compareTimer = 0x43a1;

struct CompareState {
    Renderer::Bitmap bitmap;
    std::uint64_t deviceGeneration{};
    Point source;
    View reference;
    std::filesystem::path path;
    FileRevision revision;
    std::wstring name;
    bool alpha{}, managed{}, split{}, showA{}, leftActive{};
    bool linked{true}, pendingPage{};

    bool activeA() const { return split ? leftActive : showA; }
    void align(View& current, Point currentSize, Point viewport, bool fromA);
};

} // namespace ippview::viewer
