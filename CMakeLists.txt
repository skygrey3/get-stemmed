cmake_minimum_required(VERSION 3.25)

project(StemEditor VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Release builds use link-time optimization (MSVC /GL + /LTCG). Debug and ASan builds skip it, so
# their edit-build-test loop stays fast.
if(CMAKE_BUILD_TYPE STREQUAL "Release")
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# The workspace root holds the build caches, models, temp exports and the VST3 staging folder. It sits
# next to the repository, so nothing lands on the Windows partition.
get_filename_component(STEM_EDITOR_WORKSPACE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

# Use /Zi instead of /ZI (Edit & Continue) on MSVC so ASan builds cleanly.
if(MSVC)
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT
        "$<$<CONFIG:Debug,RelWithDebInfo>:ProgramDatabase>"
    )
endif()

# ------------------------------------------------------------------------------
# Build Options & Workspace-Relative Paths
# ------------------------------------------------------------------------------
option(STEM_EDITOR_BUILD_PLUGIN "Build JUCE VST3/AU/Standalone targets" ON)
option(STEM_EDITOR_BUILD_TESTS  "Build headless Catch2 unit tests" ON)
option(STEM_EDITOR_BUILD_CLI    "Build the headless stem_cli tool" ON)
option(STEM_EDITOR_COPY_PLUGIN  "Copy built VST3 bundle to STEM_EDITOR_VST3_COPY_DIR" ON)
option(STEM_EDITOR_ENABLE_ASAN  "Enable AddressSanitizer (best with headless tests)" OFF)
option(STEM_EDITOR_ENABLE_MODEL_TESTS "Run the [model] inference integration tests" ON)
option(STEM_EDITOR_FETCH_STEMS_RUNTIME "Download the pinned stems.cpp runtime" ON)

set(STEM_EDITOR_VST3_COPY_DIR     "${STEM_EDITOR_WORKSPACE_DIR}/vst3_staging"     CACHE PATH "VST3 staging directory")
set(STEM_EDITOR_DEFAULT_MODEL_DIR "${STEM_EDITOR_WORKSPACE_DIR}/models"           CACHE PATH "Default model weights directory")
set(STEM_EDITOR_DEFAULT_TEMP_DIR  "${STEM_EDITOR_WORKSPACE_DIR}/temp/StemEditor"  CACHE PATH "Default temp WAV export directory")
set(STEM_EDITOR_TEST_TEMP_DIR     "${STEM_EDITOR_WORKSPACE_DIR}/temp/tests"       CACHE PATH "Scratch directory for unit tests")

if(NOT DEFINED FETCHCONTENT_BASE_DIR OR FETCHCONTENT_BASE_DIR STREQUAL "")
    set(FETCHCONTENT_BASE_DIR "${STEM_EDITOR_WORKSPACE_DIR}/cmake_cache" CACHE PATH "Shared FetchContent cache")
endif()

# ------------------------------------------------------------------------------
# Sanitizer Setup (MSVC requires removing /RTC1 and disabling /INCREMENTAL)
# ------------------------------------------------------------------------------
if(STEM_EDITOR_ENABLE_ASAN)
    if(MSVC)
        string(REGEX REPLACE "/RTC[^ ]*" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
        string(REGEX REPLACE "/RTC[^ ]*" "" CMAKE_C_FLAGS_DEBUG   "${CMAKE_C_FLAGS_DEBUG}")
        add_compile_options(/fsanitize=address)
        add_link_options(/INCREMENTAL:NO)
    else()
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

# ------------------------------------------------------------------------------
# Shared Project Interface Targets (keeps strict warnings off third-party code)
# ------------------------------------------------------------------------------
add_library(project_warnings INTERFACE)
target_compile_features(project_warnings INTERFACE cxx_std_20)
if(MSVC)
    target_compile_options(project_warnings INTERFACE /W4 /permissive- /Zc:__cplusplus)
else()
    target_compile_options(project_warnings INTERFACE -Wall -Wextra -Wpedantic)
endif()

add_library(project_config INTERFACE)
target_compile_definitions(project_config INTERFACE
    STEM_EDITOR_DEFAULT_MODEL_DIR="${STEM_EDITOR_DEFAULT_MODEL_DIR}"
    STEM_EDITOR_DEFAULT_TEMP_DIR="${STEM_EDITOR_DEFAULT_TEMP_DIR}"
    STEM_EDITOR_TEST_TEMP_DIR="${STEM_EDITOR_TEST_TEMP_DIR}"
)

# ------------------------------------------------------------------------------
# Dependencies (FetchContent — cached via FETCHCONTENT_BASE_DIR in presets)
# ------------------------------------------------------------------------------
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

if(STEM_EDITOR_BUILD_PLUGIN)
    FetchContent_Declare(
        JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        9.0.6
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(JUCE)
endif()

if(STEM_EDITOR_BUILD_TESTS)
    FetchContent_Declare(
        Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git
        GIT_TAG        v3.16.1
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(Catch2)
endif()

# ------------------------------------------------------------------------------
# Inference runtime + model catalog (workspace-side caches, nothing beside the VST3)
# ------------------------------------------------------------------------------
include(cmake/StemsRuntime.cmake)
include(cmake/StemModels.cmake)

if(STEM_EDITOR_FETCH_STEMS_RUNTIME)
    stem_editor_fetch_stems_runtime()
endif()

set(STEM_EDITOR_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${STEM_EDITOR_GENERATED_DIR}")
stem_editor_generate_model_catalog("${STEM_EDITOR_GENERATED_DIR}/model_catalog_data.inc")

# ------------------------------------------------------------------------------
# Target 1: dsp_core (Pure C++20, Zero JUCE Dependencies)
# ------------------------------------------------------------------------------
add_library(dsp_core STATIC
    src/dsp_core/src/AudioBlock.cpp
    src/dsp_core/src/AuditionTransport.cpp
    src/dsp_core/src/Crossfade.cpp
    src/dsp_core/src/MemoryBudget.cpp
    src/dsp_core/src/RegionSlicer.cpp
    src/dsp_core/src/Resampler.cpp
    src/dsp_core/src/TimelineMapping.cpp
    src/dsp_core/src/WaveformPeaks.cpp
)
target_include_directories(dsp_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/dsp_core/include
)
target_link_libraries(dsp_core
    PUBLIC  project_config
    PRIVATE project_warnings
)

# ------------------------------------------------------------------------------
# Target 2: inference (Native ML Backend Wrapper, Zero JUCE GUI Dependencies)
# ------------------------------------------------------------------------------
add_library(inference STATIC
    src/inference/src/DynamicLibrary.cpp
    src/inference/src/ModelCatalog.cpp
    src/inference/src/Sha256.cpp
    src/inference/src/StemEngine.cpp
    src/inference/src/StemExporter.cpp
    src/inference/src/StemSeparator.cpp
    src/inference/src/StemsCppSeparator.cpp
    src/inference/src/WavFile.cpp
)
if(WIN32)
    # RegGetValueW, for the installed runtime location.
    target_link_libraries(inference PRIVATE advapi32)
endif()
target_include_directories(inference
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/inference/include
    PRIVATE
        ${STEM_EDITOR_GENERATED_DIR}
)
target_compile_definitions(inference PUBLIC
    STEM_EDITOR_DEFAULT_STEMS_RUNTIME_DIR="${STEMS_CPP_RUNTIME_DIR}"
)
target_link_libraries(inference
    PUBLIC  dsp_core
    PRIVATE project_warnings
)

# ------------------------------------------------------------------------------
# Target 2b: stem_cli (headless regional separation, the same path the plugin drives)
# ------------------------------------------------------------------------------
if(STEM_EDITOR_BUILD_CLI)
    add_executable(stem_cli tools/stem_cli/main.cpp)
    target_link_libraries(stem_cli
        PRIVATE inference dsp_core project_warnings
    )
endif()

# ------------------------------------------------------------------------------
# Target 3: StemEditor (JUCE VST3 / AU / Standalone Plugin)
# ------------------------------------------------------------------------------
if(STEM_EDITOR_BUILD_PLUGIN)
    set(STEM_EDITOR_FORMATS VST3 Standalone)
    if(APPLE)
        list(APPEND STEM_EDITOR_FORMATS AU)
    endif()

    juce_add_plugin(StemEditor
        COMPANY_NAME                "StemEditorDev"
        IS_SYNTH                    FALSE
        NEEDS_MIDI_INPUT            FALSE
        NEEDS_MIDI_OUTPUT           FALSE
        IS_MIDI_EFFECT              FALSE
        EDITOR_WANTS_KEYBOARD_FOCUS TRUE
        COPY_PLUGIN_AFTER_BUILD     ${STEM_EDITOR_COPY_PLUGIN}
        VST3_COPY_DIR               "${STEM_EDITOR_VST3_COPY_DIR}"
        VST3_CATEGORIES             Fx
        PLUGIN_MANUFACTURER_CODE    StEd
        PLUGIN_CODE                 Stm1
        FORMATS                     ${STEM_EDITOR_FORMATS}
        PRODUCT_NAME                "StemEditor"
    )

    target_sources(StemEditor PRIVATE
        src/plugin/PluginProcessor.cpp
        src/plugin/PluginEditor.cpp
        src/plugin/StemWorkerThread.cpp
        src/plugin/WaveformView.cpp
    )

    target_compile_definitions(StemEditor PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_USE_MP3AUDIOFORMAT=1
        JUCE_VST3_CAN_REPLACE_VST2=0
    )

    if(MSVC)
        target_compile_options(StemEditor PRIVATE /bigobj)
        # Incremental linking is what leaves a ~100 MB .ilk in the artefacts folder, and JUCE
        # copies the whole bundle into the staging directory on every build. The format targets
        # (StemEditor_VST3, StemEditor_Standalone) are the ones that actually link the DLL, so they
        # need the flag too.
        foreach(stem_target StemEditor StemEditor_VST3 StemEditor_Standalone StemEditor_SharedCode)
            if(TARGET ${stem_target})
                target_link_options(${stem_target} PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
            endif()
        endforeach()
    endif()

    target_link_libraries(StemEditor
        PRIVATE
            inference
            dsp_core
            project_warnings
            juce::juce_audio_utils
            juce::juce_dsp
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags
    )
endif()

# ------------------------------------------------------------------------------
# Target 4: Headless Catch2 Unit Tests
# ------------------------------------------------------------------------------
if(STEM_EDITOR_BUILD_TESTS)
    include(CTest)
    include(Catch)

    add_executable(stem_editor_tests
        tests/app_paths_tests.cpp
        tests/audition_transport_tests.cpp
        tests/crossfade_tests.cpp
        tests/memory_budget_tests.cpp
        tests/model_tests.cpp
        tests/pipeline_tests.cpp
        tests/region_slicer_tests.cpp
        tests/resampler_tests.cpp
        tests/RtAllocationProbe.cpp
        tests/snapshot_exchange_tests.cpp
        tests/spsc_queue_tests.cpp
        tests/stem_engine_tests.cpp
        tests/wav_format_tests.cpp
        tests/waveform_tests.cpp
    )
    target_link_libraries(stem_editor_tests PRIVATE
        dsp_core
        inference
        project_warnings
        Catch2::Catch2WithMain
    )
    target_compile_definitions(stem_editor_tests PRIVATE
        STEM_EDITOR_ENABLE_MODEL_TESTS=$<BOOL:${STEM_EDITOR_ENABLE_MODEL_TESTS}>
    )

    # PRE_TEST: the test binary (and its ASan runtime) only runs under ctest, not during the build.
    catch_discover_tests(stem_editor_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 900)

    # FLAC/Ogg writing and MP3 reading only exist inside JUCE, so this suite is built alongside the
    # plugin instead of in the JUCE-free ASan tree. It reads every export format back through JUCE's
    # own readers, which is what the dr_wav-only tests could not do.
    if(STEM_EDITOR_BUILD_PLUGIN)
        juce_add_console_app(stem_editor_format_tests PRODUCT_NAME "stem_editor_format_tests")
        target_sources(stem_editor_format_tests PRIVATE
            tests/juce_format_tests.cpp
        )
        target_include_directories(stem_editor_format_tests PRIVATE src/plugin)
        target_compile_definitions(stem_editor_format_tests PRIVATE
            JUCE_USE_MP3AUDIOFORMAT=1
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            STEM_EDITOR_TEST_MP3_DEFAULT="${STEM_EDITOR_TEST_TEMP_DIR}/fixtures/tone-3s.mp3"
        )
        target_link_libraries(stem_editor_format_tests
            PRIVATE
                inference
                dsp_core
                project_warnings
                juce::juce_audio_formats
                juce::juce_audio_basics
                juce::juce_core
                Catch2::Catch2WithMain
            PUBLIC
                juce::juce_recommended_config_flags
                juce::juce_recommended_warning_flags
        )
        catch_discover_tests(stem_editor_format_tests DISCOVERY_MODE PRE_TEST
                             PROPERTIES TIMEOUT 300)
    endif()
endif()
