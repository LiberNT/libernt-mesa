/**************************************************************************
 *
 * Copyright 2012-2021 VMware, Inc.
 * All Rights Reserved.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sub license, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL
 * THE COPYRIGHT HOLDERS, AUTHORS AND/OR ITS SUPPLIERS BE LIABLE FOR ANY CLAIM,
 * DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
 * USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 **************************************************************************/

/*
 * Resource.cpp --
 *    Functions that manipulate GPU resources.
 */


#include "Resource.h"
#include "Format.h"
#include "State.h"
#include "Query.h"

#include "Debug.h"

#include "util/os_memory.h"
#include "util/u_math.h"
#include "util/u_rect.h"
#include "util/u_surface.h"

EXTERN_C struct pipe_resource *
d3d10_create_resource(struct pipe_screen *screen,
                      const struct pipe_resource *templ,
                      const D3D10GalliumResourceDesc *desc,
                      void *runtime_resource,
                      D3DKMT_HANDLE *allocation);

EXTERN_C bool
d3d10_get_open_resource_desc(
   const D3D10DDIARG_OPENRESOURCE *open_resource,
   D3D10GalliumResourceDesc *desc);

EXTERN_C struct pipe_resource *
d3d10_open_resource(struct pipe_screen *screen,
                    const struct pipe_resource *templ,
                    const D3D10DDIARG_OPENRESOURCE *open_resource,
                    void *runtime_resource,
                    D3DKMT_HANDLE *allocation);

EXTERN_C void
d3d10_destroy_resource(struct pipe_context *pipe,
                       struct pipe_resource *resource);


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateResourceSize --
 *
 *    The CalcPrivateResourceSize function determines the size of
 *    the user-mode display driver's private region of memory
 *    (that is, the size of internal driver structures, not the
 *    size of the resource video memory).
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateResourceSize(D3D10DDI_HDEVICE hDevice,                                // IN
                        __in const D3D10DDIARG_CREATERESOURCE *pCreateResource)  // IN
{
   LOG_ENTRYPOINT();
   return sizeof(Resource);
}


static pipe_resource_usage
translate_resource_usage(UINT usage)
{
   pipe_resource_usage resource_usage = PIPE_USAGE_DEFAULT;

   switch (usage) {
   case D3D10_DDI_USAGE_DEFAULT:
      resource_usage = PIPE_USAGE_DEFAULT;
      break;
   case D3D10_DDI_USAGE_IMMUTABLE:
      resource_usage = PIPE_USAGE_IMMUTABLE;
      break;
   case D3D10_DDI_USAGE_DYNAMIC:
      resource_usage = PIPE_USAGE_DYNAMIC;
      break;
   case D3D10_DDI_USAGE_STAGING:
      resource_usage = PIPE_USAGE_STAGING;
      break;
   default:
      assert(0);
      break;
   }

   return resource_usage;
}


static unsigned
translate_resource_flags(UINT flags)
{
   unsigned bind = 0;

   if (flags & D3D10_DDI_BIND_VERTEX_BUFFER)
      bind |= PIPE_BIND_VERTEX_BUFFER;

   if (flags & D3D10_DDI_BIND_INDEX_BUFFER)
      bind |= PIPE_BIND_INDEX_BUFFER;

   if (flags & D3D10_DDI_BIND_CONSTANT_BUFFER)
      bind |= PIPE_BIND_CONSTANT_BUFFER;

   if (flags & D3D10_DDI_BIND_SHADER_RESOURCE)
      bind |= PIPE_BIND_SAMPLER_VIEW;

   if (flags & D3D10_DDI_BIND_RENDER_TARGET)
      bind |= PIPE_BIND_RENDER_TARGET;

   if (flags & D3D10_DDI_BIND_DEPTH_STENCIL)
      bind |= PIPE_BIND_DEPTH_STENCIL;

   if (flags & D3D10_DDI_BIND_STREAM_OUTPUT)
      bind |= PIPE_BIND_STREAM_OUTPUT;

   if (flags & D3D10_DDI_BIND_PRESENT)
      bind |= PIPE_BIND_DISPLAY_TARGET;

   if (flags & D3D11_DDI_BIND_UNORDERED_ACCESS)
      bind |= PIPE_BIND_SHADER_IMAGE | PIPE_BIND_SHADER_BUFFER;

   return bind;
}


static enum pipe_texture_target
translate_texture_target( D3D10DDIRESOURCE_TYPE ResourceDimension,
                             UINT ArraySize)
{
   assert(ArraySize >= 1);
   switch(ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
   case D3D11DDIRESOURCE_BUFFEREX:
      assert(ArraySize == 1);
      return PIPE_BUFFER;
   case D3D10DDIRESOURCE_TEXTURE1D:
      return ArraySize > 1 ? PIPE_TEXTURE_1D_ARRAY : PIPE_TEXTURE_1D;
   case D3D10DDIRESOURCE_TEXTURE2D:
      return ArraySize > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
   case D3D10DDIRESOURCE_TEXTURE3D:
      assert(ArraySize == 1);
      return PIPE_TEXTURE_3D;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      assert(ArraySize % 6 == 0);
      return ArraySize > 6 ? PIPE_TEXTURE_CUBE_ARRAY : PIPE_TEXTURE_CUBE;
   default:
      assert(0);
      return PIPE_TEXTURE_1D;
   }
}


static void
subResourceBox(struct pipe_resource *resource, // IN
                 UINT SubResource,  // IN
                 unsigned *pLevel, // OUT
                 struct pipe_box *pBox)   // OUT
{
   UINT MipLevels = resource->last_level + 1;
   unsigned layer;
   unsigned width;
   unsigned height;
   unsigned depth;

   *pLevel = SubResource % MipLevels;
   layer = SubResource / MipLevels;

   width  = u_minify(resource->width0,  *pLevel);
   height = u_minify(resource->height0, *pLevel);
   depth  = u_minify(resource->depth0,  *pLevel);

   pBox->x = 0;
   pBox->y = 0;
   pBox->z = 0 + layer;
   pBox->width  = width;
   pBox->height = height;
   pBox->depth  = depth;
}



static bool
DepthStencilLayoutDiffers(enum pipe_format format)
{
   return format == PIPE_FORMAT_S8_UINT_Z24_UNORM ||
          format == PIPE_FORMAT_X8Z24_UNORM ||
          format == PIPE_FORMAT_S8X24_UINT;
}


static void
ConvertDepthStencilLayout(void *map, unsigned stride, unsigned layer_stride,
                          unsigned width, unsigned height, unsigned depth,
                          bool to_dxgi)
{
   for (unsigned z = 0; z < depth; ++z) {
      for (unsigned y = 0; y < height; ++y) {
         uint32_t *row = (uint32_t *)((uint8_t *)map + z * layer_stride +
                                      y * stride);
         for (unsigned x = 0; x < width; ++x) {
            row[x] = to_dxgi ? (row[x] >> 8) | (row[x] << 24)
                             : (row[x] << 8) | (row[x] >> 24);
         }
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * Planes --
 *
 *    An NV12 resource keeps its luma in `resource` and its interleaved,
 *    half-size chroma in `chroma`. A YUY2 resource is one plane whose
 *    texels hold two pixels each. The runtime addresses both in pixels.
 *
 * ----------------------------------------------------------------------
 */

struct Plane
{
   struct pipe_resource *resource;
   unsigned x_shift;
   unsigned y_shift;
};


static unsigned
PlaneCount(const Resource *pResource)
{
   return pResource->chroma ? 2 : 1;
}


static Plane
GetPlane(const Resource *pResource, unsigned index)
{
   assert(index < PlaneCount(pResource));
   const unsigned subsampled = index || pResource->Format == DXGI_FORMAT_YUY2;
   Plane plane = { index ? pResource->chroma : pResource->resource, subsampled, index };
   return plane;
}


static void
PlaneBox(const Plane *plane, const D3D10_DDI_BOX *pBox, unsigned layer, struct pipe_box *box)
{
   const unsigned x_round = (1u << plane->x_shift) - 1, y_round = (1u << plane->y_shift) - 1;

   box->x = pBox->left >> plane->x_shift;
   box->y = pBox->top >> plane->y_shift;
   box->z = pBox->front + layer;
   box->width  = ((pBox->right + x_round) >> plane->x_shift) - box->x;
   box->height = ((pBox->bottom + y_round) >> plane->y_shift) - box->y;
   box->depth  = pBox->back - pBox->front;
}


static DXGI_FORMAT
PlaneFormat(DXGI_FORMAT Format)
{
   switch (Format) {
   case DXGI_FORMAT_NV12:
      return DXGI_FORMAT_R8_UNORM;
   case DXGI_FORMAT_YUY2:
      return DXGI_FORMAT_R8G8B8A8_UNORM;
   default:
      return Format;
   }
}


/* The template addresses the first plane in its own texels. */
static void
PlaneTemplate(DXGI_FORMAT Format, struct pipe_resource *templat)
{
   if (Format == DXGI_FORMAT_YUY2)
      templat->width0 = DIV_ROUND_UP(templat->width0, 2);
}


/* A shared resource brings its chroma plane along, chained behind the luma plane. */
static HRESULT
CreatePlanes(struct pipe_screen *screen, Resource *pResource, const struct pipe_resource *luma, bool shared)
{
   if (pResource->Format != DXGI_FORMAT_NV12)
      return S_OK;
   assert(pResource->resource && !pResource->chroma && pResource->NumSubResources);
   assert(!((luma->width0 | luma->height0) & 1) && luma->nr_samples <= 1);
   if (shared) {
      if (!pResource->resource->next)
         return DXGI_DDI_ERR_UNSUPPORTED;
      pipe_resource_reference(&pResource->chroma, pResource->resource->next);
   } else {
      struct pipe_resource chroma = *luma;

      chroma.format = PIPE_FORMAT_R8G8_UNORM;
      chroma.width0 /= 2;
      chroma.height0 /= 2;
      pResource->chroma = screen->resource_create(screen, &chroma);
   }
   pResource->planar_maps = (PlanarMap *)calloc(pResource->NumSubResources, sizeof *pResource->planar_maps);
   return pResource->chroma && pResource->planar_maps ? S_OK : E_OUTOFMEMORY;
}


static void
ReleasePlanes(Resource *pResource)
{
   free(pResource->planar_maps);
   pResource->planar_maps = NULL;
   pipe_resource_reference(&pResource->chroma, NULL);
   pipe_resource_reference(&pResource->resource, NULL);
   pResource->NumSubResources = 0;
}


static bool
WriteTexture(struct pipe_context *pipe, struct pipe_resource *resource, DXGI_FORMAT Format,
             unsigned level, const struct pipe_box *box, unsigned usage,
             const void *data, unsigned row_pitch, unsigned depth_pitch)
{
   struct pipe_transfer *transfer;
   void *map = pipe->texture_map(pipe, resource, level, PIPE_MAP_WRITE | usage, box, &transfer);
   assert(map);
   if (!map)
      return false;

   const enum pipe_format source = FormatCompressedSource(Format, resource->format);
   for (int z = 0; z < box->depth; ++z) {
      uint8_t *dst = (uint8_t *)map + z * transfer->layer_stride;
      const uint8_t *src = (const uint8_t *)data + z * depth_pitch;
      if (source != PIPE_FORMAT_NONE) {
         util_format_translate(resource->format, dst, transfer->stride, 0, 0,
                               source, src, row_pitch, 0, 0, box->width, box->height);
      } else {
         util_copy_rect(dst, resource->format, transfer->stride, 0, 0,
                        box->width, box->height, src, row_pitch, 0, 0);
      }
   }
   if (DepthStencilLayoutDiffers(resource->format)) {
      ConvertDepthStencilLayout(map, transfer->stride, transfer->layer_stride,
                                box->width, box->height, box->depth, false);
   }
   pipe_texture_unmap(pipe, transfer);
   return true;
}


static bool
ReadPlane(struct pipe_context *pipe, struct pipe_resource *resource, unsigned level,
          const struct pipe_box *box, uint8_t *data, unsigned row_pitch)
{
   struct pipe_transfer *transfer;
   const void *map = pipe->texture_map(pipe, resource, level, PIPE_MAP_READ, box, &transfer);
   if (!map)
      return false;
   util_copy_rect(data, resource->format, row_pitch, 0, 0, box->width, box->height,
                  (const uint8_t *)map, transfer->stride, 0, 0);
   pipe_texture_unmap(pipe, transfer);
   return true;
}


static unsigned
PlanarMapPitch(const struct pipe_box *luma)
{
   return align(luma->width, 16);
}


/*
 * ----------------------------------------------------------------------
 *
 * CreateResource --
 *
 *    The CreateResource function creates a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
CreateResource(D3D10DDI_HDEVICE hDevice,                                // IN
               __in const D3D10DDIARG_CREATERESOURCE *pCreateResource,  // IN
               D3D10DDI_HRESOURCE hResource,                            // IN
               D3D10DDI_HRTRESOURCE hRTResource)                        // IN
{
   LOG_ENTRYPOINT();

   if ((pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) ||
       (pCreateResource->pPrimaryDesc &&
        pCreateResource->pPrimaryDesc->DriverFlags & DXGI_DDI_PRIMARY_OPTIONAL)) {

      DebugPrintf("%s(%dx%dx%d hResource=%p)\n",
	       __func__,
	       pCreateResource->pMipInfoList[0].TexelWidth,
	       pCreateResource->pMipInfoList[0].TexelHeight,
	       pCreateResource->pMipInfoList[0].TexelDepth,
	       hResource.pDrvPrivate);
      DebugPrintf("  ResourceDimension = %u\n",
	       pCreateResource->ResourceDimension);
      DebugPrintf("  Usage = %u\n",
	       pCreateResource->Usage);
      DebugPrintf("  BindFlags = 0x%x\n",
	       pCreateResource->BindFlags);
      DebugPrintf("  MapFlags = 0x%x\n",
	       pCreateResource->MapFlags);
      DebugPrintf("  MiscFlags = 0x%x\n",
	       pCreateResource->MiscFlags);
      DebugPrintf("  Format = %s\n",
	       FormatToName(pCreateResource->Format));
      DebugPrintf("  SampleDesc.Count = %u\n", pCreateResource->SampleDesc.Count);
      DebugPrintf("  SampleDesc.Quality = %u\n", pCreateResource->SampleDesc.Quality);
      DebugPrintf("  MipLevels = %u\n", pCreateResource->MipLevels);
      DebugPrintf("  ArraySize = %u\n", pCreateResource->ArraySize);
      DebugPrintf("  pPrimaryDesc = %p\n", pCreateResource->pPrimaryDesc);
      if (pCreateResource->pPrimaryDesc) {
	 DebugPrintf("    Flags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->Flags);
	 DebugPrintf("    VidPnSourceId = %u\n", pCreateResource->pPrimaryDesc->VidPnSourceId);
	 DebugPrintf("    ModeDesc.Width = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Width);
	 DebugPrintf("    ModeDesc.Height = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.Height);
	 DebugPrintf("    ModeDesc.Format = %u)\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Format);
	 DebugPrintf("    ModeDesc.RefreshRate.Numerator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Numerator);
	 DebugPrintf("    ModeDesc.RefreshRate.Denominator = %u\n", pCreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Denominator);
	 DebugPrintf("    ModeDesc.ScanlineOrdering = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.ScanlineOrdering);
	 DebugPrintf("    ModeDesc.Rotation = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Rotation);
	 DebugPrintf("    ModeDesc.Scaling = %u\n",
		  pCreateResource->pPrimaryDesc->ModeDesc.Scaling);
	 DebugPrintf("    DriverFlags = 0x%x\n",
		  pCreateResource->pPrimaryDesc->DriverFlags);
      }

   }

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;

   Resource *pResource = CastResource(hResource);

   memset(pResource, 0, sizeof *pResource);

#if 0
   if (pCreateResource->pPrimaryDesc) {
      pCreateResource->pPrimaryDesc->DriverFlags = DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT;
      if (!(pCreateResource->pPrimaryDesc->DriverFlags & DXGI_DDI_PRIMARY_OPTIONAL)) {
         // http://msdn.microsoft.com/en-us/library/windows/hardware/ff568846.aspx
         SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
         return;
      }
   }
#endif

   pResource->Format = pCreateResource->Format;
   pResource->MipLevels = pCreateResource->MipLevels;
   pResource->MiscFlags = pCreateResource->MiscFlags;

   D3D10GalliumResourceDesc desc;

   memset(&desc, 0, sizeof(desc));
   desc.ResourceDimension = pCreateResource->ResourceDimension;
   desc.Usage = pCreateResource->Usage;
   desc.BindFlags = pCreateResource->BindFlags;
   desc.MapFlags = pCreateResource->MapFlags;
   desc.MiscFlags = pCreateResource->MiscFlags;
   desc.Format = pCreateResource->Format;
   desc.SampleDesc = pCreateResource->SampleDesc;
   desc.MipLevels = pCreateResource->MipLevels;
   desc.ArraySize = pCreateResource->ArraySize;
   desc.Width = pCreateResource->pMipInfoList[0].TexelWidth;
   desc.Height = pCreateResource->pMipInfoList[0].TexelHeight;
   desc.Depth = pCreateResource->pMipInfoList[0].TexelDepth;
   desc.Primary = pCreateResource->pPrimaryDesc != NULL;
   desc.PrimaryVidPnSourceId = desc.Primary ?
      pCreateResource->pPrimaryDesc->VidPnSourceId :
      D3DDDI_ID_UNINITIALIZED;

   struct pipe_resource templat;

   memset(&templat, 0, sizeof templat);

   templat.target     = translate_texture_target( pCreateResource->ResourceDimension,
                                                  pCreateResource->ArraySize );
   pResource->buffer = templat.target == PIPE_BUFFER;

   templat.width0     = pCreateResource->pMipInfoList[0].TexelWidth;
   templat.height0    = pCreateResource->pMipInfoList[0].TexelHeight;
   templat.depth0     = pCreateResource->pMipInfoList[0].TexelDepth;
   templat.array_size = pCreateResource->ArraySize;
   templat.last_level = pCreateResource->MipLevels - 1;
   templat.nr_samples = pCreateResource->SampleDesc.Count;
   templat.nr_storage_samples = pCreateResource->SampleDesc.Count;
   templat.bind       = translate_resource_flags(pCreateResource->BindFlags);
   if (pCreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)
      templat.bind |= PIPE_BIND_SHARED;
   if (pCreateResource->MiscFlags & D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS)
      templat.bind |= PIPE_BIND_COMMAND_ARGS_BUFFER;
   if (desc.Primary)
      templat.bind |= PIPE_BIND_SCANOUT;
   templat.usage      = translate_resource_usage(pCreateResource->Usage);

   const DXGI_FORMAT StorageFormat = PlaneFormat(pCreateResource->Format);
   PlaneTemplate(pCreateResource->Format, &templat);

   if (pCreateResource->Format == DXGI_FORMAT_UNKNOWN) {
      assert(templat.target == PIPE_BUFFER);
      templat.format = PIPE_FORMAT_R8_UINT;
   } else if (templat.target == PIPE_BUFFER) {
      templat.format = FormatTranslate(pCreateResource->Format, false);
   } else {
      const BOOL bindDepthStencil =
         !!(pCreateResource->BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL);
      templat.format = PIPE_FORMAT_NONE;
      if (!templat.bind) {
         templat.format = FormatTranslateSupported(
            screen, StorageFormat,
            util_format_is_depth_or_stencil(
               FormatTranslate(StorageFormat, true)),
            templat.target, templat.nr_samples, PIPE_BIND_SAMPLER_VIEW);
      }
      if (templat.format == PIPE_FORMAT_NONE) {
         templat.format = FormatTranslateSupported(screen,
                                                   StorageFormat,
                                                   bindDepthStencil,
                                                   templat.target,
                                                   templat.nr_samples,
                                                   templat.bind);
      }
      if (templat.format == PIPE_FORMAT_NONE) {
         SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
         return;
      }
   }

   pResource->runtime_resource = (HANDLE)hRTResource.handle;
   pResource->resource = d3d10_create_resource(screen,
                                               &templat,
                                               &desc,
                                               pResource->runtime_resource,
                                               &pResource->allocation);
   if (!pResource->resource) {
      DebugPrintf("%s: failed to create resource\n", __func__);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   pResource->NumSubResources = pCreateResource->MipLevels * pCreateResource->ArraySize;
   const HRESULT hr = CreatePlanes(screen, pResource, &templat, (templat.bind & PIPE_BIND_SHARED) != 0);
   if (FAILED(hr)) {
      d3d10_destroy_resource(pipe, pResource->resource);
      ReleasePlanes(pResource);
      SetError(hDevice, hr);
      return;
   }
   pResource->transfers = (struct pipe_transfer **)calloc(pResource->NumSubResources,
                                                          sizeof *pResource->transfers);
   if (!pResource->transfers) {
      d3d10_destroy_resource(pipe, pResource->resource);
      ReleasePlanes(pResource);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   if (pCreateResource->pInitialDataUP) {
      if (pResource->buffer) {
         assert(pResource->NumSubResources == 1);
         const D3D10_DDIARG_SUBRESOURCE_UP* pInitialDataUP =
               &pCreateResource->pInitialDataUP[0];

         unsigned level;
         struct pipe_box box;
         subResourceBox(pResource->resource, 0, &level, &box);

         struct pipe_transfer *transfer;
         void *map;
         map = pipe->buffer_map(pipe,
                                pResource->resource,
                                level,
                                PIPE_MAP_WRITE |
                                PIPE_MAP_UNSYNCHRONIZED,
                                &box,
                                &transfer);
         assert(map);
         if (map) {
            memcpy(map, pInitialDataUP->pSysMem, box.width);
            pipe_buffer_unmap(pipe, transfer);
         }
      } else {
         for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
            const D3D10_DDIARG_SUBRESOURCE_UP* pInitialDataUP =
                  &pCreateResource->pInitialDataUP[SubResource];

            const uint8_t *data = (const uint8_t *)pInitialDataUP->pSysMem;

            for (unsigned i = 0; i < PlaneCount(pResource); ++i) {
               const Plane plane = GetPlane(pResource, i);
               unsigned level;
               struct pipe_box box;
               subResourceBox(plane.resource, SubResource, &level, &box);
               WriteTexture(pipe, plane.resource, pResource->Format, level, &box,
                            PIPE_MAP_UNSYNCHRONIZED, data, pInitialDataUP->SysMemPitch,
                            pInitialDataUP->SysMemSlicePitch);
               data += (size_t)pInitialDataUP->SysMemPitch * box.height;
            }
         }
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CalcPrivateOpenedResourceSize --
 *
 *    The CalcPrivateOpenedResourceSize function determines the size
 *    of the user-mode display driver's private shared region of memory
 *    (that is, the size of internal driver structures, not the size
 *    of the resource video memory) for an opened resource.
 *
 * ----------------------------------------------------------------------
 */

SIZE_T APIENTRY
CalcPrivateOpenedResourceSize(D3D10DDI_HDEVICE hDevice,                             // IN
                              __in const D3D10DDIARG_OPENRESOURCE *pOpenResource)   // IN
{
   return sizeof(Resource);
}


/*
 * ----------------------------------------------------------------------
 *
 * OpenResource --
 *
 *    The OpenResource function opens a shared resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
OpenResource(D3D10DDI_HDEVICE hDevice,                            // IN
             __in const D3D10DDIARG_OPENRESOURCE *pOpenResource,  // IN
             D3D10DDI_HRESOURCE hResource,                        // IN
             D3D10DDI_HRTRESOURCE hRTResource)                    // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_screen *screen = pipe->screen;
   Resource *pResource = CastResource(hResource);
   D3D10GalliumResourceDesc desc;
   struct pipe_resource templat;

   memset(pResource, 0, sizeof(*pResource));
   memset(&desc, 0, sizeof(desc));
   memset(&templat, 0, sizeof(templat));

   if (!pOpenResource ||
       !d3d10_get_open_resource_desc(pOpenResource, &desc) ||
       !desc.Width || !desc.Height || !desc.Depth ||
       !desc.ArraySize || !desc.MipLevels || !desc.SampleDesc.Count ||
       desc.MipLevels > UINT_MAX / desc.ArraySize) {
      SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
      return;
   }

   switch (desc.ResourceDimension) {
   case D3D10DDIRESOURCE_BUFFER:
      if (desc.ArraySize != 1)
         goto unsupported;
      break;
   case D3D10DDIRESOURCE_TEXTURE1D:
   case D3D10DDIRESOURCE_TEXTURE2D:
      break;
   case D3D10DDIRESOURCE_TEXTURE3D:
      if (desc.ArraySize != 1)
         goto unsupported;
      break;
   case D3D10DDIRESOURCE_TEXTURECUBE:
      if (desc.ArraySize % 6)
         goto unsupported;
      break;
   default:
      goto unsupported;
   }

   pResource->Format = desc.Format;
   pResource->MipLevels = desc.MipLevels;
   templat.target = translate_texture_target(desc.ResourceDimension,
                                             desc.ArraySize);
   pResource->buffer = templat.target == PIPE_BUFFER;
   templat.width0 = desc.Width;
   templat.height0 = desc.Height;
   templat.depth0 = desc.Depth;
   templat.array_size = desc.ArraySize;
   templat.last_level = desc.MipLevels - 1;
   templat.nr_samples = desc.SampleDesc.Count;
   templat.nr_storage_samples = desc.SampleDesc.Count;
   templat.bind = translate_resource_flags(desc.BindFlags);
   if (desc.MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED)
      templat.bind |= PIPE_BIND_SHARED;
   if (desc.Primary)
      templat.bind |= PIPE_BIND_SCANOUT;
   templat.usage = translate_resource_usage(desc.Usage);
   PlaneTemplate(desc.Format, &templat);

   if (desc.Format == DXGI_FORMAT_UNKNOWN) {
      if (templat.target != PIPE_BUFFER)
         goto unsupported;
      templat.format = PIPE_FORMAT_R8_UINT;
   } else if (templat.target == PIPE_BUFFER) {
      templat.format = FormatTranslate(desc.Format, false);
   } else {
      const BOOL bindDepthStencil =
         !!(desc.BindFlags & D3D10_DDI_BIND_DEPTH_STENCIL);
      templat.format = FormatTranslateSupported(screen,
                                                PlaneFormat(desc.Format),
                                                bindDepthStencil,
                                                templat.target,
                                                templat.nr_samples,
                                                templat.bind);
      if (templat.format == PIPE_FORMAT_NONE)
         goto unsupported;
   }

   pResource->runtime_resource = (HANDLE)hRTResource.handle;
   pResource->resource = d3d10_open_resource(screen,
                                             &templat,
                                             pOpenResource,
                                             pResource->runtime_resource,
                                             &pResource->allocation);
   if (!pResource->resource || !pResource->allocation) {
      if (pResource->resource)
         pipe_resource_reference(&pResource->resource, NULL);
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   pResource->NumSubResources = desc.MipLevels * desc.ArraySize;
   {
      HRESULT hr = CreatePlanes(screen, pResource, &templat, true);

      if (SUCCEEDED(hr)) {
         pResource->transfers = (struct pipe_transfer **)calloc(
            pResource->NumSubResources, sizeof(*pResource->transfers));
         if (!pResource->transfers)
            hr = E_OUTOFMEMORY;
      }
      if (FAILED(hr)) {
         d3d10_destroy_resource(pipe, pResource->resource);
         ReleasePlanes(pResource);
         SetError(hDevice, hr);
      }
   }
   return;

unsupported:
   SetError(hDevice, DXGI_DDI_ERR_UNSUPPORTED);
}


/*
 * ----------------------------------------------------------------------
 *
 * DestroyResource --
 *
 *    The DestroyResource function destroys the specified resource
 *    object. The resource object can be destoyed only if it is not
 *    currently bound to a display device, and if all views that
 *    refer to the resource are also destroyed.
 *
 * ----------------------------------------------------------------------
 */


void APIENTRY
DestroyResource(D3D10DDI_HDEVICE hDevice,       // IN
                D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);

   while (pResource->srvs_head) {
      DetachSrvFromResource(pResource->srvs_head);
   }

   if (CastDevice(hDevice)->vertex_source == pResource) {
      CastDevice(hDevice)->vertex_source = NULL;
   }
   if (pResource->so_target) {
      pipe_so_target_reference(&pResource->so_target, NULL);
   }
   assert(pResource->deferred == (pResource->discarded ? 1 : 0));
   os_free_aligned(pResource->discarded);

   for (UINT SubResource = 0; SubResource < pResource->NumSubResources; ++SubResource) {
      if (pResource->transfers[SubResource]) {
         if (pResource->buffer) {
            pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
         } else {
            pipe_texture_unmap(pipe, pResource->transfers[SubResource]);
         }
         pResource->transfers[SubResource] = NULL;
      }
   }
   for (UINT SubResource = 0; pResource->planar_maps && SubResource < pResource->NumSubResources; ++SubResource)
      free(pResource->planar_maps[SubResource].data);
   free(pResource->planar_maps);
   free(pResource->transfers);
   free(pResource->maps);

   pipe_resource_reference(&pResource->chroma, NULL);
   d3d10_destroy_resource(pipe, pResource->resource);
   pipe_resource_reference(&pResource->resource, NULL);
}


static void
MapPlanes(D3D10DDI_HDEVICE hDevice, Resource *pResource, UINT SubResource, unsigned level,
          const struct pipe_box *luma, unsigned usage, D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)
{
   struct pipe_context *pipe = CastPipeContext(hDevice);
   PlanarMap *map = &pResource->planar_maps[SubResource];
   const unsigned pitch = PlanarMapPitch(luma);
   const bool discard = usage & (PIPE_MAP_DISCARD_WHOLE_RESOURCE | PIPE_MAP_DISCARD_RANGE);

   assert(!map->data);
   map->data = (uint8_t *)malloc((size_t)pitch * luma->height * 3 / 2);
   if (!map->data) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }
   map->write = usage & PIPE_MAP_WRITE;

   uint8_t *data = map->data;
   for (unsigned i = 0; !discard && i < PlaneCount(pResource); ++i) {
      const Plane plane = GetPlane(pResource, i);
      struct pipe_box box;
      subResourceBox(plane.resource, SubResource, &level, &box);
      if (!ReadPlane(pipe, plane.resource, level, &box, data, pitch)) {
         free(map->data);
         map->data = NULL;
         SetError(hDevice, E_FAIL);
         return;
      }
      data += (size_t)pitch * box.height;
   }

   pMappedSubResource->pData = map->data;
   pMappedSubResource->RowPitch = pitch;
   pMappedSubResource->DepthPitch = pitch * luma->height;
}


static void
UnmapPlanes(struct pipe_context *pipe, Resource *pResource, UINT SubResource)
{
   PlanarMap *map = &pResource->planar_maps[SubResource];
   const uint8_t *data = map->data;
   unsigned pitch = 0;

   for (unsigned i = 0; map->write && i < PlaneCount(pResource); ++i) {
      const Plane plane = GetPlane(pResource, i);
      unsigned level;
      struct pipe_box box;
      subResourceBox(plane.resource, SubResource, &level, &box);
      if (!i)
         pitch = PlanarMapPitch(&box);
      WriteTexture(pipe, plane.resource, pResource->Format, level, &box,
                   PIPE_MAP_DISCARD_RANGE, data, pitch, 0);
      data += (size_t)pitch * box.height;
   }
   free(map->data);
   map->data = NULL;
   map->write = false;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceMap --
 *
 *    The ResourceMap function maps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceMap(D3D10DDI_HDEVICE hDevice,                                // IN
            D3D10DDI_HRESOURCE hResource,                            // IN
            UINT SubResource,                                        // IN
            D3D10_DDI_MAP DDIMap,                                    // IN
            UINT Flags,                                              // IN
            __out D3D10DDI_MAPPED_SUBRESOURCE *pMappedSubResource)   // OUT
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);
   struct pipe_resource *resource = pResource->resource;

   unsigned usage;
   switch (DDIMap) {
   case D3D10_DDI_MAP_READ:
      usage = PIPE_MAP_READ;
      break;
   case D3D10_DDI_MAP_READWRITE:
      usage = PIPE_MAP_READ | PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE:
      usage = PIPE_MAP_WRITE;
      break;
   case D3D10_DDI_MAP_WRITE_DISCARD:
      usage = PIPE_MAP_WRITE;
      if (resource->last_level == 0 && resource->array_size == 1) {
         usage |= PIPE_MAP_DISCARD_WHOLE_RESOURCE;
      } else {
         usage |= PIPE_MAP_DISCARD_RANGE;
      }
      break;
   case D3D10_DDI_MAP_WRITE_NOOVERWRITE:
      usage = PIPE_MAP_WRITE | PIPE_MAP_UNSYNCHRONIZED;
      break;
   default:
      assert(0);
      return;
   }

   assert(SubResource < pResource->NumSubResources);

   unsigned level;
   struct pipe_box box;
   subResourceBox(resource, SubResource, &level, &box);

   assert(!pResource->transfers[SubResource]);

   if (pResource->chroma) {
      MapPlanes(hDevice, pResource, SubResource, level, &box, usage, pMappedSubResource);
      return;
   }

   void *map;
   if (pResource->buffer) {
      map = pipe->buffer_map(pipe,
                             resource,
                             level,
                             usage,
                             &box,
                             &pResource->transfers[SubResource]);
   } else {
      map = pipe->texture_map(pipe,
                              resource,
                              level,
                              usage,
                              &box,
                              &pResource->transfers[SubResource]);
   }
   if (!map) {
      DebugPrintf("%s: failed to map resource\n", __func__);
      SetError(hDevice, E_FAIL);
      return;
   }

   if (!pResource->buffer && DepthStencilLayoutDiffers(resource->format)) {
      struct pipe_transfer *transfer = pResource->transfers[SubResource];

      if (!pResource->maps)
         pResource->maps = (void **)calloc(pResource->NumSubResources,
                                           sizeof *pResource->maps);
      if (!pResource->maps) {
         pipe_texture_unmap(pipe, transfer);
         pResource->transfers[SubResource] = NULL;
         SetError(hDevice, E_OUTOFMEMORY);
         return;
      }
      pResource->maps[SubResource] = map;
      if (DDIMap != D3D10_DDI_MAP_WRITE_DISCARD) {
         ConvertDepthStencilLayout(map, transfer->stride, transfer->layer_stride,
                                   transfer->box.width, transfer->box.height,
                                   transfer->box.depth, true);
      }
   }

   pMappedSubResource->pData = map;
   pMappedSubResource->RowPitch = pResource->transfers[SubResource]->stride;
   pMappedSubResource->DepthPitch = pResource->buffer
      ? pResource->transfers[SubResource]->stride
      : pResource->transfers[SubResource]->layer_stride;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUnmap --
 *
 *    The ResourceUnmap function unmaps a subresource of a resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUnmap(D3D10DDI_HDEVICE hDevice,      // IN
              D3D10DDI_HRESOURCE hResource,  // IN
              UINT SubResource)              // IN
{
   LOG_ENTRYPOINT();

   struct pipe_context *pipe = CastPipeContext(hDevice);
   Resource *pResource = CastResource(hResource);

   assert(SubResource < pResource->NumSubResources);

   if (pResource->planar_maps && pResource->planar_maps[SubResource].data) {
      UnmapPlanes(pipe, pResource, SubResource);
      return;
   }

   if (pResource->transfers[SubResource]) {
      if (pResource->buffer) {
         pipe_buffer_unmap(pipe, pResource->transfers[SubResource]);
      } else {
         struct pipe_transfer *transfer = pResource->transfers[SubResource];

         if (pResource->maps && pResource->maps[SubResource]) {
            ConvertDepthStencilLayout(pResource->maps[SubResource],
                                      transfer->stride, transfer->layer_stride,
                                      transfer->box.width, transfer->box.height,
                                      transfer->box.depth, false);
            pResource->maps[SubResource] = NULL;
         }
         pipe_texture_unmap(pipe, transfer);
      }
      pResource->transfers[SubResource] = NULL;
   }
}


/*
 *----------------------------------------------------------------------
 *
 * areResourcesCompatible --
 *
 *      Check whether two resources can be safely passed to
 *      pipe_context::resource_copy_region method.
 *
 * Results:
 *      As above.
 *
 * Side effects:
 *      None.
 *
 *----------------------------------------------------------------------
 */

static bool
areResourcesCompatible(const struct pipe_resource *src_resource, // IN
                       const struct pipe_resource *dst_resource) // IN
{
   if (src_resource->format == dst_resource->format) {
      /*
       * Trivial.
       */

      return true;
   } else if (src_resource->target == PIPE_BUFFER &&
              dst_resource->target == PIPE_BUFFER) {
      /*
       * Buffer resources are merely a collection of bytes.
       */

      return true;
   } else {
      /*
       * Check whether the formats are supported by
       * the resource_copy_region method.
       */

      const struct util_format_description *src_format_desc;
      const struct util_format_description *dst_format_desc;

      src_format_desc = util_format_description(src_resource->format);
      dst_format_desc = util_format_description(dst_resource->format);

      assert(src_format_desc->block.width  == dst_format_desc->block.width);
      assert(src_format_desc->block.height == dst_format_desc->block.height);
      assert(src_format_desc->block.bits   == dst_format_desc->block.bits);

      return util_is_format_compatible(src_format_desc, dst_format_desc);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopy --
 *
 *    The ResourceCopy function copies an entire source
 *    resource to a destination resource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopy(D3D10DDI_HDEVICE hDevice,          // IN
             D3D10DDI_HRESOURCE hDstResource,   // IN
             D3D10DDI_HRESOURCE hSrcResource)   // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);
   struct pipe_resource *dst_resource = pDstResource->resource;
   struct pipe_resource *src_resource = pSrcResource->resource;
   bool compatible;

   assert(dst_resource->target == src_resource->target);
   assert(dst_resource->last_level == src_resource->last_level);
   assert(dst_resource->array_size == src_resource->array_size);

   compatible = areResourcesCompatible(src_resource, dst_resource);
   if (!compatible) {
      for (unsigned sub = 0; sub < pDstResource->NumSubResources; ++sub) {
         ResourceCopyRegion(hDevice, hDstResource, sub, 0, 0, 0,
                            hSrcResource, sub, NULL);
      }
      return;
   }

   assert(PlaneCount(pDstResource) == PlaneCount(pSrcResource));
   for (unsigned i = 0; i < PlaneCount(pDstResource); ++i) {
      dst_resource = GetPlane(pDstResource, i).resource;
      src_resource = GetPlane(pSrcResource, i).resource;

      /* could also use one 3d copy for arrays */
      for (unsigned layer = 0; layer < dst_resource->array_size; ++layer) {
         for (unsigned level = 0; level <= dst_resource->last_level; ++level) {
            struct pipe_box box;
            box.x = 0;
            box.y = 0;
            box.z = 0 + layer;
            box.width  = u_minify(dst_resource->width0,  level);
            box.height = u_minify(dst_resource->height0, level);
            box.depth  = u_minify(dst_resource->depth0,  level);
            pipe->resource_copy_region(pipe,
                                       dst_resource, level,
                                       0, 0, layer,
                                       src_resource, level,
                                       &box);
         }
      }
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * CopyOverlappingRegion --
 *
 *    Copy between overlapping regions of one subresource. The result is
 *    that of reading the whole source before the first write, which
 *    pipe_context::resource_copy_region does not guarantee.
 *
 * ----------------------------------------------------------------------
 */

static void
CopyOverlappingRegion(D3D10DDI_HDEVICE hDevice,
                      struct pipe_resource *resource,
                      unsigned level,
                      unsigned x, unsigned y, unsigned z,
                      const struct pipe_box *src_box)
{
   struct pipe_context *pipe = CastDevice(hDevice)->pipe;
   struct pipe_resource templat = {};
   templat.target = resource->target == PIPE_BUFFER || resource->target == PIPE_TEXTURE_3D ?
      resource->target : PIPE_TEXTURE_2D;
   templat.format = resource->format;
   templat.width0 = src_box->width;
   templat.height0 = src_box->height;
   templat.depth0 = templat.target == PIPE_TEXTURE_3D ? src_box->depth : 1;
   templat.array_size = 1;
   templat.usage = PIPE_USAGE_DEFAULT;
   assert(templat.target == PIPE_TEXTURE_3D || src_box->depth == 1);
   assert(resource->nr_samples <= 1);

   struct pipe_resource *temporary = pipe->screen->resource_create(pipe->screen, &templat);
   if (!temporary) {
      SetError(hDevice, E_OUTOFMEMORY);
      return;
   }

   struct pipe_box box = *src_box;
   box.x = box.y = box.z = 0;
   pipe->resource_copy_region(pipe, temporary, 0, 0, 0, 0, resource, level, src_box);
   pipe->resource_copy_region(pipe, resource, level, x, y, z, temporary, 0, &box);
   pipe_resource_reference(&temporary, NULL);
}


static void
CopyPlaneRegion(D3D10DDI_HDEVICE hDevice,
                DXGI_FORMAT DstFormat, struct pipe_resource *dst_resource, UINT DstSubResource,
                UINT DstX, UINT DstY, UINT DstZ,
                DXGI_FORMAT SrcFormat, struct pipe_resource *src_resource, unsigned src_level,
                struct pipe_box src_box)
{
   struct pipe_context *pipe = CastPipeContext(hDevice);
   const unsigned dst_level = DstSubResource % (dst_resource->last_level + 1);
   const unsigned dst_layer = DstSubResource / (dst_resource->last_level + 1);

   enum pipe_format dst_source =
      FormatCompressedSource(DstFormat, dst_resource->format);
   enum pipe_format src_source =
      FormatCompressedSource(SrcFormat, src_resource->format);
   if (dst_source != src_source) {
      if (dst_source == PIPE_FORMAT_NONE || src_source != PIPE_FORMAT_NONE ||
          util_format_get_blocksize(src_resource->format) !=
             util_format_get_blocksize(dst_source)) {
         LOG_UNSUPPORTED(true);
         return;
      }

      unsigned bw = util_format_get_blockwidth(dst_source);
      unsigned bh = util_format_get_blockheight(dst_source);
      struct pipe_box dst_box;
      dst_box.x = DstX;
      dst_box.y = DstY;
      dst_box.z = DstZ + dst_layer;
      dst_box.width = MIN2(src_box.width * bw,
                           u_minify(dst_resource->width0, dst_level) - DstX);
      dst_box.height = MIN2(src_box.height * bh,
                            u_minify(dst_resource->height0, dst_level) - DstY);
      dst_box.depth = src_box.depth;

      struct pipe_transfer *src_transfer, *dst_transfer;
      void *src_map = pipe->texture_map(pipe, src_resource, src_level,
                                        PIPE_MAP_READ, &src_box, &src_transfer);
      if (!src_map)
         return;
      void *dst_map = pipe->texture_map(pipe, dst_resource, dst_level,
                                        PIPE_MAP_WRITE, &dst_box, &dst_transfer);
      if (dst_map) {
         for (int z = 0; z < dst_box.depth; ++z) {
            util_format_translate(dst_resource->format,
                                  (uint8_t *)dst_map + z * dst_transfer->layer_stride,
                                  dst_transfer->stride, 0, 0, dst_source,
                                  (const uint8_t *)src_map + z * src_transfer->layer_stride,
                                  src_transfer->stride, 0, 0,
                                  dst_box.width, dst_box.height);
         }
         pipe->texture_unmap(pipe, dst_transfer);
      }
      pipe->texture_unmap(pipe, src_transfer);
      return;
   }

   if (src_resource == dst_resource && src_level == dst_level) {
      const int dx = abs((int)DstX - src_box.x);
      const int dy = abs((int)DstY - src_box.y);
      const int dz = abs((int)(DstZ + dst_layer) - src_box.z);
      if (!dx && !dy && !dz)
         return;
      if (dx < src_box.width && dy < src_box.height && dz < src_box.depth) {
         CopyOverlappingRegion(hDevice, dst_resource, dst_level, DstX, DstY,
                               DstZ + dst_layer, &src_box);
         return;
      }
   }

   if (areResourcesCompatible(src_resource, dst_resource)) {
      pipe->resource_copy_region(pipe,
                                 dst_resource, dst_level,
                                 DstX, DstY, DstZ + dst_layer,
                                 src_resource, src_level,
                                 &src_box);
   } else {
      util_resource_copy_region(pipe,
                                dst_resource, dst_level,
                                DstX, DstY, DstZ + dst_layer,
                                src_resource, src_level,
                                &src_box);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceCopyRegion --
 *
 *    The ResourceCopyRegion function copies a source subresource
 *    region to a location on a destination subresource.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceCopyRegion(D3D10DDI_HDEVICE hDevice,                // IN
                   D3D10DDI_HRESOURCE hDstResource,         // IN
                   UINT DstSubResource,                     // IN
                   UINT DstX,                               // IN
                   UINT DstY,                               // IN
                   UINT DstZ,                               // IN
                   D3D10DDI_HRESOURCE hSrcResource,         // IN
                   UINT SrcSubResource,                     // IN
                   __in_opt const D3D10_DDI_BOX *pSrcBox)   // IN (optional)
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   Resource *pDstResource = CastResource(hDstResource);
   Resource *pSrcResource = CastResource(hSrcResource);

   assert(PlaneCount(pDstResource) == PlaneCount(pSrcResource));
   for (unsigned i = 0; i < PlaneCount(pDstResource); ++i) {
      const Plane dst = GetPlane(pDstResource, i), src = GetPlane(pSrcResource, i);
      const unsigned src_level = SrcSubResource % (src.resource->last_level + 1);
      const unsigned src_layer = SrcSubResource / (src.resource->last_level + 1);
      struct pipe_box src_box;

      if (pSrcBox) {
         PlaneBox(&src, pSrcBox, src_layer, &src_box);
      } else {
         unsigned level;
         subResourceBox(src.resource, SrcSubResource, &level, &src_box);
         assert(level == src_level);
      }
      CopyPlaneRegion(hDevice, pDstResource->Format, dst.resource, DstSubResource,
                      DstX >> dst.x_shift, DstY >> dst.y_shift, DstZ,
                      pSrcResource->Format, src.resource, src_level, src_box);
   }
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceResolveSubResource --
 *
 *    The ResourceResolveSubResource function resolves
 *    multiple samples to one pixel.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceResolveSubResource(D3D10DDI_HDEVICE hDevice,        // IN
                           D3D10DDI_HRESOURCE hDstResource, // IN
                           UINT DstSubResource,             // IN
                           D3D10DDI_HRESOURCE hSrcResource, // IN
                           UINT SrcSubResource,             // IN
                           DXGI_FORMAT ResolveFormat)       // IN
{
   struct pipe_context *pipe = CastPipeContext(hDevice);
   struct pipe_resource *dst = CastPipeResource(hDstResource);
   struct pipe_resource *src = CastPipeResource(hSrcResource);
   if (!dst || !src || src->nr_samples <= 1 || dst->nr_samples > 1)
      return;
   if (!CheckPredicate(CastDevice(hDevice)))
      return;

   struct pipe_blit_info blit = {};
   blit.src.resource = src;
   blit.dst.resource = dst;
   blit.src.level = SrcSubResource % (src->last_level + 1);
   blit.dst.level = DstSubResource % (dst->last_level + 1);
   blit.src.box.z = SrcSubResource / (src->last_level + 1);
   blit.dst.box.z = DstSubResource / (dst->last_level + 1);
   blit.src.box.width = u_minify(src->width0, blit.src.level);
   blit.src.box.height = u_minify(src->height0, blit.src.level);
   blit.dst.box.width = u_minify(dst->width0, blit.dst.level);
   blit.dst.box.height = u_minify(dst->height0, blit.dst.level);
   blit.src.box.depth = blit.dst.box.depth = 1;
   blit.src.format = blit.dst.format = FormatTranslate(ResolveFormat, false);
   blit.mask = PIPE_MASK_RGBA;
   blit.filter = PIPE_TEX_FILTER_NEAREST;
   pipe->blit(pipe, &blit);
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceIsStagingBusy --
 *
 *    The ResourceIsStagingBusy function determines whether a
 *    resource is currently being used by the graphics pipeline.
 *
 * ----------------------------------------------------------------------
 */

BOOL APIENTRY
ResourceIsStagingBusy(D3D10DDI_HDEVICE hDevice,       // IN
                      D3D10DDI_HRESOURCE hResource)   // IN
{
   LOG_ENTRYPOINT();

   /* ignore */

   return false;
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceReadAfterWriteHazard --
 *
 *    The ResourceReadAfterWriteHazard function informs the user-mode
 *    display driver that the specified resource was used as an output
 *    from the graphics processing unit (GPU) and that the resource
 *    will be used as an input to the GPU.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceReadAfterWriteHazard(D3D10DDI_HDEVICE hDevice,      // IN
                             D3D10DDI_HRESOURCE hResource)  // IN
{
   LOG_ENTRYPOINT();

   /* Not actually necessary */
}


/*
 * ----------------------------------------------------------------------
 *
 * ResourceUpdateSubResourceUP --
 *
 *    The ResourceUpdateSubresourceUP function updates a
 *    destination subresource region from a source
 *    system memory region.
 *
 * ----------------------------------------------------------------------
 */

void APIENTRY
ResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,                // IN
                            D3D10DDI_HRESOURCE hDstResource,         // IN
                            UINT DstSubResource,                     // IN
                            __in_opt const D3D10_DDI_BOX *pDstBox,   // IN
                            __in const void *pSysMemUP,              // IN
                            UINT RowPitch,                           // IN
                            UINT DepthPitch)                         // IN
{
   LOG_ENTRYPOINT();

   Device *pDevice = CastDevice(hDevice);
   if (!CheckPredicate(pDevice)) {
      return;
   }

   struct pipe_context *pipe = pDevice->pipe;
   Resource *pDstResource = CastResource(hDstResource);
   const uint8_t *data = (const uint8_t *)pSysMemUP;

   if (pDstResource->buffer) {
      struct pipe_resource *buffer = pDstResource->resource;
      const unsigned offset = pDstBox ? pDstBox->left : 0;
      const unsigned size = pDstBox ? pDstBox->right - pDstBox->left : buffer->width0;

      assert(offset <= buffer->width0 && size <= buffer->width0 - offset);
      pipe->buffer_subdata(pipe, buffer,
                           PIPE_MAP_WRITE | (pDstBox ? PIPE_MAP_DISCARD_RANGE : PIPE_MAP_DISCARD_WHOLE_RESOURCE),
                           offset, size, data);
      return;
   }

   for (unsigned i = 0; i < PlaneCount(pDstResource); ++i) {
      const Plane plane = GetPlane(pDstResource, i);
      unsigned level;
      struct pipe_box box;

      subResourceBox(plane.resource, DstSubResource, &level, &box);
      if (pDstBox)
         PlaneBox(&plane, pDstBox, DstSubResource / (plane.resource->last_level + 1), &box);
      const unsigned discard = !pDstBox && plane.resource->last_level == 0 && plane.resource->array_size <= 1 ?
         PIPE_MAP_DISCARD_WHOLE_RESOURCE : PIPE_MAP_DISCARD_RANGE;
      WriteTexture(pipe, plane.resource, pDstResource->Format, level, &box, discard,
                   data, RowPitch, DepthPitch);
      data += (size_t)RowPitch * box.height;
   }
}
