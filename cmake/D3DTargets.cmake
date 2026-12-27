# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Ahmed ARIF <arif193@gmail.com>
# Hardware Direct3D 10/11 user-mode driver backed by the LiberNT V3D winsys.

set(_mesa_d3d10umd_sources
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Adapter.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Debug.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Device.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Draw.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/DxgiFns.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Format.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/InputAssembly.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Order.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/OutputMerger.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Query.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Rasterizer.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Resource.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Shader.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderDump.cpp"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderParse.c"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderTGSI.c")

if(MESA_V3D)
add_library(rpi5vc4d3d SHARED EXCLUDE_FROM_ALL
    ${_mesa_d3d10umd_sources}
    "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/d3d10_v3d.c"
    "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/rpi5vc4d3d.def")
mesa_target_defaults(rpi5vc4d3d)

# The UMD declarations are part of the LiberNT DDK.  Keep this include ahead
# of llvm-mingw so the driver and runtime are built from one ABI definition.
target_include_directories(rpi5vc4d3d BEFORE PRIVATE
    "${MESA_LIBERNT_SOURCE_DIR}/sdk/include/ddk")
target_include_directories(rpi5vc4d3d PRIVATE
    "${PROJECT_BINARY_DIR}/include"
    "${PROJECT_SOURCE_DIR}/include"
    "${PROJECT_SOURCE_DIR}/include/winddk"
    "${PROJECT_BINARY_DIR}/src"
    "${PROJECT_SOURCE_DIR}/src"
    "${PROJECT_BINARY_DIR}/src/util"
    "${PROJECT_BINARY_DIR}/src/util/format"
    "${PROJECT_BINARY_DIR}/src/compiler"
    "${PROJECT_SOURCE_DIR}/src/compiler"
    "${PROJECT_BINARY_DIR}/src/compiler/nir"
    "${PROJECT_SOURCE_DIR}/src/compiler/nir"
    "${PROJECT_SOURCE_DIR}/src/gallium/include"
    "${PROJECT_BINARY_DIR}/src/gallium/auxiliary"
    "${PROJECT_SOURCE_DIR}/src/gallium/auxiliary"
    "${PROJECT_BINARY_DIR}/src/gallium/frontends/d3d10umd"
    "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd"
    "${PROJECT_BINARY_DIR}/src/gallium/drivers"
    "${PROJECT_SOURCE_DIR}/src/gallium/drivers"
    "${PROJECT_BINARY_DIR}/src/gallium/winsys"
    "${PROJECT_SOURCE_DIR}/src/gallium/winsys"
    "${PROJECT_SOURCE_DIR}/src/gallium/winsys/v3d/d3dkmt"
    "${PROJECT_BINARY_DIR}/src/broadcom"
    "${PROJECT_SOURCE_DIR}/src/broadcom"
    "${PROJECT_BINARY_DIR}/src/broadcom/cle"
    "${PROJECT_SOURCE_DIR}/src/broadcom/cle"
    "${MESA_LIBERNT_INCLUDE_DIR}"
    "${MESA_LIBERNT_INCLUDE_DIR}/libs/zlib")
target_compile_definitions(rpi5vc4d3d PRIVATE GALLIUM_V3D)
target_compile_options(rpi5vc4d3d PRIVATE
    "-idirafter${MESA_LIBERNT_SOURCE_DIR}/sdk/include/psdk"
    "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_ALIGN_CHECK=0>"
    "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_MEMORY_ACCESS=0>")
target_link_libraries(rpi5vc4d3d PRIVATE
    "-Wl,-O1"
    "-Wl,--gc-sections"
    "-Wl,--nxcompat"
    "-Wl,--dynamicbase"
    gallium
    nir
    compiler
    mesa_util
    mesa_util_simd
    blake3
    mesa_util_c11
    vtn
    xmlconfig
    broadcom_cle
    broadcom_v3d
    v3d_neon
    v3d
    v3dwinsys
    broadcom_perfcntrs
    v3d-perfcntrs-v42
    v3d-perfcntrs-v71
    v3d-v42
    v3d-v71
    "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/vc4kmt/libvc4kmt.a"
    "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/zlib/libzlib.a"
    "-static-libgcc"
    "-static-libstdc++"
    ${MESA_LINK_LIBM}
    "-lkernel32"
    "-luser32"
    "-lgdi32"
    "-ladvapi32"
    ${MESA_LINK_SYNCHRONIZATION}
    "-lws2_32")
set_target_properties(rpi5vc4d3d PROPERTIES
    PREFIX ""
    LINKER_LANGUAGE CXX
    RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/src/gallium/targets/d3d10umd")
endif()

if(MESA_LIBERNT_SOURCE_DIR)
    add_library(softgpud3d ${mesa_driver_type} EXCLUDE_FROM_ALL
        ${_mesa_d3d10umd_sources}
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderNIR.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/d3d10_softgpu.c"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/softgpud3d.def")
    mesa_target_defaults(softgpud3d)
    target_include_directories(softgpud3d BEFORE PRIVATE
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/include/ddk")
    target_include_directories(softgpud3d PRIVATE
        "${PROJECT_BINARY_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include/winddk"
        "${PROJECT_BINARY_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_BINARY_DIR}/src/util"
        "${PROJECT_BINARY_DIR}/src/util/format"
        "${PROJECT_BINARY_DIR}/src/compiler"
        "${PROJECT_SOURCE_DIR}/src/compiler"
        "${PROJECT_BINARY_DIR}/src/compiler/nir"
        "${PROJECT_SOURCE_DIR}/src/compiler/nir"
        "${PROJECT_SOURCE_DIR}/src/compiler/spirv"
        "${PROJECT_SOURCE_DIR}/src/gallium/include"
        "${PROJECT_BINARY_DIR}/src/gallium/auxiliary"
        "${PROJECT_SOURCE_DIR}/src/gallium/auxiliary"
        "${PROJECT_BINARY_DIR}/src/gallium/frontends/d3d10umd"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd"
        "${PROJECT_BINARY_DIR}/src/gallium/drivers"
        "${PROJECT_SOURCE_DIR}/src/gallium/drivers"
        "${PROJECT_BINARY_DIR}/src/gallium/winsys"
        "${PROJECT_SOURCE_DIR}/src/gallium/winsys"
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/lib/3rdparty/vkd3d/include"
        "${MESA_LIBERNT_INCLUDE_DIR}")
    target_compile_definitions(softgpud3d PRIVATE HAVE_VKD3D_SHADER=1)
    target_compile_options(softgpud3d PRIVATE
        "-idirafter${MESA_LIBERNT_SOURCE_DIR}/sdk/include/psdk"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_ALIGN_CHECK=0>"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_MEMORY_ACCESS=0>")
    target_compile_definitions(softgpud3d PRIVATE GALLIUM_LLVMPIPE)
    target_link_libraries(softgpud3d PRIVATE
        "-Wl,-O1"
        "-Wl,--gc-sections"
        "-Wl,--nxcompat"
        "-Wl,--dynamicbase"
        gallium
        nir
        compiler
        mesa_util
        mesa_util_simd
        blake3
        mesa_util_c11
        vtn
        xmlconfig
        "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/vkd3d/libvkd3d_shader_core.a")
    if(MESA_V3D)
        target_link_libraries(softgpud3d PRIVATE
            "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/zlib/libzlib.a")
    endif()
    if(MESA_PROFILE STREQUAL "i386" OR MESA_PROFILE STREQUAL "amd64" OR MESA_PROFILE STREQUAL "llvm-amd64")
        target_link_libraries(softgpud3d PRIVATE
            mesa_util_clflush
            mesa_util_clflushopt
            mesa_sse41)
    endif()
    target_link_libraries(softgpud3d PRIVATE
        llvmpipe
        ${MESA_LLVM_LIBRARIES}
        "-pthread"
        "-lntdll"
        "-lpsapi")
    target_link_libraries(softgpud3d PRIVATE
        "-static-libgcc"
        "-static-libstdc++"
        ${MESA_LINK_LIBM}
        "-lkernel32"
        "-luser32"
        "-lgdi32"
        "-ladvapi32"
        ${MESA_LINK_SYNCHRONIZATION}
        "-lws2_32")
    set_target_properties(softgpud3d PROPERTIES
        PREFIX ""
        LINKER_LANGUAGE CXX
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/src/gallium/targets/d3d10umd")

    if(NOT MESA_SWCORE)
        set(_mesa_d3d12_common
            "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Debug.cpp"
            "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/Format.cpp"
            "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderNIR.cpp")
    endif()
    add_library(softgpud3d12 ${mesa_driver_type} EXCLUDE_FROM_ALL
        ${_mesa_d3d12_common}
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd/sgd12_device.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd/sgd12_resource.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd/sgd12_pipeline.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd/sgd12_cmdlist.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd/sgd12_queue.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d12umd/d3d12_softgpu.c"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d12umd/softgpud3d12.def")
    mesa_target_defaults(softgpud3d12)
    target_include_directories(softgpud3d12 BEFORE PRIVATE
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/include/ddk")
    target_include_directories(softgpud3d12 PRIVATE
        "${PROJECT_BINARY_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include/winddk"
        "${PROJECT_BINARY_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_BINARY_DIR}/src/util"
        "${PROJECT_BINARY_DIR}/src/util/format"
        "${PROJECT_BINARY_DIR}/src/compiler"
        "${PROJECT_SOURCE_DIR}/src/compiler"
        "${PROJECT_BINARY_DIR}/src/compiler/nir"
        "${PROJECT_SOURCE_DIR}/src/compiler/nir"
        "${PROJECT_SOURCE_DIR}/src/compiler/spirv"
        "${PROJECT_SOURCE_DIR}/src/gallium/include"
        "${PROJECT_BINARY_DIR}/src/gallium/auxiliary"
        "${PROJECT_SOURCE_DIR}/src/gallium/auxiliary"
        "${PROJECT_BINARY_DIR}/src/gallium/frontends/d3d10umd"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d12umd"
        "${PROJECT_BINARY_DIR}/src/gallium/drivers"
        "${PROJECT_SOURCE_DIR}/src/gallium/drivers"
        "${PROJECT_BINARY_DIR}/src/gallium/winsys"
        "${PROJECT_SOURCE_DIR}/src/gallium/winsys"
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/lib/3rdparty/vkd3d/include"
        "${MESA_LLVM_ROOT}/include"
        "${MESA_LIBERNT_INCLUDE_DIR}")
    target_compile_definitions(softgpud3d12 PRIVATE HAVE_VKD3D_SHADER=1 GALLIUM_LLVMPIPE)
    target_compile_options(softgpud3d12 PRIVATE
        "-idirafter${MESA_LIBERNT_SOURCE_DIR}/sdk/include/psdk"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_ALIGN_CHECK=0>"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_MEMORY_ACCESS=0>")
    target_link_libraries(softgpud3d12 PRIVATE
        "-Wl,-O1"
        "-Wl,--gc-sections"
        "-Wl,--nxcompat"
        "-Wl,--dynamicbase"
        gallium
        nir
        compiler
        mesa_util
        mesa_util_simd
        blake3
        mesa_util_c11
        vtn
        xmlconfig
        "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/vkd3d/libvkd3d_shader_core.a")
    if(MESA_V3D)
        target_link_libraries(softgpud3d12 PRIVATE
            "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/zlib/libzlib.a")
    endif()
    if(MESA_PROFILE STREQUAL "i386" OR MESA_PROFILE STREQUAL "amd64" OR MESA_PROFILE STREQUAL "llvm-amd64")
        target_link_libraries(softgpud3d12 PRIVATE
            mesa_util_clflush
            mesa_util_clflushopt
            mesa_sse41)
    endif()
    target_link_libraries(softgpud3d12 PRIVATE
        llvmpipe
        ${MESA_LLVM_LIBRARIES}
        "-pthread"
        "-lntdll"
        "-lpsapi"
        "-static-libgcc"
        "-static-libstdc++"
        ${MESA_LINK_LIBM}
        "-lkernel32"
        "-luser32"
        "-lgdi32"
        "-ladvapi32"
        ${MESA_LINK_SYNCHRONIZATION}
        "-lws2_32")
    set_target_properties(softgpud3d12 PROPERTIES
        PREFIX ""
        LINKER_LANGUAGE CXX
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/src/gallium/targets/d3d12umd")
endif()
