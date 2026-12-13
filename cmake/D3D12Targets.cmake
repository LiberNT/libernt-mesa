# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Ahmed ARIF <arif.ing@outlook.com>
# Native CMake target graph for the D3D12 Gallium driver in the WGL ICD.

set(_mesa_d3d12 "${PROJECT_SOURCE_DIR}/src/gallium/drivers/d3d12")
set(_mesa_dxil "${PROJECT_SOURCE_DIR}/src/microsoft/compiler")
set(_mesa_d3d12_wgl "${PROJECT_SOURCE_DIR}/src/gallium/winsys/d3d12/wgl")

function(mesa_d3d12_target_defaults target)
    mesa_target_defaults(${target})
    target_include_directories(${target} PRIVATE
        "${_mesa_d3d12}"
        "${_mesa_dxil}"
        "${PROJECT_SOURCE_DIR}/cmake/wrl-compat"
        "${PROJECT_SOURCE_DIR}/src/gallium/drivers"
        "${PROJECT_BINARY_DIR}/src/microsoft/compiler"
        "${MESA_DIRECTX_HEADERS_ROOT}/include"
        "${PROJECT_BINARY_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include"
        "${PROJECT_SOURCE_DIR}/include/winddk"
        "${PROJECT_BINARY_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_BINARY_DIR}/src/util"
        "${PROJECT_SOURCE_DIR}/src/util"
        "${PROJECT_BINARY_DIR}/src/util/format"
        "${PROJECT_SOURCE_DIR}/src/gallium/include"
        "${PROJECT_BINARY_DIR}/src/gallium/auxiliary"
        "${PROJECT_SOURCE_DIR}/src/gallium/auxiliary"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/wgl"
        "${PROJECT_SOURCE_DIR}/src/gallium/winsys"
        "${PROJECT_BINARY_DIR}/src/compiler"
        "${PROJECT_SOURCE_DIR}/src/compiler"
        "${PROJECT_BINARY_DIR}/src/compiler/nir"
        "${PROJECT_SOURCE_DIR}/src/compiler/nir")
    target_compile_definitions(${target} PRIVATE
        HAVE_GALLIUM_D3D12_GRAPHICS
        XXH_FORCE_ALIGN_CHECK=0
        XXH_FORCE_MEMORY_ACCESS=0)
endfunction()

add_library(dxil_compiler STATIC EXCLUDE_FROM_ALL)
mesa_d3d12_target_defaults(dxil_compiler)
target_sources(dxil_compiler PRIVATE
    "${_mesa_dxil}/dxil_buffer.c"
    "${_mesa_dxil}/dxil_container.c"
    "${_mesa_dxil}/dxil_dump.c"
    "${_mesa_dxil}/dxil_enums.c"
    "${_mesa_dxil}/dxil_function.c"
    "${_mesa_dxil}/dxil_module.c"
    "${_mesa_dxil}/dxil_nir.c"
    "${_mesa_dxil}/dxil_nir_lower_int_cubemaps.c"
    "${_mesa_dxil}/dxil_nir_lower_int_samplers.c"
    "${_mesa_dxil}/dxil_nir_lower_vs_vertex_conversion.c"
    "${_mesa_dxil}/dxil_signature.c"
    "${_mesa_dxil}/dxil_nir_tess.c"
    "${_mesa_dxil}/nir_to_dxil.c"
    "${_mesa_dxil}/dxil_validator.cpp"
    "${PROJECT_BINARY_DIR}/src/microsoft/compiler/dxil_nir_algebraic.c")

add_library(d3d12 STATIC EXCLUDE_FROM_ALL)
mesa_d3d12_target_defaults(d3d12)
target_sources(d3d12 PRIVATE
    "${_mesa_d3d12}/d3d12_batch.cpp"
    "${_mesa_d3d12}/d3d12_copy.cpp"
    "${_mesa_d3d12}/d3d12_bufmgr.cpp"
    "${_mesa_d3d12}/d3d12_context_common.cpp"
    "${_mesa_d3d12}/d3d12_fence.cpp"
    "${_mesa_d3d12}/d3d12_format.c"
    "${_mesa_d3d12}/d3d12_residency.cpp"
    "${_mesa_d3d12}/d3d12_resource.cpp"
    "${_mesa_d3d12}/d3d12_resource_state.cpp"
    "${_mesa_d3d12}/d3d12_screen.cpp"
    "${_mesa_d3d12}/d3d12_blit.cpp"
    "${_mesa_d3d12}/d3d12_draw.cpp"
    "${_mesa_d3d12}/d3d12_surface.cpp"
    "${_mesa_d3d12}/d3d12_context_graphics.cpp"
    "${_mesa_d3d12}/d3d12_cmd_signature.cpp"
    "${_mesa_d3d12}/d3d12_compiler.cpp"
    "${_mesa_d3d12}/d3d12_compute_transforms.cpp"
    "${_mesa_d3d12}/d3d12_descriptor_pool.cpp"
    "${_mesa_d3d12}/d3d12_nir_passes.c"
    "${_mesa_d3d12}/d3d12_pipeline_state.cpp"
    "${_mesa_d3d12}/d3d12_query.cpp"
    "${_mesa_d3d12}/d3d12_root_signature.cpp"
    "${_mesa_d3d12}/d3d12_gs_variant.cpp"
    "${_mesa_d3d12}/d3d12_lower_image_casts.c"
    "${_mesa_d3d12}/d3d12_lower_point_sprite.c"
    "${_mesa_d3d12}/d3d12_tcs_variant.cpp"
    "${_mesa_d3d12}/d3d12_dxgi_screen.cpp"
    "${_mesa_d3d12}/d3d12_dxcore_screen.cpp"
    "${PROJECT_SOURCE_DIR}/cmake/wrl-compat/d3d12_guids.cpp")

add_library(d3d12winsys STATIC EXCLUDE_FROM_ALL)
mesa_d3d12_target_defaults(d3d12winsys)
target_sources(d3d12winsys PRIVATE
    "${_mesa_d3d12_wgl}/d3d12_wgl_winsys.c"
    "${_mesa_d3d12_wgl}/d3d12_wgl_framebuffer.cpp")

target_include_directories(mesa_gallium PRIVATE
    "${PROJECT_SOURCE_DIR}/src/gallium/winsys")
target_compile_definitions(mesa_gallium PRIVATE GALLIUM_D3D12)
target_link_libraries(mesa_gallium PRIVATE
    d3d12winsys
    d3d12
    dxil_compiler
    "-lversion")

if(MESA_LIBERNT_SOURCE_DIR)
    add_library(d3d10d3d12 SHARED EXCLUDE_FROM_ALL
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
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderNIR.cpp"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderParse.c"
        "${PROJECT_SOURCE_DIR}/src/gallium/frontends/d3d10umd/ShaderTGSI.c"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/d3d10_d3d12.c"
        "${PROJECT_SOURCE_DIR}/src/gallium/targets/d3d10umd/d3d10d3d12.def")
    mesa_target_defaults(d3d10d3d12)
    target_include_directories(d3d10d3d12 BEFORE PRIVATE
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/include/ddk")
    target_include_directories(d3d10d3d12 PRIVATE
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
        "${MESA_LIBERNT_SOURCE_DIR}/sdk/lib/3rdparty/vkd3d/include"
        "${MESA_LIBERNT_INCLUDE_DIR}")
    target_compile_definitions(d3d10d3d12 PRIVATE HAVE_VKD3D_SHADER=1)
    target_compile_options(d3d10d3d12 PRIVATE
        "-idirafter${MESA_LIBERNT_SOURCE_DIR}/sdk/include/psdk"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_ALIGN_CHECK=0>"
        "$<$<COMPILE_LANGUAGE:C>:-DXXH_FORCE_MEMORY_ACCESS=0>")
    target_link_libraries(d3d10d3d12 PRIVATE
        "-Wl,-O1"
        "-Wl,--gc-sections"
        "-Wl,--nxcompat"
        "-Wl,--dynamicbase"
        gallium
        d3d12
        dxil_compiler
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
        target_link_libraries(d3d10d3d12 PRIVATE
            "${MESA_LIBERNT_BUILD_DIR}/sdk/lib/3rdparty/zlib/libzlib.a")
    endif()
    if(MESA_PROFILE STREQUAL "i386" OR MESA_PROFILE STREQUAL "amd64" OR MESA_PROFILE STREQUAL "llvm-amd64")
        target_link_libraries(d3d10d3d12 PRIVATE
            mesa_util_clflush
            mesa_util_clflushopt
            mesa_sse41)
    endif()
    target_link_libraries(d3d10d3d12 PRIVATE
        "-static-libgcc"
        "-static-libstdc++"
        "-pthread"
        ${MESA_LINK_LIBM}
        "-lversion"
        "-lole32"
        "-luuid"
        "-lntdll"
        "-lkernel32"
        "-luser32"
        "-lgdi32"
        "-ladvapi32"
        ${MESA_LINK_SYNCHRONIZATION}
        "-lws2_32")
    set_target_properties(d3d10d3d12 PROPERTIES
        PREFIX ""
        LINKER_LANGUAGE CXX
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/src/gallium/targets/d3d10umd")
endif()
