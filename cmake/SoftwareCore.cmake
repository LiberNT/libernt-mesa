# SPDX-License-Identifier: MIT
set(_sw_dir "${PROJECT_BINARY_DIR}/softgpu")
set(_sw_drivers softgpud3d softgpud3d12 vulkan_lvp mesa_gallium)
set(_sw_exports "${_sw_dir}/mesa_swcore.def")
foreach(driver IN LISTS _sw_drivers)
    get_target_property(sources ${driver} SOURCES)
    set(definition ${sources})
    list(FILTER definition INCLUDE REGEX "\\.def$")
    list(LENGTH definition count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "${driver} needs exactly one module definition")
    endif()
    list(REMOVE_ITEM sources "${definition}")
    set_property(TARGET ${driver} PROPERTY SOURCES "${sources}")
    list(APPEND _sw_defs "${definition}")
    list(APPEND _sw_exports "${_sw_dir}/${driver}.def")
endforeach()
set(_sw_export_options)
if(MESA_ARCH STREQUAL "arm")
    set(_sw_export_options --data-forwarders)
endif()
add_custom_command(OUTPUT ${_sw_exports}
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/software_exports.py"
        "${_sw_dir}" ${_sw_export_options} ${_sw_drivers} ${_sw_defs}
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/software_exports.py" ${_sw_defs}
    VERBATIM)
add_custom_target(softgpu_exports DEPENDS ${_sw_exports})

target_compile_definitions(mesa_gallium PRIVATE DllMain=MesaSwWglMain)
add_library(mesa_swcore SHARED "${_sw_dir}/mesa_swcore.def")
add_dependencies(mesa_swcore softgpu_exports)
set_target_properties(mesa_swcore PROPERTIES PREFIX "" LINKER_LANGUAGE CXX
    RUNTIME_OUTPUT_DIRECTORY "${_sw_dir}")
if(MESA_DRIVER_MAPS)
    target_link_options(mesa_swcore PRIVATE "-Wl,-Map,${_sw_dir}/mesa_swcore.map")
endif()

foreach(driver IN LISTS _sw_drivers)
    target_sources(mesa_swcore PRIVATE $<TARGET_OBJECTS:${driver}>)
    get_target_property(libraries ${driver} LINK_LIBRARIES)
    list(APPEND _sw_libs ${libraries})

    set(entry "${driver}_entry")
    add_library(${entry} SHARED "${CMAKE_CURRENT_LIST_DIR}/software_entry.c" "${_sw_dir}/${driver}.def")
    add_dependencies(${entry} mesa_swcore)
    set_target_properties(${entry} PROPERTIES PREFIX "" OUTPUT_NAME "${driver}"
        RUNTIME_OUTPUT_DIRECTORY "${_sw_dir}")
    if(driver STREQUAL "mesa_gallium")
        set_target_properties(${entry} PROPERTIES OUTPUT_NAME "${MESA_WGL_DLL_NAME}")
        target_compile_definitions(${entry} PRIVATE MESA_WGL_ENTRY)
        target_link_libraries(${entry} PRIVATE mesa_swcore)
    endif()
    list(APPEND _sw_entries ${entry})
endforeach()

# Keep the two whole-archive groups intact when deduplicating the common libraries.
list(REMOVE_ITEM _sw_libs "-Wl,--whole-archive" "-Wl,--no-whole-archive"
    "-Wl,--start-group" "-Wl,--end-group" wgl vulkan_runtime_wsi lavapipe_st)
list(REMOVE_DUPLICATES _sw_libs)
target_link_libraries(mesa_swcore PRIVATE
    "-Wl,--whole-archive" wgl vulkan_runtime_wsi lavapipe_st "-Wl,--no-whole-archive"
    "-Wl,--start-group" ${_sw_libs} "-Wl,--end-group")
add_custom_target(softgpu ALL DEPENDS ${_sw_entries} lvp_icd)
install(TARGETS mesa_swcore ${_sw_entries} RUNTIME DESTINATION bin)
install(FILES "${MESA_LAVAPIPE_MANIFEST}" DESTINATION bin)

if(MESA_ARCH STREQUAL "arm64ec")
    return()
endif()

set(MESA_ARM64EC_BUILD_DIR "" CACHE PATH "Matching ARM64EC softgpu build for an ARM64X prefab")
set(_sw_package_target softgpu)
set(_sw_package_drivers)
if(MESA_ARM64EC_BUILD_DIR)
    if(NOT MESA_ARCH STREQUAL "arm64" OR NOT CMAKE_GENERATOR STREQUAL "Ninja")
        message(FATAL_ERROR "ARM64X packaging requires an ARM64 Ninja build")
    endif()
    load_cache("${MESA_ARM64EC_BUILD_DIR}" READ_WITH_PREFIX ec_
        MESA_ARCH MESA_SWCORE CMAKE_HOME_DIRECTORY CMAKE_GENERATOR)
    if(NOT ec_MESA_ARCH STREQUAL "arm64ec" OR NOT ec_MESA_SWCORE OR
       NOT ec_CMAKE_HOME_DIRECTORY STREQUAL PROJECT_SOURCE_DIR OR NOT ec_CMAKE_GENERATOR STREQUAL "Ninja")
        message(FATAL_ERROR "MESA_ARM64EC_BUILD_DIR must be an ARM64EC Ninja softgpu build of this source tree")
    endif()
    set(_sw_link "${MESA_LIBERNT_SOURCE_DIR}/sdk/tools/arm64x_link.py")
    set(_sw_package_target softgpu_arm64x)
    set(_sw_link_commands)
    foreach(driver mesa_swcore ${_sw_entries})
        get_target_property(name ${driver} OUTPUT_NAME)
        if(NOT name)
            set(name "${driver}")
        endif()
        set(_sw_hybrid "${PROJECT_BINARY_DIR}/arm64x/${name}.dll")
        list(APPEND _sw_link_commands
            COMMAND "${Python3_EXECUTABLE}" "${_sw_link}" --ninja "${CMAKE_MAKE_PROGRAM}"
                --native-dir "${PROJECT_BINARY_DIR}" --native-target "softgpu/${name}.dll"
                --ec-dir "${MESA_ARM64EC_BUILD_DIR}" --ec-target "softgpu/${name}.dll"
                --output "${_sw_hybrid}")
        list(APPEND _sw_package_drivers "${_sw_hybrid}")
    endforeach()
    add_custom_target(softgpu_arm64x
        COMMAND "${CMAKE_COMMAND}" --build "${MESA_ARM64EC_BUILD_DIR}" --target softgpu
        ${_sw_link_commands}
        BYPRODUCTS ${_sw_package_drivers}
        DEPENDS softgpu
        VERBATIM)
else()
    foreach(driver mesa_swcore ${_sw_entries})
        list(APPEND _sw_package_drivers "$<TARGET_FILE:${driver}>")
    endforeach()
endif()

set(MESA_PREFAB_RELEASE "${MESA_VERSION}-local" CACHE STRING "BasicRender prefab release")
set(MESA_LLVM_LICENSE "" CACHE FILEPATH "License from the LLVM sources used for this build")
set(MESA_DIRECTX_LICENSE "${MESA_DIRECTX_HEADERS_ROOT}/LICENSE" CACHE FILEPATH "DirectX-Headers license")
set(_sw_zip "${PROJECT_BINARY_DIR}/libernt-basicrender-${MESA_PREFAB_RELEASE}-${MESA_ARCH}.zip")
add_custom_target(softgpu_prefab
    COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/bin/softgpu_prefab.py"
        --output "${_sw_zip}" --release "${MESA_PREFAB_RELEASE}" --arch "${MESA_ARCH}"
        --llvm-version "${LLVM_PACKAGE_VERSION}" --llvm-license "${MESA_LLVM_LICENSE}"
        --directx-license "${MESA_DIRECTX_LICENSE}" --strip "${CMAKE_STRIP}"
        --manifest "${MESA_LAVAPIPE_MANIFEST}" ${_sw_package_drivers}
    BYPRODUCTS "${_sw_zip}"
    DEPENDS ${_sw_package_target}
    VERBATIM)
