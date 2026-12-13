/*
 * PROJECT:     LiberNT Direct3D 10/11 Gallium UMD
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     SM4/SM5 TPF to NIR translation via vkd3d-shader and spirv_to_nir
 * COPYRIGHT:   Copyright 2026 LiberNT WDDM Team
 */

#ifndef SHADER_NIR_H
#define SHADER_NIR_H

#include "DriverIncludes.h"

struct Device;
struct Shader;
struct pipe_stream_output_info;

#define D3D10UMD_MAX_STREAMS          4u
#define D3D10UMD_MAX_STREAM_REGISTERS 32u

/* The streams of a geometry shader. Without output_streams every output belongs to the first stream. */
struct shader_streams
{
   const UINT *output_streams;
   unsigned rasterized;
};

bool
ShaderShouldUseNIR(const UINT *pShaderCode);

bool
ShaderCompileNIR(Device *pDevice,
                 Shader *pShader,
                 mesa_shader_stage stage,
                 const UINT *pShaderCode,
                 const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures,
                 const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *pTessSignatures,
                 const struct shader_streams *pStreams);

void *
ShaderCreatePipeStateFromNIR(Device *pDevice,
                             Shader *pShader,
                             const struct pipe_stream_output_info *so_info,
                             unsigned tess_output_prim,
                             unsigned tess_partitioning);

void
ShaderDestroyNIR(Device *pDevice, Shader *pShader);

#endif /* SHADER_NIR_H */
