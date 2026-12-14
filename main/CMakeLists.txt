set(GP_PROVIDERS "${CMAKE_CURRENT_LIST_DIR}/../providers")
include("${CMAKE_CURRENT_LIST_DIR}/thepuk_sources.cmake")
include("${GP_PROVIDERS}/providers.cmake")
thepuk_read_providers()

set(GP_SRCS ${THEPUK_CORE_SRCS} ${THEPUK_EXT_DEFAULT_SRC})
set(GP_PROV_SRCS "")
set(GP_PROV_DIRS "")
foreach(_id ${THEPUK_PROVIDERS_ON})
    thepuk_find_provider_dir("${_id}" _pdir)
    if(_pdir)
        list(APPEND GP_PROV_DIRS "${_pdir}")
        if(CMAKE_SCRIPT_MODE_FILE)
            file(GLOB _psrcs "${_pdir}/*.c" "${_pdir}/*.cpp")
        else()
            file(GLOB _psrcs CONFIGURE_DEPENDS "${_pdir}/*.c" "${_pdir}/*.cpp")
        endif()
        list(APPEND GP_PROV_SRCS ${_psrcs})
    endif()
endforeach()

if(NOT CMAKE_SCRIPT_MODE_FILE)
    thepuk_write_provider_lists("${CMAKE_CURRENT_BINARY_DIR}/providers_list.cpp")
    list(APPEND GP_PROV_SRCS "${CMAKE_CURRENT_BINARY_DIR}/providers_list.cpp")
endif()

idf_component_register(
    SRCS ${GP_SRCS} ${GP_PROV_SRCS}
    INCLUDE_DIRS ${THEPUK_CORE_INC_DIRS} ${GP_PROV_DIRS}
    EMBED_TXTFILES "web/portal.html"
    LDFRAGMENTS "linker.lf"
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
if(THEPUK_CORE_DEFS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${THEPUK_CORE_DEFS})
endif()
thepuk_ws_task_hooks()
thepuk_lv_task_hooks()

# Size over speed for app/network/portal logic; -O2 for UI rendering, audio, echo canceller and display flush.
if(NOT CMAKE_SCRIPT_MODE_FILE AND NOT THEPUK_APP_O2)
    set(GP_FAST_RE "/main/ui/|/main/(audio|echo|board|util)[.]cpp$|/providers/[a-z]+/[a-z_]*(scene|horizon)[.]cpp$")
    foreach(_src ${GP_SRCS} ${GP_PROV_SRCS})
        if(_src MATCHES "${GP_FAST_RE}")
            set_source_files_properties("${_src}" PROPERTIES COMPILE_OPTIONS "-O2")
        else()
            set_source_files_properties("${_src}" PROPERTIES COMPILE_OPTIONS "-Os")
        endif()
    endforeach()
endif()

# Each assistant's firmware options (providers/<id>/idf.cmake).
foreach(_id ${THEPUK_PROVIDERS_ON})
    thepuk_find_provider_dir("${_id}" _pdir)
    if(_pdir AND EXISTS "${_pdir}/idf.cmake")
        include("${_pdir}/idf.cmake")
    endif()
endforeach()
