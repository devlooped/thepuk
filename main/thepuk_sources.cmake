# Reusable source list for thepuk firmware (used by main/CMakeLists.txt and parent projects embedding this repo).
# Sets:
#   THEPUK_CORE_SRCS       core firmware C/C++ sources (without ext_default.cpp)
#   THEPUK_EXT_DEFAULT_SRC default no-op extension hooks (ext_default.cpp)
#   THEPUK_CORE_INC_DIRS   core include directories
#   THEPUK_PORTAL_HTML     default uncompressed setup portal HTML path
# Defines:
#   thepuk_ws_task_hooks() call it after idf_component_register(): without it, a socket's task has its stack in
#                          internal RAM

set(_tp_main "${CMAKE_CURRENT_LIST_DIR}")
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE THEPUK_CORE_SRCS "${_tp_main}/*.c" "${_tp_main}/*.cpp")
else()
    file(GLOB_RECURSE THEPUK_CORE_SRCS CONFIGURE_DEPENDS "${_tp_main}/*.c" "${_tp_main}/*.cpp")
endif()
set(THEPUK_EXT_DEFAULT_SRC "${_tp_main}/ext_default.cpp")
list(REMOVE_ITEM THEPUK_CORE_SRCS "${THEPUK_EXT_DEFAULT_SRC}")
set(THEPUK_CORE_INC_DIRS "${_tp_main}" "${_tp_main}/ui")
set(THEPUK_PORTAL_HTML "${_tp_main}/web/portal.html")

# Compiles the WebSocket client with ws_esp.cpp's two functions in place of the calls that make and end its task, so a
# socket's task takes its stack from PSRAM (ws_esp.cpp says why, and what removes this).
function(thepuk_ws_task_hooks)
    idf_component_get_property(_ws espressif__esp_websocket_client COMPONENT_LIB)
    target_compile_definitions(${_ws} PRIVATE
        xTaskCreatePinnedToCore=thepuk_ws_task_create
        vTaskDelete=thepuk_ws_task_delete)
endfunction()
