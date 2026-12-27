/*
 * PROJECT:     LiberNT Direct3D 12 software user-mode driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     LLVMpipe screen bootstrap for softgpud3d12.dll
 * COPYRIGHT:   Copyright 2026 Earzu Chan <contact@earzuchan.me>
 */

#include <windows.h>

#include "util/u_memory.h"
#include "frontend/sw_winsys.h"
#include "pipe/p_screen.h"
#include "pipe/p_context.h"
#include "llvmpipe/lp_public.h"
#include "llvmpipe/lp_context.h"
#include "llvmpipe/lp_jit.h"
#include "llvmpipe/lp_texture_handle.h"
#include "sgd12_handles.h"

static bool
sgd12_sw_is_format_supported(struct sw_winsys *ws, unsigned tex_usage, enum pipe_format format)
{
   (void)ws;
   (void)tex_usage;
   (void)format;
   return false;
}

static void
sgd12_sw_destroy(struct sw_winsys *ws)
{
   FREE(ws);
}

struct pipe_screen *sgd12_create_screen(void);

struct pipe_screen *
sgd12_create_screen(void)
{
   struct sw_winsys *winsys = CALLOC_STRUCT(sw_winsys);
   if (!winsys)
      return NULL;

   winsys->destroy = sgd12_sw_destroy;
   winsys->is_displaytarget_format_supported = sgd12_sw_is_format_supported;

   struct pipe_screen *screen = llvmpipe_create_screen(winsys);
   if (!screen) {
      FREE(winsys);
      return NULL;
   }
   return screen;
}

void
sgd12_init_handles(struct pipe_context *pipe)
{
   llvmpipe_context(pipe)->sampler_matrix.sized_descriptors = true;
}

void *
sgd12_create_image_handle(void)
{
   return CALLOC_STRUCT(lp_sized_image_descriptor);
}

void
sgd12_set_image_handle(struct pipe_context *pipe, void *handle, struct pipe_sampler_view *view)
{
   struct pipe_sampler_view null_view = { 0 };
   struct lp_sized_image_descriptor descriptor = { 0 };

   if (view) {
      lp_jit_bindless_texture_from_pipe(&descriptor.image.texture, view);
      lp_jit_texture_from_pipe(&descriptor.state, view);
   }

   descriptor.image.functions = llvmpipe_get_texture_functions(llvmpipe_context(pipe), view ? view : &null_view);
   memcpy(handle, &descriptor, sizeof(descriptor));
}

void
sgd12_copy_image_handle(void *handle, const void *source)
{
   memcpy(handle, source, sizeof(struct lp_sized_image_descriptor));
}

void *
sgd12_create_sampler_handle(struct pipe_context *pipe, const struct pipe_sampler_state *state)
{
   struct lp_sampler_descriptor *descriptor = CALLOC_STRUCT(lp_sampler_descriptor);

   if (!descriptor)
      return NULL;
   lp_jit_sampler_from_pipe(&descriptor->jit, state);

   struct lp_texture_handle *handle = (void *)(uintptr_t)pipe->create_texture_handle(pipe, NULL, state);
   descriptor->sampler_index = handle->sampler_index;
   pipe->delete_texture_handle(pipe, (uint64_t)(uintptr_t)handle);
   return descriptor;
}

void
sgd12_destroy_handle(void *handle)
{
   FREE(handle);
}

void
sgd12_register_shader(struct pipe_context *pipe, struct nir_shader *nir)
{
   struct pipe_shader_state state = { 0 };

   state.type = PIPE_SHADER_IR_NIR;
   state.ir.nir = nir;
   llvmpipe_register_shader(pipe, &state);
}
