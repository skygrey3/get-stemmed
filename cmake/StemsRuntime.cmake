# Fetches the pinned stems.cpp Windows runtime (core + Vulkan backend) and unpacks it into the
# workspace, outside the repository: <workspace>/cmake_cache/stems-runtime holds the zips,
# <workspace>/tools/stems-runtime holds the DLLs that StemsCppSeparator loads.
#
# The zips are verified against the SHA-256 values published in the release's SHA256SUMS. Nothing
# here is a build-time link dependency: the DLLs are loaded at runtime with LoadLibraryExW and a
# DLL_LOAD_DIR search, so they never have to sit beside GetStemmed.vst3.

set(STEMS_CPP_VERSION "v0.1.10" CACHE STRING "stems.cpp release to use")

# Script mode (`cmake -P cmake/StemsRuntime.cmake`, used by scripts\fetch_runtime.cmd).
if(CMAKE_SCRIPT_MODE_FILE AND NOT DEFINED GET_STEMMED_WORKSPACE_DIR)
    get_filename_component(GET_STEMMED_WORKSPACE_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
endif()

set(STEMS_CPP_ZIP_BASE
    "https://github.com/betweentwomidnights/stems.cpp/releases/download/${STEMS_CPP_VERSION}")

set(STEMS_CPP_PACKAGES
    "stems-${STEMS_CPP_VERSION}-windows-x64-core.zip|c9035e11236725b55feb0eff0e276fc1a70bc1c695df35113922150b1f622071"
    "stems-${STEMS_CPP_VERSION}-windows-x64-vulkan.zip|23389d0525b042f48c8f58e59158d14d6c93fd155903bcb7caaf4843c6a25fb8"
)

set(STEMS_CPP_CACHE_DIR "${GET_STEMMED_WORKSPACE_DIR}/cmake_cache/stems-runtime" CACHE PATH
    "Cached stems.cpp release archives")
set(STEMS_CPP_RUNTIME_DIR "${GET_STEMMED_WORKSPACE_DIR}/tools/stems-runtime" CACHE PATH
    "Unpacked stems.cpp runtime (stems.dll and its ggml backends)")

# Downloads one archive if it is missing and verifies it either way.
function(_get_stemmed_stems_archive name expected_sha256)
    set(zip "${STEMS_CPP_CACHE_DIR}/${name}")

    if(EXISTS "${zip}")
        file(SHA256 "${zip}" actual_sha256)
        if(NOT actual_sha256 STREQUAL expected_sha256)
            message(FATAL_ERROR
                "Cached ${name} has the wrong hash.\n  expected ${expected_sha256}\n  actual   ${actual_sha256}\n"
                "Delete ${zip} and reconfigure to download it again.")
        endif()
    else()
        message(STATUS "Downloading ${name} (${STEMS_CPP_VERSION})")
        file(DOWNLOAD "${STEMS_CPP_ZIP_BASE}/${name}" "${zip}"
             EXPECTED_HASH "SHA256=${expected_sha256}"
             TLS_VERIFY ON
             STATUS download_status)
        list(GET download_status 0 download_code)
        list(GET download_status 1 download_message)
        if(NOT download_code EQUAL 0)
            file(REMOVE "${zip}")
            message(FATAL_ERROR "Could not download ${name}: ${download_message}")
        endif()
    endif()

    file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${STEMS_CPP_RUNTIME_DIR}")
endfunction()

function(get_stemmed_fetch_stems_runtime)
    if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(STATUS "stems.cpp runtime: no pinned package for this platform, skipping")
        return()
    endif()

    file(MAKE_DIRECTORY "${STEMS_CPP_CACHE_DIR}" "${STEMS_CPP_RUNTIME_DIR}")

    set(stamp "${STEMS_CPP_RUNTIME_DIR}/.stamp-${STEMS_CPP_VERSION}")
    if(EXISTS "${stamp}" AND EXISTS "${STEMS_CPP_RUNTIME_DIR}/stems.dll")
        return()
    endif()

    foreach(package IN LISTS STEMS_CPP_PACKAGES)
        string(REPLACE "|" ";" fields "${package}")
        list(GET fields 0 archive_name)
        list(GET fields 1 archive_sha256)
        _get_stemmed_stems_archive("${archive_name}" "${archive_sha256}")
    endforeach()

    foreach(required stems.dll stems-ggml.dll stems-ggml-base.dll stems-ggml-vulkan.dll)
        if(NOT EXISTS "${STEMS_CPP_RUNTIME_DIR}/${required}")
            message(FATAL_ERROR "stems.cpp runtime is incomplete: ${required} is missing from ${STEMS_CPP_RUNTIME_DIR}")
        endif()
    endforeach()

    file(WRITE "${stamp}" "${STEMS_CPP_VERSION}\n")
    message(STATUS "stems.cpp runtime ${STEMS_CPP_VERSION} ready in ${STEMS_CPP_RUNTIME_DIR}")
endfunction()

if(CMAKE_SCRIPT_MODE_FILE)
    get_stemmed_fetch_stems_runtime()
endif()
