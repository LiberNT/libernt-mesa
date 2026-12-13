/*
 * PROJECT:     LiberNT Direct3D 10/11 Gallium UMD
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Keep a software renderer's work behind the fence waits queued on its context
 * COPYRIGHT:   Copyright 2026 LiberNT
 */

/*
 * The runtime queues fence waits and signals on the device's kernel contexts. A software renderer
 * executes on the CPU, so nothing there holds its work back. After each flush the next call queues
 * a signal of "admit" on a context that carries nothing else: until it is reached, calls are kept
 * in a batch that a worker thread runs once the wait in front of it is over. A flush kept that way
 * makes the present context wait for "done", so a signal queued after it follows the batch.
 */

#include "Order.h"
#include "State.h"
#include "Query.h"

#include <new>
#include <type_traits>
#include <string.h>

#include "util/os_memory.h"
#include "util/os_time.h"
#include "util/u_atomic.h"
#include "util/u_inlines.h"

struct Command
{
   Command *next = NULL;

   virtual ~Command() {}
   virtual void Run(D3D10DDI_HDEVICE hDevice) = 0;
};

template<class Function>
struct Call : Command
{
   Function function;

   explicit Call(const Function &source) : function(source) {}
   void Run(D3D10DDI_HDEVICE hDevice) override { function(hDevice); }
};

struct Batch
{
   Batch *next;
   UINT64 sequence;
   Command *first;
   Command *last;
};

struct Order
{
   Device *device;
   HANDLE context;
   D3DKMT_HANDLE admit;
   D3DKMT_HANDLE done;
   const UINT64 *admit_value;
   UINT64 admit_sequence;
   UINT64 done_sequence;

   /* Only the calling thread uses this: a flush happened since the last admission. */
   bool armed;

   SRWLOCK lock;
   CONDITION_VARIABLE wake;
   CONDITION_VARIABLE idle;
   Batch *first;
   Batch *last;
   int pending;
   bool stopping;
   HANDLE thread;
   HANDLE event;
};

struct OrderGuard
{
   Order *order;

   explicit OrderGuard(Order *o) : order(o) { AcquireSRWLockExclusive(&order->lock); }
   ~OrderGuard() { ReleaseSRWLockExclusive(&order->lock); }
};

static bool
CreateFence(Device *pDevice, D3DKMT_HANDLE *fence, const UINT64 **value)
{
   D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 args = {};

   args.Info.Type = D3DDDI_MONITORED_FENCE;
   args.Info.MonitoredFence.EngineAffinity = 1;
   if (FAILED(pDevice->KTCallbacks.pfnCreateSynchronizationObject2Cb(pDevice->hDevice, &args)) ||
       !args.hSyncObject)
      return false;
   *fence = args.hSyncObject;
   if (value)
      *value = static_cast<const UINT64 *>(args.Info.MonitoredFence.FenceValueCPUVirtualAddress);
   return !value || *value;
}

static void
DestroyFence(Device *pDevice, D3DKMT_HANDLE fence)
{
   if (fence) {
      D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT args = {};
      args.hSyncObject = fence;
      pDevice->KTCallbacks.pfnDestroySynchronizationObjectCb(pDevice->hDevice, &args);
   }
}

static void
FinishPipe(Device *pDevice)
{
   struct pipe_screen *screen = pDevice->screen;
   struct pipe_fence_handle *fence = NULL;

   pDevice->pipe->flush(pDevice->pipe, &fence, 0);
   if (fence) {
      screen->fence_finish(screen, NULL, fence, OS_TIMEOUT_INFINITE);
      screen->fence_reference(screen, &fence, NULL);
   }
}

static void
SignalDone(Device *pDevice, UINT64 sequence)
{
   D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU args = {};

   args.ObjectCount = 1;
   args.ObjectHandleArray = &pDevice->order->done;
   args.FenceValueArray = &sequence;
   pDevice->KTCallbacks.pfnSignalSynchronizationObjectFromCpuCb(pDevice->hDevice, &args);
}

/* Fails once the device is gone, when nothing is left to keep in order. */
static void
WaitAdmitted(Order *order, UINT64 sequence)
{
   Device *pDevice = order->device;
   D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU args = {};

   args.ObjectCount = 1;
   args.ObjectHandleArray = &order->admit;
   args.FenceValueArray = &sequence;
   args.hAsyncEvent = order->event;
   if (SUCCEEDED(pDevice->KTCallbacks.pfnWaitForSynchronizationObjectFromCpuCb(pDevice->hDevice, &args)))
      WaitForSingleObject(order->event, INFINITE);
}

static DWORD WINAPI
OrderWorker(LPVOID parameter)
{
   Order *order = static_cast<Order *>(parameter);
   D3D10DDI_HDEVICE hDevice = { order->device };

   order->device->order_thread = GetCurrentThreadId();
   AcquireSRWLockExclusive(&order->lock);
   for (;;) {
      while (!order->first && !order->stopping)
         SleepConditionVariableSRW(&order->wake, &order->lock, INFINITE, 0);
      Batch *batch = order->first;
      if (!batch)
         break;

      ReleaseSRWLockExclusive(&order->lock);
      WaitAdmitted(order, batch->sequence);
      AcquireSRWLockExclusive(&order->lock);

      assert(order->first == batch && order->pending > 0);
      while (Command *command = batch->first) {
         batch->first = command->next;
         command->Run(hDevice);
         delete command;
      }

      order->first = batch->next;
      if (!order->first)
         order->last = NULL;
      delete batch;
      p_atomic_dec(&order->pending);
      assert((order->pending == 0) == (order->first == NULL));
      if (!order->first)
         WakeAllConditionVariable(&order->idle);
   }
   ReleaseSRWLockExclusive(&order->lock);
   return 0;
}

static inline bool
Busy(const Order *order)
{
   return order->armed || p_atomic_read(&order->pending) != 0;
}

static void
WaitIdle(Order *order)
{
   OrderGuard guard(order);

   while (order->pending)
      SleepConditionVariableSRW(&order->idle, &order->lock, INFINITE, 0);
   assert(!order->first && !order->last);
}

static bool
StartWorker(Order *order)
{
   if (!order->event)
      order->event = CreateEventW(NULL, FALSE, FALSE, NULL);
   if (order->event && !order->thread)
      order->thread = CreateThread(NULL, 0, OrderWorker, order, 0, NULL);
   return order->thread != NULL;
}

/* Returns whether calls have to be kept, after asking the kernel where a flush left the context. */
static bool
Pending(Order *order)
{
   if (order->armed) {
      Device *pDevice = order->device;
      const UINT64 sequence = ++order->admit_sequence;
      D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 args = {};

      order->armed = false;
      args.ObjectCount = 1;
      args.ObjectHandleArray = &order->admit;
      args.BroadcastContextCount = 1;
      args.BroadcastContextArray = &order->context;
      args.MonitoredFenceValueArray = &sequence;
      HRESULT hr = pDevice->KTCallbacks.pfnSignalSynchronizationObjectFromGpu2Cb(pDevice->hDevice, &args);
      if (FAILED(hr)) {
         SetError({ pDevice }, hr);
      } else if (p_atomic_read(order->admit_value) < sequence) {
         Batch *batch = StartWorker(order) ? new (std::nothrow) Batch() : NULL;
         if (!batch) {
            SetError({ pDevice }, E_OUTOFMEMORY);
            return p_atomic_read(&order->pending) != 0;
         }
         batch->sequence = sequence;

         OrderGuard guard(order);
         assert(!order->last || order->last->sequence < sequence);
         if (order->last)
            order->last->next = batch;
         else
            order->first = batch;
         order->last = batch;
         p_atomic_inc(&order->pending);
         WakeConditionVariable(&order->wake);
      }
   }
   return p_atomic_read(&order->pending) != 0;
}

static void
Finish(Order *order)
{
   if (Pending(order))
      WaitIdle(order);
}

/* Keeps a call for the worker, or makes it here when the worker has caught up meanwhile. */
template<class Function>
static void
Defer(Order *order, const Function &function)
{
   Command *command = new (std::nothrow) Call<Function>(function);

   if (command) {
      OrderGuard guard(order);
      if (order->last) {
         if (order->last->last)
            order->last->last->next = command;
         else
            order->last->first = command;
         order->last->last = command;
         return;
      }
   } else {
      WaitIdle(order);
   }
   delete command;
   Function now(function);
   now(D3D10DDI_HDEVICE{ order->device });
}

template<class T, unsigned Max>
struct Array
{
   T values[Max];
   bool present;

   Array(const T *source, unsigned count) : present(source != NULL)
   {
      assert(count <= Max);
      if (source)
         memcpy(values, source, count * sizeof(T));
   }
   operator const T *() const { return present ? values : NULL; }
};

template<class T>
static inline void
MarkUsed(T *object)
{
   if (object)
      p_atomic_inc(&object->deferred);
}

template<class T>
static inline void
MarkDone(T *object)
{
   if (object) {
      assert(object->deferred > 0);
      p_atomic_dec(&object->deferred);
   }
}

struct Always
{
   template<class... Args>
   static bool Forced(Args...) { return false; }
};

/* Calls that only use what they are given by value. */
struct Record : Always
{
   template<class Function, class... Args>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, Args... args)
   {
      if (!Pending(order))
         return real(hDevice, args...);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, args...); });
   }
};

/* Calls that use the renderer but nothing that could be waiting. */
struct Locked : Always
{
   template<class Function, class... Args>
   static auto Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, Args... args)
   {
      OrderGuard guard(order);
      return real(hDevice, args...);
   }
};

/* FIXME: destroying an object waits for the calls that may still use it */
struct Synchronous : Always
{
   template<class Function, class... Args>
   static auto Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, Args... args)
   {
      Finish(order);
      return real(hDevice, args...);
   }
};

/* Every array these take fits its API limit; a longer list waits instead. */
struct ShaderResources : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                    const D3D10DDI_HSHADERRESOURCEVIEW *views)
   {
      if (!Pending(order))
         return real(hDevice, start, count, views);
      const Array<D3D10DDI_HSHADERRESOURCEVIEW, D3D10_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> copy(views, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, start, count, copy); });
   }
};

struct Samplers : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                    const D3D10DDI_HSAMPLER *samplers)
   {
      if (!Pending(order))
         return real(hDevice, start, count, samplers);
      const Array<D3D10DDI_HSAMPLER, D3D10_COMMONSHADER_SAMPLER_SLOT_COUNT> copy(samplers, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, start, count, copy); });
   }
};

struct ConstantBuffers : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                    const D3D10DDI_HRESOURCE *buffers, const UINT *first, const UINT *constants)
   {
      if (!Pending(order))
         return real(hDevice, start, count, buffers, first, constants);
      const Array<D3D10DDI_HRESOURCE, D3D10_COMMONSHADER_CONSTANT_BUFFER_HW_SLOT_COUNT> buffer_copy(buffers, count);
      const Array<UINT, D3D10_COMMONSHADER_CONSTANT_BUFFER_HW_SLOT_COUNT> first_copy(first, count);
      const Array<UINT, D3D10_COMMONSHADER_CONSTANT_BUFFER_HW_SLOT_COUNT> constant_copy(constants, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, start, count, buffer_copy, first_copy, constant_copy);
      });
   }
};

struct VertexBuffers : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                    const D3D10DDI_HRESOURCE *buffers, const UINT *strides, const UINT *offsets)
   {
      if (!Pending(order))
         return real(hDevice, start, count, buffers, strides, offsets);
      const Array<D3D10DDI_HRESOURCE, PIPE_MAX_ATTRIBS> buffer_copy(buffers, count);
      const Array<UINT, PIPE_MAX_ATTRIBS> stride_copy(strides, count);
      const Array<UINT, PIPE_MAX_ATTRIBS> offset_copy(offsets, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, start, count, buffer_copy, stride_copy, offset_copy);
      });
   }
};

struct StreamOutputTargets : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT count, UINT clear,
                    const D3D10DDI_HRESOURCE *buffers, const UINT *offsets)
   {
      if (!Pending(order))
         return real(hDevice, count, clear, buffers, offsets);
      const Array<D3D10DDI_HRESOURCE, PIPE_MAX_SO_BUFFERS> buffer_copy(buffers, count);
      const Array<UINT, PIPE_MAX_SO_BUFFERS> offset_copy(offsets, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, count, clear, buffer_copy, offset_copy); });
   }
};

struct RenderTargets : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice,
                    const D3D10DDI_HRENDERTARGETVIEW *targets, UINT count, UINT clear,
                    D3D10DDI_HDEPTHSTENCILVIEW depth, const D3D11DDI_HUNORDEREDACCESSVIEW *views,
                    const UINT *counters, UINT view_start, UINT view_count, UINT range_start, UINT range_size)
   {
      if (!Pending(order))
         return real(hDevice, targets, count, clear, depth, views, counters, view_start, view_count,
                     range_start, range_size);
      const Array<D3D10DDI_HRENDERTARGETVIEW, PIPE_MAX_COLOR_BUFS> target_copy(targets, count);
      const Array<D3D11DDI_HUNORDEREDACCESSVIEW, D3D11_1_UAV_SLOT_COUNT> view_copy(views, view_count);
      const Array<UINT, D3D11_1_UAV_SLOT_COUNT> counter_copy(counters, view_count);
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, target_copy, count, clear, depth, view_copy, counter_copy, view_start, view_count,
              range_start, range_size);
      });
   }
};

struct UnorderedAccessViews : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT start, UINT count,
                    const D3D11DDI_HUNORDEREDACCESSVIEW *views, const UINT *counters)
   {
      if (!Pending(order))
         return real(hDevice, start, count, views, counters);
      const Array<D3D11DDI_HUNORDEREDACCESSVIEW, D3D11_1_UAV_SLOT_COUNT> view_copy(views, count);
      const Array<UINT, D3D11_1_UAV_SLOT_COUNT> counter_copy(counters, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, start, count, view_copy, counter_copy); });
   }
};

/* Viewports and scissor rectangles. */
struct Rectangles : Always
{
   template<class Function, class T>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, UINT count, UINT clear,
                    const T *rectangles)
   {
      if (!Pending(order))
         return real(hDevice, count, clear, rectangles);
      const Array<T, PIPE_MAX_VIEWPORTS> copy(rectangles, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, count, clear, copy); });
   }
};

struct BlendFactor : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HBLENDSTATE state,
                    const FLOAT *factor, UINT mask)
   {
      if (!Pending(order))
         return real(hDevice, state, factor, mask);
      const Array<FLOAT, 4> copy(factor, 4);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, state, copy, mask); });
   }
};

struct ClearValue : Always
{
   template<class Function, class View, class T>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, View view, T *value)
   {
      if (!Pending(order))
         return real(hDevice, view, value);
      const Array<typename std::remove_const<T>::type, 4> copy(value, 4);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, view, const_cast<T *>(copy.values)); });
   }
};

struct ClearRectangles : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE type,
                    VOID *view, const FLOAT *color, const D3D10_DDI_RECT *rectangles, UINT count)
   {
      const unsigned max = 16;

      if (!Pending(order))
         return real(hDevice, type, view, color, rectangles, count);
      if (count > max) {
         WaitIdle(order);
         return real(hDevice, type, view, color, rectangles, count);
      }
      const Array<FLOAT, 4> color_copy(color, 4);
      const Array<D3D10_DDI_RECT, max> copy(rectangles, count);
      Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, type, view, color_copy, copy, count); });
   }
};

struct ShaderWithInterfaces : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADER shader,
                    UINT count, const UINT *instances, const D3D11DDIARG_POINTERDATA *pointers)
   {
      if (Pending(order) && !count)
         return Defer(order, [=](D3D10DDI_HDEVICE h) { real(h, shader, 0, NULL, NULL); });
      WaitIdle(order);
      real(hDevice, shader, count, instances, pointers);
   }
};

struct CopyResource : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE target,
                    D3D10DDI_HRESOURCE source)
   {
      if (!Pending(order))
         return real(hDevice, target, source);
      MarkUsed(CastResource(target));
      MarkUsed(CastResource(source));
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, target, source);
         MarkDone(CastResource(target));
         MarkDone(CastResource(source));
      });
   }
};

struct CopyRegion : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE target,
                    UINT target_index, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE source,
                    UINT source_index, const D3D10_DDI_BOX *box, UINT flags)
   {
      if (!Pending(order))
         return real(hDevice, target, target_index, x, y, z, source, source_index, box, flags);
      const Array<D3D10_DDI_BOX, 1> copy(box, 1);
      MarkUsed(CastResource(target));
      MarkUsed(CastResource(source));
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, target, target_index, x, y, z, source, source_index, copy, flags);
         MarkDone(CastResource(target));
         MarkDone(CastResource(source));
      });
   }
};

struct CopyCount : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE target,
                    UINT offset, D3D11DDI_HUNORDEREDACCESSVIEW view)
   {
      if (!Pending(order))
         return real(hDevice, target, offset, view);
      MarkUsed(CastResource(target));
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, target, offset, view);
         MarkDone(CastResource(target));
      });
   }
};

struct UpdateContents : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE target,
                    UINT index, const D3D10_DDI_BOX *box, const VOID *source, UINT row_pitch,
                    UINT depth_pitch, UINT flags)
   {
      Resource *pResource = CastResource(target);

      if (Pending(order) && pResource->buffer) {
         const size_t size = box ? (box->right > box->left ? box->right - box->left : 0)
                                 : pResource->resource->width0;
         void *contents = size ? MALLOC(size) : NULL;

         if (contents) {
            const Array<D3D10_DDI_BOX, 1> copy(box, 1);
            memcpy(contents, source, size);
            MarkUsed(pResource);
            return Defer(order, [=](D3D10DDI_HDEVICE h) {
               real(h, target, index, copy, contents, row_pitch, depth_pitch, flags);
               FREE(contents);
               MarkDone(CastResource(target));
            });
         }
      }
      /* FIXME: updating a texture waits for the calls in front of it */
      WaitIdle(order);
      real(hDevice, target, index, box, source, row_pitch, depth_pitch, flags);
   }
};

struct MapStaging : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource,
                    UINT index, D3D10_DDI_MAP type, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *mapped)
   {
      if (p_atomic_read(&CastResource(resource)->deferred) == 0) {
         OrderGuard guard(order);
         return real(hDevice, resource, index, type, flags, mapped);
      }
      if (flags & D3D10_DDI_MAP_FLAG_DONOTWAIT)
         return SetError(hDevice, DXGI_DDI_ERR_WASSTILLDRAWING);
      WaitIdle(order);
      real(hDevice, resource, index, type, flags, mapped);
   }
};

struct MapDiscard : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource,
                    UINT index, D3D10_DDI_MAP type, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *mapped)
   {
      Resource *pResource = CastResource(resource);

      if (Pending(order) && pResource->buffer) {
         const unsigned size = pResource->resource->width0;

         assert(!pResource->discarded);
         pResource->discarded = os_malloc_aligned(size, 64);
         if (pResource->discarded) {
            MarkUsed(pResource);
            mapped->pData = pResource->discarded;
            mapped->RowPitch = size;
            mapped->DepthPitch = size;
            return;
         }
      }
      /* FIXME: discarding a texture waits for the calls in front of it */
      WaitIdle(order);
      real(hDevice, resource, index, type, flags, mapped);
   }
};

struct MapNoOverwrite : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource,
                    UINT index, D3D10_DDI_MAP type, UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *mapped)
   {
      if (p_atomic_read(&CastResource(resource)->deferred) == 0) {
         OrderGuard guard(order);
         return real(hDevice, resource, index, type, flags, mapped);
      }
      WaitIdle(order);
      real(hDevice, resource, index, type, flags, mapped);
   }
};

struct Unmap
{
   static bool Forced(D3D10DDI_HRESOURCE resource, UINT)
   {
      return CastResource(resource)->discarded != NULL;
   }

   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource,
                    UINT index)
   {
      Resource *pResource = CastResource(resource);
      void *contents = pResource->discarded;

      if (!contents) {
         OrderGuard guard(order);
         return real(hDevice, resource, index);
      }
      pResource->discarded = NULL;
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         struct pipe_context *pipe = CastPipeContext(h);
         struct pipe_resource *buffer = pResource->resource;

         pipe->buffer_subdata(pipe, buffer, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE, 0,
                              buffer->width0, contents);
         os_free_aligned(contents);
         MarkDone(pResource);
      });
   }
};

struct StagingBusy : Always
{
   template<class Function>
   static BOOL Slow(Order *, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE resource)
   {
      return p_atomic_read(&CastResource(resource)->deferred) != 0 || real(hDevice, resource);
   }
};

struct QueryCall : Always
{
   template<class Function>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY query)
   {
      if (!Pending(order))
         return real(hDevice, query);
      MarkUsed(CastQuery(query));
      Defer(order, [=](D3D10DDI_HDEVICE h) {
         real(h, query);
         MarkDone(CastQuery(query));
      });
   }
};

struct QueryData : Always
{
   template<class Function, class... Args>
   static void Slow(Order *order, Function real, D3D10DDI_HDEVICE hDevice, D3D10DDI_HQUERY query, Args... args)
   {
      if (p_atomic_read(&CastQuery(query)->deferred) != 0)
         return SetError(hDevice, DXGI_DDI_ERR_WASSTILLDRAWING);
      OrderGuard guard(order);
      real(hDevice, query, args...);
   }
};

/* Each entry point keeps its implementation, which is the same for every device. */
template<int Slot, class Policy, class Function>
struct Hook;

template<int Slot, class Policy, class Result, class... Args>
struct Hook<Slot, Policy, Result (APIENTRY *)(D3D10DDI_HDEVICE, Args...)>
{
   static inline Result (APIENTRY *real)(D3D10DDI_HDEVICE, Args...) = NULL;

   static Result APIENTRY Entry(D3D10DDI_HDEVICE hDevice, Args... args)
   {
      Order *order = CastDevice(hDevice)->order;

      if (likely(!order || (!Busy(order) && !Policy::Forced(args...))))
         return real(hDevice, args...);
      return Policy::Slow(order, real, hDevice, args...);
   }
};

/* The work in front of a flush is finished here, so whatever the runtime queues next follows it. */
static BOOL APIENTRY
OrderFlush(D3D10DDI_HDEVICE hDevice, UINT)
{
   Device *pDevice = CastDevice(hDevice);
   Order *order = pDevice->order;

   if (!order || !Pending(order)) {
      FinishPipe(pDevice);
   } else {
      const UINT64 sequence = ++order->done_sequence;
      D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU args = {};

      args.hContext = pDevice->hContext;
      args.ObjectCount = 1;
      args.ObjectHandleArray = &order->done;
      args.MonitoredFenceValueArray = &sequence;
      if (SUCCEEDED(pDevice->KTCallbacks.pfnWaitForSynchronizationObjectFromGpuCb(pDevice->hDevice, &args))) {
         Defer(order, [=](D3D10DDI_HDEVICE h) {
            FinishPipe(CastDevice(h));
            SignalDone(CastDevice(h), sequence);
         });
      } else {
         WaitIdle(order);
         FinishPipe(pDevice);
      }
   }
   if (order)
      order->armed = true;
   return TRUE;
}

void
OrderInstall(D3D11_1DDI_DEVICEFUNCS *d)
{
#define HOOK(Policy, Name) \
   do { \
      typedef Hook<__LINE__, Policy, decltype(d->pfn##Name)> Entry; \
      assert(d->pfn##Name); \
      Entry::real = d->pfn##Name; \
      d->pfn##Name = Entry::Entry; \
   } while (0)

   HOOK(UpdateContents, DefaultConstantBufferUpdateSubresourceUP);
   HOOK(UpdateContents, ResourceUpdateSubresourceUP);
   HOOK(ConstantBuffers, VsSetConstantBuffers);
   HOOK(ConstantBuffers, PsSetConstantBuffers);
   HOOK(ConstantBuffers, GsSetConstantBuffers);
   HOOK(ConstantBuffers, HsSetConstantBuffers);
   HOOK(ConstantBuffers, DsSetConstantBuffers);
   HOOK(ConstantBuffers, CsSetConstantBuffers);
   HOOK(ShaderResources, VsSetShaderResources);
   HOOK(ShaderResources, PsSetShaderResources);
   HOOK(ShaderResources, GsSetShaderResources);
   HOOK(ShaderResources, HsSetShaderResources);
   HOOK(ShaderResources, DsSetShaderResources);
   HOOK(ShaderResources, CsSetShaderResources);
   HOOK(Samplers, VsSetSamplers);
   HOOK(Samplers, PsSetSamplers);
   HOOK(Samplers, GsSetSamplers);
   HOOK(Samplers, HsSetSamplers);
   HOOK(Samplers, DsSetSamplers);
   HOOK(Samplers, CsSetSamplers);
   HOOK(Record, VsSetShader);
   HOOK(Record, PsSetShader);
   HOOK(Record, GsSetShader);
   HOOK(Record, HsSetShader);
   HOOK(Record, DsSetShader);
   HOOK(Record, CsSetShader);
   HOOK(ShaderWithInterfaces, VsSetShaderWithIfaces);
   HOOK(ShaderWithInterfaces, PsSetShaderWithIfaces);
   HOOK(ShaderWithInterfaces, GsSetShaderWithIfaces);
   HOOK(ShaderWithInterfaces, HsSetShaderWithIfaces);
   HOOK(ShaderWithInterfaces, DsSetShaderWithIfaces);
   HOOK(ShaderWithInterfaces, CsSetShaderWithIfaces);
   HOOK(Record, IaSetInputLayout);
   HOOK(Record, IaSetIndexBuffer);
   HOOK(Record, IaSetTopology);
   HOOK(VertexBuffers, IaSetVertexBuffers);
   HOOK(StreamOutputTargets, SoSetTargets);
   HOOK(RenderTargets, SetRenderTargets);
   HOOK(UnorderedAccessViews, CsSetUnorderedAccessViews);
   HOOK(BlendFactor, SetBlendState);
   HOOK(Record, SetDepthStencilState);
   HOOK(Record, SetRasterizerState);
   HOOK(Rectangles, SetViewports);
   HOOK(Rectangles, SetScissorRects);
   HOOK(Record, SetPredication);
   HOOK(Record, SetResourceMinLOD);

   HOOK(Record, Draw);
   HOOK(Record, DrawIndexed);
   HOOK(Record, DrawInstanced);
   HOOK(Record, DrawIndexedInstanced);
   HOOK(Record, DrawAuto);
   HOOK(Record, DrawInstancedIndirect);
   HOOK(Record, DrawIndexedInstancedIndirect);
   HOOK(Record, Dispatch);
   HOOK(Record, DispatchIndirect);
   HOOK(Record, GenMips);
   HOOK(Record, ClearDepthStencilView);
   HOOK(ClearValue, ClearRenderTargetView);
   HOOK(ClearValue, ClearUnorderedAccessViewUint);
   HOOK(ClearValue, ClearUnorderedAccessViewFloat);
   HOOK(ClearRectangles, ClearView);
   HOOK(CopyResource, ResourceCopy);
   HOOK(CopyResource, ResourceConvert);
   HOOK(CopyRegion, ResourceCopyRegion);
   HOOK(CopyRegion, ResourceConvertRegion);
   HOOK(Record, ResourceResolveSubresource);
   HOOK(CopyCount, CopyStructureCount);
   HOOK(QueryCall, QueryBegin);
   HOOK(QueryCall, QueryEnd);
   HOOK(QueryData, QueryGetData);

   HOOK(MapStaging, StagingResourceMap);
   HOOK(Unmap, StagingResourceUnmap);
   HOOK(Synchronous, ResourceMap);
   HOOK(Unmap, ResourceUnmap);
   HOOK(MapDiscard, DynamicIABufferMapDiscard);
   HOOK(MapDiscard, DynamicConstantBufferMapDiscard);
   HOOK(MapDiscard, DynamicResourceMapDiscard);
   HOOK(MapNoOverwrite, DynamicIABufferMapNoOverwrite);
   HOOK(MapNoOverwrite, DynamicConstantBufferMapNoOverwrite);
   HOOK(Unmap, DynamicIABufferUnmap);
   HOOK(Unmap, DynamicConstantBufferUnmap);
   HOOK(Unmap, DynamicResourceUnmap);
   HOOK(StagingBusy, ResourceIsStagingBusy);

   HOOK(Locked, CreateResource);
   HOOK(Locked, OpenResource);
   HOOK(Locked, CreateShaderResourceView);
   HOOK(Locked, CreateRenderTargetView);
   HOOK(Locked, CreateDepthStencilView);
   HOOK(Locked, CreateUnorderedAccessView);
   HOOK(Locked, CreateElementLayout);
   HOOK(Locked, CreateBlendState);
   HOOK(Locked, CreateDepthStencilState);
   HOOK(Locked, CreateRasterizerState);
   HOOK(Locked, CreateSampler);
   HOOK(Locked, CreateQuery);
   HOOK(Locked, CreateVertexShader);
   HOOK(Locked, CreatePixelShader);
   HOOK(Locked, CreateGeometryShader);
   HOOK(Locked, CreateGeometryShaderWithStreamOutput);
   HOOK(Locked, CreateHullShader);
   HOOK(Locked, CreateDomainShader);
   HOOK(Locked, CreateComputeShader);

   HOOK(Synchronous, DestroyResource);
   HOOK(Synchronous, DestroyShaderResourceView);
   HOOK(Synchronous, DestroyRenderTargetView);
   HOOK(Synchronous, DestroyDepthStencilView);
   HOOK(Synchronous, DestroyUnorderedAccessView);
   HOOK(Synchronous, DestroyElementLayout);
   HOOK(Synchronous, DestroyBlendState);
   HOOK(Synchronous, DestroyDepthStencilState);
   HOOK(Synchronous, DestroyRasterizerState);
   HOOK(Synchronous, DestroySampler);
   HOOK(Synchronous, DestroyQuery);
   HOOK(Synchronous, DestroyShader);
#undef HOOK

   d->pfnFlush = OrderFlush;
}

void
OrderFinish(Device *pDevice)
{
   if (pDevice->order)
      Finish(pDevice->order);
}

static void
Release(Device *pDevice, Order *order)
{
   if (order->thread) {
      AcquireSRWLockExclusive(&order->lock);
      order->stopping = true;
      ReleaseSRWLockExclusive(&order->lock);
      WakeConditionVariable(&order->wake);
      WaitForSingleObject(order->thread, INFINITE);
      CloseHandle(order->thread);
   }
   if (order->event)
      CloseHandle(order->event);
   assert(!order->first && order->pending == 0);
   DestroyFence(pDevice, order->admit);
   DestroyFence(pDevice, order->done);
   if (order->context) {
      D3DDDICB_DESTROYCONTEXT args = {};
      args.hContext = order->context;
      pDevice->KTCallbacks.pfnDestroyContextCb(pDevice->hDevice, &args);
   }
   delete order;
}

bool
OrderCreate(Device *pDevice)
{
   const D3DDDI_DEVICECALLBACKS *callbacks = &pDevice->KTCallbacks;

   /* A renderer with its own kernel contexts is ordered by the waits queued there. */
   if (pDevice->screen->caps.accelerated || !pDevice->hContext)
      return false;
   if (!callbacks->pfnCreateContextCb || !callbacks->pfnDestroyContextCb ||
       !callbacks->pfnCreateSynchronizationObject2Cb || !callbacks->pfnDestroySynchronizationObjectCb ||
       !callbacks->pfnSignalSynchronizationObjectFromGpu2Cb ||
       !callbacks->pfnWaitForSynchronizationObjectFromGpuCb ||
       !callbacks->pfnSignalSynchronizationObjectFromCpuCb ||
       !callbacks->pfnWaitForSynchronizationObjectFromCpuCb)
      return false;

   Order *order = new (std::nothrow) Order();
   if (!order)
      return false;
   order->device = pDevice;
   InitializeSRWLock(&order->lock);
   InitializeConditionVariable(&order->wake);
   InitializeConditionVariable(&order->idle);

   D3DDDICB_CREATECONTEXT args = {};
   if (SUCCEEDED(callbacks->pfnCreateContextCb(pDevice->hDevice, &args)))
      order->context = args.hContext;
   if (!order->context || !CreateFence(pDevice, &order->admit, &order->admit_value) ||
       !CreateFence(pDevice, &order->done, NULL)) {
      Release(pDevice, order);
      return false;
   }
   pDevice->order = order;
   return true;
}

void
OrderDestroy(Device *pDevice)
{
   Order *order = pDevice->order;

   if (order) {
      Finish(order);
      pDevice->order = NULL;
      Release(pDevice, order);
   }
}
