/*
 * PROJECT:     LiberNT Direct3D 12 software user-mode driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Descriptor handles, implemented over llvmpipe in d3d12_softgpu.c
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

#pragma once

struct nir_shader;
struct pipe_context;
struct pipe_sampler_state;
struct pipe_sampler_view;

#ifdef __cplusplus
extern "C" {
#endif

void sgd12_init_handles(struct pipe_context *pipe);
void *sgd12_create_image_handle(void);
void sgd12_set_image_handle(struct pipe_context *pipe, void *handle, struct pipe_sampler_view *view);
void sgd12_copy_image_handle(void *handle, const void *source);
void *sgd12_create_sampler_handle(struct pipe_context *pipe, const struct pipe_sampler_state *state);
void sgd12_destroy_handle(void *handle);
void sgd12_register_shader(struct pipe_context *pipe, struct nir_shader *nir);

#ifdef __cplusplus
}
#endif
