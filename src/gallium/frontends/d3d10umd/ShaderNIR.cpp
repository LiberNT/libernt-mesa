/*
 * PROJECT:     LiberNT Direct3D 10/11 Gallium UMD
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     SM4/SM5 TPF to NIR translation via vkd3d-shader and spirv_to_nir
 * COPYRIGHT:   Copyright 2026 LiberNT WDDM Team
 */

#include "ShaderNIR.h"
#include "Shader.h"
#include "State.h"
#include "Debug.h"

#if HAVE_VKD3D_SHADER

#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <vector>

#include "ShaderNIRCore.h"

#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/spirv/nir_spirv.h"
#include "util/ralloc.h"

#define DXBC_TAG(a, b, c, d) \
   ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | \
    ((uint32_t)(uint8_t)(c) << 16) | ((uint32_t)(uint8_t)(d) << 24))

#define TAG_ISGN_CHUNK DXBC_TAG('I', 'S', 'G', 'N')
#define TAG_OSGN_CHUNK DXBC_TAG('O', 'S', 'G', 'N')
#define TAG_OSG5_CHUNK DXBC_TAG('O', 'S', 'G', '5')
#define TAG_PCSG_CHUNK DXBC_TAG('P', 'C', 'S', 'G')
#define TAG_SHDR_CHUNK DXBC_TAG('S', 'H', 'D', 'R')
#define TAG_SHEX_CHUNK DXBC_TAG('S', 'H', 'E', 'X')
#define TAG_DXIL_CHUNK DXBC_TAG('D', 'X', 'I', 'L')

#ifndef D3D11_SB_GLOBAL_FLAG_ENABLE_DOUBLE_PRECISION_FLOAT_OPS
#define D3D11_SB_GLOBAL_FLAG_ENABLE_DOUBLE_PRECISION_FLOAT_OPS (1u << 12)
#endif
#ifndef D3D11_SB_GLOBAL_FLAG_ENABLE_RAW_AND_STRUCTURED_BUFFERS
#define D3D11_SB_GLOBAL_FLAG_ENABLE_RAW_AND_STRUCTURED_BUFFERS (1u << 14)
#endif

struct PsSystemOutputScan
{
   uint32_t depth_sysval;
   bool has_coverage;
};

static PsSystemOutputScan
scan_ps_system_outputs(const UINT *tokens)
{
   PsSystemOutputScan out = { VKD3D_SHADER_SV_DEPTH, false };
   if (!tokens || tokens[1] < 2)
      return out;

   const UINT total = tokens[1];
   UINT pos = 2;
   while (pos < total) {
      const UINT tok = tokens[pos];
      const UINT opcode = tok & D3D10_SB_OPCODE_TYPE_MASK;
      if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) {
         if (pos + 1 >= total || tokens[pos + 1] < 2)
            break;
         pos += tokens[pos + 1];
         continue;
      }
      const UINT insn_len = (tok >> D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT) & 0x7fu;
      if (insn_len == 0 || pos + insn_len > total)
         break;

      if (opcode == D3D10_SB_OPCODE_DCL_OUTPUT && insn_len >= 2) {
         UINT op_idx = pos + 1;
         while (op_idx < pos + insn_len && (tokens[op_idx - 1] & D3D10_SB_OPCODE_EXTENDED_MASK))
            ++op_idx;
         if (op_idx < pos + insn_len) {
            const UINT reg_type = (tokens[op_idx] & D3D10_SB_OPERAND_TYPE_MASK) >> D3D10_SB_OPERAND_TYPE_SHIFT;
            if (reg_type == 12u) /* D3D10_SB_OPERAND_TYPE_OUTPUT_DEPTH */
               out.depth_sysval = VKD3D_SHADER_SV_DEPTH;
            else if (reg_type == 38u) /* D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_GREATER_EQUAL */
               out.depth_sysval = VKD3D_SHADER_SV_DEPTH_GREATER_EQUAL;
            else if (reg_type == 39u) /* D3D11_SB_OPERAND_TYPE_OUTPUT_DEPTH_LESS_EQUAL */
               out.depth_sysval = VKD3D_SHADER_SV_DEPTH_LESS_EQUAL;
            else if (reg_type == 15u) /* D3D11_SB_OPERAND_TYPE_OUTPUT_COVERAGE_MASK */
               out.has_coverage = true;
         }
      }
      pos += insn_len;
   }
   return out;
}

/* The runtime describes the outputs of the drawn stream only. Those of the others come from the shader itself. */
static void
collect_geometry_outputs(const UINT *tokens, const D3D10DDIARG_SIGNATURE_ENTRY *entries, UINT count,
                         const struct shader_streams *streams,
                         std::vector<D3D10DDIARG_SIGNATURE_ENTRY> &outputs, std::vector<UINT> &output_streams)
{
   bool described[D3D10UMD_MAX_STREAMS] = {};
   const UINT total = tokens[1];
   UINT stream = 0;

   for (UINT i = 0; i < count; ++i) {
      const UINT owner = streams->output_streams ? streams->output_streams[i] : streams->rasterized;

      assert(owner < D3D10UMD_MAX_STREAMS);
      outputs.push_back(entries[i]);
      output_streams.push_back(owner);
      described[owner] = true;
   }

   for (UINT pos = 2; pos < total;) {
      const UINT opcode = tokens[pos] & D3D10_SB_OPCODE_TYPE_MASK;
      const bool custom = opcode == D3D10_SB_OPCODE_CUSTOMDATA;
      const UINT length = custom ? (pos + 1 < total ? tokens[pos + 1] : 0)
                                 : (tokens[pos] >> D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT) & 0x7fu;
      const UINT end = pos + length;
      UINT operand = pos + 1, index;

      if (!length || end > total)
         break;
      pos = end;
      if (opcode != D3D11_SB_OPCODE_DCL_STREAM && opcode != D3D10_SB_OPCODE_DCL_OUTPUT &&
          opcode != D3D10_SB_OPCODE_DCL_OUTPUT_SIV && opcode != D3D10_SB_OPCODE_DCL_OUTPUT_SGV)
         continue;
      while (operand < end && (tokens[operand - 1] & D3D10_SB_OPCODE_EXTENDED_MASK))
         ++operand;
      index = operand + 1;
      while (index < end && (tokens[index - 1] & D3D10_SB_OPERAND_EXTENDED_MASK))
         ++index;
      if (index >= end)
         continue;
      if (opcode == D3D11_SB_OPCODE_DCL_STREAM) {
         stream = tokens[index];
         continue;
      }
      if (stream >= D3D10UMD_MAX_STREAMS || described[stream] ||
          ((tokens[operand] & D3D10_SB_OPERAND_TYPE_MASK) >> D3D10_SB_OPERAND_TYPE_SHIFT) != D3D10_SB_OPERAND_TYPE_OUTPUT)
         continue;

      D3D10DDIARG_SIGNATURE_ENTRY entry = {};
      if (opcode != D3D10_SB_OPCODE_DCL_OUTPUT)
         entry.SystemValue = static_cast<D3D10_SB_NAME>(tokens[end - 1] & 0xffffu);
      entry.Register = tokens[index];
      entry.Mask = (tokens[operand] & D3D10_SB_OPERAND_4_COMPONENT_MASK_MASK) >> D3D10_SB_OPERAND_4_COMPONENT_MASK_SHIFT;
      outputs.push_back(entry);
      output_streams.push_back(stream);
   }
   assert(outputs.size() == output_streams.size());
}

bool
ShaderShouldUseNIR(const UINT *pShaderCode)
{
   if (!pShaderCode || pShaderCode[1] < 2)
      return false;

#ifdef GALLIUM_LLVMPIPE
   return true;
#endif

   const UINT ver = pShaderCode[0];
   const UINT prog_type = (ver >> 16) & 0xffffu;
   const UINT major = (ver >> 4) & 0xfu;

   if (major >= 5 || prog_type >= 3)
      return true;

   const UINT total = pShaderCode[1];
   UINT pos = 2;
   while (pos < total) {
      const UINT tok = pShaderCode[pos];
      const UINT opcode = tok & D3D10_SB_OPCODE_TYPE_MASK;
      if (opcode == D3D10_SB_OPCODE_CUSTOMDATA) {
         if (pos + 1 >= total || pShaderCode[pos + 1] < 2)
            break;
         pos += pShaderCode[pos + 1];
         continue;
      }
      const UINT len = (tok >> D3D10_SB_TOKENIZED_INSTRUCTION_LENGTH_SHIFT) & 0x7fu;
      if (len == 0 || pos + len > total)
         break;
      if (opcode == D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS &&
          (tok & (D3D11_SB_GLOBAL_FLAG_ENABLE_RAW_AND_STRUCTURED_BUFFERS |
                  D3D11_SB_GLOBAL_FLAG_ENABLE_DOUBLE_PRECISION_FLOAT_OPS)))
         return true;
      if (opcode >= D3D10_SB_NUM_OPCODES)
         return true;
      pos += len;
   }
   return false;
}

static void
append_u32(std::vector<uint8_t> &buf, uint32_t v)
{
   const uint8_t bytes[4] = {
      (uint8_t)(v & 0xffu),
      (uint8_t)((v >> 8) & 0xffu),
      (uint8_t)((v >> 16) & 0xffu),
      (uint8_t)((v >> 24) & 0xffu),
   };
   buf.insert(buf.end(), bytes, bytes + 4);
}

static void
write_u32_at(std::vector<uint8_t> &buf, size_t offset, uint32_t v)
{
   buf[offset + 0] = (uint8_t)(v & 0xffu);
   buf[offset + 1] = (uint8_t)((v >> 8) & 0xffu);
   buf[offset + 2] = (uint8_t)((v >> 16) & 0xffu);
   buf[offset + 3] = (uint8_t)((v >> 24) & 0xffu);
}

static uint32_t
append_cstring(std::vector<uint8_t> &buf, const char *s)
{
   const uint32_t off = (uint32_t)buf.size();
   const size_t n = strlen(s) + 1;
   buf.insert(buf.end(), reinterpret_cast<const uint8_t *>(s),
              reinterpret_cast<const uint8_t *>(s) + n);
   return off;
}

static void
build_signature_chunk(std::vector<uint8_t> &out,
                      const D3D10DDIARG_SIGNATURE_ENTRY *entries,
                      UINT count,
                      UINT prog_type,
                      bool is_output,
                      bool is_patch_const,
                      const PsSystemOutputScan &ps_scan,
                      const UINT *streams = NULL)
{
   out.clear();
   if (!entries)
      count = 0;

   append_u32(out, count);
   append_u32(out, 8u);

   const size_t row_size = streams ? 28u : 24u;
   const size_t table_base = out.size();
   out.resize(table_base + (size_t)count * row_size, 0);

   uint32_t clip_idx = 0;
   uint32_t cull_idx = 0;
   bool ps_depth_emitted = false;

   for (UINT i = 0; i < count; ++i) {
      const D3D10DDIARG_SIGNATURE_ENTRY &e = entries[i];
      uint32_t sysval = e.SystemValue;
      uint32_t sem_idx = i;
      uint32_t comp_type = VKD3D_SHADER_COMPONENT_FLOAT;
      uint32_t reg = e.Register;
      const uint32_t mask = (e.Mask & 0xfu) ? (e.Mask & 0xfu) : 0x1u;
      const char *sem_name = "TEXCOORD";

      if (prog_type == 0u && is_output && !is_patch_const && sysval == D3D10_SB_NAME_UNDEFINED) {
         if (reg != ~0u) {
            sem_name = "SV_Target";
            sem_idx = reg;
            sysval = VKD3D_SHADER_SV_NONE;
         } else if (!ps_depth_emitted && (!ps_scan.has_coverage || count > 1)) {
            ps_depth_emitted = true;
            sem_idx = 0;
            sysval = VKD3D_SHADER_SV_NONE;
            if (ps_scan.depth_sysval == VKD3D_SHADER_SV_DEPTH_GREATER_EQUAL)
               sem_name = "SV_DepthGreaterEqual";
            else if (ps_scan.depth_sysval == VKD3D_SHADER_SV_DEPTH_LESS_EQUAL)
               sem_name = "SV_DepthLessEqual";
            else
               sem_name = "SV_Depth";
         } else {
            sem_name = "SV_Coverage";
            sem_idx = 0;
            sysval = VKD3D_SHADER_SV_NONE;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
         }
      } else {
         /* The distances of a control point are ordinary values for the domain shader. */
         if (prog_type == 3u && is_output && !is_patch_const &&
             (sysval == D3D10_SB_NAME_CLIP_DISTANCE || sysval == D3D10_SB_NAME_CULL_DISTANCE))
            sysval = D3D10_SB_NAME_UNDEFINED;
         switch (sysval) {
         case D3D10_SB_NAME_UNDEFINED:
            sem_name = "TEXCOORD";
            sem_idx = i;
            break;
         case D3D10_SB_NAME_POSITION:
            sem_name = "SV_Position";
            sem_idx = 0;
            break;
         case D3D10_SB_NAME_CLIP_DISTANCE:
            sem_name = "SV_ClipDistance";
            sem_idx = clip_idx++;
            break;
         case D3D10_SB_NAME_CULL_DISTANCE:
            sem_name = "SV_CullDistance";
            sem_idx = cull_idx++;
            break;
         case D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX:
            sem_name = "SV_RenderTargetArrayIndex";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX:
            sem_name = "SV_ViewportArrayIndex";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_VERTEX_ID:
            sem_name = "SV_VertexID";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_PRIMITIVE_ID:
            sem_name = "SV_PrimitiveID";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_INSTANCE_ID:
            sem_name = "SV_InstanceID";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_IS_FRONT_FACE:
            sem_name = "SV_IsFrontFace";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case D3D10_SB_NAME_SAMPLE_INDEX:
            sem_name = "SV_SampleIndex";
            sem_idx = 0;
            comp_type = VKD3D_SHADER_COMPONENT_UINT;
            break;
         case 11u: case 12u: case 13u: case 14u:
            sem_name = "SV_TessFactor";
            sem_idx = sysval - 11u;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_QUADEDGE;
            break;
         case 15u: case 16u:
            sem_name = "SV_InsideTessFactor";
            sem_idx = sysval - 15u;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_QUADINT;
            break;
         case 17u: case 18u: case 19u:
            sem_name = "SV_TessFactor";
            sem_idx = sysval - 17u;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_TRIEDGE;
            break;
         case 20u:
            sem_name = "SV_InsideTessFactor";
            sem_idx = 0;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_TRIINT;
            break;
         case 21u:
            sem_name = "SV_TessFactor";
            sem_idx = 0;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_LINEDET;
            break;
         case 22u:
            sem_name = "SV_TessFactor";
            sem_idx = 0;
            sysval = VKD3D_SHADER_SV_TESS_FACTOR_LINEDEN;
            break;
         default:
            sysval = VKD3D_SHADER_SV_NONE;
            break;
         }
      }

      const bool invert_used = is_output || (is_patch_const && prog_type == 3u);
      const uint32_t used_bits = invert_used ? 0u : mask;
      const uint32_t mask_word = mask | (used_bits << 8);
      const uint32_t name_off = append_cstring(out, sem_name);

      size_t row = table_base + (size_t)i * row_size;
      if (streams) {
         write_u32_at(out, row, streams[i]);
         row += 4;
      }
      write_u32_at(out, row + 0, name_off);
      write_u32_at(out, row + 4, sem_idx);
      write_u32_at(out, row + 8, sysval);
      write_u32_at(out, row + 12, comp_type);
      write_u32_at(out, row + 16, reg);
      write_u32_at(out, row + 20, mask_word);
   }

   while (out.size() & 3u)
      out.push_back(0);
}

static void
shared_var_info(const struct glsl_type *type, unsigned *size, unsigned *align)
{
   assert(glsl_type_is_vector_or_scalar(type));
   const uint32_t comp_size = glsl_type_is_boolean(type)
      ? 4u : glsl_get_bit_size(type) / 8u;
   const unsigned length = glsl_get_vector_elements(type);
   *size = comp_size * length;
   *align = comp_size;
}

static bool
remove_non_compute_barriers_cb(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   (void)b;
   if (intr->intrinsic != nir_intrinsic_barrier)
      return false;
   const bool is_compute = data != NULL;
   if (is_compute) {
      if (nir_intrinsic_execution_scope(intr) != SCOPE_NONE)
         return false;
      if (nir_intrinsic_memory_scope(intr) == SCOPE_WORKGROUP ||
          nir_intrinsic_memory_scope(intr) == SCOPE_DEVICE ||
          nir_intrinsic_memory_scope(intr) == SCOPE_QUEUE_FAMILY)
         return false;
   }
   nir_instr_remove(&intr->instr);
   return true;
}

static nir_def *
deref_array_offset(nir_builder *b, nir_deref_instr *deref, nir_variable **out_var)
{
   nir_def *offset = nir_imm_int(b, 0);
   while (deref->deref_type != nir_deref_type_var) {
      assert(deref->deref_type == nir_deref_type_array);
      const unsigned stride = MAX2(glsl_get_aoa_size(deref->type), 1u);
      offset = nir_iadd(b, offset, nir_imul_imm(b, deref->arr.index.ssa, stride));
      deref = nir_deref_instr_parent(deref);
   }
   *out_var = deref->var;
   return offset;
}

static struct shader_heap_binding *
find_heap_binding(const struct shader_heap_layout *heap, const nir_variable *var)
{
   for (unsigned i = 0; i < heap->binding_count; ++i) {
      if (heap->bindings[i].set == var->data.descriptor_set && heap->bindings[i].binding == var->data.binding)
         return &heap->bindings[i];
   }
   return NULL;
}

static struct shader_heap_binding *
find_tex_binding(const struct shader_heap_layout *heap, nir_tex_instr *tex, nir_tex_src_type type,
                 nir_deref_instr **deref)
{
   const int source = nir_tex_instr_src_index(tex, type);

   if (source < 0)
      return NULL;
   *deref = nir_src_as_deref(tex->src[source].src);
   nir_variable *var = nir_deref_instr_get_variable(*deref);
   return var ? find_heap_binding(heap, var) : NULL;
}

static bool
find_elements_cb(nir_builder *b, nir_instr *instr, void *data)
{
   const struct shader_heap_layout *heap = static_cast<const struct shader_heap_layout *>(data);
   nir_deref_instr *deref = NULL;

   (void)b;
   if (instr->type != nir_instr_type_tex)
      return false;

   nir_tex_instr *tex = nir_instr_as_tex(instr);
   const struct shader_heap_binding *sampler = find_tex_binding(heap, tex, nir_tex_src_sampler_deref, &deref);
   struct shader_heap_binding *texture = find_tex_binding(heap, tex, nir_tex_src_texture_deref, &deref);
   if (!texture || (sampler && sampler->in_memory))
      return false;

   uint64_t index = 0;
   if (deref->deref_type == nir_deref_type_array)
      index = nir_src_is_const(deref->arr.index) ? nir_src_as_uint(deref->arr.index) : UINT64_MAX;
   if (index < 128u)
      texture->elements[index / 64u] |= 1ull << (index % 64u);
   else
      texture->dynamic = true;
   return false;
}

static void
move_constant_arrays_to_slots(nir_shader *nir, struct shader_heap_layout *heap)
{
   NIR_PASS(_, nir, nir_opt_copy_prop);
   NIR_PASS(_, nir, nir_opt_constant_folding);
   nir_shader_instructions_pass(nir, find_elements_cb, nir_metadata_all, heap);

   for (unsigned i = 0; i < heap->binding_count; ++i) {
      struct shader_heap_binding *binding = &heap->bindings[i];
      const unsigned slots = binding->elements[1] ? 64u + util_last_bit64(binding->elements[1])
                                                  : util_last_bit64(binding->elements[0]);

      if (!binding->in_memory || binding->dynamic || binding->set != heap->texture_set || !slots ||
          slots > heap->slot_count - heap->next_slot)
         continue;
      nir_foreach_variable_in_shader(var, nir) {
         if (var->data.descriptor_set == binding->set && var->data.binding == binding->binding)
            var->data.binding = heap->next_slot;
      }
      binding->binding = heap->next_slot;
      binding->count = slots;
      binding->in_memory = false;
      heap->next_slot += slots;
   }
}

static nir_def *
load_heap_handle(nir_builder *b, const struct shader_heap_layout *heap, const struct shader_heap_binding *binding,
                 nir_def *index, bool sampler)
{
   nir_def *ubo = nir_imm_int(b, 0);
   const unsigned entry = (binding->entry + 1u) * SHADER_HEAP_ENTRY_SIZE;
   nir_def *base = nir_load_ubo(b, 1, 64, ubo, nir_imm_int(b, entry), .align_mul = 8, .range = ~0u);
   nir_def *last = nir_load_ubo(b, 1, 32, ubo, nir_imm_int(b, entry + 8), .align_mul = 8, .range = ~0u);
   nir_def *null = nir_load_ubo(b, 1, 64, ubo, nir_imm_int(b, sampler ? 8 : 0), .align_mul = 8, .range = ~0u);

   index = nir_umin(b, index, last);
   nir_def *offset = nir_imul_imm(b, nir_u2u64(b, index), heap->descriptor_size);
   nir_def *address = nir_iadd_imm(b, nir_iadd(b, base, offset), heap->handle_offset);
   nir_def *handle = nir_load_global_constant(b, 1, 64, address, .align_mul = 8);
   return nir_bcsel(b, nir_ieq_imm(b, handle, 0), null, handle);
}

/* An instruction takes texture and sampler both from slots or both from memory, one in memory pulls the other along. */
static bool
lower_heap_tex_cb(nir_builder *b, nir_instr *instr, void *data)
{
   const struct shader_heap_layout *heap = static_cast<const struct shader_heap_layout *>(data);

   if (instr->type != nir_instr_type_tex)
      return false;

   nir_tex_instr *tex = nir_instr_as_tex(instr);
   const int sources[2] = { nir_tex_instr_src_index(tex, nir_tex_src_texture_deref),
                            nir_tex_instr_src_index(tex, nir_tex_src_sampler_deref) };
   const struct shader_heap_binding *bindings[2] = {};
   bool in_memory = false;

   for (unsigned i = 0; i < 2; ++i) {
      nir_variable *var = NULL;

      if (sources[i] < 0)
         continue;
      var = nir_deref_instr_get_variable(nir_src_as_deref(tex->src[sources[i]].src));
      bindings[i] = var ? find_heap_binding(heap, var) : NULL;
      assert(bindings[i]);
      if (!bindings[i])
         return false;
      in_memory |= bindings[i]->in_memory;
   }
   if (!in_memory)
      return false;

   b->cursor = nir_before_instr(instr);
   for (unsigned i = 0; i < 2; ++i) {
      if (sources[i] < 0)
         continue;
      nir_variable *var;
      nir_def *index = deref_array_offset(b, nir_src_as_deref(tex->src[sources[i]].src), &var);
      nir_def *handle = load_heap_handle(b, heap, bindings[i], index, i == 1);
      nir_src_rewrite(&tex->src[sources[i]].src, handle);
      tex->src[sources[i]].src_type = i ? nir_tex_src_sampler_handle : nir_tex_src_texture_handle;
   }
   tex->texture_index = 0;
   tex->sampler_index = 0;
   return true;
}

static enum pipe_format
fallback_image_format_for_var(const nir_variable *var)
{
   const struct glsl_type *t = glsl_without_array(var->type);
   switch (glsl_get_sampler_result_type(t)) {
   case GLSL_TYPE_UINT:
   case GLSL_TYPE_UINT16:
   case GLSL_TYPE_UINT8:
   case GLSL_TYPE_UINT64:
      return PIPE_FORMAT_R32_UINT;
   case GLSL_TYPE_INT:
   case GLSL_TYPE_INT16:
   case GLSL_TYPE_INT8:
   case GLSL_TYPE_INT64:
      return PIPE_FORMAT_R32_SINT;
   default:
      return PIPE_FORMAT_R32_FLOAT;
   }
}

/* Counters below buffers live in storage buffers, the rest in the images from image_base on. */
struct uav_counter_layout
{
   unsigned image_base;
   unsigned buffers;
};

/* The only parameter buffer holds the sample count of the render target. */
static bool
lower_parameter_cb(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   (void)data;
   if (intr->intrinsic != nir_intrinsic_load_deref)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   while (deref->deref_type != nir_deref_type_var && deref->deref_type != nir_deref_type_cast)
      deref = nir_deref_instr_parent(deref);
   if (deref->deref_type != nir_deref_type_cast)
      return false;

   nir_intrinsic_instr *descriptor = nir_src_as_intrinsic(deref->parent);
   if (!descriptor || descriptor->intrinsic != nir_intrinsic_load_vulkan_descriptor)
      return false;
   nir_intrinsic_instr *index = nir_src_as_intrinsic(descriptor->src[0]);
   if (!index || index->intrinsic != nir_intrinsic_vulkan_resource_index ||
       nir_intrinsic_desc_set(index) != D3D10UMD_DESC_SET_PARAMETER)
      return false;

   assert(intr->def.num_components == 1 && intr->def.bit_size == 32);
   b->cursor = nir_before_instr(&intr->instr);
   /* FIXME: drivers without the count always get a single sample */
   nir_def_replace(&intr->def, b->shader->options && b->shader->options->has_rasterization_samples ?
                               nir_load_rasterization_samples_amd(b) : nir_imm_int(b, 1));
   return true;
}

static bool
lower_vk_resources_cb(nir_builder *b, nir_instr *instr, void *data)
{
   const struct uav_counter_layout *counters = static_cast<const struct uav_counter_layout *>(data);
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);
   b->cursor = nir_before_instr(instr);

   switch (intrin->intrinsic) {
   case nir_intrinsic_vulkan_resource_index: {
      const unsigned desc_set = nir_intrinsic_desc_set(intrin);
      const unsigned binding = nir_intrinsic_binding(intrin);
      unsigned base_slot = binding;
      if (desc_set == D3D10UMD_DESC_SET_CBV)
         base_slot = Shader_pipe_constant_buffer_index(binding);
      nir_def *slot = nir_iadd_imm(b, intrin->src[0].ssa, base_slot);
      nir_def_rewrite_uses(&intrin->def, nir_vec2(b, slot, nir_imm_int(b, 0)));
      nir_instr_remove(instr);
      return true;
   }
   case nir_intrinsic_vulkan_resource_reindex: {
      nir_def *base = intrin->src[0].ssa;
      nir_def *delta = intrin->src[1].ssa;
      nir_def *slot = nir_iadd(b, nir_channel(b, base, 0), delta);
      nir_def_rewrite_uses(&intrin->def, nir_vec2(b, slot, nir_channel(b, base, 1)));
      nir_instr_remove(instr);
      return true;
   }
   case nir_intrinsic_load_vulkan_descriptor:
      nir_def_rewrite_uses(&intrin->def, intrin->src[0].ssa);
      nir_instr_remove(instr);
      return true;

   case nir_intrinsic_image_deref_load:
   case nir_intrinsic_image_deref_store:
   case nir_intrinsic_image_deref_atomic:
   case nir_intrinsic_image_deref_atomic_swap:
   case nir_intrinsic_image_deref_size:
   case nir_intrinsic_image_deref_samples: {
      nir_deref_instr *deref = nir_src_as_deref(intrin->src[0]);
      nir_variable *var = NULL;
      nir_def *arr_off = deref_array_offset(b, deref, &var);
      unsigned base = var->data.binding;
      if (var->data.descriptor_set == D3D10UMD_DESC_SET_UAV_COUNTER) {
         if (base < counters->buffers) {
            assert(intrin->intrinsic == nir_intrinsic_image_deref_atomic);
            assert(intrin->def.bit_size == 32);
            nir_def *value = nir_ssbo_atomic(b, 32, nir_iadd_imm(b, arr_off, base),
                                             nir_imul_imm(b, nir_channel(b, intrin->src[1].ssa, 0), 4),
                                             intrin->src[3].ssa,
                                             .atomic_op = nir_intrinsic_atomic_op(intrin));
            nir_def_rewrite_uses(&intrin->def, value);
            nir_instr_remove(instr);
            return true;
         }
         base = base - counters->buffers + counters->image_base;
      }
      if (nir_intrinsic_has_format(intrin) &&
          nir_intrinsic_format(intrin) == PIPE_FORMAT_NONE) {
         nir_intrinsic_set_format(intrin, fallback_image_format_for_var(var));
      }
      nir_def *img_idx = nir_iadd_imm(b, arr_off, base);
      nir_rewrite_image_intrinsic(intrin, img_idx, nir_image_intrinsic_type_default);
      nir_intrinsic_set_range_base(intrin, 0);
      return true;
   }
   default:
      return false;
   }
}

/* True when the index that the source adds to the slot differs from thread to thread or from draw to draw. */
static bool
fold_tex_offset(nir_tex_instr *tex, nir_tex_src_type type, unsigned *slot)
{
   const int index = nir_tex_instr_src_index(tex, type);

   if (index < 0)
      return false;
   if (!nir_src_is_const(tex->src[index].src))
      return true;
   *slot += nir_src_as_uint(tex->src[index].src);
   nir_tex_instr_remove_src(tex, index);
   return false;
}

static bool
mark_indexed_access_cb(nir_builder *b, nir_instr *instr, void *data)
{
   (void)b;
   (void)data;

   if (instr->type == nir_instr_type_tex) {
      nir_tex_instr *tex = nir_instr_as_tex(instr);

      tex->texture_non_uniform = fold_tex_offset(tex, nir_tex_src_texture_offset, &tex->texture_index) ||
                                 nir_tex_instr_src_index(tex, nir_tex_src_texture_handle) >= 0;
      tex->sampler_non_uniform = fold_tex_offset(tex, nir_tex_src_sampler_offset, &tex->sampler_index) ||
                                 nir_tex_instr_src_index(tex, nir_tex_src_sampler_handle) >= 0;
      return tex->texture_non_uniform || tex->sampler_non_uniform;
   }
   if (instr->type != nir_instr_type_intrinsic)
      return false;

   nir_intrinsic_instr *intrin = nir_instr_as_intrinsic(instr);

   switch (intrin->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_get_ssbo_size:
   case nir_intrinsic_image_load:
   case nir_intrinsic_image_store:
   case nir_intrinsic_image_atomic:
   case nir_intrinsic_image_atomic_swap:
   case nir_intrinsic_image_size:
   case nir_intrinsic_image_samples:
      if (nir_src_is_const(intrin->src[0]))
         return false;
      nir_intrinsic_set_access(intrin, (enum gl_access_qualifier)(nir_intrinsic_access(intrin) | ACCESS_NON_UNIFORM));
      return true;
   default:
      return false;
   }
}

/* Every thread reaches the resource that its own index selects, also when the shader does not declare the index as
 * non-uniform. Buffers read and written through SSBO instructions already use one index for each thread. */
static void
lower_indexed_access(nir_shader *nir)
{
   bool indexed = false;

   NIR_PASS(indexed, nir, nir_shader_instructions_pass, mark_indexed_access_cb, nir_metadata_all, NULL);
   if (!indexed)
      return;

   nir_lower_non_uniform_access_options options = {};
   options.types = (enum nir_lower_non_uniform_access_type)(
      nir_lower_non_uniform_ubo_access | nir_lower_non_uniform_texture_access | nir_lower_non_uniform_texture_query |
      nir_lower_non_uniform_image_access | nir_lower_non_uniform_image_query | nir_lower_non_uniform_get_ssbo_size);
   NIR_PASS(_, nir, nir_opt_non_uniform_access);
   NIR_PASS(_, nir, nir_lower_non_uniform_access, &options);
}

static void
optimize_d3d_nir(nir_shader *nir)
{
   bool progress;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_lower_vars_to_ssa);
      NIR_PASS(progress, nir, nir_opt_copy_prop_vars);
      NIR_PASS(progress, nir, nir_opt_dead_write_vars);
      if (nir->options && nir->options->lower_to_scalar) {
         NIR_PASS(progress, nir, nir_lower_alu_to_scalar,
                  nir->options->lower_to_scalar_filter, NULL);
         NIR_PASS(progress, nir, nir_lower_phis_to_scalar, NULL, NULL);
      }
      NIR_PASS(progress, nir, nir_lower_alu);
      NIR_PASS(progress, nir, nir_lower_pack);
      NIR_PASS(progress, nir, nir_opt_copy_prop);
      NIR_PASS(progress, nir, nir_opt_remove_phis);
      NIR_PASS(progress, nir, nir_opt_dce);
      NIR_PASS(progress, nir, nir_opt_if, nir_opt_if_optimize_phi_true_false);
      NIR_PASS(progress, nir, nir_opt_dead_cf);
      NIR_PASS(progress, nir, nir_opt_cse);
      NIR_PASS(progress, nir, nir_opt_algebraic);
      NIR_PASS(progress, nir, nir_opt_constant_folding);
      NIR_PASS(progress, nir, nir_opt_undef);
      if (nir->options && nir->options->max_unroll_iterations)
         NIR_PASS(progress, nir, nir_opt_loop_unroll);
   } while (progress);
}

void
ShaderNIRSetTessellationModes(nir_shader *nir,
                              unsigned tess_output_prim,
                              unsigned tess_partitioning)
{
   if (nir->info.stage != MESA_SHADER_TESS_EVAL)
      return;

   nir->info.tess.point_mode = (tess_output_prim == VKD3D_SHADER_TESSELLATOR_OUTPUT_POINT);
   /* draw_tess passes !vertex_order_cw (i.e. nir->info.tess.ccw) to CHWTessellator::tes_vertex_order_cw. */
   nir->info.tess.ccw = (tess_output_prim == VKD3D_SHADER_TESSELLATOR_OUTPUT_TRIANGLE_CW);

   switch (tess_partitioning) {
   case VKD3D_SHADER_TESSELLATOR_PARTITIONING_FRACTIONAL_ODD:
      nir->info.tess.spacing = TESS_SPACING_FRACTIONAL_ODD;
      break;
   case VKD3D_SHADER_TESSELLATOR_PARTITIONING_FRACTIONAL_EVEN:
      nir->info.tess.spacing = TESS_SPACING_FRACTIONAL_EVEN;
      break;
   case VKD3D_SHADER_TESSELLATOR_PARTITIONING_INTEGER:
   case VKD3D_SHADER_TESSELLATOR_PARTITIONING_POW2:
   default:
      nir->info.tess.spacing = TESS_SPACING_EQUAL;
      break;
   }
}

static const struct vkd3d_shader_compile_option shader_nir_compile_options[] = {
   { VKD3D_SHADER_COMPILE_OPTION_API_VERSION, VKD3D_SHADER_API_VERSION_1_15 },
   { VKD3D_SHADER_COMPILE_OPTION_STRIP_DEBUG, 1 },
   { VKD3D_SHADER_COMPILE_OPTION_ORDINARY_DISTANCE_INPUTS, 1 },
   { VKD3D_SHADER_COMPILE_OPTION_BUFFER_UAV, VKD3D_SHADER_COMPILE_OPTION_BUFFER_UAV_STORAGE_TEXEL_BUFFER },
   { VKD3D_SHADER_COMPILE_OPTION_TYPED_UAV, VKD3D_SHADER_COMPILE_OPTION_TYPED_UAV_READ_FORMAT_UNKNOWN },
   { VKD3D_SHADER_COMPILE_OPTION_FRAGMENT_COORDINATE_ORIGIN, VKD3D_SHADER_COMPILE_OPTION_FRAGMENT_COORDINATE_ORIGIN_UPPER_LEFT },
   { VKD3D_SHADER_COMPILE_OPTION_FEATURE,
     VKD3D_SHADER_COMPILE_OPTION_FEATURE_INT64 |
     VKD3D_SHADER_COMPILE_OPTION_FEATURE_FLOAT64 |
     VKD3D_SHADER_COMPILE_OPTION_FEATURE_ZERO_INITIALIZE_WORKGROUP_MEMORY },
};

bool
ShaderNIRIsDxil(const UINT *pShaderCode)
{
   return pShaderCode && pShaderCode[1] >= 6 && pShaderCode[2] == TAG_DXIL_CHUNK;
}

bool
ShaderNIRWrapDxbc(const UINT *pShaderCode,
                  mesa_shader_stage stage,
                  const D3D10DDIARG_SIGNATURE_ENTRY *in_entries, UINT in_count,
                  const D3D10DDIARG_SIGNATURE_ENTRY *out_entries, UINT out_count,
                  const D3D10DDIARG_SIGNATURE_ENTRY *patch_entries, UINT patch_count,
                  const struct shader_streams *streams,
                  struct vkd3d_shader_code *dxbc)
{
   memset(dxbc, 0, sizeof(*dxbc));
   if (!pShaderCode || pShaderCode[1] < 2)
      return false;

   const UINT ver = pShaderCode[0];
   const UINT prog_type = (ver >> 16) & 0xffffu;
   const UINT major = (ver >> 4) & 0xfu;

   const bool dxil = ShaderNIRIsDxil(pShaderCode);
   const PsSystemOutputScan ps_scan =
      (prog_type == 0u && !dxil) ? scan_ps_system_outputs(pShaderCode)
                                 : PsSystemOutputScan{ VKD3D_SHADER_SV_DEPTH, false };

   std::vector<uint8_t> isgn_buf, osgn_buf, pcsg_buf;
   struct vkd3d_shader_dxbc_section_desc sections[4];
   size_t num_sections = 0;

   if (stage != MESA_SHADER_COMPUTE) {
      build_signature_chunk(isgn_buf, in_entries, in_count, prog_type, false, false, ps_scan);
      build_signature_chunk(osgn_buf, out_entries, out_count, prog_type, true, false, ps_scan,
                            streams->output_streams);

      sections[num_sections].tag = TAG_ISGN_CHUNK;
      sections[num_sections].data.code = isgn_buf.data();
      sections[num_sections].data.size = isgn_buf.size();
      ++num_sections;

      sections[num_sections].tag = streams->output_streams ? TAG_OSG5_CHUNK : TAG_OSGN_CHUNK;
      sections[num_sections].data.code = osgn_buf.data();
      sections[num_sections].data.size = osgn_buf.size();
      ++num_sections;

      if (stage == MESA_SHADER_TESS_CTRL || stage == MESA_SHADER_TESS_EVAL) {
         build_signature_chunk(pcsg_buf, patch_entries, patch_count, prog_type, false, true, ps_scan);
         sections[num_sections].tag = TAG_PCSG_CHUNK;
         sections[num_sections].data.code = pcsg_buf.data();
         sections[num_sections].data.size = pcsg_buf.size();
         ++num_sections;
      }
   }

   sections[num_sections].tag = dxil ? TAG_DXIL_CHUNK : (major >= 5u) ? TAG_SHEX_CHUNK : TAG_SHDR_CHUNK;
   sections[num_sections].data.code = pShaderCode;
   sections[num_sections].data.size = (size_t)pShaderCode[1] * sizeof(UINT);
   ++num_sections;

   return vkd3d_shader_serialize_dxbc(num_sections, sections, dxbc, NULL) >= 0;
}

bool
ShaderNIRScan(const struct vkd3d_shader_code *dxbc,
              enum vkd3d_shader_source_type source_type,
              mesa_shader_stage stage,
              struct vkd3d_shader_scan_descriptor_info *descriptors,
              struct vkd3d_shader_scan_hull_shader_tessellation_info *hs_tess_info)
{
   memset(descriptors, 0, sizeof(*descriptors));
   descriptors->type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_DESCRIPTOR_INFO;
   if (stage == MESA_SHADER_TESS_CTRL && hs_tess_info) {
      memset(hs_tess_info, 0, sizeof(*hs_tess_info));
      hs_tess_info->type = VKD3D_SHADER_STRUCTURE_TYPE_SCAN_HULL_SHADER_TESSELLATION_INFO;
      descriptors->next = hs_tess_info;
   }

   struct vkd3d_shader_compile_info scan_info = {};
   scan_info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
   scan_info.next = descriptors;
   scan_info.source = *dxbc;
   scan_info.source_type = source_type;
   scan_info.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
   scan_info.options = shader_nir_compile_options;
   scan_info.option_count = ARRAY_SIZE(shader_nir_compile_options);
   scan_info.log_level = VKD3D_SHADER_LOG_WARNING;

   char *scan_msgs = NULL;
   const int scan_ret = vkd3d_shader_scan(&scan_info, &scan_msgs);
   if (scan_msgs) {
      if (scan_ret < 0)
         DebugPrintf("ShaderCompileNIR scan error (%d): %s\n", scan_ret, scan_msgs);
      vkd3d_shader_free_messages(scan_msgs);
   }
   return scan_ret >= 0;
}

bool
ShaderNIRCompileSpirv(const struct vkd3d_shader_code *dxbc,
                      enum vkd3d_shader_source_type source_type,
                      mesa_shader_stage stage,
                      const struct vkd3d_shader_resource_binding *bindings, unsigned binding_count,
                      const struct vkd3d_shader_uav_counter_binding *uav_counters, unsigned uav_counter_count,
                      const struct vkd3d_shader_push_constant_buffer *push_constants, unsigned push_constant_count,
                      const struct shader_streams *streams,
                      struct vkd3d_shader_code *spirv)
{
   struct vkd3d_shader_compile_option options[ARRAY_SIZE(shader_nir_compile_options) + 1];

   memcpy(options, shader_nir_compile_options, sizeof(shader_nir_compile_options));
   options[ARRAY_SIZE(shader_nir_compile_options)] = { VKD3D_SHADER_COMPILE_OPTION_RASTERISED_STREAM, streams->rasterized };

   static const enum vkd3d_shader_spirv_extension spirv_exts[] = {
      VKD3D_SHADER_SPIRV_EXTENSION_EXT_DEMOTE_TO_HELPER_INVOCATION,
      VKD3D_SHADER_SPIRV_EXTENSION_EXT_DESCRIPTOR_INDEXING,
      VKD3D_SHADER_SPIRV_EXTENSION_EXT_STENCIL_EXPORT,
      VKD3D_SHADER_SPIRV_EXTENSION_EXT_VIEWPORT_INDEX_LAYER,
   };

   memset(spirv, 0, sizeof(*spirv));

   struct vkd3d_shader_spirv_domain_shader_target_info ds_target = {};
   ds_target.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_DOMAIN_SHADER_TARGET_INFO;
   ds_target.output_primitive = VKD3D_SHADER_TESSELLATOR_OUTPUT_TRIANGLE_CW;
   ds_target.partitioning = VKD3D_SHADER_TESSELLATOR_PARTITIONING_INTEGER;

   struct vkd3d_shader_spirv_target_info spirv_target = {};
   spirv_target.type = VKD3D_SHADER_STRUCTURE_TYPE_SPIRV_TARGET_INFO;
   spirv_target.next = (stage == MESA_SHADER_TESS_EVAL) ? &ds_target : NULL;
   spirv_target.entry_point = "main";
   spirv_target.environment = VKD3D_SHADER_SPIRV_ENVIRONMENT_VULKAN_1_0;
   spirv_target.extensions = spirv_exts;
   spirv_target.extension_count = ARRAY_SIZE(spirv_exts);

   struct vkd3d_shader_interface_info iface_info = {};
   iface_info.type = VKD3D_SHADER_STRUCTURE_TYPE_INTERFACE_INFO;
   iface_info.next = &spirv_target;
   iface_info.bindings = binding_count ? bindings : NULL;
   iface_info.binding_count = binding_count;
   iface_info.push_constant_buffers = push_constant_count ? push_constants : NULL;
   iface_info.push_constant_buffer_count = push_constant_count;
   iface_info.uav_counters = uav_counter_count ? uav_counters : NULL;
   iface_info.uav_counter_count = uav_counter_count;

   struct vkd3d_shader_parameter1 samples_parameter = {};
   samples_parameter.name = VKD3D_SHADER_PARAMETER_NAME_RASTERIZER_SAMPLE_COUNT;
   samples_parameter.type = VKD3D_SHADER_PARAMETER_TYPE_BUFFER;
   samples_parameter.data_type = VKD3D_SHADER_PARAMETER_DATA_TYPE_UINT32;
   samples_parameter.u.buffer.set = D3D10UMD_DESC_SET_PARAMETER;

   struct vkd3d_shader_parameter_info parameter_info = {};
   parameter_info.type = VKD3D_SHADER_STRUCTURE_TYPE_PARAMETER_INFO;
   parameter_info.next = iface_info.next;
   parameter_info.parameter_count = 1;
   parameter_info.parameters = &samples_parameter;
   if (stage == MESA_SHADER_FRAGMENT)
      iface_info.next = &parameter_info;

   struct vkd3d_shader_compile_info compile_info = {};
   compile_info.type = VKD3D_SHADER_STRUCTURE_TYPE_COMPILE_INFO;
   compile_info.next = &iface_info;
   compile_info.source = *dxbc;
   compile_info.source_type = source_type;
   compile_info.target_type = VKD3D_SHADER_TARGET_SPIRV_BINARY;
   compile_info.options = options;
   compile_info.option_count = ARRAY_SIZE(options);
   compile_info.log_level = VKD3D_SHADER_LOG_WARNING;

   char *compile_msgs = NULL;
   const int comp_ret = vkd3d_shader_compile(&compile_info, spirv, &compile_msgs);
   if (compile_msgs) {
      if (comp_ret < 0)
         DebugPrintf("ShaderCompileNIR compile error (%d): %s\n", comp_ret, compile_msgs);
      vkd3d_shader_free_messages(compile_msgs);
   }
   if (comp_ret < 0) {
      memset(spirv, 0, sizeof(*spirv));
      return false;
   }
   if (!spirv->code || (spirv->size % 4) != 0) {
      vkd3d_shader_free_shader_code(spirv);
      memset(spirv, 0, sizeof(*spirv));
      return false;
   }
   return true;
}

/* The register components that hold the values of one kind, in the order of the array that replaced them. */
struct value_slots
{
   unsigned count;
   uint8_t registers[PIPE_MAX_CLIP_OR_CULL_DISTANCE_COUNT];
   uint8_t components[PIPE_MAX_CLIP_OR_CULL_DISTANCE_COUNT];
   nir_variable *variables[PIPE_MAX_CLIP_OR_CULL_DISTANCE_COUNT];
};

static const struct
{
   unsigned name;
   int location;
} index_values[3] = {
   { D3D10_SB_NAME_RENDER_TARGET_ARRAY_INDEX, VARYING_SLOT_LAYER },
   { D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX, VARYING_SLOT_VIEWPORT },
   { D3D10_SB_NAME_PRIMITIVE_ID, VARYING_SLOT_PRIMITIVE_ID },
};

struct value_layout
{
   struct value_slots outputs[2];
   struct value_slots indices[3];
   nir_variable *rasterized;
};

static unsigned
output_stream(const struct shader_streams *streams, unsigned index)
{
   return streams->output_streams ? streams->output_streams[index] : 0;
}

static void
find_value_slots(const D3D10DDIARG_SIGNATURE_ENTRY *entries, unsigned count, unsigned name,
                 const struct shader_streams *streams, struct value_slots *slots)
{
   uint8_t masks[PIPE_MAX_SHADER_OUTPUTS] = {};

   for (unsigned i = 0; i < count; ++i) {
      if (output_stream(streams, i) != streams->rasterized)
         continue;
      if (entries[i].SystemValue == name && entries[i].Register < ARRAY_SIZE(masks))
         masks[entries[i].Register] |= entries[i].Mask & 0xfu;
   }
   for (unsigned i = 0; i < count; ++i) {
      const unsigned reg = entries[i].Register;

      if (entries[i].SystemValue != name || reg >= ARRAY_SIZE(masks) ||
          output_stream(streams, i) != streams->rasterized)
         continue;
      u_foreach_bit(component, masks[reg]) {
         if (slots->count == ARRAY_SIZE(slots->registers))
            return;
         slots->registers[slots->count] = (uint8_t)reg;
         slots->components[slots->count++] = (uint8_t)component;
      }
      masks[reg] = 0;
   }
}

static nir_deref_instr *
build_value_deref(nir_builder *b, struct value_slots *slots, unsigned index, nir_variable *array,
                  nir_deref_instr *vertex)
{
   nir_variable *var = slots->variables[index];

   if (!var) {
      const struct glsl_type *type = glsl_type_is_array(array->type) ? glsl_float_type() : array->type;

      if (vertex)
         type = glsl_array_type(type, glsl_get_length(array->type), 0);
      var = nir_variable_clone(array, b->shader);
      var->type = type;
      var->data.compact = false;
      var->data.location = VARYING_SLOT_VAR0 + slots->registers[index];
      var->data.location_frac = slots->components[index];
      nir_shader_add_variable(b->shader, var);
      slots->variables[index] = var;
   }

   nir_deref_instr *deref = nir_build_deref_var(b, var);
   return vertex ? nir_build_deref_array(b, deref, vertex->arr.index.ssa) : deref;
}

static bool
lower_system_values_cb(nir_builder *b, nir_intrinsic_instr *intr, void *data)
{
   struct value_layout *layout = static_cast<struct value_layout *>(data);

   if (intr->intrinsic != nir_intrinsic_load_deref && intr->intrinsic != nir_intrinsic_store_deref)
      return false;

   nir_deref_instr *deref = nir_src_as_deref(intr->src[0]);
   nir_variable *array = nir_deref_instr_get_variable(deref);

   if (array && array->data.mode == nir_var_shader_out && intr->intrinsic == nir_intrinsic_store_deref) {
      for (unsigned i = 0; i < ARRAY_SIZE(index_values); ++i) {
         if (array->data.location != index_values[i].location || !layout->indices[i].count)
            continue;
         b->cursor = nir_before_instr(&intr->instr);
         nir_store_deref(b, build_value_deref(b, &layout->indices[i], 0, array, NULL), intr->src[1].ssa, 0x1);
         return true;
      }
   }
   if (!array || array->data.mode != nir_var_shader_out ||
       (array->data.location != VARYING_SLOT_CLIP_DIST0 && array->data.location != VARYING_SLOT_CULL_DIST0) ||
       array == layout->rasterized)
      return false;
   assert(deref->deref_type == nir_deref_type_array && nir_src_is_const(deref->arr.index));

   const unsigned kind = array->data.location == VARYING_SLOT_CULL_DIST0;
   const unsigned index = nir_src_as_uint(deref->arr.index);
   struct value_slots *slots = &layout->outputs[kind];
   nir_deref_instr *vertex = nir_deref_instr_parent(deref);

   assert(index < slots->count);
   if (index >= slots->count)
      return false;
   if (vertex->deref_type == nir_deref_type_var)
      vertex = NULL;
   b->cursor = nir_before_instr(&intr->instr);
   if (intr->intrinsic == nir_intrinsic_store_deref && layout->rasterized) {
      const unsigned first = kind ? layout->outputs[0].count : 0;

      nir_store_deref(b, nir_build_deref_array_imm(b, nir_build_deref_var(b, layout->rasterized), first + index),
                      intr->src[1].ssa, 0x1);
   }
   nir_src_rewrite(&intr->src[0], &build_value_deref(b, slots, index, array, vertex)->def);
   return true;
}

/* Other stages and stream output find the values that the rasterizer interprets by their register, like every other
 * element. The rasterizer finds the distances in a single array that starts with the clip distances. */
static void
lower_system_values(nir_shader *nir, const struct shader_signatures *signatures)
{
   const mesa_shader_stage stage = nir->info.stage;
   struct value_layout layout = {};
   bool progress = false;

   if (stage == MESA_SHADER_COMPUTE || stage == MESA_SHADER_FRAGMENT)
      return;
   find_value_slots(signatures->outputs, signatures->output_count, D3D10_SB_NAME_CLIP_DISTANCE, &signatures->streams,
                    &layout.outputs[0]);
   find_value_slots(signatures->outputs, signatures->output_count, D3D10_SB_NAME_CULL_DISTANCE, &signatures->streams,
                    &layout.outputs[1]);

   if (stage != MESA_SHADER_TESS_CTRL) {
      for (unsigned i = 0; i < ARRAY_SIZE(index_values); ++i)
         find_value_slots(signatures->outputs, signatures->output_count, index_values[i].name, &signatures->streams,
                          &layout.indices[i]);
   }

   const unsigned rasterized = layout.outputs[0].count + layout.outputs[1].count;
   if (stage != MESA_SHADER_TESS_CTRL && rasterized) {
      assert(rasterized <= PIPE_MAX_CLIP_OR_CULL_DISTANCE_COUNT);
      layout.rasterized = nir_variable_create(nir, nir_var_shader_out, glsl_array_type(glsl_float_type(), rasterized, 0),
                                              "distances");
      layout.rasterized->data.location = VARYING_SLOT_CLIP_DIST0;
      layout.rasterized->data.compact = true;
      layout.rasterized->data.stream = signatures->streams.rasterized;
      nir->info.clip_distance_array_size = layout.outputs[0].count;
      nir->info.cull_distance_array_size = layout.outputs[1].count;
   }
   NIR_PASS(progress, nir, nir_shader_intrinsics_pass, lower_system_values_cb, nir_metadata_control_flow, &layout);
   if (!progress && !layout.rasterized)
      return;
   nir_remove_dead_derefs(nir);
   nir_foreach_variable_with_modes_safe(var, nir, nir_var_shader_out) {
      if (var != layout.rasterized &&
          (var->data.location == VARYING_SLOT_CLIP_DIST0 || var->data.location == VARYING_SLOT_CULL_DIST0))
         exec_node_remove(&var->node);
   }
}

/* Finds the output that holds each register that stream output can name. */
void
ShaderNIRMapOutputs(nir_shader *nir, const struct shader_signatures *signatures,
                    uint8_t slots[D3D10UMD_MAX_STREAMS][D3D10UMD_MAX_STREAM_REGISTERS])
{
   memset(slots, 0xff, D3D10UMD_MAX_STREAMS * sizeof(*slots));
   nir_foreach_shader_out_variable(var, nir) {
      if (var->data.driver_location >= PIPE_MAX_SHADER_OUTPUTS)
         continue;
      for (unsigned i = 0; i < signatures->output_count; ++i) {
         const D3D10DDIARG_SIGNATURE_ENTRY &e = signatures->outputs[i];
         const unsigned stream = output_stream(&signatures->streams, i);
         const bool position = e.SystemValue == D3D10_SB_NAME_POSITION && stream == signatures->streams.rasterized;
         const int location = position ? (int)VARYING_SLOT_POS : (int)(VARYING_SLOT_VAR0 + e.Register);

         if (e.Register < D3D10UMD_MAX_STREAM_REGISTERS && stream < D3D10UMD_MAX_STREAMS &&
             (int)var->data.location == location)
            slots[stream][e.Register] = (uint8_t)var->data.driver_location;
      }
   }
}

nir_shader *
ShaderNIRFromSpirv(struct pipe_screen *screen,
                   mesa_shader_stage stage,
                   const struct vkd3d_shader_code *spirv,
                   const struct shader_signatures *signatures,
                   uint8_t vs_input_driver_loc[PIPE_MAX_ATTRIBS],
                   unsigned *num_vs_inputs,
                   unsigned uav_counter_image_base,
                   unsigned uav_counter_buffers,
                   struct shader_heap_layout *heap)
{
   struct spirv_to_nir_options vtn_opts = {};
   vtn_opts.environment = NIR_SPIRV_VULKAN;
   vtn_opts.ubo_addr_format = nir_address_format_32bit_index_offset;
   vtn_opts.ssbo_addr_format = nir_address_format_32bit_index_offset;
   vtn_opts.shared_addr_format = nir_address_format_32bit_offset;
   vtn_opts.skip_os_break_in_debug_build = true;

   const nir_shader_compiler_options *nir_opts = screen->nir_options[stage];
   nir_shader *nir = spirv_to_nir(static_cast<const uint32_t *>(spirv->code),
                                  spirv->size / sizeof(uint32_t),
                                  NULL, stage, "main", &vtn_opts, nir_opts);
   if (!nir)
      return NULL;

   nir->info.separate_shader = true;

   if (stage == MESA_SHADER_FRAGMENT) {
      nir->info.fs.sample_mask_in_all_samples = true;
      nir->info.fs.frag_coord_at_center = true;
      nir_foreach_variable_with_modes(var, nir, nir_var_shader_in | nir_var_system_value) {
         const bool position = var->data.mode == nir_var_system_value ?
                               var->data.location == SYSTEM_VALUE_FRAG_COORD :
                               var->data.location == VARYING_SLOT_POS;
         if (position && var->data.sample) {
            nir->info.fs.frag_coord_at_center = false;
            nir->info.fs.uses_sample_shading = true;
         }
      }
   }

   NIR_PASS(_, nir, nir_lower_variable_initializers, nir_var_function_temp);
   NIR_PASS(_, nir, nir_lower_returns);
   NIR_PASS(_, nir, nir_inline_functions);
   NIR_PASS(_, nir, nir_opt_copy_prop);
   NIR_PASS(_, nir, nir_opt_constant_folding);
   NIR_PASS(_, nir, nir_opt_deref);
   nir_remove_non_entrypoints(nir);
   NIR_PASS(_, nir, nir_lower_variable_initializers, (nir_variable_mode)~0);
   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_split_per_member_structs);
   NIR_PASS(_, nir, nir_remove_dead_variables,
            nir_var_shader_in | nir_var_shader_out | nir_var_system_value, NULL);

   if (stage == MESA_SHADER_FRAGMENT) {
      NIR_PASS(_, nir, nir_shader_intrinsics_pass, lower_parameter_cb, nir_metadata_control_flow, NULL);
      NIR_PASS(_, nir, nir_opt_dce);
      nir_foreach_variable_with_modes_safe(var, nir, nir_var_mem_ubo) {
         if (var->data.descriptor_set == D3D10UMD_DESC_SET_PARAMETER)
            exec_node_remove(&var->node);
      }
   }

   if (stage != MESA_SHADER_TESS_CTRL) {
      NIR_PASS(_, nir, nir_shader_intrinsics_pass, remove_non_compute_barriers_cb,
               nir_metadata_control_flow,
               stage == MESA_SHADER_COMPUTE ? (void *)(uintptr_t)1 : NULL);
   }

   nir_lower_sysvals_to_varyings_options sysvals_opts = {};
   sysvals_opts.frag_coord = !screen->caps.fs_position_is_sysval;
   sysvals_opts.point_coord = !screen->caps.fs_point_is_sysval;
   sysvals_opts.layer_id = true;
   sysvals_opts.primitive_id = (stage == MESA_SHADER_FRAGMENT);
   NIR_PASS(_, nir, nir_lower_sysvals_to_varyings, &sysvals_opts);

   NIR_PASS(_, nir, nir_lower_system_values);
   NIR_PASS(_, nir, nir_lower_is_helper_invocation);

   nir_lower_compute_system_values_options cs_sv_opts = {};
   NIR_PASS(_, nir, nir_lower_compute_system_values, &cs_sv_opts);

   NIR_PASS(_, nir, nir_lower_io_vars_to_temporaries,
            nir_shader_get_entrypoint(nir),
            nir_var_shader_out | nir_var_shader_in);
   NIR_PASS(_, nir, nir_split_var_copies);
   NIR_PASS(_, nir, nir_lower_global_vars_to_local);
   NIR_PASS(_, nir, nir_lower_memcpy);

   NIR_PASS(_, nir, nir_lower_explicit_io,
            nir_var_mem_ubo | nir_var_mem_ssbo,
            nir_address_format_32bit_index_offset);

   struct uav_counter_layout counters = { uav_counter_image_base, uav_counter_buffers };
   NIR_PASS(_, nir, nir_shader_instructions_pass, lower_vk_resources_cb,
            nir_metadata_control_flow, &counters);

   if (heap) {
      move_constant_arrays_to_slots(nir, heap);
      NIR_PASS(_, nir, nir_shader_instructions_pass, lower_heap_tex_cb, nir_metadata_control_flow, heap);
      NIR_PASS(_, nir, nir_opt_dce);
   }
   NIR_PASS(_, nir, nir_lower_samplers);

   if (stage == MESA_SHADER_COMPUTE) {
      NIR_PASS(_, nir, nir_lower_vars_to_explicit_types, nir_var_mem_shared, shared_var_info);
      NIR_PASS(_, nir, nir_lower_explicit_io, nir_var_mem_shared, nir_address_format_32bit_offset);
   }

   if (stage == MESA_SHADER_VERTEX || stage == MESA_SHADER_GEOMETRY) {
      NIR_PASS(_, nir, nir_lower_io_array_vars_to_elements_no_indirects, false);
   } else if (stage == MESA_SHADER_FRAGMENT) {
      NIR_PASS(_, nir, nir_lower_io_array_vars_to_elements_no_indirects, true);
   } else if (stage == MESA_SHADER_TESS_CTRL) {
      NIR_PASS(_, nir, nir_lower_array_deref_of_vec, nir_var_shader_out, NULL,
               (nir_lower_array_deref_of_vec_options)(
                  nir_lower_direct_array_deref_of_vec_store |
                  nir_lower_indirect_array_deref_of_vec_store));
   }

   nir_lower_tex_options tex_opts = {};
   tex_opts.lower_tg4_offsets = true;
   NIR_PASS(_, nir, nir_lower_tex, &tex_opts);

   if (nir_opts && nir_opts->lower_int64_options)
      NIR_PASS(_, nir, nir_lower_int64);

   optimize_d3d_nir(nir);
   lower_indexed_access(nir);
   NIR_PASS(_, nir, nir_lower_var_copies);
   NIR_PASS(_, nir, nir_remove_dead_variables,
            nir_var_function_temp | nir_var_shader_temp, NULL);
   NIR_PASS(_, nir, nir_opt_dce);
   lower_system_values(nir, signatures);

   for (unsigned i = 0; i < PIPE_MAX_ATTRIBS; ++i)
      vs_input_driver_loc[i] = 0xffu;
   *num_vs_inputs = 0;

   if (stage == MESA_SHADER_VERTEX) {
      unsigned next_loc = 0;
      uint64_t registers = 0;
      static_assert(PIPE_MAX_ATTRIBS <= 64, "registers is too small");

      /* An input picked by an index is one variable over several registers. */
      nir_foreach_shader_in_variable(var, nir) {
         const unsigned reg = var->data.location - VERT_ATTRIB_GENERIC0;
         const unsigned slots = glsl_count_attribute_slots(var->type, false);

         if (var->data.location < VERT_ATTRIB_GENERIC0)
            continue;
         assert(slots && reg + slots <= PIPE_MAX_ATTRIBS);
         registers |= BITFIELD64_RANGE(reg, slots);
      }
      u_foreach_bit64(reg, registers)
         vs_input_driver_loc[reg] = (uint8_t)next_loc++;
      nir_foreach_shader_in_variable(var, nir) {
         var->data.driver_location = var->data.location >= VERT_ATTRIB_GENERIC0 ?
            vs_input_driver_loc[var->data.location - VERT_ATTRIB_GENERIC0] : next_loc++;
      }
      nir->num_inputs = next_loc;
      *num_vs_inputs = next_loc;
   } else {
      nir_assign_io_var_locations(nir, nir_var_shader_in);
   }

   nir_assign_io_var_locations(nir, nir_var_shader_out);
   return nir;
}

void
ShaderNIRFinalize(struct pipe_screen *screen,
                  nir_shader *nir,
                  unsigned num_textures,
                  uint32_t samplers_mask,
                  uint64_t images_mask,
                  uint64_t image_buffers_mask,
                  uint64_t msaa_images_mask,
                  unsigned num_ubos)
{
   if (screen->finalize_nir)
      screen->finalize_nir(screen, nir, true);

   nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
   if (nir->info.bit_sizes_float & 64)
      nir->info.float_controls_execution_mode |= FLOAT_CONTROLS_DENORM_PRESERVE_FP64 |
                                                 FLOAT_CONTROLS_DENORM_FLUSH_TO_ZERO_FP32;

   BITSET_ZERO(nir->info.textures_used);
   for (unsigned i = 0; i < num_textures && i < PIPE_MAX_SHADER_SAMPLER_VIEWS; ++i)
      BITSET_SET(nir->info.textures_used, i);
   nir->info.num_textures = num_textures;

   BITSET_ZERO(nir->info.samplers_used);
   nir->info.samplers_used[0] = samplers_mask;

   BITSET_ZERO(nir->info.images_used);
   BITSET_ZERO(nir->info.image_buffers);
   BITSET_ZERO(nir->info.msaa_images);
   nir->info.images_used[0] = (BITSET_WORD)images_mask;
   nir->info.images_used[1] = (BITSET_WORD)(images_mask >> 32);
   nir->info.image_buffers[0] = (BITSET_WORD)image_buffers_mask;
   nir->info.image_buffers[1] = (BITSET_WORD)(image_buffers_mask >> 32);
   nir->info.msaa_images[0] = (BITSET_WORD)msaa_images_mask;
   nir->info.msaa_images[1] = (BITSET_WORD)(msaa_images_mask >> 32);
   nir->info.num_images = util_last_bit64(images_mask);
   nir->info.num_ubos = num_ubos;
   if (images_mask)
      nir->info.writes_memory = true;

   nir_sweep(nir);
}

bool
ShaderCompileNIR(Device *pDevice,
                 Shader *pShader,
                 mesa_shader_stage stage,
                 const UINT *pShaderCode,
                 const D3D10DDIARG_STAGE_IO_SIGNATURES *pSignatures,
                 const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *pTessSignatures,
                 const struct shader_streams *pStreams)
{
   if (!pDevice || !pDevice->screen || !pDevice->pipe || !pShader ||
       !pShaderCode || pShaderCode[1] < 2)
      return false;

   const D3D10DDIARG_SIGNATURE_ENTRY *in_entries = NULL;
   UINT in_count = 0;
   const D3D10DDIARG_SIGNATURE_ENTRY *out_entries = NULL;
   UINT out_count = 0;
   const D3D10DDIARG_SIGNATURE_ENTRY *patch_entries = NULL;
   UINT patch_count = 0;

   if (pTessSignatures) {
      in_entries = pTessSignatures->pInputSignature;
      in_count = pTessSignatures->NumInputSignatureEntries;
      out_entries = pTessSignatures->pOutputSignature;
      out_count = pTessSignatures->NumOutputSignatureEntries;
      patch_entries = pTessSignatures->pPatchConstantSignature;
      patch_count = pTessSignatures->NumPatchConstantSignatureEntries;
   } else if (pSignatures) {
      in_entries = pSignatures->pInputSignature;
      in_count = pSignatures->NumInputSignatureEntries;
      out_entries = pSignatures->pOutputSignature;
      out_count = pSignatures->NumOutputSignatureEntries;
   }

   struct shader_streams streams = pStreams ? *pStreams : shader_streams{};
   std::vector<D3D10DDIARG_SIGNATURE_ENTRY> stream_outputs;
   std::vector<UINT> output_streams;
   if (stage == MESA_SHADER_GEOMETRY) {
      collect_geometry_outputs(pShaderCode, out_entries, out_count, &streams, stream_outputs, output_streams);
      const bool several = std::any_of(output_streams.begin(), output_streams.end(), [](UINT owner) { return owner != 0; });
      out_entries = stream_outputs.data();
      out_count = (UINT)stream_outputs.size();
      streams.output_streams = several ? output_streams.data() : NULL;
   }
   struct vkd3d_shader_code dxbc = {};
   if (!ShaderNIRWrapDxbc(pShaderCode, stage, in_entries, in_count, out_entries, out_count,
                          patch_entries, patch_count, &streams, &dxbc))
      return false;

   struct vkd3d_shader_scan_hull_shader_tessellation_info hs_tess_info;
   struct vkd3d_shader_scan_descriptor_info scan_desc;
   if (!ShaderNIRScan(&dxbc, VKD3D_SHADER_SOURCE_DXBC_TPF, stage, &scan_desc, &hs_tess_info)) {
      vkd3d_shader_free_shader_code(&dxbc);
      return false;
   }

   if (stage == MESA_SHADER_TESS_CTRL) {
      pShader->tess_output_prim = hs_tess_info.output_primitive;
      pShader->tess_partitioning = hs_tess_info.partitioning;
   }

   memset(&pShader->resources, 0, sizeof(pShader->resources));
   memset(&pShader->uavs, 0, sizeof(pShader->uavs));
   std::vector<struct vkd3d_shader_resource_binding> bindings;
   std::vector<struct vkd3d_shader_uav_counter_binding> uav_counters;
   uint32_t samplers_mask = 0;
   uint64_t images_mask = 0;
   uint64_t image_buffers_mask = 0;
   uint64_t msaa_images_mask = 0;
   unsigned max_ubo_slot_plus_one = 0;

   for (unsigned i = 0; i < scan_desc.descriptor_count; ++i) {
      const struct vkd3d_shader_descriptor_info &d = scan_desc.descriptors[i];
      const unsigned count = (d.count == ~0u || d.count == 0) ? 1u : d.count;
      struct vkd3d_shader_resource_binding b = {};
      b.type = d.type;
      b.register_space = d.register_space;
      b.register_index = d.register_index;
      b.shader_visibility = VKD3D_SHADER_VISIBILITY_ALL;
      b.flags = VKD3D_SHADER_BINDING_FLAG_BUFFER | VKD3D_SHADER_BINDING_FLAG_IMAGE;
      b.binding.count = count;

      switch (d.type) {
      case VKD3D_SHADER_DESCRIPTOR_TYPE_CBV:
         b.binding.set = D3D10UMD_DESC_SET_CBV;
         b.binding.binding = d.register_index;
         max_ubo_slot_plus_one = MAX2(max_ubo_slot_plus_one,
            Shader_pipe_constant_buffer_index(d.register_index + count - 1) + 1u);
         break;
      case VKD3D_SHADER_DESCRIPTOR_TYPE_SRV: {
         const unsigned base_slot = pShader->resources.count;
         for (unsigned k = 0; k < count && pShader->resources.count < ARRAY_SIZE(pShader->resources.slots); ++k)
            pShader->resources.slots[pShader->resources.count++] = d.register_index + k;
         b.binding.set = D3D10UMD_DESC_SET_SRV;
         b.binding.binding = base_slot;
         break;
      }
      case VKD3D_SHADER_DESCRIPTOR_TYPE_SAMPLER:
         b.binding.set = D3D10UMD_DESC_SET_SAMPLER;
         b.binding.binding = d.register_index;
         for (unsigned k = 0; k < count && (d.register_index + k) < 32u; ++k)
            samplers_mask |= (1u << (d.register_index + k));
         break;
      case VKD3D_SHADER_DESCRIPTOR_TYPE_UAV:
         b.binding.set = D3D10UMD_DESC_SET_UAV;
         b.binding.binding = pShader->uavs.count;
         if (count > ARRAY_SIZE(pShader->uavs.slots) - pShader->uavs.count ||
             d.register_index > ARRAY_SIZE(pDevice->graphics_uavs) - count) {
            vkd3d_shader_free_scan_descriptor_info(&scan_desc);
            vkd3d_shader_free_shader_code(&dxbc);
            return false;
         }
         for (unsigned k = 0; k < count; ++k) {
            const uint64_t bit = BITFIELD64_BIT(pShader->uavs.count);
            pShader->uavs.slots[pShader->uavs.count++] = d.register_index + k;
            images_mask |= bit;
            if (d.resource_type == VKD3D_SHADER_RESOURCE_BUFFER)
               image_buffers_mask |= bit;
            if (d.resource_type == VKD3D_SHADER_RESOURCE_TEXTURE_2DMS ||
                d.resource_type == VKD3D_SHADER_RESOURCE_TEXTURE_2DMSARRAY)
               msaa_images_mask |= bit;
         }
         if (d.flags & VKD3D_SHADER_DESCRIPTOR_INFO_FLAG_UAV_COUNTER) {
            struct vkd3d_shader_uav_counter_binding cb = {};
            cb.register_space = d.register_space;
            cb.register_index = d.register_index;
            cb.shader_visibility = VKD3D_SHADER_VISIBILITY_ALL;
            cb.binding.set = D3D10UMD_DESC_SET_UAV_COUNTER;
            cb.binding.binding = pShader->uavs.counter_count;
            cb.binding.count = count;
            cb.offset = 0;
            uav_counters.push_back(cb);
            for (unsigned k = 0; k < count; ++k)
               pShader->uavs.counters[pShader->uavs.counter_count++] = d.register_index + k;
         }
         break;
      default:
         continue;
      }
      bindings.push_back(b);
   }

   vkd3d_shader_free_scan_descriptor_info(&scan_desc);

   const struct pipe_shader_caps *caps = &pDevice->screen->shader_caps[stage];
   const unsigned counter_buffers = MIN2(pShader->uavs.counter_count,
                                         MIN2(caps->max_shader_buffers, PIPE_MAX_SHADER_BUFFERS));
   const unsigned num_images = pShader->uavs.count + pShader->uavs.counter_count - counter_buffers;
   /* TODO: shaders whose views and counters together need more slots than the driver has */
   if (num_images > MIN2(caps->max_shader_images, PIPE_MAX_SHADER_IMAGES)) {
      vkd3d_shader_free_shader_code(&dxbc);
      return false;
   }
   for (unsigned i = pShader->uavs.count; i < num_images; ++i) {
      images_mask |= BITFIELD64_BIT(i);
      image_buffers_mask |= BITFIELD64_BIT(i);
   }

   struct vkd3d_shader_code spirv = {};
   const bool compiled = ShaderNIRCompileSpirv(&dxbc, VKD3D_SHADER_SOURCE_DXBC_TPF, stage,
                                               bindings.data(), (unsigned)bindings.size(),
                                               uav_counters.data(), (unsigned)uav_counters.size(),
                                               NULL, 0, &streams, &spirv);
   vkd3d_shader_free_shader_code(&dxbc);
   if (!compiled)
      return false;

   const struct shader_signatures signatures = { in_entries, in_count, out_entries, out_count, streams };
   nir_shader *nir = ShaderNIRFromSpirv(pDevice->screen, stage, &spirv, &signatures,
                                        pShader->vs_input_driver_loc, &pShader->num_vs_inputs,
                                        pShader->uavs.count, counter_buffers);
   vkd3d_shader_free_shader_code(&spirv);
   if (!nir)
      return false;

   ShaderNIRMapOutputs(nir, &signatures, pShader->output_slots);
   pShader->rasterized_stream = (uint8_t)streams.rasterized;
   pShader->writes_position = nir_find_variable_with_location(nir, nir_var_shader_out, VARYING_SLOT_POS) != NULL;
   pShader->clip_distances = MIN2(nir->info.clip_distance_array_size, PIPE_MAX_CLIP_PLANES);
   pShader->position_checked = true;

   ShaderNIRFinalize(pDevice->screen, nir, pShader->resources.count, samplers_mask, images_mask,
                     image_buffers_mask, msaa_images_mask, max_ubo_slot_plus_one);
   nir->info.num_ssbos = counter_buffers;

   if (stage == MESA_SHADER_COMPUTE) {
      pShader->cs_block_size[0] = MAX2(nir->info.workgroup_size[0], 1u);
      pShader->cs_block_size[1] = MAX2(nir->info.workgroup_size[1], 1u);
      pShader->cs_block_size[2] = MAX2(nir->info.workgroup_size[2], 1u);
   }

   pShader->writes_sample_mask = stage == MESA_SHADER_FRAGMENT &&
      (nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK)) != 0;
   pShader->is_nir = true;
   pShader->nir_template = nir;
   return true;
}

void *
ShaderCreatePipeStateFromNIR(Device *pDevice,
                             Shader *pShader,
                             const struct pipe_stream_output_info *so_info,
                             unsigned tess_output_prim,
                             unsigned tess_partitioning)
{
   if (!pDevice || !pDevice->pipe || !pShader || !pShader->nir_template)
      return NULL;

   struct pipe_context *pipe = pDevice->pipe;
   nir_shader *cloned = nir_shader_clone(NULL, pShader->nir_template);
   if (!cloned)
      return NULL;

   if (pShader->type == MESA_SHADER_COMPUTE) {
      struct pipe_compute_state cs_state = {};
      cs_state.ir_type = PIPE_SHADER_IR_NIR;
      cs_state.prog = cloned;
      cs_state.static_shared_mem = cloned->info.shared_size;
      if (!pipe->create_compute_state) {
         ralloc_free(cloned);
         return NULL;
      }
      return pipe->create_compute_state(pipe, &cs_state);
   }

   if (pShader->type == MESA_SHADER_TESS_EVAL && tess_output_prim != 0)
      ShaderNIRSetTessellationModes(cloned, tess_output_prim, tess_partitioning);

   struct pipe_shader_state state = {};
   state.type = PIPE_SHADER_IR_NIR;
   state.ir.nir = cloned;
   if (so_info)
      state.stream_output = *so_info;

   switch (pShader->type) {
   case MESA_SHADER_VERTEX:
      return pipe->create_vs_state(pipe, &state);
   case MESA_SHADER_FRAGMENT:
      return pipe->create_fs_state(pipe, &state);
   case MESA_SHADER_GEOMETRY:
      return pipe->create_gs_state(pipe, &state);
   case MESA_SHADER_TESS_CTRL:
      if (!pipe->create_tcs_state) {
         ralloc_free(cloned);
         return NULL;
      }
      return pipe->create_tcs_state(pipe, &state);
   case MESA_SHADER_TESS_EVAL:
      if (!pipe->create_tes_state) {
         ralloc_free(cloned);
         return NULL;
      }
      return pipe->create_tes_state(pipe, &state);
   default:
      ralloc_free(cloned);
      return NULL;
   }
}

void
ShaderDestroyNIR(Device *pDevice, Shader *pShader)
{
   if (!pDevice || !pDevice->pipe || !pShader || !pShader->is_nir)
      return;

   struct pipe_context *pipe = pDevice->pipe;
   for (unsigned i = 0; i < 4; ++i) {
      for (unsigned j = 0; j < 4; ++j) {
         if (pShader->ds_variants[i][j]) {
            if (pShader->ds_variants[i][j] != pShader->handle && pipe->delete_tes_state)
               pipe->delete_tes_state(pipe, pShader->ds_variants[i][j]);
            pShader->ds_variants[i][j] = NULL;
         }
      }
   }

   if (pShader->nir_template) {
      ralloc_free(pShader->nir_template);
      pShader->nir_template = NULL;
   }
}

#endif /* HAVE_VKD3D_SHADER */
