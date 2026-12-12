# The scene is compiled and packed by the application's bundle owner
# (app_status_ui), because the ui_apps partition holds exactly one GSPB. This
# component therefore registers no bundle of its own; the owner's SCENES list
# references ui/wifi_select.json and its gspc run produces the headers used here.
#
# The owner name arrives through a CACHE variable (main/CMakeLists.txt sets it)
# so it also resolves during requirement extraction, where ordinary component
# variables are unavailable.
set(mosaico_ui_bundle_owner "app_status_ui")
if(MOSAICO_UI_BUNDLE_OWNER)
    set(mosaico_ui_bundle_owner "${MOSAICO_UI_BUNDLE_OWNER}")
endif()

idf_component_register(SRCS "app_wifi_ui.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-gsp app_wifi_prov log freertos)

# app_wifi_ui.c includes the merged bundle_gsp.h, so this component needs the
# owner's generated directories on its compile line and must wait for the owner
# to emit them. Both directions point at the owner, so the graph stays acyclic.
idf_component_get_property(mosaico_ui_bundle_owner_lib ${mosaico_ui_bundle_owner}
    COMPONENT_LIB)
set(mosaico_ui_bundle_owner_gen
    "${CMAKE_BINARY_DIR}/esp-idf/${mosaico_ui_bundle_owner}/gsp_gen_bundle")
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${mosaico_ui_bundle_owner_gen}")
add_dependencies(${COMPONENT_LIB} ${mosaico_ui_bundle_owner_lib})
