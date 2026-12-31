/*
 * PROJECT:     LiberNT Direct3D Gallium UMDs
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     DXBC/DXIL to Gallium NIR stages shared by the D3D10/11 and D3D12 drivers
 * COPYRIGHT:   Copyright 2026 Earzu Chan <contact@earzuchan.me>
 */

#ifndef SHADER_NIR_CORE_H
#define SHADER_NIR_CORE_H

#include "DriverIncludes.h"
#include "ShaderNIR.h"

#include <vkd3d_shader.h>

#include "compiler/nir/nir.h"

#define D3D10UMD_DESC_SET_CBV         0u
#define D3D10UMD_DESC_SET_SRV         1u
#define D3D10UMD_DESC_SET_SAMPLER     2u
#define D3D10UMD_DESC_SET_UAV         3u
#define D3D10UMD_DESC_SET_UAV_COUNTER 4u
#define D3D10UMD_DESC_SET_PARAMETER   5u

bool
ShaderNIRIsDxil(const UINT *pShaderCode);

bool
ShaderNIRWrapDxbc(const UINT *pShaderCode,
                  mesa_shader_stage stage,
                  const D3D10DDIARG_SIGNATURE_ENTRY *in_entries, UINT in_count,
                  const D3D10DDIARG_SIGNATURE_ENTRY *out_entries, UINT out_count,
                  const D3D10DDIARG_SIGNATURE_ENTRY *patch_entries, UINT patch_count,
                  const struct shader_streams *streams,
                  struct vkd3d_shader_code *dxbc);

bool
ShaderNIRScan(const struct vkd3d_shader_code *dxbc,
              enum vkd3d_shader_source_type source_type,
              mesa_shader_stage stage,
              struct vkd3d_shader_scan_descriptor_info *descriptors,
              struct vkd3d_shader_scan_hull_shader_tessellation_info *hs_tess_info);

bool
ShaderNIRCompileSpirv(const struct vkd3d_shader_code *dxbc,
                      enum vkd3d_shader_source_type source_type,
                      mesa_shader_stage stage,
                      const struct vkd3d_shader_resource_binding *bindings, unsigned binding_count,
                      const struct vkd3d_shader_uav_counter_binding *uav_counters, unsigned uav_counter_count,
                      const struct vkd3d_shader_push_constant_buffer *push_constants, unsigned push_constant_count,
                      const struct shader_streams *streams,
                      struct vkd3d_shader_code *spirv);

struct shader_signatures
{
   const D3D10DDIARG_SIGNATURE_ENTRY *inputs;
   unsigned input_count;
   const D3D10DDIARG_SIGNATURE_ENTRY *outputs;
   unsigned output_count;
   struct shader_streams streams;
};

struct shader_heap_binding
{
   unsigned set;
   unsigned binding;
   unsigned entry;
   unsigned count;
   bool in_memory;
   bool dynamic;
   uint64_t elements[2];
};

struct shader_heap_layout
{
   struct shader_heap_binding *bindings;
   unsigned binding_count;
   unsigned texture_set;
   unsigned next_slot;
   unsigned slot_count;
   unsigned descriptor_size;
   unsigned handle_offset;
};

#define SHADER_HEAP_ENTRY_SIZE 16u

void
ShaderNIRMapOutputs(nir_shader *nir, const struct shader_signatures *signatures,
                    uint8_t slots[D3D10UMD_MAX_STREAMS][D3D10UMD_MAX_STREAM_REGISTERS]);

nir_shader *
ShaderNIRFromSpirv(struct pipe_screen *screen,
                   mesa_shader_stage stage,
                   const struct vkd3d_shader_code *spirv,
                   const struct shader_signatures *signatures,
                   uint8_t vs_input_driver_loc[PIPE_MAX_ATTRIBS],
                   unsigned *num_vs_inputs,
                   unsigned uav_counter_image_base,
                   unsigned uav_counter_buffers,
                   struct shader_heap_layout *heap = NULL);

void
ShaderNIRSetTessellationModes(nir_shader *nir,
                              unsigned tess_output_prim,
                              unsigned tess_partitioning);

void
ShaderNIRFinalize(struct pipe_screen *screen,
                  nir_shader *nir,
                  unsigned num_textures,
                  uint32_t samplers_mask,
                  uint64_t images_mask,
                  uint64_t image_buffers_mask,
                  uint64_t msaa_images_mask,
                  unsigned num_ubos);

#endif /* SHADER_NIR_CORE_H */
