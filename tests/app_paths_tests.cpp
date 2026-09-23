#include <catch2/catch_test_macros.hpp>

#include <dsp_core/AppPaths.h>

#include <cstdlib>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

namespace {

// Sets (or clears) an environment variable and restores the previous value on destruction.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        const auto previous = read(name_.c_str());
        if (!previous.empty()) {
            previous_ = previous;
            hadPrevious_ = true;
        }
        apply(value);
    }

    ~ScopedEnv() noexcept { apply(hadPrevious_ ? previous_.c_str() : nullptr); }

    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    static std::string read(const char* name) {
#if defined(_WIN32)
        char* raw = nullptr;
        std::size_t length = 0;
        std::string value;
        if (_dupenv_s(&raw, &length, name) == 0 && raw != nullptr) {
            value.assign(raw);
            std::free(raw);
        }
        return value;
#else
        const char* raw = std::getenv(name);
        return raw != nullptr ? std::string(raw) : std::string();
#endif
    }

    void apply(const char* value) const {
#if defined(_WIN32)
        _putenv_s(name_.c_str(), value != nullptr ? value : "");
#else
        if (value != nullptr) {
            setenv(name_.c_str(), value, 1);
        } else {
            unsetenv(name_.c_str());
        }
#endif
    }

    std::string name_;
    std::string previous_;
    bool hadPrevious_ = false;
};

} // namespace

TEST_CASE("resolveEnvOrDefault prefers the environment variable", "[paths]") {
    const ScopedEnv override_( "STEM_EDITOR_TEST_OVERRIDE_PATH", STEM_EDITOR_TEST_TEMP_DIR);

    const auto resolved = stem_editor::resolveEnvOrDefault("STEM_EDITOR_TEST_OVERRIDE_PATH",
                                                           "/fallback/should/not/be/used");
    CHECK(resolved == fs::path(STEM_EDITOR_TEST_TEMP_DIR));
}

TEST_CASE("resolveEnvOrDefault falls back when the variable is missing or empty", "[paths]") {
    CHECK(stem_editor::resolveEnvOrDefault("STEM_EDITOR_TEST_DEFINITELY_UNSET_VARIABLE",
                                           "/fallback/root") == fs::path("/fallback/root"));

    const ScopedEnv empty("STEM_EDITOR_TEST_EMPTY_VARIABLE", "");
    CHECK(stem_editor::resolveEnvOrDefault("STEM_EDITOR_TEST_EMPTY_VARIABLE", "/fallback/empty") ==
          fs::path("/fallback/empty"));
}

TEST_CASE("the model and temp resolvers honour the environment and create the directory",
          "[paths]") {
    const fs::path scratch = fs::path(STEM_EDITOR_TEST_TEMP_DIR) / "app_paths";

    {
        const ScopedEnv models("STEM_EDITOR_MODEL_DIR", (scratch / "models").string().c_str());
        const auto resolved = stem_editor::getModelDirectory();
        CHECK(resolved == scratch / "models");
        CHECK(fs::is_directory(resolved));
    }

    {
        const ScopedEnv temp("STEM_EDITOR_TEMP_DIR", (scratch / "exports").string().c_str());
        const auto resolved = stem_editor::getTempExportDirectory();
        CHECK(resolved == scratch / "exports");
        CHECK(fs::is_directory(resolved));
    }
}

TEST_CASE("the configured defaults live next to the repository, not on C:", "[paths]") {
    const fs::path modelDefault(STEM_EDITOR_DEFAULT_MODEL_DIR);
    const fs::path tempDefault(STEM_EDITOR_DEFAULT_TEMP_DIR);

    CHECK(modelDefault.filename() == "models");
    CHECK(tempDefault.filename() == "StemEditor");
    CHECK(modelDefault.parent_path() == tempDefault.parent_path().parent_path());
}
