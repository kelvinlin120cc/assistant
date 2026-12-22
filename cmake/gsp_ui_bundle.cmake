# Pack several authored scenes into the single deployable GSP bundle stored in
# the ui_apps partition. This follows the workspace's single-scene helper but
# keeps the assistant's explicit scene order and adds the UI resource image to
# the System Update bundle.
include_guard(GLOBAL)

set(_mosaico_gsp_tools "${MOSAICO_UTILS_ROOT}/mosaico-tools/tools")

function(mosaico_gsp_add_ui_bundle_scenes component)
    if(NOT ARGN)
        message(FATAL_ERROR "At least one GSP scene is required")
    endif()

    set(gsp_bundle_symbol bundle)
    gsp_add_bundle(${component}
        SCENES ${ARGN}
        PIXEL_FORMAT rgb565
        DEPLOYABLE
        SYMBOL ${gsp_bundle_symbol})

    # The deployable bytes are packed into ui_apps rather than embedded in the
    # application binary, so keep the compiler-generated assembly out of the
    # application build.
    set(gsp_bundle_dir "${CMAKE_CURRENT_BINARY_DIR}/gsp_gen_${gsp_bundle_symbol}")
    set(gsp_bundle_path "${gsp_bundle_dir}/${gsp_bundle_symbol}.gspb")
    set(gsp_embed_source "${gsp_bundle_dir}/${gsp_bundle_symbol}_embed.S")
    if(CMAKE_HOST_WIN32)
        idf_build_get_property(build_python PYTHON)
        set(depfile_normalizer
            "${_mosaico_gsp_tools}/normalize_gsp_depfile.py")
        if(EXISTS "${gsp_bundle_dir}/${gsp_bundle_symbol}.d")
            execute_process(COMMAND "${build_python}" "${depfile_normalizer}"
                "${gsp_bundle_dir}/${gsp_bundle_symbol}.d"
                --repair-ninja-cache "${CMAKE_BINARY_DIR}"
                RESULT_VARIABLE depfile_result)
            if(NOT depfile_result EQUAL 0)
                message(FATAL_ERROR "Could not repair Windows GSP dependency paths")
            endif()
        endif()
        add_custom_command(OUTPUT "${gsp_bundle_path}" APPEND
            COMMAND "${build_python}" "${depfile_normalizer}"
                "${gsp_bundle_dir}/${gsp_bundle_symbol}.d"
            DEPENDS "${depfile_normalizer}"
            VERBATIM)
    endif()
    if(NOT EXISTS "${gsp_embed_source}")
        message(FATAL_ERROR
            "ESP-GSP did not generate the expected embed source: "
            "${gsp_embed_source}")
    endif()
    set_source_files_properties("${gsp_embed_source}"
        PROPERTIES HEADER_FILE_ONLY TRUE)

    partition_table_get_partition_info(ui_apps_size
        "--partition-name ui_apps" "size")
    if(NOT ui_apps_size)
        message(FATAL_ERROR "The ui_apps partition is missing from partitions.csv")
    endif()

    idf_build_get_property(build_python PYTHON)
    set(ui_apps_image "${CMAKE_BINARY_DIR}/ui_apps.bin")
    set(ui_apps_packer "${_mosaico_gsp_tools}/pack_gsp_partition.py")
    add_custom_command(
        OUTPUT "${ui_apps_image}"
        COMMAND "${build_python}" "${ui_apps_packer}"
            --bundle "${gsp_bundle_path}"
            --output "${ui_apps_image}"
            --max-size "${ui_apps_size}"
        DEPENDS "${gsp_bundle_path}" "${ui_apps_packer}"
        COMMENT "Packing deployable GSPB into ui_apps.bin"
        VERBATIM)
    add_custom_target(gsp-ui-apps-image ALL DEPENDS "${ui_apps_image}")

    set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_UI_APPS_IMAGE
        "${ui_apps_image}")
    set_property(GLOBAL PROPERTY MOSAICO_SYSTEM_UPDATE_UI_APPS_TARGET
        gsp-ui-apps-image)
endfunction()
