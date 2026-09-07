cmake_minimum_required(VERSION 3.25)

project(StemEditor VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The workspace root (D:/dev/VST_PROJECT by default) holds the build caches, models, temp exports
# and the VST3 staging folder next to the repository, so nothing lands on the Windows partition.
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
option(STEM_EDITOR_COPY_PLUGIN  "Copy built VST3 bundle to STEM_EDITOR_VST3_COPY_DIR" ON)
option(STEM_EDITOR_ENABLE_ASAN  "Enable AddressSanitizer (best with headless tests)" OFF)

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
# Target 1: dsp_core (Pure C++20, Zero JUCE Dependencies)
# ------------------------------------------------------------------------------
add_library(dsp_core STATIC
    src/dsp_core/src/AudioBlock.cpp
    src/dsp_core/src/Crossfade.cpp
    src/dsp_core/src/RegionSlicer.cpp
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
    src/inference/src/StemSeparator.cpp
)
target_include_directories(inference PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/inference/include
)
target_link_libraries(inference
    PUBLIC  dsp_core
    PRIVATE project_warnings
)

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
    )

    target_compile_definitions(StemEditor PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
    )

    if(MSVC)
        target_compile_options(StemEditor PRIVATE /bigobj)
        # Incremental linking is what leaves a ~100 MB .ilk in the artefacts folder, and JUCE
        # copies the whole bundle into the staging directory on every build.
        target_link_options(StemEditor PRIVATE "$<$<CONFIG:Debug>:/INCREMENTAL:NO>")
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
        tests/crossfade_tests.cpp
        tests/pipeline_tests.cpp
        tests/region_slicer_tests.cpp
    )
    target_link_libraries(stem_editor_tests PRIVATE
        dsp_core
        inference
        project_warnings
        Catch2::Catch2WithMain
    )

    # PRE_TEST: the test binary (and its ASan runtime) only runs under ctest, not during the build.
    catch_discover_tests(stem_editor_tests DISCOVERY_MODE PRE_TEST)
endif()
