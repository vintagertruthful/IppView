#include "model_session.h"

#include <stdexcept>
#include <windows.h>
#include <combaseapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.AI.MachineLearning.h>

namespace ippview {
namespace {
namespace ml = winrt::Windows::AI::MachineLearning;

// Bound each caller-visible tensor to 256 MiB, within WinRT's 32-bit array length.
constexpr std::size_t maxElements = 256u * 1024 * 1024 / sizeof(float);

struct Apartment {
    Apartment() { winrt::init_apartment(); }
    ~Apartment() { winrt::uninit_apartment(); }
};

// Keep cached WinRT factories alive between short-lived worker apartments.
struct MtaLifetime {
    CO_MTA_USAGE_COOKIE cookie{};
    MtaLifetime() { winrt::check_hresult(CoIncrementMTAUsage(&cookie)); }
    ~MtaLifetime() { CoDecrementMTAUsage(cookie); }
};

ml::LearningModel loadModel(std::span<const char> bytes) {
    using namespace winrt::Windows::Storage::Streams;
    using winrt::Windows::Foundation::Metadata::ApiInformation;
    if (!ApiInformation::IsTypePresent(L"Windows.AI.MachineLearning.LearningModel"))
        throw std::runtime_error("Windows ML unavailable");
    static const MtaLifetime lifetime;

    // Both pinned opset-14 graphs serialize only IR 9 fields. WinML rejects
    // the exporter's IR 10 version tag, so change only this in-memory varint.
    if (bytes.size() < 3 || bytes.size() > 32u * 1024 * 1024 || bytes[0] != 8 || bytes[1] != 10)
        throw std::invalid_argument("Unexpected model header");
    InMemoryRandomAccessStream stream;
    DataWriter writer(stream);
    writer.WriteBytes({8, 9});
    const auto data = reinterpret_cast<const std::uint8_t*>(bytes.data());
    writer.WriteBytes({data + 2, data + bytes.size()});
    if (writer.StoreAsync().get() != bytes.size()) throw std::runtime_error("Incomplete model stream");
    writer.DetachStream();
    stream.Seek(0);
    return ml::LearningModel::LoadFromStream(RandomAccessStreamReference::CreateFromStream(stream));
}

template<class T>
std::vector<T> copyTensorData(const winrt::Windows::Foundation::Collections::IVectorView<T>& view,
                              std::size_t limit) {
    const auto count = view.Size();
    if (count == 0 || count > limit) throw std::length_error("Invalid model tensor size");
    std::vector<T> result(count);
    if (view.GetMany(0, result) != count) throw std::runtime_error("Incomplete model tensor");
    return result;
}
} // namespace

struct ModelSession::State {
    Apartment apartment;
    ml::LearningModelSession session{nullptr};
    winrt::hstring input;
    winrt::hstring output;

    explicit State(std::span<const char> bytes) {
        const auto model = loadModel(bytes);
        const auto inputs = model.InputFeatures();
        const auto outputs = model.OutputFeatures();
        if (inputs.Size() != 1 || outputs.Size() != 1)
            throw std::runtime_error("Expected one model input and one output");
        input = inputs.GetAt(0).Name();
        output = outputs.GetAt(0).Name();
        session = ml::LearningModelSession(model, ml::LearningModelDevice(ml::LearningModelDeviceKind::Cpu));
    }
};

ModelSession::ModelSession(std::span<const char> verifiedModel)
    : state_(std::make_unique<State>(verifiedModel)) {}
ModelSession::~ModelSession() = default;

ModelOutput ModelSession::evaluate(std::span<const float> data, int height, int width) {
    if (height <= 0 || width <= 0 || data.size() > maxElements ||
        data.size() != std::size_t{3} * height * width)
        throw std::invalid_argument("Invalid model input dimensions");

    ml::LearningModelBinding binding(state_->session);
    binding.Bind(state_->input, ml::TensorFloat::CreateFromArray({1, 3, height, width}, data));
    const auto result = state_->session.Evaluate(binding, L"");
    if (!result.Succeeded()) throw winrt::hresult_error(result.ErrorStatus());
    const auto tensor = result.Outputs().Lookup(state_->output).as<ml::TensorFloat>();
    return {copyTensorData(tensor.Shape(), 32), copyTensorData(tensor.GetAsVectorView(), maxElements)};
}

} // namespace ippview
