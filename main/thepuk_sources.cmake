# Reusable source list for thepuk firmware (used by main/CMakeLists.txt and parent projects embedding this repo).
# Sets:
#   THEPUK_CORE_SRCS       core firmware C/C++ sources (without ext_default.cpp)
#   THEPUK_CORE_DEFS       optional compile definitions derived from the feature toggles below
#   THEPUK_EXT_DEFAULT_SRC default no-op extension hooks (ext_default.cpp)
#   THEPUK_CORE_INC_DIRS   core include directories
#   THEPUK_PORTAL_HTML     default uncompressed setup portal HTML path
# Optional feature toggles (all ON by default; extenders may set OFF to omit unused built-in features):
#   THEPUK_APP_AVATARS      generated app avatar shapes (ui/avatar_shapes.inc)
#   THEPUK_JARVIS_HUD       Jarvis HUD fonts (ui/fonts/font_hud_*.c)
#   THEPUK_CLASSIC_FALLBACK classic STT/TTS fallback pipeline in botlink.cpp
# Defines:
#   thepuk_ws_task_hooks() call it after idf_component_register(): without it, a socket's task has its stack in
#                          internal RAM, and ws_esp.cpp's functions for it are unused

set(_tp_main "${CMAKE_CURRENT_LIST_DIR}")
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB_RECURSE THEPUK_CORE_SRCS "${_tp_main}/*.c" "${_tp_main}/*.cpp")
else()
    file(GLOB_RECURSE THEPUK_CORE_SRCS CONFIGURE_DEPENDS "${_tp_main}/*.c" "${_tp_main}/*.cpp")
endif()
set(THEPUK_EXT_DEFAULT_SRC "${_tp_main}/ext_default.cpp")
list(REMOVE_ITEM THEPUK_CORE_SRCS "${THEPUK_EXT_DEFAULT_SRC}")
set(THEPUK_CORE_DEFS "")
if(DEFINED THEPUK_APP_AVATARS AND NOT THEPUK_APP_AVATARS)
    list(APPEND THEPUK_CORE_DEFS THEPUK_NO_APP_AVATARS)
endif()
if(DEFINED THEPUK_JARVIS_HUD AND NOT THEPUK_JARVIS_HUD)
    list(FILTER THEPUK_CORE_SRCS EXCLUDE REGEX "/ui/fonts/font_hud_[0-9]+[.]c$")
    list(APPEND THEPUK_CORE_DEFS THEPUK_NO_JARVIS_HUD)
endif()
if(DEFINED THEPUK_CLASSIC_FALLBACK AND NOT THEPUK_CLASSIC_FALLBACK)
    list(APPEND THEPUK_CORE_DEFS THEPUK_NO_CLASSIC_FALLBACK)
endif()
set(THEPUK_CORE_INC_DIRS "${_tp_main}" "${_tp_main}/ui")
set(THEPUK_PORTAL_HTML "${_tp_main}/web/portal.html")

# Compiles the WebSocket client with ws_esp.cpp's functions in place of some of its calls: the two that make and end
# its task, so a socket's task takes its stack from PSRAM, and its read, so a read on a socket that was just closed
# doesn't wait out the read timeout (ws_esp.cpp says why, and what removes each).
function(thepuk_ws_task_hooks)
    idf_component_get_property(_ws espressif__esp_websocket_client COMPONENT_LIB)
    target_compile_definitions(${_ws} PRIVATE
        xTaskCreatePinnedToCore=thepuk_ws_task_create
        vTaskDelete=thepuk_ws_task_delete
        esp_transport_read=thepuk_ws_transport_read)
endfunction()

# Compiles LVGL's FreeRTOS OSAL with board.cpp's task hooks so the software draw worker threads take their stacks
# from PSRAM instead of internal RAM (16 KB saved).
function(thepuk_lv_task_hooks)
    idf_component_get_property(_lv lvgl__lvgl COMPONENT_LIB)
    target_compile_definitions(${_lv} PRIVATE
        xTaskCreatePinnedToCore=thepuk_lv_task_create
        vTaskDelete=thepuk_lv_task_delete)
endfunction()
