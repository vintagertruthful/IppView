#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace ippview {

struct ModelOutput {
    std::vector<std::int64_t> shape;
    std::vector<float> values;
};

// Construct, evaluate and destroy on the same MTA worker thread.
class ModelSession {
public:
    // Only accepts the two pinned, SHA-256 verified ONNX models.
    explicit ModelSession(std::span<const char> verifiedModel);
    ~ModelSession();
    ModelSession(const ModelSession&) = delete;
    ModelSession& operator=(const ModelSession&) = delete;

    // Borrows the contiguous [1, 3, height, width] input until return.
    ModelOutput evaluate(std::span<const float> data, int height, int width);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace ippview
