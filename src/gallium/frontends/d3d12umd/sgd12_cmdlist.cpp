/*
 * PROJECT:     LiberNT Direct3D 12 software user-mode driver
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Command pools, recorders, command list recording and execution
 * COPYRIGHT:   Copyright 2026 Earzu Chan <contact@earzuchan.me>
 */

#include "sgd12.h"
#include "Format.h"
#include "ShaderParse.h"

#include "cso_cache/cso_context.h"
#include "util/format/u_format.h"
#include "util/u_inlines.h"
#include "util/u_framebuffer.h"
#include "util/u_math.h"
#include "util/u_memory.h"
#include "util/u_surface.h"
#include "util/u_upload_mgr.h"

extern "C" {
#include "llvmpipe/lp_texture.h"
}

enum sgd12_cmd_op : uint16_t
{
   SGD12_CMD_SET_PSO = 1,
   SGD12_CMD_CLEAR_ROOT,
   SGD12_CMD_SET_ROOT_SIG,
   SGD12_CMD_SET_ROOT_TABLE,
   SGD12_CMD_SET_ROOT_CONSTANTS,
   SGD12_CMD_SET_ROOT_DESCRIPTOR,
   SGD12_CMD_IA_TOPOLOGY,
   SGD12_CMD_IA_VB,
   SGD12_CMD_IA_IB,
   SGD12_CMD_SO_TARGETS,
   SGD12_CMD_RS_VIEWPORTS,
   SGD12_CMD_RS_SCISSORS,
   SGD12_CMD_OM_BLEND_FACTOR,
   SGD12_CMD_OM_STENCIL_REF,
   SGD12_CMD_OM_RENDER_TARGETS,
   SGD12_CMD_CLEAR_RTV,
   SGD12_CMD_CLEAR_DSV,
   SGD12_CMD_CLEAR_UAV_UINT,
   SGD12_CMD_CLEAR_UAV_FLOAT,
   SGD12_CMD_DRAW,
   SGD12_CMD_DRAW_INDEXED,
   SGD12_CMD_DISPATCH,
   SGD12_CMD_EXECUTE_INDIRECT,
   SGD12_CMD_EXECUTE_BUNDLE,
   SGD12_CMD_COPY_BUFFER,
   SGD12_CMD_COPY_TEXTURE,
   SGD12_CMD_COPY_RESOURCE,
   SGD12_CMD_RESOLVE,
   SGD12_CMD_BARRIER,
   SGD12_CMD_BEGIN_QUERY,
   SGD12_CMD_END_QUERY,
   SGD12_CMD_RESOLVE_QUERY,
   SGD12_CMD_SET_PREDICATION,
   SGD12_CMD_WRITE_IMMEDIATE,
};

struct sgd12_cmd_hdr
{
   uint16_t op;
   uint16_t aux;
   uint32_t size;
};

static inline struct sgd12_command_list *
sgd12_list_from(D3D12DDI_HCOMMANDLIST handle)
{
   return static_cast<struct sgd12_command_list *>(handle.pDrvPrivate);
}

static void
sgd12_emit(struct sgd12_command_list *list, enum sgd12_cmd_op op, uint16_t aux, const void *payload, size_t size)
{
   struct sgd12_cmd_hdr hdr = { (uint16_t)op, aux, (uint32_t)size };
   const size_t base = list->commands.size();
   list->commands.resize(base + sizeof(hdr) + size);
   memcpy(list->commands.data() + base, &hdr, sizeof(hdr));
   if (size && payload)
      memcpy(list->commands.data() + base + sizeof(hdr), payload, size);
}

static void
sgd12_emit_two(struct sgd12_command_list *list, enum sgd12_cmd_op op, uint16_t aux,
               const void *a, size_t sa, const void *b, size_t sb)
{
   struct sgd12_cmd_hdr hdr = { (uint16_t)op, aux, (uint32_t)(sa + sb) };
   const size_t base = list->commands.size();
   list->commands.resize(base + sizeof(hdr) + sa + sb);
   memcpy(list->commands.data() + base, &hdr, sizeof(hdr));
   if (sa && a)
      memcpy(list->commands.data() + base + sizeof(hdr), a, sa);
   if (sb && b)
      memcpy(list->commands.data() + base + sizeof(hdr) + sa, b, sb);
}

/* Command pools and recorders */

static SIZE_T APIENTRY
sgd12_calc_pool_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *args)
{
   (void)handle;
   (void)args;
   return sizeof(struct sgd12_command_pool);
}

static HRESULT APIENTRY
sgd12_create_pool(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_POOL_0040 *args,
                  D3D12DDI_HCOMMANDPOOL_0040 out)
{
   (void)handle;
   struct sgd12_command_pool *pool = new (out.pDrvPrivate) sgd12_command_pool();
   pool->flags = args ? (unsigned)args->PoolFlags : 0;
   return S_OK;
}

static VOID APIENTRY
sgd12_destroy_pool(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDPOOL_0040 pool)
{
   (void)handle;
   if (pool.pDrvPrivate)
      static_cast<struct sgd12_command_pool *>(pool.pDrvPrivate)->~sgd12_command_pool();
}

static VOID APIENTRY
sgd12_reset_pool(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDPOOL_0040 pool)
{
   (void)handle;
   (void)pool;
}

static SIZE_T APIENTRY
sgd12_calc_recorder_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *args)
{
   (void)handle;
   (void)args;
   return sizeof(void *);
}

static HRESULT APIENTRY
sgd12_create_recorder(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_RECORDER_0040 *args,
                      D3D12DDI_HCOMMANDRECORDER_0040 out)
{
   (void)handle;
   (void)args;
   if (out.pDrvPrivate)
      memset(out.pDrvPrivate, 0, sizeof(void *));
   return S_OK;
}

static VOID APIENTRY
sgd12_destroy_recorder(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDRECORDER_0040 recorder)
{
   (void)handle;
   (void)recorder;
}

static VOID APIENTRY
sgd12_recorder_set_pool(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDRECORDER_0040 recorder, D3D12DDI_HCOMMANDPOOL_0040 pool)
{
   (void)handle;
   if (recorder.pDrvPrivate)
      *static_cast<void **>(recorder.pDrvPrivate) = pool.pDrvPrivate;
}

static SIZE_T APIENTRY
sgd12_calc_list_size(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args)
{
   (void)handle;
   (void)args;
   return sizeof(struct sgd12_command_list);
}

static HRESULT APIENTRY
sgd12_create_list(D3D12DDI_HDEVICE handle, const D3D12DDIARG_CREATE_COMMAND_LIST_0040 *args,
                  D3D12DDI_HCOMMANDLIST out, D3D12DDI_HRTCOMMANDLIST rt)
{
   if (!args || !out.pDrvPrivate)
      return E_INVALIDARG;
   struct sgd12_command_list *list = new (out.pDrvPrivate) sgd12_command_list();
   list->device = sgd12_device_from(handle);
   list->type = args->Type;
   list->rt = rt;
   list->commands.reserve(1024);
   return S_OK;
}

static VOID APIENTRY
sgd12_destroy_list(D3D12DDI_HDEVICE handle, D3D12DDI_HCOMMANDLIST list_handle)
{
   (void)handle;
   if (list_handle.pDrvPrivate)
      static_cast<struct sgd12_command_list *>(list_handle.pDrvPrivate)->~sgd12_command_list();
}

void
sgd12_fill_cmdlist_device_funcs(D3D12DDI_DEVICE_FUNCS_CORE_0109 *funcs)
{
   funcs->pfnCalcPrivateCommandPoolSize = sgd12_calc_pool_size;
   funcs->pfnCreateCommandPool = sgd12_create_pool;
   funcs->pfnDestroyCommandPool = sgd12_destroy_pool;
   funcs->pfnResetCommandPool = sgd12_reset_pool;
   funcs->pfnCalcPrivateCommandRecorderSize = sgd12_calc_recorder_size;
   funcs->pfnCreateCommandRecorder = sgd12_create_recorder;
   funcs->pfnDestroyCommandRecorder = sgd12_destroy_recorder;
   funcs->pfnCommandRecorderSetCommandPoolAsTarget = sgd12_recorder_set_pool;
   funcs->pfnCalcPrivateCommandListSize = sgd12_calc_list_size;
   funcs->pfnCreateCommandList = sgd12_create_list;
   funcs->pfnDestroyCommandList = sgd12_destroy_list;
}

/* Command list recording DDI */

struct sgd12_root_const_cmd { uint32_t index; uint32_t offset; uint32_t count; };
struct sgd12_root_u64_cmd { uint32_t index; uint32_t kind; uint64_t value; };
struct sgd12_draw_cmd { uint32_t count; uint32_t instances; uint32_t start; int32_t base_vertex; uint32_t start_inst; };
struct sgd12_dispatch_cmd { uint32_t x, y, z; };
struct sgd12_copy_buf_cmd { struct sgd12_resource *dst; uint64_t dst_off; struct sgd12_resource *src; uint64_t src_off; uint64_t bytes; };
struct sgd12_copy_tex_cmd {
   struct sgd12_resource *dst;
   uint64_t dst_off_or_sub;
   uint8_t dst_pitched;
   uint8_t src_pitched;
   uint8_t has_box;
   uint8_t pad;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT dst_layout;
   uint32_t dst_x, dst_y, dst_z;
   struct sgd12_resource *src;
   uint64_t src_off_or_sub;
   D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT src_layout;
   D3D12DDI_BOX box;
};
struct sgd12_copy_res_cmd { struct sgd12_resource *dst; struct sgd12_resource *src; };
struct sgd12_resolve_cmd {
   struct sgd12_resource *dst;
   uint32_t dst_sub;
   uint32_t dst_x, dst_y;
   struct sgd12_resource *src;
   uint32_t src_sub;
   DXGI_FORMAT format;
   D3D12DDI_RESOLVE_MODE mode;
   uint8_t has_rect;
   D3D12DDI_RECT rect;
};
struct sgd12_rt_cmd { uint32_t count; uint32_t has_dsv; struct sgd12_view *rtvs[SGD12_MAX_RTS]; struct sgd12_view *dsv; };
struct sgd12_clear_rtv_cmd { struct sgd12_view *view; float color[4]; uint32_t rect_count; };
struct sgd12_clear_dsv_cmd { struct sgd12_view *view; uint32_t flags; float depth; uint8_t stencil; uint32_t rect_count; };
struct sgd12_clear_uav_cmd { struct sgd12_view *view; struct sgd12_resource *res; uint32_t values[4]; uint32_t rect_count; };
struct sgd12_query_cmd { struct sgd12_query_heap *heap; D3D12DDI_QUERY_TYPE type; uint32_t index; };
struct sgd12_resolve_query_cmd {
   struct sgd12_query_heap *heap;
   D3D12DDI_QUERY_TYPE type;
   uint32_t start;
   uint32_t count;
   struct sgd12_resource *dst;
   uint64_t dst_offset;
};
struct sgd12_pred_cmd { struct sgd12_resource *buf; uint64_t offset; D3D12DDI_PREDICATION_OP op; };
struct sgd12_indirect_cmd {
   struct sgd12_command_signature *sig;
   uint32_t max_count;
   struct sgd12_resource *arg_buf;
   uint64_t arg_off;
   struct sgd12_resource *cnt_buf;
   uint64_t cnt_off;
};

static VOID APIENTRY sgd12_cmd_close(D3D12DDI_HCOMMANDLIST) {}

static VOID APIENTRY
sgd12_cmd_reset(D3D12DDI_HCOMMANDLIST list_handle, const D3D12DDIARG_RESETCOMMANDLIST_0040 *args)
{
   (void)args;
   sgd12_list_from(list_handle)->commands.clear();
}

static VOID APIENTRY
sgd12_cmd_set_pso(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HPIPELINESTATE pso)
{
   struct sgd12_pipeline_state *p = static_cast<struct sgd12_pipeline_state *>(pso.pDrvPrivate);
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_PSO, 0, &p, sizeof(p));
}

static VOID APIENTRY
sgd12_cmd_clear_root(D3D12DDI_HCOMMANDLIST list_handle)
{
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_CLEAR_ROOT, 0, NULL, 0);
}

static VOID APIENTRY
sgd12_cmd_set_gfx_rs(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HROOTSIGNATURE rs)
{
   struct sgd12_root_signature *p = static_cast<struct sgd12_root_signature *>(rs.pDrvPrivate);
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_SIG, 0, &p, sizeof(p));
}

static VOID APIENTRY
sgd12_cmd_set_cs_rs(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HROOTSIGNATURE rs)
{
   struct sgd12_root_signature *p = static_cast<struct sgd12_root_signature *>(rs.pDrvPrivate);
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_SIG, 1, &p, sizeof(p));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_table(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE h)
{
   struct sgd12_root_u64_cmd c = { index, 0, h.ptr };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_TABLE, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_cs_table(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_DESCRIPTOR_HANDLE h)
{
   struct sgd12_root_u64_cmd c = { index, 0, h.ptr };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_TABLE, 1, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_const(D3D12DDI_HCOMMANDLIST list_handle, UINT index, UINT val, UINT offset)
{
   struct sgd12_root_const_cmd c = { index, offset, 1 };
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_CONSTANTS, 0, &c, sizeof(c), &val, sizeof(val));
}

static VOID APIENTRY
sgd12_cmd_set_cs_const(D3D12DDI_HCOMMANDLIST list_handle, UINT index, UINT val, UINT offset)
{
   struct sgd12_root_const_cmd c = { index, offset, 1 };
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_CONSTANTS, 1, &c, sizeof(c), &val, sizeof(val));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_consts(D3D12DDI_HCOMMANDLIST list_handle, UINT index, UINT count, const void *data, UINT offset)
{
   if (!count || !data)
      return;
   struct sgd12_root_const_cmd c = { index, offset, count };
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_CONSTANTS, 0,
                  &c, sizeof(c), data, (size_t)count * sizeof(uint32_t));
}

static VOID APIENTRY
sgd12_cmd_set_cs_consts(D3D12DDI_HCOMMANDLIST list_handle, UINT index, UINT count, const void *data, UINT offset)
{
   if (!count || !data)
      return;
   struct sgd12_root_const_cmd c = { index, offset, count };
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_CONSTANTS, 1,
                  &c, sizeof(c), data, (size_t)count * sizeof(uint32_t));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_cbv(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_CBV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_cs_cbv(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_CBV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 1, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_srv(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_SRV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_cs_srv(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_SRV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 1, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_gfx_uav(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_UAV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_cs_uav(D3D12DDI_HCOMMANDLIST list_handle, UINT index, D3D12DDI_GPU_VIRTUAL_ADDRESS va)
{
   struct sgd12_root_u64_cmd c = { index, SGD12_BIND_UAV, va };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_ROOT_DESCRIPTOR, 1, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_ia_topology(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_PRIMITIVE_TOPOLOGY topo)
{
   uint32_t v = (uint32_t)topo;
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_IA_TOPOLOGY, 0, &v, sizeof(v));
}

static VOID APIENTRY
sgd12_cmd_ia_vb(D3D12DDI_HCOMMANDLIST list_handle, UINT start_slot, UINT count, const D3D12DDI_VERTEX_BUFFER_VIEW *views)
{
   if (!count)
      return;
   if (views) {
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_IA_VB, (uint16_t)start_slot,
                 views, (size_t)count * sizeof(*views));
   } else {
      std::vector<D3D12DDI_VERTEX_BUFFER_VIEW> empty(count);
      memset(empty.data(), 0, count * sizeof(*views));
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_IA_VB, (uint16_t)start_slot,
                 empty.data(), (size_t)count * sizeof(*views));
   }
}

static VOID APIENTRY
sgd12_cmd_ia_ib(D3D12DDI_HCOMMANDLIST list_handle, const D3D12DDI_INDEX_BUFFER_VIEW *view)
{
   D3D12DDI_INDEX_BUFFER_VIEW v = {};
   if (view)
      v = *view;
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_IA_IB, 0, &v, sizeof(v));
}

static VOID APIENTRY
sgd12_cmd_so_targets(D3D12DDI_HCOMMANDLIST list_handle, UINT start_slot, UINT count,
                     const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW *views)
{
   if (!count)
      return;
   if (views) {
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SO_TARGETS, (uint16_t)start_slot,
                 views, (size_t)count * sizeof(*views));
   } else {
      std::vector<D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW> empty(count);
      memset(empty.data(), 0, count * sizeof(*views));
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SO_TARGETS, (uint16_t)start_slot,
                 empty.data(), (size_t)count * sizeof(*views));
   }
}

static VOID APIENTRY
sgd12_cmd_rs_viewports(D3D12DDI_HCOMMANDLIST list_handle, UINT count, const D3D12DDI_VIEWPORT *vps)
{
   count = MIN2(count, SGD12_MAX_VIEWPORTS);
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_RS_VIEWPORTS, (uint16_t)count,
              vps, (size_t)count * sizeof(*vps));
}

static VOID APIENTRY
sgd12_cmd_rs_scissors(D3D12DDI_HCOMMANDLIST list_handle, UINT count, const D3D12DDI_RECT *rects)
{
   count = MIN2(count, SGD12_MAX_VIEWPORTS);
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_RS_SCISSORS, (uint16_t)count,
              rects, (size_t)count * sizeof(*rects));
}

static VOID APIENTRY
sgd12_cmd_om_blend_factor(D3D12DDI_HCOMMANDLIST list_handle, const FLOAT factor[4])
{
   float v[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
   if (factor)
      memcpy(v, factor, sizeof(v));
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_OM_BLEND_FACTOR, 0, v, sizeof(v));
}

static VOID APIENTRY
sgd12_cmd_om_stencil_ref(D3D12DDI_HCOMMANDLIST list_handle, UINT ref)
{
   uint32_t v = ref;
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_OM_STENCIL_REF, 0, &v, sizeof(v));
}

static VOID APIENTRY
sgd12_cmd_om_render_targets(D3D12DDI_HCOMMANDLIST list_handle, UINT count,
                            const D3D12DDI_CPU_DESCRIPTOR_HANDLE *rtvs, BOOL single,
                            const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dsv)
{
   struct sgd12_rt_cmd c = {};
   c.count = MIN2(count, SGD12_MAX_RTS);
   for (uint32_t i = 0; i < c.count; ++i) {
      SIZE_T ptr = 0;
      if (rtvs)
         ptr = single ? (rtvs[0].ptr + (SIZE_T)i * SGD12_DESCRIPTOR_SIZE) : rtvs[i].ptr;
      struct sgd12_descriptor *d = ptr ? sgd12_descriptor_from(ptr) : NULL;
      c.rtvs[i] = (d && d->type == SGD12_DESC_VIEW) ? d->view : NULL;
   }
   if (dsv && dsv->ptr) {
      struct sgd12_descriptor *d = sgd12_descriptor_from(dsv->ptr);
      if (d && d->type == SGD12_DESC_VIEW) {
         c.has_dsv = 1;
         c.dsv = d->view;
      }
   }
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_OM_RENDER_TARGETS, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_clear_rtv(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_CPU_DESCRIPTOR_HANDLE rtv,
                    const FLOAT color[4], UINT rect_count, const D3D12DDI_RECT *rects)
{
   if (!rtv.ptr || !color)
      return;
   struct sgd12_descriptor *d = sgd12_descriptor_from(rtv.ptr);
   if (!d || d->type != SGD12_DESC_VIEW || !d->view)
      return;
   struct sgd12_clear_rtv_cmd c = {};
   c.view = d->view;
   memcpy(c.color, color, sizeof(c.color));
   c.rect_count = rects ? rect_count : 0;
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_CLEAR_RTV, 0,
                  &c, sizeof(c), rects, (size_t)c.rect_count * sizeof(*rects));
}

static VOID APIENTRY
sgd12_cmd_clear_dsv(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_CPU_DESCRIPTOR_HANDLE dsv,
                    UINT flags, FLOAT depth, UINT8 stencil, UINT rect_count, const D3D12DDI_RECT *rects)
{
   if (!dsv.ptr)
      return;
   struct sgd12_descriptor *d = sgd12_descriptor_from(dsv.ptr);
   if (!d || d->type != SGD12_DESC_VIEW || !d->view)
      return;
   struct sgd12_clear_dsv_cmd c = {};
   c.view = d->view;
   c.flags = flags;
   c.depth = depth;
   c.stencil = stencil;
   c.rect_count = rects ? rect_count : 0;
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_CLEAR_DSV, 0,
                  &c, sizeof(c), rects, (size_t)c.rect_count * sizeof(*rects));
}

static VOID APIENTRY
sgd12_cmd_clear_uav_uint(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu,
                         D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu, D3D12DDI_HRESOURCE res,
                         const UINT values[4], UINT rect_count, const D3D12DDI_RECT *rects)
{
   (void)gpu;
   if (!cpu.ptr || !values)
      return;
   struct sgd12_descriptor *d = sgd12_descriptor_from(cpu.ptr);
   struct sgd12_clear_uav_cmd c = {};
   c.view = (d && d->type == SGD12_DESC_VIEW) ? d->view : NULL;
   c.res = sgd12_resource_from(res);
   memcpy(c.values, values, sizeof(c.values));
   c.rect_count = rects ? rect_count : 0;
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_CLEAR_UAV_UINT, 0,
                  &c, sizeof(c), rects, (size_t)c.rect_count * sizeof(*rects));
}

static VOID APIENTRY
sgd12_cmd_clear_uav_float(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_GPU_DESCRIPTOR_HANDLE gpu,
                          D3D12DDI_CPU_DESCRIPTOR_HANDLE cpu, D3D12DDI_HRESOURCE res,
                          const FLOAT values[4], UINT rect_count, const D3D12DDI_RECT *rects)
{
   (void)gpu;
   if (!cpu.ptr || !values)
      return;
   struct sgd12_descriptor *d = sgd12_descriptor_from(cpu.ptr);
   struct sgd12_clear_uav_cmd c = {};
   c.view = (d && d->type == SGD12_DESC_VIEW) ? d->view : NULL;
   c.res = sgd12_resource_from(res);
   memcpy(c.values, values, sizeof(c.values));
   c.rect_count = rects ? rect_count : 0;
   sgd12_emit_two(sgd12_list_from(list_handle), SGD12_CMD_CLEAR_UAV_FLOAT, 0,
                  &c, sizeof(c), rects, (size_t)c.rect_count * sizeof(*rects));
}

static VOID APIENTRY
sgd12_cmd_draw(D3D12DDI_HCOMMANDLIST list_handle, UINT vcount, UINT icount, UINT vstart, UINT istart)
{
   struct sgd12_draw_cmd c = { vcount, icount, vstart, 0, istart };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_DRAW, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_draw_indexed(D3D12DDI_HCOMMANDLIST list_handle, UINT idx_count, UINT icount, UINT istart_idx,
                       INT base_vertex, UINT istart)
{
   struct sgd12_draw_cmd c = { idx_count, icount, istart_idx, base_vertex, istart };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_DRAW_INDEXED, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_dispatch(D3D12DDI_HCOMMANDLIST list_handle, UINT x, UINT y, UINT z)
{
   struct sgd12_dispatch_cmd c = { x, y, z };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_DISPATCH, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_execute_indirect(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HCOMMANDSIGNATURE sig, UINT max_count,
                           D3D12DDIARG_BUFFER_PLACEMENT arg_buf, D3D12DDIARG_BUFFER_PLACEMENT cnt_buf)
{
   struct sgd12_indirect_cmd c = {};
   c.sig = static_cast<struct sgd12_command_signature *>(sig.pDrvPrivate);
   c.max_count = max_count;
   c.arg_buf = sgd12_resource_from(arg_buf.BaseAddress.UMD.hResource);
   c.arg_off = arg_buf.BaseAddress.UMD.Offset;
   c.cnt_buf = sgd12_resource_from(cnt_buf.BaseAddress.UMD.hResource);
   c.cnt_off = cnt_buf.BaseAddress.UMD.Offset;
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_EXECUTE_INDIRECT, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_execute_bundle(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HCOMMANDLIST bundle_handle)
{
   struct sgd12_command_list *bundle = sgd12_list_from(bundle_handle);
   if (bundle && !bundle->commands.empty()) {
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_EXECUTE_BUNDLE, 0,
                 bundle->commands.data(), bundle->commands.size());
   }
}

static VOID APIENTRY
sgd12_cmd_copy_buffer(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDIARG_BUFFER_PLACEMENT dst,
                      D3D12DDIARG_BUFFER_PLACEMENT src, UINT64 bytes)
{
   struct sgd12_copy_buf_cmd c = {
      sgd12_resource_from(dst.BaseAddress.UMD.hResource), dst.BaseAddress.UMD.Offset,
      sgd12_resource_from(src.BaseAddress.UMD.hResource), src.BaseAddress.UMD.Offset,
      bytes,
   };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_COPY_BUFFER, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_copy_texture(D3D12DDI_HCOMMANDLIST list_handle,
                       const D3D12DDIARG_BUFFER_PLACEMENT *dst, D3D12DDIARG_PLACED_RESOURCE dst_placed,
                       UINT dst_x, UINT dst_y, UINT dst_z,
                       const D3D12DDIARG_BUFFER_PLACEMENT *src, D3D12DDIARG_PLACED_RESOURCE src_placed,
                       const D3D12DDI_BOX *src_box)
{
   if (!dst || !src)
      return;
   struct sgd12_copy_tex_cmd c = {};
   c.dst = sgd12_resource_from(dst->BaseAddress.UMD.hResource);
   c.dst_off_or_sub = dst->BaseAddress.UMD.Offset;
   c.dst_pitched = (dst_placed.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED && dst_placed.pLayout) ? 1 : 0;
   if (c.dst_pitched)
      c.dst_layout = *static_cast<const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *>(dst_placed.pLayout);
   c.dst_x = dst_x;
   c.dst_y = dst_y;
   c.dst_z = dst_z;
   c.src = sgd12_resource_from(src->BaseAddress.UMD.hResource);
   c.src_off_or_sub = src->BaseAddress.UMD.Offset;
   c.src_pitched = (src_placed.Layout == D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED && src_placed.pLayout) ? 1 : 0;
   if (c.src_pitched)
      c.src_layout = *static_cast<const D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT *>(src_placed.pLayout);
   if (src_box) {
      c.has_box = 1;
      c.box = *src_box;
   }
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_COPY_TEXTURE, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_copy_resource(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HRESOURCE dst, D3D12DDI_HRESOURCE src)
{
   struct sgd12_copy_res_cmd c = { sgd12_resource_from(dst), sgd12_resource_from(src) };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_COPY_RESOURCE, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_resolve(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HRESOURCE dst, UINT dst_sub,
                  D3D12DDI_HRESOURCE src, UINT src_sub, DXGI_FORMAT format)
{
   struct sgd12_resolve_cmd c = {};
   c.dst = sgd12_resource_from(dst);
   c.dst_sub = dst_sub;
   c.src = sgd12_resource_from(src);
   c.src_sub = src_sub;
   c.format = format;
   c.mode = D3D12DDI_RESOLVE_MODE_AVERAGE;
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_RESOLVE, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_resolve_region(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HRESOURCE dst, UINT dst_sub,
                         UINT dst_x, UINT dst_y, D3D12DDI_HRESOURCE src, UINT src_sub,
                         D3D12DDI_RECT *src_rect, DXGI_FORMAT format, D3D12DDI_RESOLVE_MODE mode)
{
   struct sgd12_resolve_cmd c = {};
   c.dst = sgd12_resource_from(dst);
   c.dst_sub = dst_sub;
   c.dst_x = dst_x;
   c.dst_y = dst_y;
   c.src = sgd12_resource_from(src);
   c.src_sub = src_sub;
   c.format = format;
   c.mode = mode;
   if (src_rect) {
      c.has_rect = 1;
      c.rect = *src_rect;
   }
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_RESOLVE, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_barrier(D3D12DDI_HCOMMANDLIST list_handle, UINT count, const D3D12DDIARG_RESOURCE_BARRIER_0022 *barriers)
{
   (void)barriers;
   if (count)
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_BARRIER, 0, NULL, 0);
}

static VOID APIENTRY
sgd12_cmd_begin_query(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type, UINT index)
{
   struct sgd12_query_cmd c = { static_cast<struct sgd12_query_heap *>(heap.pDrvPrivate), type, index };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_BEGIN_QUERY, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_end_query(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type, UINT index)
{
   struct sgd12_query_cmd c = { static_cast<struct sgd12_query_heap *>(heap.pDrvPrivate), type, index };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_END_QUERY, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_resolve_query(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HQUERYHEAP heap, D3D12DDI_QUERY_TYPE type,
                        UINT start, UINT count, D3D12DDI_HRESOURCE dst, UINT64 dst_off)
{
   struct sgd12_resolve_query_cmd c = {
      static_cast<struct sgd12_query_heap *>(heap.pDrvPrivate), type, start, count, sgd12_resource_from(dst), dst_off
   };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_RESOLVE_QUERY, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_set_predication(D3D12DDI_HCOMMANDLIST list_handle, D3D12DDI_HRESOURCE buf, UINT64 offset,
                          D3D12DDI_PREDICATION_OP op)
{
   struct sgd12_pred_cmd c = { sgd12_resource_from(buf), offset, op };
   sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_SET_PREDICATION, 0, &c, sizeof(c));
}

static VOID APIENTRY
sgd12_cmd_write_immediate(D3D12DDI_HCOMMANDLIST list_handle, UINT count,
                          const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params,
                          const D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 *modes)
{
   (void)modes;
   if (count && params) {
      sgd12_emit(sgd12_list_from(list_handle), SGD12_CMD_WRITE_IMMEDIATE, (uint16_t)count,
                 params, (size_t)count * sizeof(*params));
   }
}

static VOID APIENTRY sgd12_cmd_set_descriptor_heaps(D3D12DDI_HCOMMANDLIST, UINT, D3D12DDI_HDESCRIPTORHEAP *) {}
static VOID APIENTRY sgd12_cmd_discard_resource(D3D12DDI_HCOMMANDLIST, D3D12DDI_HRESOURCE, const D3D12DDIARG_DISCARD_RESOURCE_0003 *) {}
static VOID APIENTRY sgd12_cmd_set_marker(D3D12DDI_HCOMMANDLIST, UINT64) {}
static VOID APIENTRY sgd12_cmd_set_depth_bounds(D3D12DDI_HCOMMANDLIST, FLOAT, FLOAT) {}
static VOID APIENTRY sgd12_cmd_set_sample_positions(D3D12DDI_HCOMMANDLIST, UINT, UINT, D3D12DDI_SAMPLE_POSITION *) {}
static VOID APIENTRY sgd12_cmd_set_protected_session(D3D12DDI_HCOMMANDLIST, D3D12DDI_HPROTECTEDRESOURCESESSION_0030) {}
static VOID APIENTRY sgd12_cmd_set_view_instance_mask(D3D12DDI_HCOMMANDLIST, UINT) {}
static VOID APIENTRY sgd12_cmd_copy_tiles(D3D12DDI_HCOMMANDLIST, D3D12DDI_HRESOURCE, const D3D12DDI_TILED_RESOURCE_COORDINATE *,
                                          const D3D12DDI_TILE_REGION_SIZE *, D3D12DDI_HRESOURCE, UINT64, D3D12DDI_TILE_COPY_FLAGS) {}

void
sgd12_fill_list_funcs(D3D12DDI_COMMAND_LIST_FUNCS_3D_0108 *funcs)
{
   funcs->pfnCloseCommandList = sgd12_cmd_close;
   funcs->pfnResetCommandList = sgd12_cmd_reset;
   funcs->pfnDrawInstanced = sgd12_cmd_draw;
   funcs->pfnDrawIndexedInstanced = sgd12_cmd_draw_indexed;
   funcs->pfnDispatch = sgd12_cmd_dispatch;
   funcs->pfnClearUnorderedAccessViewUint = sgd12_cmd_clear_uav_uint;
   funcs->pfnClearUnorderedAccessViewFloat = sgd12_cmd_clear_uav_float;
   funcs->pfnClearRenderTargetView = sgd12_cmd_clear_rtv;
   funcs->pfnClearDepthStencilView = sgd12_cmd_clear_dsv;
   funcs->pfnDiscardResource = sgd12_cmd_discard_resource;
   funcs->pfnCopyTextureRegion = sgd12_cmd_copy_texture;
   funcs->pfnResourceCopy = sgd12_cmd_copy_resource;
   funcs->pfnCopyTiles = sgd12_cmd_copy_tiles;
   funcs->pfnCopyBufferRegion = sgd12_cmd_copy_buffer;
   funcs->pfnResourceResolveSubresource = sgd12_cmd_resolve;
   funcs->pfnExecuteBundle = sgd12_cmd_execute_bundle;
   funcs->pfnExecuteIndirect = sgd12_cmd_execute_indirect;
   funcs->pfnResourceBarrier = sgd12_cmd_barrier;
   funcs->pfnBeginQuery = sgd12_cmd_begin_query;
   funcs->pfnEndQuery = sgd12_cmd_end_query;
   funcs->pfnResolveQueryData = sgd12_cmd_resolve_query;
   funcs->pfnSetPredication = sgd12_cmd_set_predication;
   funcs->pfnIaSetTopology = sgd12_cmd_ia_topology;
   funcs->pfnRsSetViewports = sgd12_cmd_rs_viewports;
   funcs->pfnRsSetScissorRects = sgd12_cmd_rs_scissors;
   funcs->pfnOmSetBlendFactor = sgd12_cmd_om_blend_factor;
   funcs->pfnOmSetStencilRef = sgd12_cmd_om_stencil_ref;
   funcs->pfnSetPipelineState = sgd12_cmd_set_pso;
   funcs->pfnSetDescriptorHeaps = sgd12_cmd_set_descriptor_heaps;
   funcs->pfnSetComputeRootSignature = sgd12_cmd_set_cs_rs;
   funcs->pfnSetGraphicsRootSignature = sgd12_cmd_set_gfx_rs;
   funcs->pfnSetComputeRootDescriptorTable = sgd12_cmd_set_cs_table;
   funcs->pfnSetGraphicsRootDescriptorTable = sgd12_cmd_set_gfx_table;
   funcs->pfnSetComputeRoot32BitConstant = sgd12_cmd_set_cs_const;
   funcs->pfnSetGraphicsRoot32BitConstant = sgd12_cmd_set_gfx_const;
   funcs->pfnSetComputeRoot32BitConstants = sgd12_cmd_set_cs_consts;
   funcs->pfnSetGraphicsRoot32BitConstants = sgd12_cmd_set_gfx_consts;
   funcs->pfnSetComputeRootConstantBufferView = sgd12_cmd_set_cs_cbv;
   funcs->pfnSetGraphicsRootConstantBufferView = sgd12_cmd_set_gfx_cbv;
   funcs->pfnSetComputeRootShaderResourceView = sgd12_cmd_set_cs_srv;
   funcs->pfnSetGraphicsRootShaderResourceView = sgd12_cmd_set_gfx_srv;
   funcs->pfnSetComputeRootUnorderedAccessView = sgd12_cmd_set_cs_uav;
   funcs->pfnSetGraphicsRootUnorderedAccessView = sgd12_cmd_set_gfx_uav;
   funcs->pfnIASetIndexBuffer = sgd12_cmd_ia_ib;
   funcs->pfnIASetVertexBuffers = sgd12_cmd_ia_vb;
   funcs->pfnSOSetTargets = sgd12_cmd_so_targets;
   funcs->pfnOMSetRenderTargets = sgd12_cmd_om_render_targets;
   funcs->pfnSetMarker = sgd12_cmd_set_marker;
   funcs->pfnClearRootArguments = sgd12_cmd_clear_root;
   funcs->pfnAtomicCopyBufferRegion = sgd12_cmd_copy_buffer;
   funcs->pfnOMSetDepthBounds = sgd12_cmd_set_depth_bounds;
   funcs->pfnSetSamplePositions = sgd12_cmd_set_sample_positions;
   funcs->pfnResourceResolveSubresourceRegion = sgd12_cmd_resolve_region;
   funcs->pfnSetProtectedResourceSession = sgd12_cmd_set_protected_session;
   funcs->pfnWriteBufferImmediate = sgd12_cmd_write_immediate;
   funcs->pfnSetViewInstanceMask = sgd12_cmd_set_view_instance_mask;
}

/* Execution engine */

struct sgd12_root_arg_state
{
   struct sgd12_root_signature *sig = NULL;
   uint64_t values[SGD12_MAX_ROOT_PARAMS] = {};
   uint32_t constants[SGD12_MAX_ROOT_PARAMS][SGD12_MAX_ROOT_DWORDS] = {};
   uint32_t constant_counts[SGD12_MAX_ROOT_PARAMS] = {};
};

struct sgd12_active_query
{
   struct pipe_query *query;
   struct sgd12_query_heap *heap;
   unsigned index;
   D3D12DDI_QUERY_TYPE type;
};

struct sgd12_heap_entry
{
   uint64_t address;
   uint64_t last;
};
static_assert(sizeof(struct sgd12_heap_entry) == SHADER_HEAP_ENTRY_SIZE, "layout of the shader's table");

struct sgd12_heap_table
{
   struct pipe_resource *buffer;
   unsigned offset;
   std::vector<struct sgd12_heap_entry> entries;
};

struct sgd12_exec_state
{
   struct sgd12_queue *queue = NULL;
   struct sgd12_pipeline_state *gfx_pso = NULL;
   struct sgd12_pipeline_state *cs_pso = NULL;
   struct sgd12_root_arg_state root[2];
   D3D12DDI_PRIMITIVE_TOPOLOGY topology = D3D12DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
   D3D12DDI_VERTEX_BUFFER_VIEW vbs[SGD12_MAX_VERTEX_BUFFERS] = {};
   D3D12DDI_INDEX_BUFFER_VIEW ib = {};
   struct pipe_framebuffer_state fb = {};
   struct pipe_viewport_state vps[SGD12_MAX_VIEWPORTS] = {};
   unsigned num_vps = 0;
   struct pipe_scissor_state scissors[SGD12_MAX_VIEWPORTS] = {};
   unsigned num_scissors = 0;
   unsigned scissors_sent = SGD12_MAX_VIEWPORTS;
   struct pipe_blend_color blend_color = { { 1.0f, 1.0f, 1.0f, 1.0f } };
   struct pipe_stencil_ref stencil_ref = {};
   bool predicated_out = false;
   std::vector<struct sgd12_active_query> queries;
   D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW so_views[PIPE_MAX_SO_BUFFERS] = {};
   struct pipe_stream_output_target *so_targets[PIPE_MAX_SO_BUFFERS] = {};
   uint32_t *so_counters[PIPE_MAX_SO_BUFFERS] = {};
   bool so_dirty = false;
   bool gfx_dirty = true;
   int rs_multisample = -1;
   std::vector<struct sgd12_heap_entry> heap_entries;
   struct sgd12_heap_table heap_tables[MESA_SHADER_COMPUTE + 1] = {};
};

static enum mesa_prim
sgd12_prim_mode(D3D12DDI_PRIMITIVE_TOPOLOGY topo, unsigned *patch_verts)
{
   *patch_verts = 0;
   if (topo >= D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST &&
       topo <= D3D12DDI_PRIMITIVE_TOPOLOGY_32_CONTROL_POINT_PATCHLIST) {
      *patch_verts = (unsigned)(topo - D3D12DDI_PRIMITIVE_TOPOLOGY_1_CONTROL_POINT_PATCHLIST) + 1u;
      return MESA_PRIM_PATCHES;
   }
   switch (topo) {
   case D3D12DDI_PRIMITIVE_TOPOLOGY_POINTLIST: return MESA_PRIM_POINTS;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST: return MESA_PRIM_LINES;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP: return MESA_PRIM_LINE_STRIP;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST: return MESA_PRIM_TRIANGLES;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP: return MESA_PRIM_TRIANGLE_STRIP;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINELIST_ADJ: return MESA_PRIM_LINES_ADJACENCY;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_LINESTRIP_ADJ: return MESA_PRIM_LINE_STRIP_ADJACENCY;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST_ADJ: return MESA_PRIM_TRIANGLES_ADJACENCY;
   case D3D12DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP_ADJ: return MESA_PRIM_TRIANGLE_STRIP_ADJACENCY;
   default: return MESA_PRIM_TRIANGLES;
   }
}

/* The value counts when the predicate is set, not when a command asks. */
static bool
sgd12_predicate_holds(const struct sgd12_pred_cmd *cmd)
{
   uint64_t value;

   if (!cmd->buf || !cmd->buf->cpu || cmd->buf->size < sizeof(value) || cmd->offset > cmd->buf->size - sizeof(value))
      return false;
   memcpy(&value, cmd->buf->cpu + cmd->offset, sizeof(value));
   return cmd->op == D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO ? value != 0 : value == 0;
}

static bool
sgd12_bind_heap_addresses(struct sgd12_exec_state *st, struct sgd12_shader *shader,
                          const struct sgd12_root_arg_state &args,
                          const struct sgd12_root_signature *rs)
{
   struct sgd12_device *device = st->queue->device;
   struct pipe_context *pipe = st->queue->pipe;
   struct sgd12_heap_table *table = &st->heap_tables[shader->stage];
   std::vector<struct sgd12_heap_entry> &entries = st->heap_entries;
   struct pipe_constant_buffer cb = {};

   entries.clear();
   entries.push_back({ (uint64_t)(uintptr_t)device->null_image, (uint64_t)(uintptr_t)device->null_sampler });
   for (const struct sgd12_binding &b : shader->bindings) {
      struct sgd12_heap_entry e = { (uint64_t)(uintptr_t)&device->null_descriptor, 0 };

      if (b.kind != SGD12_BIND_SRV && b.kind != SGD12_BIND_SAMPLER) {
      } else if (b.source == SGD12_SOURCE_TABLE && b.root_index < SGD12_MAX_ROOT_PARAMS && args.values[b.root_index]) {
         const uint64_t address = args.values[b.root_index] + (uint64_t)b.table_offset * SGD12_DESCRIPTOR_SIZE;
         const uint64_t count = MIN2(sgd12_descriptors_left(device, address), (uint64_t)MAX2(b.count, 1u));

         if (count)
            e = { address, count - 1u };
      } else if (b.source == SGD12_SOURCE_STATIC_SAMPLER && rs && b.root_index < rs->static_samplers.size() &&
                 rs->static_samplers[b.root_index].sampler) {
         e.address = (uint64_t)(uintptr_t)&rs->static_samplers[b.root_index].sampler->descriptor;
      }
      entries.push_back(e);
   }

   const unsigned bytes = (unsigned)(entries.size() * sizeof(entries[0]));
   if (!table->buffer || table->entries.size() != entries.size() ||
       memcmp(table->entries.data(), entries.data(), bytes)) {
      void *ptr = NULL;

      u_upload_alloc_ref(st->queue->upload, 0, bytes, 16, &table->offset, &table->buffer, &ptr);
      if (!ptr) {
         pipe_resource_reference(&table->buffer, NULL);
         return false;
      }
      memcpy(ptr, entries.data(), bytes);
      table->entries = entries;
   }
   cb.buffer = table->buffer;
   cb.buffer_offset = table->offset;
   cb.buffer_size = bytes;
   pipe->set_constant_buffer(pipe, shader->stage, 0, &cb);
   return true;
}

static bool
sgd12_bind_stage_resources(struct sgd12_exec_state *st, struct sgd12_shader *shader,
                           const struct sgd12_root_arg_state &args,
                           const struct sgd12_root_signature *rs)
{
   struct pipe_context *pipe = st->queue->pipe;
   struct sgd12_device *device = st->queue->device;
   const mesa_shader_stage stage = shader->stage;

   struct pipe_sampler_view *srvs[SGD12_MAX_SRVS] = {};
   struct pipe_sampler_view *held_srvs[SGD12_MAX_SRVS];
   unsigned num_held_srvs = 0;
   const struct sgd12_descriptor *srv_descriptors[SGD12_MAX_SRVS] = {};
   unsigned num_srvs = 0;
   void *samplers[SGD12_MAX_SAMPLERS] = {};
   unsigned num_samplers = 0;
   struct pipe_image_view images[PIPE_MAX_SHADER_IMAGES] = {};
   unsigned num_images = 0;

   if (shader->reads_heap && !sgd12_bind_heap_addresses(st, shader, args, rs))
      return false;

   for (const struct sgd12_binding &b : shader->bindings) {
      if (b.in_memory)
         continue;
      for (unsigned k = 0; k < b.slot_count; ++k) {
         const unsigned slot = b.slot + k;
         switch (b.kind) {
         case SGD12_BIND_CBV: {
            struct pipe_constant_buffer cb = {};
            if (b.source == SGD12_SOURCE_ROOT_CONSTANTS && b.root_index < SGD12_MAX_ROOT_PARAMS) {
               unsigned dwords = args.constant_counts[b.root_index];
               if (rs && b.root_index < rs->params.size())
                  dwords = MAX2(dwords, rs->params[b.root_index].constants);
               if (dwords) {
                  const unsigned bytes = align(dwords * 4u, 16u);
                  unsigned up_off = 0;
                  void *ptr = NULL;
                  u_upload_alloc_ref(st->queue->upload, 0, bytes, 16, &up_off, &cb.buffer, &ptr);
                  if (ptr) {
                     memset(ptr, 0, bytes);
                     memcpy(ptr, args.constants[b.root_index], MIN2(dwords, SGD12_MAX_ROOT_DWORDS) * 4u);
                     cb.buffer_offset = up_off;
                     cb.buffer_size = bytes;
                  }
               }
            } else if (b.source == SGD12_SOURCE_ROOT_DESCRIPTOR && b.root_index < SGD12_MAX_ROOT_PARAMS) {
               uint64_t off = 0;
               struct sgd12_resource *res = sgd12_lookup_buffer(device, args.values[b.root_index], &off);
               if (res && res->pipe) {
                  cb.buffer = res->pipe;
                  cb.buffer_offset = (unsigned)off;
                  cb.buffer_size = (unsigned)(res->size - off);
               }
            } else if (b.source == SGD12_SOURCE_TABLE && b.root_index < SGD12_MAX_ROOT_PARAMS &&
                       args.values[b.root_index]) {
               const struct sgd12_descriptor *d =
                  sgd12_descriptor_from((SIZE_T)(args.values[b.root_index] +
                                                 (uint64_t)(b.table_offset + k) * SGD12_DESCRIPTOR_SIZE));
               if (d && d->type == SGD12_DESC_CBV && d->cbv_va) {
                  uint64_t off = 0;
                  struct sgd12_resource *res = sgd12_lookup_buffer(device, d->cbv_va, &off);
                  if (res && res->pipe) {
                     cb.buffer = res->pipe;
                     cb.buffer_offset = (unsigned)off;
                     cb.buffer_size = MIN2(d->cbv_size, (unsigned)(res->size - off));
                  }
               }
            }
            const unsigned pipe_slot = Shader_pipe_constant_buffer_index(slot);
            if (pipe_slot < PIPE_MAX_CONSTANT_BUFFERS)
               pipe->set_constant_buffer(pipe, stage, pipe_slot, &cb);
            if (b.source == SGD12_SOURCE_ROOT_CONSTANTS && cb.buffer)
               pipe_resource_reference(&cb.buffer, NULL);
            break;
         }
         case SGD12_BIND_SRV: {
            if (slot >= SGD12_MAX_SRVS || !(b.elements[k / 64u] >> (k % 64u) & 1u))
               break;
            struct pipe_sampler_view *sv = NULL;
            if (b.source == SGD12_SOURCE_ROOT_DESCRIPTOR && b.root_index < SGD12_MAX_ROOT_PARAMS) {
               uint64_t off = 0;
               struct sgd12_resource *res = sgd12_lookup_buffer(device, args.values[b.root_index], &off);
               if (res)
                  sv = sgd12_buffer_sampler_view(device, res, off, res->size - off, PIPE_FORMAT_R32_UINT);
            } else if (b.source == SGD12_SOURCE_TABLE && b.root_index < SGD12_MAX_ROOT_PARAMS &&
                       args.values[b.root_index]) {
               const struct sgd12_descriptor *d =
                  sgd12_descriptor_from((SIZE_T)(args.values[b.root_index] +
                                                 (uint64_t)(b.table_offset + k) * SGD12_DESCRIPTOR_SIZE));
               if (d && d->type == SGD12_DESC_SRV && d->view)
                  srv_descriptors[slot] = d;
            }
            srvs[slot] = sv;
            num_srvs = MAX2(num_srvs, slot + 1u);
            break;
         }
         case SGD12_BIND_SAMPLER: {
            if (slot >= SGD12_MAX_SAMPLERS)
               break;
            void *cso = NULL;
            if (b.source == SGD12_SOURCE_STATIC_SAMPLER && rs && b.root_index < rs->static_samplers.size()) {
               if (rs->static_samplers[b.root_index].sampler)
                  cso = rs->static_samplers[b.root_index].sampler->cso;
            } else if (b.source == SGD12_SOURCE_TABLE && b.root_index < SGD12_MAX_ROOT_PARAMS &&
                       args.values[b.root_index]) {
               const struct sgd12_descriptor *d =
                  sgd12_descriptor_from((SIZE_T)(args.values[b.root_index] +
                                                 (uint64_t)(b.table_offset + k) * SGD12_DESCRIPTOR_SIZE));
               if (d && d->type == SGD12_DESC_SAMPLER && d->sampler)
                  cso = d->sampler->cso;
            }
            samplers[slot] = cso;
            num_samplers = MAX2(num_samplers, slot + 1u);
            break;
         }
         case SGD12_BIND_UAV: {
            if (slot >= SGD12_MAX_UAVS)
               break;
            if (b.source == SGD12_SOURCE_ROOT_DESCRIPTOR && b.root_index < SGD12_MAX_ROOT_PARAMS) {
               uint64_t off = 0;
               struct sgd12_resource *res = sgd12_lookup_buffer(device, args.values[b.root_index], &off);
               if (res && res->pipe) {
                  images[slot].resource = res->pipe;
                  images[slot].format = PIPE_FORMAT_R32_UINT;
                  images[slot].access = PIPE_IMAGE_ACCESS_READ_WRITE;
                  images[slot].shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;
                  images[slot].u.buf.offset = (unsigned)off;
                  images[slot].u.buf.size = (unsigned)(res->size - off);
               }
            } else if (b.source == SGD12_SOURCE_TABLE && b.root_index < SGD12_MAX_ROOT_PARAMS &&
                       args.values[b.root_index]) {
               const struct sgd12_descriptor *d =
                  sgd12_descriptor_from((SIZE_T)(args.values[b.root_index] +
                                                 (uint64_t)(b.table_offset + k) * SGD12_DESCRIPTOR_SIZE));
               if (d && d->type == SGD12_DESC_VIEW && d->view) {
                  images[slot] = d->view->image;
                  if (b.counter != ~0u && d->view->counter && d->view->counter->pipe) {
                     const unsigned cslot = shader->counter_base + b.counter + k;
                     assert(cslot < PIPE_MAX_SHADER_IMAGES);
                     images[cslot].resource = d->view->counter->pipe;
                     images[cslot].format = PIPE_FORMAT_R32_UINT;
                     images[cslot].access = PIPE_IMAGE_ACCESS_READ_WRITE;
                     images[cslot].shader_access = PIPE_IMAGE_ACCESS_READ_WRITE;
                     images[cslot].u.buf.offset = (unsigned)d->view->counter_offset;
                     images[cslot].u.buf.size = 4u;
                     num_images = MAX2(num_images, cslot + 1u);
                  }
               }
            }
            num_images = MAX2(num_images, slot + 1u);
            break;
         }
         }
      }
   }

   AcquireSRWLockShared(&device->srv_lock);
   for (unsigned i = 0; i < num_srvs; ++i) {
      const struct sgd12_descriptor *d = srv_descriptors[i];
      if (d && d->view->serial == d->view_serial && d->view->sampler_view) {
         held_srvs[num_held_srvs] = NULL;
         pipe_sampler_view_reference(&held_srvs[num_held_srvs++], d->view->sampler_view);
         srvs[i] = d->view->sampler_view;
      }
   }
   ReleaseSRWLockShared(&device->srv_lock);
   pipe->set_sampler_views(pipe, stage, 0, num_srvs, 0, num_srvs ? srvs : NULL);
   for (unsigned i = 0; i < num_held_srvs; ++i)
      pipe_sampler_view_reference(&held_srvs[i], NULL);
   pipe->bind_sampler_states(pipe, stage, 0, num_samplers, num_samplers ? samplers : NULL);
   if (pipe->set_shader_images)
      pipe->set_shader_images(pipe, stage, 0, num_images, 0, num_images ? images : NULL);
   return true;
}

static void
sgd12_release_stream_output(struct sgd12_exec_state *st)
{
   static const unsigned no_offset = 0;
   struct pipe_context *pipe = st->queue->pipe;

   pipe->set_stream_output_targets(pipe, 1, &st->queue->empty_so_target, &no_offset, MESA_PRIM_UNKNOWN);
   for (unsigned i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      pipe_so_target_reference(&st->so_targets[i], NULL);
      st->so_counters[i] = NULL;
   }
}

/* The filled sizes live in application memory, which other commands may write between two draws. */
static bool
sgd12_begin_stream_output(struct sgd12_exec_state *st)
{
   struct pipe_context *pipe = st->queue->pipe;
   unsigned offsets[PIPE_MAX_SO_BUFFERS] = {};
   bool bound = false;

   if (st->so_dirty) {
      sgd12_release_stream_output(st);
      for (unsigned i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
         const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW &view = st->so_views[i];
         uint64_t offset = 0;
         uint64_t counter = 0;
         struct sgd12_resource *res = sgd12_lookup_buffer(st->queue->device, view.BufferLocation, &offset);
         struct sgd12_resource *filled = sgd12_lookup_buffer(st->queue->device, view.BufferFilledSizeLocation, &counter);
         if (!res || !res->pipe || !filled || !filled->cpu || counter + sizeof(uint32_t) > filled->size)
            continue;
         st->so_targets[i] = pipe->create_stream_output_target(pipe, res->pipe, (unsigned)offset,
                                                               (unsigned)MIN2(view.SizeInBytes, res->size - offset));
         if (st->so_targets[i])
            st->so_counters[i] = reinterpret_cast<uint32_t *>(filled->cpu + counter);
      }
      st->so_dirty = false;
   }
   for (unsigned i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      assert(!st->so_targets[i] == !st->so_counters[i]);
      if (!st->so_targets[i])
         continue;
      offsets[i] = MIN2(*st->so_counters[i], st->so_targets[i]->buffer_size);
      bound = true;
   }
   if (bound)
      pipe->set_stream_output_targets(pipe, PIPE_MAX_SO_BUFFERS, st->so_targets, offsets, MESA_PRIM_UNKNOWN);
   return bound;
}

static void
sgd12_end_stream_output(struct sgd12_exec_state *st)
{
   struct pipe_context *pipe = st->queue->pipe;

   for (unsigned i = 0; i < PIPE_MAX_SO_BUFFERS; ++i) {
      if (st->so_targets[i])
         *st->so_counters[i] = pipe->stream_output_target_offset(st->so_targets[i]);
   }
}

static bool
sgd12_query_matches(D3D12DDI_QUERY_HEAP_TYPE heap, D3D12DDI_QUERY_TYPE type, unsigned *pipe_type, unsigned *index)
{
   *index = 0;
   switch (type) {
   case D3D12DDI_QUERY_TYPE_OCCLUSION:
   case D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION:
      *pipe_type = PIPE_QUERY_OCCLUSION_COUNTER;
      return heap == D3D12DDI_QUERY_HEAP_TYPE_OCCLUSION;
   case D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS:
      *pipe_type = PIPE_QUERY_PIPELINE_STATISTICS;
      return heap == D3D12DDI_QUERY_HEAP_TYPE_PIPELINE_STATISTICS;
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3:
      *pipe_type = PIPE_QUERY_SO_STATISTICS;
      *index = (unsigned)type - (unsigned)D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0;
      return heap == D3D12DDI_QUERY_HEAP_TYPE_SO_STATISTICS;
   default:
      return false;
   }
}

static void
sgd12_store_query(const struct sgd12_active_query &active, const union pipe_query_result &res)
{
   uint8_t *out = active.heap->results + (size_t)active.index * active.heap->element_size;

   switch (active.type) {
   case D3D12DDI_QUERY_TYPE_PIPELINE_STATISTICS: {
      const struct pipe_query_data_pipeline_statistics &s = res.pipeline_statistics;
      const D3D12_QUERY_DATA_PIPELINE_STATISTICS data = {
         s.ia_vertices, s.ia_primitives, s.vs_invocations, s.gs_invocations, s.gs_primitives, s.c_invocations,
         s.c_primitives, s.ps_invocations, s.hs_invocations, s.ds_invocations, s.cs_invocations
      };
      assert(active.heap->element_size == sizeof(data));
      memcpy(out, &data, sizeof(data));
      break;
   }
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM0:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM1:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM2:
   case D3D12DDI_QUERY_TYPE_SO_STATISTICS_STREAM3: {
      const D3D12_QUERY_DATA_SO_STATISTICS data = {
         res.so_statistics.num_primitives_written, res.so_statistics.primitives_storage_needed
      };
      assert(active.heap->element_size == sizeof(data));
      memcpy(out, &data, sizeof(data));
      break;
   }
   default: {
      const uint64_t data = active.type == D3D12DDI_QUERY_TYPE_BINARY_OCCLUSION ? res.u64 != 0 : res.u64;
      assert(active.heap->element_size == sizeof(data));
      memcpy(out, &data, sizeof(data));
      break;
   }
   }
}

/* A pipeline that forces its sample count rasterizes without the depth buffer,
 * and a draw without any target covers what its viewports and scissors reach. */
static void
sgd12_update_framebuffer(struct sgd12_exec_state *st)
{
   struct pipe_context *pipe = st->queue->pipe;
   const struct sgd12_rasterizer_state *rs = st->gfx_pso->rasterizer;
   const uint8_t forced = rs ? rs->forced_samples : 0;
   unsigned width = st->fb.width, height = st->fb.height;

   if (!st->fb.nr_cbufs && !st->fb.zsbuf.texture) {
      const float limit = (float)pipe->screen->caps.max_texture_2d_size;
      width = height = 1;
      for (unsigned i = 0; i < st->num_vps; ++i) {
         const struct pipe_viewport_state *vp = &st->vps[i];
         const float right = ceilf(CLAMP(vp->translate[0] + fabsf(vp->scale[0]), 0.0f, limit));
         const float bottom = ceilf(CLAMP(vp->translate[1] + fabsf(vp->scale[1]), 0.0f, limit));
         width = MAX2(width, MIN2((unsigned)right, (unsigned)st->scissors[i].maxx));
         height = MAX2(height, MIN2((unsigned)bottom, (unsigned)st->scissors[i].maxy));
      }
   }
   if (st->fb.width == width && st->fb.height == height && st->fb.forced_samples == forced)
      return;

   st->fb.width = width;
   st->fb.height = height;
   st->fb.forced_samples = forced;
   struct pipe_framebuffer_state fb = st->fb;
   if (forced)
      memset(&fb.zsbuf, 0, sizeof(fb.zsbuf));
   pipe->set_framebuffer_state(pipe, &fb);
}

static bool
sgd12_prepare_graphics(struct sgd12_exec_state *st)
{
   struct pipe_context *pipe = st->queue->pipe;
   struct cso_context *cso = st->queue->cso;
   struct sgd12_device *device = st->queue->device;
   struct sgd12_pipeline_state *pso = st->gfx_pso;

   if (!pso)
      return false;

   sgd12_update_framebuffer(st);

   /* Triangles rasterize per sample on a multisampled target, and the sample
    * mask applies to the single sample of any other target. */
   const unsigned forced = st->fb.forced_samples;
   const int multisample = forced ? forced > 1 :
                           util_framebuffer_get_num_samples(&st->fb) > 1 || !(pso->sample_mask & 1);
   if (pso->rasterizer && (st->gfx_dirty || multisample != st->rs_multisample)) {
      struct pipe_rasterizer_state rs = pso->rasterizer->state;
      rs.multisample = multisample;
      rs.rasterizer_discard = pso->rasterizer_discard;
      rs.rasterization_stream = pso->rasterized_stream;
      cso_set_rasterizer(cso, &rs);
      st->rs_multisample = multisample;
   }

   if (st->gfx_dirty) {
      if (pso->blend) {
         const struct sgd12_shader *ps = pso->shaders[MESA_SHADER_FRAGMENT];
         struct pipe_blend_state blend = pso->blend->state;
         /* A pixel shader that writes its own coverage mask turns alpha to coverage off. */
         if (ps && ps->nir && (ps->nir->info.outputs_written & BITFIELD64_BIT(FRAG_RESULT_SAMPLE_MASK)))
            blend.alpha_to_coverage = 0;
         cso_set_blend(cso, &blend);
      }
      if (pso->depth_stencil)
         cso_set_depth_stencil_alpha(cso, &pso->depth_stencil->state);
      pipe->set_sample_mask(pipe, pso->sample_mask);
      pipe->set_blend_color(pipe, &st->blend_color);
      pipe->set_stencil_ref(pipe, st->stencil_ref);

      void *vs = sgd12_queue_get_shader_cso(st->queue, pso->shaders[MESA_SHADER_VERTEX]);
      void *fs = sgd12_queue_get_shader_cso(st->queue, pso->shaders[MESA_SHADER_FRAGMENT]);
      void *gs = sgd12_queue_get_shader_cso(st->queue, pso->shaders[MESA_SHADER_GEOMETRY]);
      void *tcs = sgd12_queue_get_shader_cso(st->queue, pso->shaders[MESA_SHADER_TESS_CTRL]);
      void *tes = sgd12_queue_get_shader_cso(st->queue, pso->shaders[MESA_SHADER_TESS_EVAL]);
      cso_set_vertex_shader_handle(cso, vs);
      cso_set_fragment_shader_handle(cso, fs ? fs : st->queue->empty_fs);
      cso_set_geometry_shader_handle(cso, gs);
      if (pipe->bind_tcs_state)
         cso_set_tessctrl_shader_handle(cso, tcs);
      if (pipe->bind_tes_state)
         cso_set_tesseval_shader_handle(cso, tes);
      st->gfx_dirty = false;
   }

   /* Vertex elements matched to VS NIR driver locations + bound VB strides */
   struct cso_velems_state velems = {};
   struct sgd12_shader *vs = pso->shaders[MESA_SHADER_VERTEX];
   if (vs && vs->num_vs_inputs) {
      velems.count = MIN2(vs->num_vs_inputs, PIPE_MAX_ATTRIBS);
      for (unsigned dloc = 0; dloc < velems.count; ++dloc) {
         bool matched = false;
         if (pso->layout) {
            for (const D3D12DDIARG_INPUT_ELEMENT_DESC &e : pso->layout->elements) {
               if (e.InputRegister < PIPE_MAX_ATTRIBS && vs->vs_input_driver_loc[e.InputRegister] == dloc) {
                  velems.velems[dloc].src_offset = e.AlignedByteOffset;
                  velems.velems[dloc].vertex_buffer_index = e.InputSlot;
                  velems.velems[dloc].src_format = sgd12_format(e.Format);
                  /* Without a step rate every instance reads the data of the first one. */
                  velems.velems[dloc].instance_divisor =
                     e.InputSlotClass != D3D12DDI_INPUT_CLASSIFICIATION_PER_INSTANCE_DATA ? 0 :
                     e.InstanceDataStepRate ? e.InstanceDataStepRate : UINT32_MAX;
                  velems.velems[dloc].src_stride =
                     e.InputSlot < SGD12_MAX_VERTEX_BUFFERS ? st->vbs[e.InputSlot].StrideInBytes : 0;
                  matched = true;
                  break;
               }
            }
         }
         if (!matched) {
            velems.velems[dloc].src_offset = 0;
            velems.velems[dloc].vertex_buffer_index = 0;
            velems.velems[dloc].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
            velems.velems[dloc].src_stride = 0;
         }
      }
   }
   cso_set_vertex_elements(cso, &velems);

   /* Vertex buffers */
   struct pipe_vertex_buffer pvbs[SGD12_MAX_VERTEX_BUFFERS] = {};
   unsigned ends[SGD12_MAX_VERTEX_BUFFERS] = {};
   unsigned num_vbs = 0;
   for (unsigned i = 0; i < SGD12_MAX_VERTEX_BUFFERS; ++i) {
      if (!st->vbs[i].BufferLocation || !st->vbs[i].SizeInBytes)
         continue;
      uint64_t off = 0;
      struct sgd12_resource *res = sgd12_lookup_buffer(device, st->vbs[i].BufferLocation, &off);
      if (res && res->pipe) {
         pvbs[i].buffer.resource = res->pipe;
         pvbs[i].buffer_offset = (unsigned)off;
         ends[i] = (unsigned)MIN2(off + st->vbs[i].SizeInBytes, (uint64_t)UINT32_MAX);
         num_vbs = i + 1u;
      }
   }
   pipe->set_vertex_buffers(pipe, num_vbs, num_vbs ? pvbs : NULL);
   if (pipe->set_buffer_ends) {
      uint64_t off = 0;
      const struct sgd12_resource *ib_res = sgd12_lookup_buffer(device, st->ib.BufferLocation, &off);
      const uint64_t end = ib_res && ib_res->pipe ? off + st->ib.SizeInBytes : 0;

      pipe->set_buffer_ends(pipe, num_vbs, ends, (unsigned)MIN2(end, (uint64_t)UINT32_MAX));
   }

   /* Viewports and scissors */
   if (st->num_vps)
      pipe->set_viewport_states(pipe, 0, st->num_vps, st->vps);
   {
      /* A viewport or a scissor that is not set lets nothing through. */
      const unsigned used = MIN2(st->num_vps, st->num_scissors);
      const unsigned sent = MAX2(used, st->scissors_sent);
      struct pipe_scissor_state scissors[SGD12_MAX_VIEWPORTS] = {};

      memcpy(scissors, st->scissors, used * sizeof(scissors[0]));
      if (sent)
         pipe->set_scissor_states(pipe, 0, sent, scissors);
      st->scissors_sent = used;
   }

   /* Shader bindings */
   const struct sgd12_root_signature *rs = st->root[0].sig ? st->root[0].sig : pso->root_signature;
   static const mesa_shader_stage gfx_stages[] = {
      MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT, MESA_SHADER_GEOMETRY,
      MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
   };
   for (mesa_shader_stage stage : gfx_stages) {
      if (pso->shaders[stage] && !sgd12_bind_stage_resources(st, pso->shaders[stage], st->root[0], rs))
         return false;
   }
   return true;
}

static void
sgd12_do_draw(struct sgd12_exec_state *st, bool indexed, uint32_t count, uint32_t instances,
              uint32_t start, int32_t base_vertex, uint32_t start_instance)
{
   if (!count || !instances || !st->gfx_pso || st->predicated_out)
      return;

   if (!sgd12_prepare_graphics(st))
      return;
   struct pipe_context *pipe = st->queue->pipe;
   unsigned patch_verts = 0;
   struct pipe_draw_info info = {};
   info.mode = sgd12_prim_mode(st->topology, &patch_verts);
   if (patch_verts && pipe->set_patch_vertices)
      pipe->set_patch_vertices(pipe, (uint8_t)patch_verts);
   info.instance_count = instances;
   info.start_instance = start_instance;

   struct pipe_draw_start_count_bias draw = {};
   draw.start = start;
   draw.count = count;
   draw.index_bias = base_vertex;

   if (indexed) {
      uint64_t off = 0;
      struct sgd12_resource *ib_res = sgd12_lookup_buffer(st->queue->device, st->ib.BufferLocation, &off);
      const unsigned index_size = st->ib.Format == DXGI_FORMAT_R32_UINT ? 4u : 2u;
      info.index_size = (uint8_t)index_size;
      if (ib_res && ib_res->pipe) {
         info.index.resource = ib_res->pipe;
         draw.start = (unsigned)MIN2(start + off / index_size, (uint64_t)UINT32_MAX);
      } else {
         /* Every index reads as zero, the end set with the state covers none */
         static const uint32_t no_index = 0;

         if (!pipe->set_buffer_ends)
            return;
         info.has_user_indices = true;
         info.index.user = &no_index;
      }
      if (st->gfx_pso->strip_cut != D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_DISABLED) {
         info.primitive_restart = true;
         info.restart_index = st->gfx_pso->strip_cut == D3D12DDI_INDEX_BUFFER_STRIP_CUT_VALUE_0xFFFFFFFF
                              ? 0xffffffffu : 0xffffu;
      }
   }
   const bool capture = sgd12_begin_stream_output(st);
   pipe->draw_vbo(pipe, &info, 0, NULL, &draw, 1);
   if (capture)
      sgd12_end_stream_output(st);
}

static void
sgd12_do_dispatch(struct sgd12_exec_state *st, uint32_t x, uint32_t y, uint32_t z)
{
   if (!x || !y || !z || !st->cs_pso || !st->cs_pso->shaders[MESA_SHADER_COMPUTE] || st->predicated_out)
      return;
   struct pipe_context *pipe = st->queue->pipe;
   struct sgd12_shader *cs = st->cs_pso->shaders[MESA_SHADER_COMPUTE];
   void *cso = sgd12_queue_get_shader_cso(st->queue, cs);
   if (!cso || !pipe->bind_compute_state || !pipe->launch_grid)
      return;

   pipe->bind_compute_state(pipe, cso);
   const struct sgd12_root_signature *rs = st->root[1].sig ? st->root[1].sig : st->cs_pso->root_signature;
   if (!sgd12_bind_stage_resources(st, cs, st->root[1], rs))
      return;

   struct pipe_grid_info grid = {};
   grid.block[0] = MAX2(cs->block[0], 1u);
   grid.block[1] = MAX2(cs->block[1], 1u);
   grid.block[2] = MAX2(cs->block[2], 1u);
   grid.grid[0] = x;
   grid.grid[1] = y;
   grid.grid[2] = z;
   pipe->launch_grid(pipe, &grid);
   if (pipe->memory_barrier)
      pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
}

static uint32_t
sgd12_clear_integer(float value, bool is_signed)
{
   if (is_signed)
      return value > -2147483648.0f ? (value < 2147483648.0f ? (uint32_t)(int32_t)value : 0x7fffffffu)
                                    : (value <= -2147483648.0f ? 0x80000000u : 0u);
   return value > 0.0f ? (value < 4294967296.0f ? (uint32_t)value : 0xffffffffu) : 0u;
}

/* Integer targets take the truncated color, limited to the range of the format */
static union pipe_color_union
sgd12_clear_color(enum pipe_format format, const float color[4])
{
   union pipe_color_union result;
   const bool is_sint = util_format_is_pure_sint(format);

   memcpy(result.f, color, sizeof(result.f));
   if (is_sint || util_format_is_pure_uint(format)) {
      for (unsigned i = 0; i < 4; ++i)
         result.ui[i] = sgd12_clear_integer(color[i], is_sint);
   }
   return result;
}

/* An unsigned clear stores the low bits of each value in the channel, whatever the format */
static void
sgd12_pack_bits(enum pipe_format format, const uint32_t values[4], union util_color *texel)
{
   memset(texel, 0, sizeof(*texel));
   if (format == PIPE_FORMAT_R11G11B10_FLOAT) {
      texel->ui[0] = (values[0] & 0x7ffu) | (values[1] & 0x7ffu) << 11 | (values[2] & 0x3ffu) << 22;
      return;
   }
   const struct util_format_description *desc = util_format_description(format);
   assert(desc->block.width == 1 && desc->block.height == 1 && desc->block.bits <= sizeof(*texel) * 8);
   for (unsigned i = 0; i < 4; ++i) {
      const unsigned channel = desc->swizzle[i];
      if (channel >= desc->nr_channels)
         continue;
      const unsigned size = desc->channel[channel].size, shift = desc->channel[channel].shift;
      assert(shift % 32 + size <= 32);
      texel->ui[shift / 32] |= (size < 32 ? values[i] & ((1u << size) - 1) : values[i]) << (shift % 32);
   }
}

static void
sgd12_clear_uav(struct pipe_context *pipe, const struct sgd12_clear_uav_cmd *c, bool is_float,
                const D3D12DDI_RECT *rects)
{
   const struct pipe_image_view *image = &c->view->image;
   struct pipe_resource *resource = image->resource;
   const enum pipe_format format = image->format != PIPE_FORMAT_NONE ? image->format : PIPE_FORMAT_R32_UINT;
   const unsigned bytes = util_format_get_blocksize(format);
   union util_color texel;

   if (is_float) {
      float color[4];
      memcpy(color, c->values, sizeof(color));
      const union pipe_color_union converted = sgd12_clear_color(format, color);
      util_pack_color_union(format, &texel, &converted);
   } else {
      sgd12_pack_bits(format, c->values, &texel);
   }

   const bool buffer = resource->target == PIPE_BUFFER;
   const unsigned level = buffer ? 0 : image->u.tex.level;
   const unsigned width = buffer ? image->u.buf.size / bytes : u_minify(resource->width0, level);
   const unsigned height = buffer ? 1 : u_minify(resource->height0, level);
   const D3D12DDI_RECT whole = { 0, 0, (LONG)width, (LONG)height };
   const uint32_t count = c->rect_count ? c->rect_count : 1;

   for (uint32_t i = 0; i < count; ++i) {
      const D3D12DDI_RECT *rect = c->rect_count ? &rects[i] : &whole;
      struct pipe_box box = {};
      box.x = MAX2(rect->left, 0);
      box.y = MAX2(rect->top, 0);
      box.width = (int)MIN2((unsigned)MAX2(rect->right, 0), width) - box.x;
      box.height = (int)MIN2((unsigned)MAX2(rect->bottom, 0), height) - box.y;
      if (box.width <= 0 || box.height <= 0)
         continue;
      if (buffer) {
         pipe->clear_buffer(pipe, resource, image->u.buf.offset + box.x * bytes, box.width * bytes, &texel, bytes);
         continue;
      }
      box.z = image->u.tex.first_layer;
      box.depth = image->u.tex.last_layer - image->u.tex.first_layer + 1;
      struct pipe_transfer *transfer = NULL;
      uint8_t *data = static_cast<uint8_t *>(pipe->texture_map(pipe, resource, level, PIPE_MAP_WRITE, &box, &transfer));
      if (!data)
         continue;
      util_fill_box(data, format, transfer->stride, transfer->layer_stride, 0, 0, 0, box.width, box.height, box.depth,
                    &texel);
      pipe->texture_unmap(pipe, transfer);
   }
}

/* Where the bytes of one plane sit in a texel; a depth buffer keeps its stencil plane in the same texels */
struct sgd12_plane { unsigned offset, data, size; bool shared; };

static struct sgd12_plane
sgd12_format_plane(enum pipe_format format, unsigned plane)
{
   if (format == PIPE_FORMAT_Z24_UNORM_S8_UINT)
      return plane ? sgd12_plane{ 3, 1, 1, true } : sgd12_plane{ 0, 3, 4, true };
   if (format == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT)
      return plane ? sgd12_plane{ 4, 1, 1, true } : sgd12_plane{ 0, 4, 4, true };
   const unsigned bytes = util_format_get_blocksize(format);
   return { 0, bytes, bytes, false };
}

static unsigned
sgd12_subresource_plane(const struct sgd12_resource *res, uint64_t sub)
{
   const unsigned layers = res->type == D3D12DDI_RT_TEXTURE3D ? 1u : MAX2(res->pipe->array_size, 1u);
   return (unsigned)(sub / (MAX2(res->mip_levels, 1u) * layers));
}

static void
sgd12_copy_plane(uint8_t *dst, unsigned dst_step, unsigned dst_stride, const struct sgd12_plane &to,
                 const uint8_t *src, unsigned src_step, unsigned src_stride, const struct sgd12_plane &from,
                 unsigned width, unsigned height)
{
   const unsigned data = MIN2(to.data, from.data), pad = to.shared ? 0 : to.size - data;

   for (unsigned y = 0; y < height; ++y) {
      for (unsigned x = 0; x < width; ++x) {
         uint8_t *texel = dst + (size_t)y * dst_stride + (size_t)x * dst_step + to.offset;
         memcpy(texel, src + (size_t)y * src_stride + (size_t)x * src_step + from.offset, data);
         if (pad)
            memset(texel + data, 0, pad);
      }
   }
}

static void
sgd12_take_extreme(enum pipe_format format, bool minimum, union pipe_color_union *kept,
                   const union pipe_color_union *texels, unsigned width)
{
   const bool is_uint = util_format_is_pure_uint(format), is_sint = util_format_is_pure_sint(format);

   for (unsigned x = 0; x < width; ++x) {
      for (unsigned i = 0; i < 4; ++i) {
         union pipe_color_union *to = &kept[x];
         const union pipe_color_union *from = &texels[x];
         if (is_uint)
            to->ui[i] = minimum ? MIN2(to->ui[i], from->ui[i]) : MAX2(to->ui[i], from->ui[i]);
         else if (is_sint)
            to->i[i] = minimum ? MIN2(to->i[i], from->i[i]) : MAX2(to->i[i], from->i[i]);
         else
            to->f[i] = minimum ? fminf(to->f[i], from->f[i]) : fmaxf(to->f[i], from->f[i]);
      }
   }
}

/* Each channel becomes the smallest or the largest value among the samples */
static void
sgd12_resolve_extreme(struct pipe_context *pipe, const struct pipe_blit_info *blit, bool minimum)
{
   const enum pipe_format format = blit->src.format;
   const unsigned width = blit->src.box.width, height = blit->src.box.height;
   const unsigned samples = blit->src.resource->nr_samples;

   assert(samples > 1 && blit->dst.resource->nr_samples <= 1);
   /* The adapter has no programmable sample positions, so the runtime refuses depth buffers */
   assert(!util_format_is_depth_or_stencil(blit->src.resource->format));

   std::vector<union pipe_color_union> kept((size_t)width * height), row(width);
   for (unsigned sample = 0; sample < samples; ++sample) {
      struct pipe_transfer *transfer = NULL;
      const uint8_t *data = static_cast<const uint8_t *>(llvmpipe_transfer_map_ms(pipe, blit->src.resource,
                                      blit->src.level, PIPE_MAP_READ, sample, &blit->src.box, &transfer));
      if (!data)
         return;
      for (unsigned y = 0; y < height; ++y) {
         union pipe_color_union *line = &kept[(size_t)y * width];
         util_format_unpack_rgba(format, sample ? row.data() : line, data + (size_t)y * transfer->stride, width);
         if (sample)
            sgd12_take_extreme(format, minimum, line, row.data(), width);
      }
      pipe->texture_unmap(pipe, transfer);
   }

   struct pipe_transfer *transfer = NULL;
   uint8_t *data = static_cast<uint8_t *>(pipe->texture_map(pipe, blit->dst.resource, blit->dst.level, PIPE_MAP_WRITE,
                                                            &blit->dst.box, &transfer));
   if (!data)
      return;
   for (unsigned y = 0; y < height; ++y)
      util_format_pack_rgba(format, data + (size_t)y * transfer->stride, &kept[(size_t)y * width], width);
   pipe->texture_unmap(pipe, transfer);
}

static void
sgd12_do_copy_texture(struct sgd12_exec_state *st, const struct sgd12_copy_tex_cmd *c)
{
   if (!c->dst || !c->src || !c->dst->pipe || !c->src->pipe)
      return;
   struct pipe_context *pipe = st->queue->pipe;

   if (!c->dst_pitched && c->src_pitched) {
      /* Buffer (pitched footprint) -> Texture subresource */
      const unsigned sub = (unsigned)c->dst_off_or_sub;
      struct pipe_resource *dst = sgd12_plane_texture(c->dst, sgd12_subresource_plane(c->dst, sub));
      const unsigned mip = sgd12_level(dst, sub % MAX2(c->dst->mip_levels, 1u));
      const unsigned layer = sub / MAX2(c->dst->mip_levels, 1u) % MAX2(dst->array_size, 1u);
      const struct sgd12_plane plane = sgd12_format_plane(dst->format, sgd12_subresource_plane(c->dst, sub));
      const enum pipe_format fmt = dst->format;
      const unsigned bx = c->has_box ? (unsigned)c->box.Left : 0;
      const unsigned by = c->has_box ? (unsigned)c->box.Top : 0;
      const unsigned bz = c->has_box ? (unsigned)c->box.Front : 0;
      const unsigned w = c->has_box ? (unsigned)(c->box.Right - c->box.Left) : c->src_layout.PhysicalWidth;
      const unsigned h = c->has_box ? (unsigned)(c->box.Bottom - c->box.Top) : c->src_layout.PhysicalHeight;
      const unsigned d = c->has_box ? (unsigned)(c->box.Back - c->box.Front) : c->src_layout.PhysicalDepth;
      const unsigned mw = u_minify(dst->width0, mip);
      const unsigned mh = u_minify(dst->height0, mip);
      const unsigned md = c->dst->type == D3D12DDI_RT_TEXTURE3D ? u_minify(dst->depth0, mip) : 1u;
      struct pipe_box dst_box = {};
      dst_box.x = (int)c->dst_x;
      dst_box.y = (int)c->dst_y;
      dst_box.z = (int)(c->dst->type == D3D12DDI_RT_TEXTURE3D ? c->dst_z : layer);
      dst_box.width = (int)MIN2(w, mw > c->dst_x ? mw - c->dst_x : 0);
      dst_box.height = (int)MIN2(h, mh > c->dst_y ? mh - c->dst_y : 0);
      dst_box.depth = (int)MIN2(d, md > c->dst_z ? md - c->dst_z : 0);
      if (dst_box.width <= 0 || dst_box.height <= 0 || dst_box.depth <= 0 || !c->src->cpu)
         return;
      const unsigned bw = util_format_get_blockwidth(fmt);
      const unsigned bh = util_format_get_blockheight(fmt);
      const unsigned bs = plane.size;
      const uint64_t src_off = c->src_off_or_sub +
                               (uint64_t)bz * c->src_layout.SlicePitch +
                               (uint64_t)(by / bh) * c->src_layout.Pitch +
                               (uint64_t)(bx / bw) * bs;
      if (src_off >= c->src->size)
         return;
      if (plane.shared) {
         const struct sgd12_plane packed = { 0, plane.size, plane.size, false };
         struct pipe_transfer *xfer = NULL;
         uint8_t *mapped = static_cast<uint8_t *>(pipe->texture_map(pipe, dst, mip, PIPE_MAP_READ_WRITE,
                                                                    &dst_box, &xfer));
         if (!mapped)
            return;
         sgd12_copy_plane(mapped, util_format_get_blocksize(fmt), xfer->stride, plane, c->src->cpu + src_off, bs,
                          c->src_layout.Pitch, packed, dst_box.width, dst_box.height);
         pipe->texture_unmap(pipe, xfer);
         return;
      }
      pipe->texture_subdata(pipe, dst, mip, PIPE_MAP_WRITE, &dst_box,
                            c->src->cpu + src_off, c->src_layout.Pitch, c->src_layout.SlicePitch);
      return;
   }

   if (c->dst_pitched && !c->src_pitched) {
      /* Texture subresource -> Buffer (pitched footprint) */
      const unsigned sub = (unsigned)c->src_off_or_sub;
      struct pipe_resource *src = sgd12_plane_texture(c->src, sgd12_subresource_plane(c->src, sub));
      const unsigned mip = sgd12_level(src, sub % MAX2(c->src->mip_levels, 1u));
      const unsigned layer = sub / MAX2(c->src->mip_levels, 1u) % MAX2(src->array_size, 1u);
      const struct sgd12_plane plane = sgd12_format_plane(src->format, sgd12_subresource_plane(c->src, sub));
      const unsigned mw = u_minify(src->width0, mip);
      const unsigned mh = u_minify(src->height0, mip);
      const unsigned md = c->src->type == D3D12DDI_RT_TEXTURE3D ? u_minify(src->depth0, mip) : 1u;
      struct pipe_box src_box = {};
      src_box.x = c->has_box ? (int)c->box.Left : 0;
      src_box.y = c->has_box ? (int)c->box.Top : 0;
      src_box.z = (int)(c->src->type == D3D12DDI_RT_TEXTURE3D ? (c->has_box ? c->box.Front : 0) : layer);
      src_box.width = (int)(c->has_box ? (c->box.Right - c->box.Left) : mw);
      src_box.height = (int)(c->has_box ? (c->box.Bottom - c->box.Top) : mh);
      src_box.depth = (int)(c->has_box ? (c->box.Back - c->box.Front) : md);
      if (src_box.width <= 0 || src_box.height <= 0 || src_box.depth <= 0 || !c->dst->cpu)
         return;
      struct pipe_transfer *xfer = NULL;
      uint8_t *mapped = static_cast<uint8_t *>(pipe->texture_map(pipe, src, mip, PIPE_MAP_READ, &src_box, &xfer));
      if (!mapped)
         return;
      const enum pipe_format fmt = src->format;
      const unsigned bw = util_format_get_blockwidth(fmt);
      const unsigned bh = util_format_get_blockheight(fmt);
      const unsigned bs = plane.size;
      const unsigned row_bytes = DIV_ROUND_UP((unsigned)src_box.width, bw) * bs;
      const unsigned rows = DIV_ROUND_UP((unsigned)src_box.height, bh);
      for (int z = 0; z < src_box.depth; ++z) {
         for (unsigned y = 0; y < rows; ++y) {
            const uint64_t dst_off = c->dst_off_or_sub +
                                     (uint64_t)(c->dst_z + (unsigned)z) * c->dst_layout.SlicePitch +
                                     (uint64_t)(c->dst_y / bh + y) * c->dst_layout.Pitch +
                                     (uint64_t)(c->dst_x / bw) * bs;
            if (dst_off + row_bytes <= c->dst->size) {
               const uint8_t *row = mapped + (size_t)z * xfer->layer_stride + (size_t)y * xfer->stride;
               const struct sgd12_plane packed = { 0, plane.size, plane.size, false };
               if (plane.shared)
                  sgd12_copy_plane(c->dst->cpu + dst_off, bs, 0, packed, row, util_format_get_blocksize(fmt), 0, plane,
                                   src_box.width, 1);
               else
                  memcpy(c->dst->cpu + dst_off, row, row_bytes);
            }
         }
      }
      pipe->texture_unmap(pipe, xfer);
      return;
   }

   if (!c->dst_pitched && !c->src_pitched) {
      /* Texture subresource -> Texture subresource */
      const unsigned dst_sub = (unsigned)c->dst_off_or_sub;
      struct pipe_resource *dst = sgd12_plane_texture(c->dst, sgd12_subresource_plane(c->dst, dst_sub));
      const unsigned dst_mip = sgd12_level(dst, dst_sub % MAX2(c->dst->mip_levels, 1u));
      const unsigned dst_layer = dst_sub / MAX2(c->dst->mip_levels, 1u) % MAX2(dst->array_size, 1u);
      const unsigned src_sub = (unsigned)c->src_off_or_sub;
      struct pipe_resource *src = sgd12_plane_texture(c->src, sgd12_subresource_plane(c->src, src_sub));
      const unsigned src_mip = sgd12_level(src, src_sub % MAX2(c->src->mip_levels, 1u));
      const unsigned src_layer = src_sub / MAX2(c->src->mip_levels, 1u) % MAX2(src->array_size, 1u);
      const unsigned mw = u_minify(src->width0, src_mip);
      const unsigned mh = u_minify(src->height0, src_mip);
      const unsigned md = c->src->type == D3D12DDI_RT_TEXTURE3D ? u_minify(src->depth0, src_mip) : 1u;
      struct pipe_box src_box = {};
      src_box.x = c->has_box ? (int)c->box.Left : 0;
      src_box.y = c->has_box ? (int)c->box.Top : 0;
      src_box.z = (int)(c->src->type == D3D12DDI_RT_TEXTURE3D ? (c->has_box ? c->box.Front : 0) : src_layer);
      src_box.width = (int)(c->has_box ? (c->box.Right - c->box.Left) : mw);
      src_box.height = (int)(c->has_box ? (c->box.Bottom - c->box.Top) : mh);
      src_box.depth = (int)(c->has_box ? (c->box.Back - c->box.Front) : md);
      const unsigned dst_z = c->dst->type == D3D12DDI_RT_TEXTURE3D ? c->dst_z : dst_layer;
      const enum pipe_format dst_format = dst->format, src_format = src->format;
      const struct sgd12_plane to = sgd12_format_plane(dst_format, sgd12_subresource_plane(c->dst, dst_sub));
      const struct sgd12_plane from = sgd12_format_plane(src_format, sgd12_subresource_plane(c->src, src_sub));
      if (to.shared || from.shared) {
         struct pipe_box dst_box = src_box;
         dst_box.x = (int)c->dst_x;
         dst_box.y = (int)c->dst_y;
         dst_box.z = (int)dst_z;
         const unsigned samples = MAX2(src->nr_samples, 1);
         assert(samples == MAX2(dst->nr_samples, 1));
         for (unsigned sample = 0; sample < samples; ++sample) {
            struct pipe_transfer *read = NULL, *write = NULL;
            uint8_t *data = static_cast<uint8_t *>(llvmpipe_transfer_map_ms(pipe, src, src_mip, PIPE_MAP_READ,
                                                                            sample, &src_box, &read));
            uint8_t *target = data ? static_cast<uint8_t *>(llvmpipe_transfer_map_ms(pipe, dst, dst_mip,
                                                            PIPE_MAP_READ_WRITE, sample, &dst_box, &write)) : NULL;
            if (target) {
               sgd12_copy_plane(target, util_format_get_blocksize(dst_format), write->stride, to, data,
                                util_format_get_blocksize(src_format), read->stride, from, src_box.width, src_box.height);
               pipe->texture_unmap(pipe, write);
            }
            if (data)
               pipe->texture_unmap(pipe, read);
         }
         return;
      }
      pipe->resource_copy_region(pipe, dst, dst_mip, c->dst_x, c->dst_y, dst_z,
                                 src, src_mip, &src_box);
   }
}

static void
sgd12_execute_stream(struct sgd12_exec_state *st, const uint8_t *data, size_t size)
{
   struct pipe_context *pipe = st->queue->pipe;
   size_t pos = 0;

   while (pos + sizeof(struct sgd12_cmd_hdr) <= size) {
      struct sgd12_cmd_hdr hdr;
      memcpy(&hdr, data + pos, sizeof(hdr));
      pos += sizeof(hdr);
      if (pos + hdr.size > size)
         break;
      const uint8_t *payload = data + pos;
      pos += hdr.size;

      switch ((enum sgd12_cmd_op)hdr.op) {
      case SGD12_CMD_SET_PSO: {
         struct sgd12_pipeline_state *pso = NULL;
         memcpy(&pso, payload, sizeof(pso));
         if (pso) {
            if (pso->compute) {
               st->cs_pso = pso;
            } else {
               st->gfx_pso = pso;
               st->gfx_dirty = true;
            }
         }
         break;
      }
      case SGD12_CMD_CLEAR_ROOT:
         st->root[0] = sgd12_root_arg_state();
         st->root[1] = sgd12_root_arg_state();
         break;
      case SGD12_CMD_SET_ROOT_SIG: {
         struct sgd12_root_signature *rs = NULL;
         memcpy(&rs, payload, sizeof(rs));
         st->root[hdr.aux & 1u].sig = rs;
         break;
      }
      case SGD12_CMD_SET_ROOT_TABLE:
      case SGD12_CMD_SET_ROOT_DESCRIPTOR: {
         struct sgd12_root_u64_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (c.index < SGD12_MAX_ROOT_PARAMS)
            st->root[hdr.aux & 1u].values[c.index] = c.value;
         break;
      }
      case SGD12_CMD_SET_ROOT_CONSTANTS: {
         struct sgd12_root_const_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (c.index < SGD12_MAX_ROOT_PARAMS && c.offset < SGD12_MAX_ROOT_DWORDS) {
            const uint32_t n = MIN2(c.count, SGD12_MAX_ROOT_DWORDS - c.offset);
            memcpy(&st->root[hdr.aux & 1u].constants[c.index][c.offset], payload + sizeof(c), n * sizeof(uint32_t));
            st->root[hdr.aux & 1u].constant_counts[c.index] =
               MAX2(st->root[hdr.aux & 1u].constant_counts[c.index], c.offset + n);
         }
         break;
      }
      case SGD12_CMD_IA_TOPOLOGY: {
         uint32_t v = 0;
         memcpy(&v, payload, sizeof(v));
         st->topology = (D3D12DDI_PRIMITIVE_TOPOLOGY)v;
         break;
      }
      case SGD12_CMD_IA_VB: {
         const unsigned count = hdr.size / sizeof(D3D12DDI_VERTEX_BUFFER_VIEW);
         for (unsigned i = 0; i < count && (hdr.aux + i) < SGD12_MAX_VERTEX_BUFFERS; ++i)
            memcpy(&st->vbs[hdr.aux + i], payload + i * sizeof(D3D12DDI_VERTEX_BUFFER_VIEW),
                   sizeof(D3D12DDI_VERTEX_BUFFER_VIEW));
         break;
      }
      case SGD12_CMD_IA_IB:
         memcpy(&st->ib, payload, sizeof(st->ib));
         break;
      case SGD12_CMD_SO_TARGETS: {
         const unsigned count = hdr.size / sizeof(D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW);
         for (unsigned i = 0; i < count && (hdr.aux + i) < PIPE_MAX_SO_BUFFERS; ++i)
            memcpy(&st->so_views[hdr.aux + i], payload + i * sizeof(D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW),
                   sizeof(D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW));
         st->so_dirty = true;
         break;
      }
      case SGD12_CMD_RS_VIEWPORTS: {
         const unsigned count = MIN2((unsigned)hdr.aux, SGD12_MAX_VIEWPORTS);
         const D3D12DDI_VIEWPORT *vps = reinterpret_cast<const D3D12DDI_VIEWPORT *>(payload);
         st->num_vps = count;
         for (unsigned i = 0; i < count; ++i) {
            st->vps[i].scale[0] = vps[i].Width * 0.5f;
            st->vps[i].scale[1] = -vps[i].Height * 0.5f;
            st->vps[i].scale[2] = vps[i].MaxDepth - vps[i].MinDepth;
            st->vps[i].translate[0] = vps[i].TopLeftX + vps[i].Width * 0.5f;
            st->vps[i].translate[1] = vps[i].TopLeftY + vps[i].Height * 0.5f;
            st->vps[i].translate[2] = vps[i].MinDepth;
            st->vps[i].swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
            st->vps[i].swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
            st->vps[i].swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
            st->vps[i].swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
         }
         break;
      }
      case SGD12_CMD_RS_SCISSORS: {
         const unsigned count = MIN2((unsigned)hdr.aux, SGD12_MAX_VIEWPORTS);
         const D3D12DDI_RECT *rects = reinterpret_cast<const D3D12DDI_RECT *>(payload);
         st->num_scissors = count;
         memset(st->scissors, 0, sizeof(st->scissors));
         for (unsigned i = 0; i < count; ++i) {
            st->scissors[i].minx = rects[i].left > 0 ? (unsigned)rects[i].left : 0u;
            st->scissors[i].miny = rects[i].top > 0 ? (unsigned)rects[i].top : 0u;
            st->scissors[i].maxx = rects[i].right > 0 ? (unsigned)rects[i].right : 0u;
            st->scissors[i].maxy = rects[i].bottom > 0 ? (unsigned)rects[i].bottom : 0u;
         }
         break;
      }
      case SGD12_CMD_OM_BLEND_FACTOR:
         memcpy(st->blend_color.color, payload, sizeof(st->blend_color.color));
         pipe->set_blend_color(pipe, &st->blend_color);
         break;
      case SGD12_CMD_OM_STENCIL_REF: {
         uint32_t v = 0;
         memcpy(&v, payload, sizeof(v));
         st->stencil_ref.ref_value[0] = (uint8_t)v;
         st->stencil_ref.ref_value[1] = (uint8_t)v;
         pipe->set_stencil_ref(pipe, st->stencil_ref);
         break;
      }
      case SGD12_CMD_OM_RENDER_TARGETS: {
         struct sgd12_rt_cmd c;
         memcpy(&c, payload, sizeof(c));
         st->fb.nr_cbufs = 0;
         uint32_t width = 0, height = 0;
         for (unsigned i = 0; i < PIPE_MAX_COLOR_BUFS; ++i) {
            struct sgd12_view *v = (i < c.count) ? c.rtvs[i] : NULL;
            struct pipe_resource *tex = (v && v->surface.texture) ? v->surface.texture : NULL;
            pipe_resource_reference(&st->fb.cbufs[i].texture, tex);
            if (tex) {
               st->fb.cbufs[i] = v->surface;
               st->fb.nr_cbufs = (uint8_t)(i + 1u);
               if (!width) {
                  width = u_minify(tex->width0, v->surface.level);
                  height = u_minify(tex->height0, v->surface.level);
               }
            } else {
               memset(&st->fb.cbufs[i], 0, sizeof(st->fb.cbufs[i]));
            }
         }
         struct pipe_resource *dtex = (c.has_dsv && c.dsv && c.dsv->surface.texture) ? c.dsv->surface.texture : NULL;
         pipe_resource_reference(&st->fb.zsbuf.texture, dtex);
         if (dtex) {
            st->fb.zsbuf = c.dsv->surface;
            if (!width) {
               width = u_minify(dtex->width0, c.dsv->surface.level);
               height = u_minify(dtex->height0, c.dsv->surface.level);
            }
         } else {
            memset(&st->fb.zsbuf, 0, sizeof(st->fb.zsbuf));
         }
         st->fb.width = width ? width : 1u;
         st->fb.height = height ? height : 1u;
         st->fb.forced_samples = 0;
         pipe->set_framebuffer_state(pipe, &st->fb);
         break;
      }
      case SGD12_CMD_CLEAR_RTV: {
         struct sgd12_clear_rtv_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (!c.view || !c.view->surface.texture)
            break;
         const union pipe_color_union col = sgd12_clear_color(c.view->surface.format, c.color);
         const unsigned w = u_minify(c.view->surface.texture->width0, c.view->surface.level);
         const unsigned h = u_minify(c.view->surface.texture->height0, c.view->surface.level);
         if (!c.rect_count) {
            pipe->clear_render_target(pipe, &c.view->surface, &col, 0, 0, w, h, false);
         } else {
            const D3D12DDI_RECT *rects = reinterpret_cast<const D3D12DDI_RECT *>(payload + sizeof(c));
            for (uint32_t i = 0; i < c.rect_count; ++i) {
               const unsigned x0 = rects[i].left > 0 ? (unsigned)rects[i].left : 0u;
               const unsigned y0 = rects[i].top > 0 ? (unsigned)rects[i].top : 0u;
               const unsigned x1 = MIN2(rects[i].right > 0 ? (unsigned)rects[i].right : 0u, w);
               const unsigned y1 = MIN2(rects[i].bottom > 0 ? (unsigned)rects[i].bottom : 0u, h);
               if (x1 > x0 && y1 > y0)
                  pipe->clear_render_target(pipe, &c.view->surface, &col, x0, y0, x1 - x0, y1 - y0, false);
            }
         }
         break;
      }
      case SGD12_CMD_CLEAR_DSV: {
         struct sgd12_clear_dsv_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (!c.view || !c.view->surface.texture)
            break;
         unsigned pflags = 0;
         if (c.flags & D3D12_CLEAR_FLAG_DEPTH) pflags |= PIPE_CLEAR_DEPTH;
         if (c.flags & D3D12_CLEAR_FLAG_STENCIL) pflags |= PIPE_CLEAR_STENCIL;
         if (!pflags)
            break;
         const unsigned w = u_minify(c.view->surface.texture->width0, c.view->surface.level);
         const unsigned h = u_minify(c.view->surface.texture->height0, c.view->surface.level);
         if (!c.rect_count) {
            pipe->clear_depth_stencil(pipe, &c.view->surface, pflags, c.depth, c.stencil, 0, 0, w, h, false);
         } else {
            const D3D12DDI_RECT *rects = reinterpret_cast<const D3D12DDI_RECT *>(payload + sizeof(c));
            for (uint32_t i = 0; i < c.rect_count; ++i) {
               const unsigned x0 = rects[i].left > 0 ? (unsigned)rects[i].left : 0u;
               const unsigned y0 = rects[i].top > 0 ? (unsigned)rects[i].top : 0u;
               const unsigned x1 = MIN2(rects[i].right > 0 ? (unsigned)rects[i].right : 0u, w);
               const unsigned y1 = MIN2(rects[i].bottom > 0 ? (unsigned)rects[i].bottom : 0u, h);
               if (x1 > x0 && y1 > y0)
                  pipe->clear_depth_stencil(pipe, &c.view->surface, pflags, c.depth, c.stencil,
                                            x0, y0, x1 - x0, y1 - y0, false);
            }
         }
         break;
      }
      case SGD12_CMD_CLEAR_UAV_UINT:
      case SGD12_CMD_CLEAR_UAV_FLOAT: {
         struct sgd12_clear_uav_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (!c.view || !c.view->image.resource)
            break;
         sgd12_clear_uav(pipe, &c, hdr.op == SGD12_CMD_CLEAR_UAV_FLOAT,
                         reinterpret_cast<const D3D12DDI_RECT *>(payload + sizeof(c)));
         break;
      }
      case SGD12_CMD_DRAW: {
         struct sgd12_draw_cmd c;
         memcpy(&c, payload, sizeof(c));
         sgd12_do_draw(st, false, c.count, c.instances, c.start, 0, c.start_inst);
         break;
      }
      case SGD12_CMD_DRAW_INDEXED: {
         struct sgd12_draw_cmd c;
         memcpy(&c, payload, sizeof(c));
         sgd12_do_draw(st, true, c.count, c.instances, c.start, c.base_vertex, c.start_inst);
         break;
      }
      case SGD12_CMD_DISPATCH: {
         struct sgd12_dispatch_cmd c;
         memcpy(&c, payload, sizeof(c));
         sgd12_do_dispatch(st, c.x, c.y, c.z);
         break;
      }
      case SGD12_CMD_EXECUTE_INDIRECT: {
         struct sgd12_indirect_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (!c.sig || !c.arg_buf || !c.arg_buf->cpu)
            break;
         uint32_t count = c.max_count;
         if (c.cnt_buf && c.cnt_buf->cpu && c.cnt_off + sizeof(uint32_t) <= c.cnt_buf->size) {
            uint32_t actual = 0;
            memcpy(&actual, c.cnt_buf->cpu + c.cnt_off, sizeof(actual));
            count = MIN2(count, actual);
         }
         for (uint32_t i = 0; i < count; ++i) {
            uint64_t off = c.arg_off + (uint64_t)i * c.sig->stride;
            for (const D3D12DDI_INDIRECT_ARGUMENT_DESC &a : c.sig->arguments) {
               if (off >= c.arg_buf->size)
                  break;
               const uint8_t *p = c.arg_buf->cpu + off;
               switch (a.Type) {
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW: {
                  D3D12_DRAW_ARGUMENTS da;
                  memcpy(&da, p, sizeof(da));
                  sgd12_do_draw(st, false, da.VertexCountPerInstance, da.InstanceCount,
                                da.StartVertexLocation, 0, da.StartInstanceLocation);
                  off += sizeof(da);
                  break;
               }
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED: {
                  D3D12_DRAW_INDEXED_ARGUMENTS da;
                  memcpy(&da, p, sizeof(da));
                  sgd12_do_draw(st, true, da.IndexCountPerInstance, da.InstanceCount,
                                da.StartIndexLocation, da.BaseVertexLocation, da.StartInstanceLocation);
                  off += sizeof(da);
                  break;
               }
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_DISPATCH: {
                  D3D12_DISPATCH_ARGUMENTS da;
                  memcpy(&da, p, sizeof(da));
                  sgd12_do_dispatch(st, da.ThreadGroupCountX, da.ThreadGroupCountY, da.ThreadGroupCountZ);
                  off += sizeof(da);
                  break;
               }
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
                  if (a.VertexBuffer.Slot < SGD12_MAX_VERTEX_BUFFERS)
                     memcpy(&st->vbs[a.VertexBuffer.Slot], p, sizeof(D3D12DDI_VERTEX_BUFFER_VIEW));
                  off += sizeof(D3D12DDI_VERTEX_BUFFER_VIEW);
                  break;
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:
                  memcpy(&st->ib, p, sizeof(D3D12DDI_INDEX_BUFFER_VIEW));
                  off += sizeof(D3D12DDI_INDEX_BUFFER_VIEW);
                  break;
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT:
                  if (a.Constant.RootParameterIndex < SGD12_MAX_ROOT_PARAMS &&
                      a.Constant.DestOffsetIn32BitValues < SGD12_MAX_ROOT_DWORDS) {
                     const unsigned n = MIN2(a.Constant.Num32BitValuesToSet,
                                             SGD12_MAX_ROOT_DWORDS - a.Constant.DestOffsetIn32BitValues);
                     memcpy(&st->root[0].constants[a.Constant.RootParameterIndex][a.Constant.DestOffsetIn32BitValues],
                            p, n * sizeof(uint32_t));
                     memcpy(&st->root[1].constants[a.Constant.RootParameterIndex][a.Constant.DestOffsetIn32BitValues],
                            p, n * sizeof(uint32_t));
                  }
                  off += (uint64_t)a.Constant.Num32BitValuesToSet * sizeof(uint32_t);
                  break;
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
               case D3D12DDI_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: {
                  uint64_t va = 0;
                  memcpy(&va, p, sizeof(va));
                  const unsigned idx = a.ConstantBufferView.RootParameterIndex;
                  if (idx < SGD12_MAX_ROOT_PARAMS) {
                     st->root[0].values[idx] = va;
                     st->root[1].values[idx] = va;
                  }
                  off += sizeof(va);
                  break;
               }
               default:
                  break;
               }
            }
         }
         break;
      }
      case SGD12_CMD_EXECUTE_BUNDLE:
         sgd12_execute_stream(st, payload, hdr.size);
         break;
      case SGD12_CMD_COPY_BUFFER: {
         struct sgd12_copy_buf_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (c.dst && c.src && c.dst->cpu && c.src->cpu && c.bytes &&
             c.dst_off + c.bytes <= c.dst->size && c.src_off + c.bytes <= c.src->size) {
            memmove(c.dst->cpu + c.dst_off, c.src->cpu + c.src_off, (size_t)c.bytes);
         }
         break;
      }
      case SGD12_CMD_COPY_TEXTURE: {
         struct sgd12_copy_tex_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         sgd12_do_copy_texture(st, &c);
         break;
      }
      case SGD12_CMD_COPY_RESOURCE: {
         struct sgd12_copy_res_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (!c.dst || !c.src || !c.dst->pipe || !c.src->pipe)
            break;
         if (c.dst->type == D3D12DDI_RT_BUFFER && c.src->type == D3D12DDI_RT_BUFFER) {
            const uint64_t bytes = MIN2(c.dst->size, c.src->size);
            if (c.dst->cpu && c.src->cpu && bytes)
               memmove(c.dst->cpu, c.src->cpu, (size_t)bytes);
         } else {
            const unsigned mips = MIN2(c.dst->pipe->last_level, c.src->pipe->last_level) + 1u;
            const unsigned layers = MIN2(c.dst->pipe->array_size, c.src->pipe->array_size);
            const unsigned planes = c.dst->chroma && c.src->chroma ? 2 : 1;
            for (unsigned i = 0; i < mips * planes; ++i) {
               struct pipe_resource *dst = sgd12_plane_texture(c.dst, i / mips), *src = sgd12_plane_texture(c.src, i / mips);
               const unsigned mip = i % mips;
               struct pipe_box box = {};
               box.width = u_minify(src->width0, mip);
               box.height = u_minify(src->height0, mip);
               box.depth = c.src->type == D3D12DDI_RT_TEXTURE3D ? u_minify(src->depth0, mip) : layers;
               pipe->resource_copy_region(pipe, dst, mip, 0, 0, 0, src, mip, &box);
            }
         }
         break;
      }
      case SGD12_CMD_RESOLVE: {
         struct sgd12_resolve_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (!c.dst || !c.src || !c.dst->pipe || !c.src->pipe)
            break;
         const unsigned dst_mip = sgd12_level(c.dst->pipe, c.dst_sub % MAX2(c.dst->mip_levels, 1u));
         const unsigned dst_layer = c.dst_sub / MAX2(c.dst->mip_levels, 1u);
         const unsigned src_mip = sgd12_level(c.src->pipe, c.src_sub % MAX2(c.src->mip_levels, 1u));
         const unsigned src_layer = c.src_sub / MAX2(c.src->mip_levels, 1u);
         struct pipe_blit_info blit = {};
         blit.dst.resource = c.dst->pipe;
         blit.dst.level = dst_mip;
         blit.dst.format = sgd12_format(c.format);
         if (blit.dst.format == PIPE_FORMAT_NONE)
            blit.dst.format = c.dst->pipe->format;
         blit.src.resource = c.src->pipe;
         blit.src.level = src_mip;
         blit.src.format = blit.dst.format;
         const unsigned sw = u_minify(c.src->pipe->width0, src_mip);
         const unsigned sh = u_minify(c.src->pipe->height0, src_mip);
         blit.src.box.x = c.has_rect ? c.rect.left : 0;
         blit.src.box.y = c.has_rect ? c.rect.top : 0;
         blit.src.box.z = (int)src_layer;
         blit.src.box.width = c.has_rect ? (c.rect.right - c.rect.left) : (int)sw;
         blit.src.box.height = c.has_rect ? (c.rect.bottom - c.rect.top) : (int)sh;
         blit.src.box.depth = 1;
         blit.dst.box.x = (int)c.dst_x;
         blit.dst.box.y = (int)c.dst_y;
         blit.dst.box.z = (int)dst_layer;
         blit.dst.box.width = blit.src.box.width;
         blit.dst.box.height = blit.src.box.height;
         blit.dst.box.depth = 1;
         blit.mask = PIPE_MASK_RGBA;
         blit.filter = PIPE_TEX_FILTER_NEAREST;
         if (c.mode == D3D12DDI_RESOLVE_MODE_MIN || c.mode == D3D12DDI_RESOLVE_MODE_MAX)
            sgd12_resolve_extreme(pipe, &blit, c.mode == D3D12DDI_RESOLVE_MODE_MIN);
         else
            pipe->blit(pipe, &blit);
         break;
      }
      case SGD12_CMD_BARRIER:
         if (pipe->memory_barrier)
            pipe->memory_barrier(pipe, PIPE_BARRIER_ALL);
         break;
      case SGD12_CMD_BEGIN_QUERY: {
         struct sgd12_query_cmd c;
         memcpy(&c, payload, sizeof(c));
         unsigned type = 0;
         unsigned index = 0;
         if (!c.heap || c.index >= c.heap->count || !sgd12_query_matches(c.heap->type, c.type, &type, &index))
            break;
         struct pipe_query *query = pipe->create_query(pipe, type, index);
         if (query) {
            pipe->begin_query(pipe, query);
            st->queries.push_back({ query, c.heap, c.index, c.type });
         }
         break;
      }
      case SGD12_CMD_END_QUERY: {
         struct sgd12_query_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (!c.heap || c.index >= c.heap->count)
            break;
         if (c.type == D3D12DDI_QUERY_TYPE_TIMESTAMP) {
            LARGE_INTEGER qpc;
            QueryPerformanceCounter(&qpc);
            uint64_t ts = (uint64_t)qpc.QuadPart;
            memcpy(c.heap->results + (size_t)c.index * c.heap->element_size, &ts, sizeof(ts));
            break;
         }
         for (auto it = st->queries.begin(); it != st->queries.end(); ++it) {
            if (it->heap != c.heap || it->index != c.index || it->type != c.type)
               continue;
            pipe->end_query(pipe, it->query);
            union pipe_query_result res = {};
            if (pipe->get_query_result(pipe, it->query, true, &res))
               sgd12_store_query(*it, res);
            pipe->destroy_query(pipe, it->query);
            st->queries.erase(it);
            break;
         }
         break;
      }
      case SGD12_CMD_RESOLVE_QUERY: {
         struct sgd12_resolve_query_cmd c;
         memcpy(&c, payload, sizeof(c));
         if (st->predicated_out)
            break;
         if (c.heap && c.dst && c.dst->cpu && c.start < c.heap->count) {
            const uint32_t n = MIN2(c.count, c.heap->count - c.start);
            const size_t bytes = (size_t)n * c.heap->element_size;
            if (c.dst_offset + bytes <= c.dst->size)
               memcpy(c.dst->cpu + c.dst_offset, c.heap->results + (size_t)c.start * c.heap->element_size, bytes);
         }
         break;
      }
      case SGD12_CMD_SET_PREDICATION: {
         struct sgd12_pred_cmd c;
         memcpy(&c, payload, sizeof(c));
         st->predicated_out = sgd12_predicate_holds(&c);
         break;
      }
      case SGD12_CMD_WRITE_IMMEDIATE: {
         const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *params =
            reinterpret_cast<const D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 *>(payload);
         if (st->predicated_out)
            break;
         for (unsigned i = 0; i < hdr.aux; ++i) {
            uint64_t off = 0;
            struct sgd12_resource *res = sgd12_lookup_buffer(st->queue->device, params[i].Dst, &off);
            if (res && res->cpu && off + sizeof(uint32_t) <= res->size)
               memcpy(res->cpu + off, &params[i].Value, sizeof(uint32_t));
         }
         break;
      }
      default:
         break;
      }
   }
}

/* A released pipeline's shaders are deleted between two command buffers, and a new
 * shader at the address of a bound one would never be bound. */
static void
sgd12_unbind_shaders(struct sgd12_queue *queue)
{
   cso_set_vertex_shader_handle(queue->cso, NULL);
   cso_set_fragment_shader_handle(queue->cso, NULL);
   cso_set_geometry_shader_handle(queue->cso, NULL);
   if (queue->pipe->bind_tcs_state)
      cso_set_tessctrl_shader_handle(queue->cso, NULL);
   if (queue->pipe->bind_tes_state)
      cso_set_tesseval_shader_handle(queue->cso, NULL);
   if (queue->pipe->bind_compute_state)
      queue->pipe->bind_compute_state(queue->pipe, NULL);
}

void
sgd12_execute_buffer(struct sgd12_queue *queue, const uint8_t *data, size_t size)
{
   struct sgd12_exec_state st;
   st.queue = queue;
   sgd12_execute_stream(&st, data, size);
   for (const struct sgd12_active_query &active : st.queries) {
      queue->pipe->end_query(queue->pipe, active.query);
      queue->pipe->destroy_query(queue->pipe, active.query);
   }
   sgd12_release_stream_output(&st);
   sgd12_unbind_shaders(queue);
   for (unsigned i = 0; i < PIPE_MAX_COLOR_BUFS; ++i)
      pipe_resource_reference(&st.fb.cbufs[i].texture, NULL);
   pipe_resource_reference(&st.fb.zsbuf.texture, NULL);
   for (struct sgd12_heap_table &table : st.heap_tables)
      pipe_resource_reference(&table.buffer, NULL);
   struct pipe_framebuffer_state empty_fb = {};
   queue->pipe->set_framebuffer_state(queue->pipe, &empty_fb);
   queue->pipe->set_vertex_buffers(queue->pipe, 0, NULL);
   for (unsigned s = 0; s < SGD12_STAGES; ++s) {
      queue->pipe->set_sampler_views(queue->pipe, (mesa_shader_stage)s, 0, 0, SGD12_MAX_SRVS, NULL);
      queue->pipe->bind_sampler_states(queue->pipe, (mesa_shader_stage)s, 0, 0, NULL);
      if (queue->pipe->set_shader_images)
         queue->pipe->set_shader_images(queue->pipe, (mesa_shader_stage)s, 0, 0, PIPE_MAX_SHADER_IMAGES, NULL);
   }
}
