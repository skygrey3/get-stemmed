#include <inference/StemsCppSeparator.h>

#include <dsp_core/AppPaths.h>

#include <inference/DynamicLibrary.h>
#include <inference/ModelCatalog.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>

#include "../third_party/libstems_v1.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace stem_editor {
namespace {

#if defined(_WIN32)
constexpr const char* kLibraryName = "stems.dll";
constexpr const wchar_t* kRuntimeRegistryKey = L"Software\\StemEditorDev\\StemEditor";
constexpr const wchar_t* kRuntimeRegistryValue = L"RuntimeDir";
#elif defined(__APPLE__)
constexpr const char* kLibraryName = "libstems.dylib";
#else
constexpr const char* kLibraryName = "libstems.so";
#endif

std::string toUtf8(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::string messageOf(const stems_error_v1& error) {
    if (error.size >= STEMS_ERROR_V1_MIN_SIZE && error.message[0] != '\0') {
        return std::string(error.message);
    }
    return "status " + std::to_string(static_cast<int>(error.code));
}

// Where an installer would register the runtime once it lives outside the dev workspace. The value
// is only a hint: it is ignored when the DLL is not there, because a stale key must not break a
// working dev tree.
std::filesystem::path installedRuntimeDirectory() {
#if defined(_WIN32)
    std::wstring buffer(1024, L'\0');
    DWORD size = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    const auto status = RegGetValueW(HKEY_CURRENT_USER, kRuntimeRegistryKey, kRuntimeRegistryValue,
                                     RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buffer.data(),
                                     &size);
    if (status == ERROR_SUCCESS && size > sizeof(wchar_t)) {
        buffer.resize(size / sizeof(wchar_t));
        while (!buffer.empty() && buffer.back() == L'\0') {
            buffer.pop_back();
        }
        if (!buffer.empty()) {
            std::error_code ec;
            const std::filesystem::path path(buffer);
            if (std::filesystem::exists(path / kLibraryName, ec)) {
                return path;
            }
        }
    }
#endif
    return {};
}

std::filesystem::path compileTimeRuntimeDirectory() {
#if defined(STEM_EDITOR_DEFAULT_STEMS_RUNTIME_DIR)
    return std::filesystem::path(STEM_EDITOR_DEFAULT_STEMS_RUNTIME_DIR);
#else
    return {};
#endif
}

} // namespace

std::filesystem::path defaultStemsRuntimeDirectory() {
    return resolveStemsRuntimeDirectory();
}

std::filesystem::path resolveStemsRuntimeDirectory(std::string* error) {
    // 1. Explicit override (scripts, tests, a portable install).
    const auto fromEnv =
        resolveEnvOrDefault("STEM_EDITOR_STEMS_RUNTIME_DIR", "");
    std::error_code ec;
    if (!fromEnv.empty() && std::filesystem::exists(fromEnv / kLibraryName, ec)) {
        return fromEnv;
    }
    if (!fromEnv.empty()) {
        // A set-but-empty override must not silently fall through to another runtime: the user asked
        // for that directory. Fall through only because the DLL is missing, and say so.
        if (error != nullptr) {
            *error = "STEM_EDITOR_STEMS_RUNTIME_DIR=" + fromEnv.string() +
                     " does not contain " + kLibraryName;
        }
        return fromEnv;
    }

    // 2. An installed runtime that an installer wrote. It can sit on any drive, and never beside
    //    the .vst3.
    const auto installed = installedRuntimeDirectory();
    if (!installed.empty()) {
        return installed;
    }

    // 3. The dev workspace default from CMake.
    const auto compileTime = compileTimeRuntimeDirectory();
    if (error != nullptr && (compileTime.empty() || !std::filesystem::exists(compileTime / kLibraryName, ec))) {
        *error = "no stems runtime found (run: scripts\\fetch_runtime.cmd, or set "
                 "STEM_EDITOR_STEMS_RUNTIME_DIR)";
    }
    return compileTime;
}

struct StemsCppSeparator::Impl {
    std::filesystem::path modelPath;
    std::string modelPathUtf8;
    StemsDevice device = StemsDevice::Auto;

    DynamicLibrary library;
    const stems_api_v1* api = nullptr;
    stems_context* context = nullptr;

    std::string reportedName = "stems";
    std::string backend = "none";
    std::vector<std::string> names;
    std::int64_t segment = 0;
    std::string lastError;

    // Valid only while separate() runs: the runtime calls back between segments on this thread.
    const ProgressCallback* progress = nullptr;
    const CancelCallback* cancel = nullptr;
    bool cancelRequested = false;

    std::vector<float> planar;

    static void STEMS_CALL onProgressTrampoline(void* user, const stems_progress_v1* p) {
        auto* self = static_cast<Impl*>(user);
        if (self == nullptr || self->progress == nullptr || !(*self->progress)) {
            return;
        }
        if (p != nullptr && p->size >= STEMS_PROGRESS_V1_MIN_SIZE) {
            (*self->progress)(p->fraction);
        }
    }

    static int32_t STEMS_CALL onCancelTrampoline(void* user) {
        auto* self = static_cast<Impl*>(user);
        if (self == nullptr || self->cancel == nullptr || !(*self->cancel)) {
            return 0;
        }
        if ((*self->cancel)()) {
            self->cancelRequested = true;
            return 1;
        }
        return 0;
    }

    void unload() noexcept {
        if (api != nullptr && context != nullptr) {
            api->context_destroy(context);
        }
        context = nullptr;
        api = nullptr;
        library.close();
        names.clear();
        backend = "none";
        segment = 0;
        planar.clear();
        planar.shrink_to_fit();
    }
};

StemsCppSeparator::StemsCppSeparator(std::filesystem::path modelPath, StemsDevice device)
    : impl_(std::make_unique<Impl>()) {
    impl_->modelPath = std::move(modelPath);
    impl_->device = device;
}

StemsCppSeparator::~StemsCppSeparator() {
    impl_->unload();
}

bool StemsCppSeparator::load(std::string& error) {
    error.clear();
    impl_->unload();

    std::string resolveError;
    const auto runtimeDir = resolveStemsRuntimeDirectory(&resolveError);
    const auto libraryPath = runtimeDir / kLibraryName;

    if (runtimeDir.empty()) {
        error = resolveError.empty() ? "no stems runtime directory configured" : resolveError;
        impl_->lastError = error;
        return false;
    }

    if (!impl_->library.open(libraryPath, error)) {
        error = "stems runtime: " + error +
                " (run: scripts\\fetch_runtime.cmd, or set STEM_EDITOR_STEMS_RUNTIME_DIR)";
        impl_->lastError = error;
        return false;
    }

    using GetApiFn = const stems_api_v1*(STEMS_CALL*)(uint32_t);
    const auto getApi = reinterpret_cast<GetApiFn>(impl_->library.symbol("stems_get_api"));
    if (getApi == nullptr) {
        error = libraryPath.filename().string() + " does not export stems_get_api";
        impl_->lastError = error;
        impl_->unload();
        return false;
    }

    const auto* api = getApi(STEMS_ABI_VERSION_1);
    if (api == nullptr || api->size < STEMS_API_V1_MIN_SIZE || api->abi_version != STEMS_ABI_VERSION_1) {
        error = libraryPath.filename().string() + " does not provide the stems C ABI v1";
        impl_->lastError = error;
        impl_->unload();
        return false;
    }
    impl_->api = api;

    std::error_code ec;
    if (!std::filesystem::exists(impl_->modelPath, ec)) {
        error = "model file missing: " + impl_->modelPath.string();
        impl_->lastError = error;
        impl_->unload();
        return false;
    }

    impl_->modelPathUtf8 = toUtf8(impl_->modelPath);

    stems_context_config_v1 config{};
    config.size = sizeof(config);
    api->context_config_init(&config);
    config.model_path = impl_->modelPathUtf8.c_str();
    config.device = impl_->device == StemsDevice::Cpu ? "cpu" : nullptr;
    config.cpu_threads = 0; // one per physical core

    stems_error_v1 stemsError{};
    stemsError.size = sizeof(stemsError);
    api->error_init(&stemsError);

    stems_context* context = nullptr;
    if (api->context_create(&config, &context, &stemsError) != STEMS_STATUS_OK_V1) {
        error = "could not open " + impl_->modelPath.filename().string() + ": " + messageOf(stemsError);
        impl_->lastError = error;
        impl_->unload();
        return false;
    }
    impl_->context = context;

    stems_model_info_v1 info{};
    info.size = sizeof(info);
    api->model_info_init(&info);
    if (api->model_info(context, &info, &stemsError) != STEMS_STATUS_OK_V1) {
        error = "could not read model info: " + messageOf(stemsError);
        impl_->lastError = error;
        impl_->unload();
        return false;
    }

    impl_->reportedName = info.name != nullptr ? info.name : "stems";
    impl_->backend = info.backend != nullptr ? info.backend : "unknown";
    impl_->segment = static_cast<std::int64_t>(info.segment_samples);
    impl_->names.clear();
    for (uint32_t i = 0; i < info.n_sources && i < STEMS_MAX_SOURCES_V1; ++i) {
        impl_->names.emplace_back(info.source_names[i] != nullptr ? info.source_names[i]
                                                                 : "stem " + std::to_string(i));
    }

    if (impl_->names.empty()) {
        error = "model reported no stems";
        impl_->lastError = error;
        impl_->unload();
        return false;
    }

    return true;
}

void StemsCppSeparator::unload() noexcept {
    impl_->unload();
}

bool StemsCppSeparator::isLoaded() const noexcept {
    return impl_->context != nullptr;
}

std::string StemsCppSeparator::modelName() const {
    return impl_->reportedName;
}

std::size_t StemsCppSeparator::stemCount() const noexcept {
    return impl_->names.size();
}

const char* StemsCppSeparator::stemName(std::size_t index) const {
    return index < impl_->names.size() ? impl_->names[index].c_str() : nullptr;
}

std::string StemsCppSeparator::backendName() const {
    return impl_->backend;
}

bool StemsCppSeparator::isGpuBackend() const noexcept {
    return !impl_->backend.empty() && impl_->backend != "CPU";
}

std::int64_t StemsCppSeparator::segmentSamples() const noexcept {
    return impl_->segment;
}

const std::string& StemsCppSeparator::lastError() const noexcept {
    return impl_->lastError;
}

bool StemsCppSeparator::separate(const SeparationRequest& request, StemResult& result,
                                 const ProgressCallback& onProgress,
                                 const CancelCallback& shouldCancel) {
    result = {};
    impl_->lastError.clear();

    if (impl_->api == nullptr || impl_->context == nullptr) {
        impl_->lastError = "runtime not loaded";
        return false;
    }

    if (!request.input.isValid() || request.input.numSamples <= 0) {
        impl_->lastError = "invalid input audio";
        return false;
    }

    const auto channels = request.input.numChannels;
    const auto samples = request.input.numSamples;

    // The C ABI wants one contiguous planar block: samples[channel * n_samples + sample].
    const auto total = static_cast<std::size_t>(channels) * static_cast<std::size_t>(samples);
    impl_->planar.assign(total, 0.0f);
    for (int c = 0; c < channels; ++c) {
        std::memcpy(impl_->planar.data() + static_cast<std::size_t>(c) * static_cast<std::size_t>(samples),
                    request.input.channels[c], static_cast<std::size_t>(samples) * sizeof(float));
    }

    impl_->progress = &onProgress;
    impl_->cancel = &shouldCancel;
    impl_->cancelRequested = false;

    auto* api = impl_->api;

    stems_request_v1 stemsRequest{};
    stemsRequest.size = sizeof(stemsRequest);
    api->request_init(&stemsRequest);
    stemsRequest.input.size = sizeof(stemsRequest.input);
    api->audio_view_init(&stemsRequest.input);
    stemsRequest.input.samples = impl_->planar.data();
    stemsRequest.input.n_samples = static_cast<uint64_t>(samples);
    stemsRequest.input.n_channels = static_cast<uint32_t>(channels);
    stemsRequest.input.sample_rate = static_cast<uint32_t>(request.input.sampleRate);
    stemsRequest.input.layout = STEMS_AUDIO_PLANAR_V1;
    stemsRequest.shifts = request.shifts;
    stemsRequest.overlap = request.overlap;
    stemsRequest.seed = request.seed;
    stemsRequest.on_progress = &Impl::onProgressTrampoline;
    stemsRequest.should_cancel = &Impl::onCancelTrampoline;
    stemsRequest.callback_user = impl_.get();

    stems_result_v1 stemsResult{};
    stemsResult.size = sizeof(stemsResult);
    api->result_init(&stemsResult);

    stems_error_v1 stemsError{};
    stemsError.size = sizeof(stemsError);
    api->error_init(&stemsError);

    const auto status = api->separate(impl_->context, &stemsRequest, &stemsResult, &stemsError);

    impl_->progress = nullptr;
    impl_->cancel = nullptr;

    if (status != STEMS_STATUS_OK_V1) {
        if (status == STEMS_STATUS_CANCELLED_V1) {
            impl_->lastError = "cancelled";
        } else {
            impl_->lastError = messageOf(stemsError);
        }
        api->result_free(&stemsResult);
        return false;
    }

    const bool shapeIsValid = stemsResult.n_sources > 0 &&
                              static_cast<int>(stemsResult.n_channels) == channels &&
                              static_cast<std::int64_t>(stemsResult.n_samples) == samples &&
                              static_cast<double>(stemsResult.sample_rate) == request.input.sampleRate &&
                              stemsResult.samples != nullptr;

    if (!shapeIsValid) {
        impl_->lastError = "runtime returned audio that does not match the request";
        api->result_free(&stemsResult);
        return false;
    }

    result.names.assign(impl_->names.begin(),
                        impl_->names.begin() + std::min<std::size_t>(impl_->names.size(),
                                                                    stemsResult.n_sources));
    result.stems.clear();
    result.stems.reserve(stemsResult.n_sources);

    const auto stemChannels = static_cast<int>(stemsResult.n_channels);
    for (uint32_t source = 0; source < stemsResult.n_sources; ++source) {
        AudioBuffer stem(stemChannels, samples, request.input.sampleRate);
        for (int c = 0; c < stemChannels; ++c) {
            const auto* from = stemsResult.samples +
                               (static_cast<std::size_t>(source) * static_cast<std::size_t>(stemChannels) +
                                static_cast<std::size_t>(c)) *
                                   static_cast<std::size_t>(samples);
            std::memcpy(stem.channelData(c), from, static_cast<std::size_t>(samples) * sizeof(float));
        }
        result.stems.push_back(std::move(stem));
    }

    api->result_free(&stemsResult);
    return true;
}

bool StemsCppSeparator::warmUp(std::string& error, const CancelCallback& shouldCancel) {
    error.clear();

    if (impl_->context == nullptr) {
        error = "runtime not loaded";
        return false;
    }

    // One model segment of very quiet deterministic noise: it exercises the same shapes the first
    // real job will use (including the Vulkan pipeline build) without making a sound.
    const auto segment = impl_->segment > 0 ? impl_->segment
                                            : static_cast<std::int64_t>(44100.0 * 7.8);
    if (segment <= 0) {
        error = "runtime reported no segment size";
        return false;
    }

    AudioBuffer noise(2, segment, 44100.0);
    std::uint32_t state = 0x5EED1234u;
    for (int c = 0; c < noise.numChannels(); ++c) {
        float* data = noise.channelData(c);
        for (std::int64_t i = 0; i < segment; ++i) {
            state = state * 1664525u + 1013904223u;
            const auto unit = static_cast<float>((state >> 9) & 0x7FFFu) / 32768.0f;
            data[i] = (unit * 2.0f - 1.0f) * 1.0e-3f;
        }
    }

    SeparationRequest request;
    request.input = noise.view();
    request.shifts = 0;
    request.overlap = -1.0f;
    request.seed = 0x5EEDu;

    StemResult result;
    if (!separate(request, result, {}, shouldCancel)) {
        error = impl_->lastError.empty() ? "warm-up separation failed" : impl_->lastError;
        return false;
    }
    return true;
}

std::unique_ptr<StemsCppSeparator> openModel(const std::string& modelId, StemsDevice device,
                                             std::string& error) {
    error.clear();

    const auto* entry = findModel(modelId);
    if (entry == nullptr) {
        error = "unknown model '" + modelId + "'; pinned models: " + modelIdList();
        return nullptr;
    }

    if (!isModelAvailable(*entry, error)) {
        error = entry->id + ": " + error +
                "\n  run: scripts\\fetch_models.cmd   (downloads the pinned models into the model directory)";
        return nullptr;
    }

    auto separator = std::make_unique<StemsCppSeparator>(modelPath(*entry), device);
    if (!separator->load(error)) {
        return nullptr;
    }
    return separator;
}

} // namespace stem_editor
