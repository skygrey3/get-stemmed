# The pinned model catalog. It is the single source of truth for the C++ ModelCatalog, which gets a
# generated model_catalog_data.inc, and for the downloader (`cmake -P cmake/StemModels.cmake`).
#
# Fields use the pipe character as the separator. A comma is safe inside a field, a pipe is not:
#   id | file name | SHA-256 | download URL | stem names, comma separated | licence | upstream repo
#      | context pad, seconds
#
# The context pad is the minimum audio that stays around a regional selection before inference. The
# value is per model. The HTDemucs mask depends on longer structure than the Mel-Band RoFormer mask.
# See the [model] pad sweep in tests/model_tests.cpp. The hashes match the SHA256SUMS file of each
# Hugging Face repository.

set(STEM_EDITOR_MODEL_ENTRIES
    "htdemucs|htdemucs-42M-v1.0-F16.gguf|0531c009533f69d292f71263815d447ce23224062fbf6335db19d3577efb87c7|https://huggingface.co/thepatch/htdemucs-GGUF/resolve/main/htdemucs-42M-v1.0-F16.gguf|drums,bass,other,vocals|MIT|thepatch/htdemucs-GGUF|2.0"
    "mel_band_roformer_kim|mel_band_roformer_kim-0.2B-v1.0-F16.gguf|096e097b66367654c9b909979a55cf873a7a4d784f4599d4754ff420492ee139|https://huggingface.co/thepatch/mel-band-roformer-kim-GGUF/resolve/main/mel_band_roformer_kim-0.2B-v1.0-F16.gguf|vocals,instrumental|MIT|thepatch/mel-band-roformer-kim-GGUF|1.0"
)

# Writes the initializer list consumed by src/inference/src/ModelCatalog.cpp.
function(stem_editor_generate_model_catalog output_file)
    set(content "// Generated from cmake/StemModels.cmake. Do not edit.\n")
    foreach(entry IN LISTS STEM_EDITOR_MODEL_ENTRIES)
        string(REPLACE "|" ";" fields "${entry}")
        list(LENGTH fields field_count)
        if(NOT field_count EQUAL 8)
            message(FATAL_ERROR "Malformed model entry (${field_count} fields): ${entry}")
        endif()

        list(GET fields 0 model_id)
        list(GET fields 1 model_file)
        list(GET fields 2 model_sha256)
        list(GET fields 3 model_url)
        list(GET fields 4 model_stems)
        list(GET fields 5 model_license)
        list(GET fields 6 model_repo)
        list(GET fields 7 model_pad)

        string(APPEND content
            "MODEL_ENTRY(\"${model_id}\", \"${model_file}\", \"${model_sha256}\", \"${model_url}\", \"${model_stems}\", \"${model_license}\", \"${model_repo}\", ${model_pad})\n")
    endforeach()

    file(WRITE "${output_file}" "${content}")
endfunction()

# Script mode: cmake -DSTEM_EDITOR_MODELS_DIR=<dir> -P cmake/StemModels.cmake
if(CMAKE_SCRIPT_MODE_FILE)
    if(NOT DEFINED STEM_EDITOR_MODELS_DIR)
        message(FATAL_ERROR "Set -DSTEM_EDITOR_MODELS_DIR=<directory> when running this script with -P")
    endif()

    file(MAKE_DIRECTORY "${STEM_EDITOR_MODELS_DIR}")

    foreach(entry IN LISTS STEM_EDITOR_MODEL_ENTRIES)
        string(REPLACE "|" ";" fields "${entry}")
        list(GET fields 0 model_id)
        list(GET fields 1 model_file)
        list(GET fields 2 model_sha256)
        list(GET fields 3 model_url)

        set(target "${STEM_EDITOR_MODELS_DIR}/${model_file}")
        if(EXISTS "${target}")
            file(SHA256 "${target}" actual_sha256)
            if(actual_sha256 STREQUAL model_sha256)
                message(STATUS "${model_id}: up to date (${model_file})")
                continue()
            endif()
            message(STATUS "${model_id}: hash mismatch, downloading again")
            file(REMOVE "${target}")
        endif()

        message(STATUS "${model_id}: downloading ${model_file}")
        file(DOWNLOAD "${model_url}" "${target}.part"
             EXPECTED_HASH "SHA256=${model_sha256}"
             TLS_VERIFY ON
             STATUS download_status)
        list(GET download_status 0 download_code)
        list(GET download_status 1 download_message)
        if(NOT download_code EQUAL 0)
            file(REMOVE "${target}.part")
            message(FATAL_ERROR "${model_id}: download failed: ${download_message}")
        endif()

        file(RENAME "${target}.part" "${target}")
        message(STATUS "${model_id}: ready (${target})")
    endforeach()
endif()
