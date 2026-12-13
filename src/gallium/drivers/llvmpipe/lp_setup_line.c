/**************************************************************************
 *
 * Copyright 2007 VMware, Inc.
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
 * The above copyright notice and this permission notice (including the
 * next paragraph) shall be included in all copies or substantial portions
 * of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT.
 * IN NO EVENT SHALL VMWARE AND/OR ITS SUPPLIERS BE LIABLE FOR
 * ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 **************************************************************************/

/*
 * Binning code for lines
 */

#include "util/u_math.h"
#include "util/u_memory.h"
#include "lp_perf.h"
#include "lp_setup_context.h"
#include "lp_rast.h"
#include "lp_state_fs.h"
#include "lp_state_setup.h"
#include "lp_context.h"
#include "draw/draw_context.h"

#define NUM_CHANNELS 4

struct lp_line_info {

   float x1;
   float y1;
   float dx;
   float dy;
   float oneoverarea;
   bool frontfacing;

   const float (*v1)[4];
   const float (*v2)[4];

   float (*a0)[4];
   float (*dadx)[4];
   float (*dady)[4];
};


/**
 * Compute a0 for a constant-valued coefficient (GL_FLAT shading).
 */
static void
constant_coef(struct lp_setup_context *setup,
              struct lp_line_info *info,
              unsigned slot,
              const float value,
              unsigned i)
{
   info->a0[slot][i] = value;
   info->dadx[slot][i] = 0.0f;
   info->dady[slot][i] = 0.0f;
}


/**
 * Compute a0, dadx and dady for a linearly interpolated coefficient,
 * for a triangle.
 */
static void
linear_coef(struct lp_setup_context *setup,
            struct lp_line_info *info,
            unsigned slot,
            unsigned vert_attr,
            unsigned i)
{
   float a1 = info->v1[vert_attr][i];
   float a2 = info->v2[vert_attr][i];
   float da21 = a1 - a2;
   float dadx = da21 * info->dx * info->oneoverarea;
   float dady = da21 * info->dy * info->oneoverarea;

   info->dadx[slot][i] = dadx;
   info->dady[slot][i] = dady;
   info->a0[slot][i] = (a1 -
                        (dadx * (info->x1 - setup->pixel_offset) +
                         dady * (info->y1 - setup->pixel_offset)));
}


/**
 * Compute a0, dadx and dady for a perspective-corrected interpolant,
 * for a triangle.
 * We basically multiply the vertex value by 1/w before computing
 * the plane coefficients (a0, dadx, dady).
 * Later, when we compute the value at a particular fragment position we'll
 * divide the interpolated value by the interpolated W at that fragment.
 */
static void
perspective_coef(struct lp_setup_context *setup,
                 struct lp_line_info *info,
                 unsigned slot,
                 unsigned vert_attr,
                 unsigned i)
{
   /* premultiply by 1/w  (v[0][3] is always 1/w):
    */
   float a1 = info->v1[vert_attr][i] * info->v1[0][3];
   float a2 = info->v2[vert_attr][i] * info->v2[0][3];
   float da21 = a1 - a2;
   float dadx = da21 * info->dx * info->oneoverarea;
   float dady = da21 * info->dy * info->oneoverarea;

   info->dadx[slot][i] = dadx;
   info->dady[slot][i] = dady;
   info->a0[slot][i] = (a1 -
                        (dadx * (info->x1 - setup->pixel_offset) +
                         dady * (info->y1 - setup->pixel_offset)));
}


static void
setup_fragcoord_coef(struct lp_setup_context *setup,
                     struct lp_line_info *info,
                     unsigned slot,
                     unsigned usage_mask)
{
   /*X*/
   if (usage_mask & TGSI_WRITEMASK_X) {
      info->a0[slot][0] = 0.0;
      info->dadx[slot][0] = 1.0;
      info->dady[slot][0] = 0.0;
   }

   /*Y*/
   if (usage_mask & TGSI_WRITEMASK_Y) {
      info->a0[slot][1] = 0.0;
      info->dadx[slot][1] = 0.0;
      info->dady[slot][1] = 1.0;
   }

   /*Z*/
   if (usage_mask & TGSI_WRITEMASK_Z) {
      linear_coef(setup, info, slot, 0, 2);
   }

   /*W*/
   if (usage_mask & TGSI_WRITEMASK_W) {
      linear_coef(setup, info, slot, 0, 3);
   }
}


/**
 * Compute the tri->coef[] array dadx, dady, a0 values.
 */
static void
setup_line_coefficients(struct lp_setup_context *setup,
                        struct lp_line_info *info)
{
   const struct lp_setup_variant_key *key = &setup->setup.variant->key;
   unsigned fragcoord_usage_mask = TGSI_WRITEMASK_XYZ;

   /* setup interpolation for all the remaining attributes:
    */
   for (unsigned slot = 0; slot < key->num_inputs; slot++) {
      unsigned vert_attr = key->inputs[slot].src_index;
      unsigned usage_mask = key->inputs[slot].usage_mask;
      unsigned i;

      switch (key->inputs[slot].interp) {
      case LP_INTERP_CONSTANT:
         if (key->flatshade_first) {
            for (i = 0; i < NUM_CHANNELS; i++)
               if (usage_mask & (1 << i))
                  constant_coef(setup, info, slot+1,
                                info->v1[vert_attr][i], i);
         } else {
            for (i = 0; i < NUM_CHANNELS; i++)
               if (usage_mask & (1 << i))
                  constant_coef(setup, info, slot+1,
                                info->v2[vert_attr][i], i);
         }
         break;

      case LP_INTERP_LINEAR:
         for (i = 0; i < NUM_CHANNELS; i++)
            if (usage_mask & (1 << i))
               linear_coef(setup, info, slot+1, vert_attr, i);
         break;

      case LP_INTERP_PERSPECTIVE:
         for (i = 0; i < NUM_CHANNELS; i++)
            if (usage_mask & (1 << i))
               perspective_coef(setup, info, slot+1, vert_attr, i);
         fragcoord_usage_mask |= TGSI_WRITEMASK_W;
         break;

      case LP_INTERP_POSITION:
         /*
          * The generated pixel interpolators will pick up the coeffs from
          * slot 0, so all need to ensure that the usage mask is covers all
          * usages.
          */
         fragcoord_usage_mask |= usage_mask;
         break;

      case LP_INTERP_FACING:
         for (i = 0; i < NUM_CHANNELS; i++)
            if (usage_mask & (1 << i))
               constant_coef(setup, info, slot+1,
                             info->frontfacing ? 1.0f : -1.0f, i);
         break;

      default:
         assert(0);
      }
   }

   /* The internal position input is in slot zero:
    */
   setup_fragcoord_coef(setup, info, 0, fragcoord_usage_mask);
}



static inline int
subpixel_snap(float a)
{
   return util_iround(FIXED_ONE * a);
}


static inline float
subpixel_position(float a)
{
   return subpixel_snap(a) * (1.0f / FIXED_ONE);
}


/**
 * Print line vertex attribs (for debug).
 */
static void
print_line(struct lp_setup_context *setup,
           const float (*v1)[4],
           const float (*v2)[4])
{
   const struct lp_setup_variant_key *key = &setup->setup.variant->key;

   debug_printf("llvmpipe line\n");
   for (unsigned i = 0; i < 1 + key->num_inputs; i++) {
      debug_printf("  v1[%d]:  %f %f %f %f\n", i,
                   v1[i][0], v1[i][1], v1[i][2], v1[i][3]);
   }
   for (unsigned i = 0; i < 1 + key->num_inputs; i++) {
      debug_printf("  v2[%d]:  %f %f %f %f\n", i,
                   v2[i][0], v2[i][1], v2[i][2], v2[i][3]);
   }
}


static inline bool
sign(float x)
{
   return x >= 0;
}


/* Used on positive floats only:
 */
static inline float
fracf(float f)
{
   return f - floorf(f);
}


/* The diamond around a pixel centre holds its two lower edges and the corner
 * between them, and the right corner for a line closer to vertical.
 */
static bool
in_diamond(int x, int y, bool y_major)
{
   const int half = FIXED_ONE / 2;

   return (y_major && x == half && y == 0) ||
          (x + y <= half && y - x <= half && x - y < half && -x - y < half);
}


static int
ceil_div(int64_t a, int64_t b)
{
   assert(b > 0);
   return (int)(a > 0 ? (a + b - 1) / b : a / b);
}


/**
 * The pixels of an aliased line one pixel wide: those whose diamond it leaves.
 * Every step along the major axis lights one pixel, the line passes its centre
 * within half a pixel.
 *
 * \param start, end  in fixed point, relative to the centre of pixel 0,0, as
 *                    major and minor coordinate
 * \param first, last the range of pixels along the major axis, and their
 *                    position on the minor axis
 */
static bool
aliased_line_span(const int start[2], const int end[2], bool y_major,
                  int first[2], int last[2])
{
   const int half = FIXED_ONE / 2;
   const int dmajor = end[0] - start[0], dminor = end[1] - start[1];
   const int64_t length = abs(dmajor);
   const int lowest = ceil_div((int64_t)MIN2(start[0], end[0]) - half, FIXED_ONE);
   const int highest = -ceil_div(-((int64_t)MAX2(start[0], end[0]) + half), FIXED_ONE);
   bool any = false;

   assert(length && length >= abs(dminor));
   for (int major = lowest; major <= highest; major++) {
      const int s = start[0] - major * FIXED_ONE, e = end[0] - major * FIXED_ONE;
      const int64_t crossing = start[1] * length +
                               (int64_t)-s * (dmajor > 0 ? dminor : -dminor);
      const int minor = ceil_div(crossing - half * length, FIXED_ONE * length);
      const int s_minor = start[1] - minor * FIXED_ONE;
      const int e_minor = end[1] - minor * FIXED_ONE;
      const bool in_start = y_major ? in_diamond(s_minor, s, true) : in_diamond(s, s_minor, false);
      const bool in_end = y_major ? in_diamond(e_minor, e, true) : in_diamond(e, e_minor, false);

      if (!in_end && (in_start || (s < 0) != (e < 0))) {
         if (!any) {
            first[0] = major;
            first[1] = minor;
         }
         last[0] = major;
         last[1] = minor;
         any = true;
         /* Only the ends of the line need the test */
         if (major < highest - 2 && major > lowest + 1)
            major = highest - 3;
      }
   }
   return any;
}


static bool
try_setup_line(struct lp_setup_context *setup,
               const float (*v1)[4],
               const float (*v2)[4])
{
   struct llvmpipe_context *lp_context = (struct llvmpipe_context *)setup->pipe;
   struct lp_scene *scene = setup->scene;
   const struct lp_setup_variant_key *key = &setup->setup.variant->key;
   float width = MAX2(1.0, setup->line_width);

   if (lp_context->active_statistics_queries) {
      lp_context->pipeline_statistics.c_primitives++;
   }

   if (0)
      print_line(setup, v1, v2);

   if (lp_setup_zero_sample_mask(setup)) {
      if (0) debug_printf("zero sample mask\n");
      LP_COUNT(nr_culled_tris);
      return true;
   }

   const float (*pv)[4];
   if (setup->flatshade_first) {
      pv = v1;
   } else {
      pv = v2;
   }

   unsigned viewport_index = 0;
   if (setup->viewport_index_slot > 0) {
      unsigned *udata = (unsigned*)pv[setup->viewport_index_slot];
      viewport_index = lp_clamp_viewport_idx(*udata);
   }

   unsigned layer = 0;
   if (setup->layer_slot > 0) {
      layer = *(unsigned*)pv[setup->layer_slot];
      layer = MIN2(layer, scene->fb_max_layer);
   }

   const float x1 = subpixel_position(v1[0][0]);
   const float y1 = subpixel_position(v1[0][1]);
   const float dx = x1 - subpixel_position(v2[0][0]);
   const float dy = y1 - subpixel_position(v2[0][1]);
   const float area = dx * dx + dy * dy;
   if (area == 0) {
      LP_COUNT(nr_culled_tris);
      return true;
   }

   struct lp_line_info info;
   info.oneoverarea = 1.0f / area;
   info.x1 = x1;
   info.y1 = y1;
   info.dx = dx;
   info.dy = dy;
   info.v1 = v1;
   info.v2 = v2;

   const float pixel_offset = setup->raster_offset;

   int x[4], y[4];
   const bool aliased = !setup->rectangular_lines && !setup->sample_coverage &&
                        util_iround(width) == 1;
   int first[2], last[2];
   bool y_major = false;

   if (aliased) {
      /* GL counts rows from the bottom, which turns the diamond over */
      const int flip = setup->bottom_edge_rule ? -1 : 1;
      const int sx = subpixel_snap(v1[0][0] - pixel_offset);
      const int sy = subpixel_snap(v1[0][1] - pixel_offset);
      const int ex = subpixel_snap(v2[0][0] - pixel_offset);
      const int ey = subpixel_snap(v2[0][1] - pixel_offset);

      y_major = abs(ey - sy) > abs(ex - sx);
      const int start[2] = { y_major ? sy * flip : sx, y_major ? sx : sy * flip };
      const int end[2] = { y_major ? ey * flip : ex, y_major ? ex : ey * flip };

      if (start[0] == end[0] || !aliased_line_span(start, end, y_major, first, last)) {
         LP_COUNT(nr_culled_tris);
         return true;
      }
      if (flip < 0) {
         if (y_major) {
            const int top = -last[0], top_x = last[1];
            last[0] = -first[0];
            last[1] = first[1];
            first[0] = top;
            first[1] = top_x;
         } else {
            first[1] = -first[1];
            last[1] = -last[1];
         }
      }

      if (y_major) {
         const float dxdy = dx / dy;
         const bool down = ey > sy;

         info.dx = 0.0f;
         info.dy *= 1.0f + dxdy * dxdy;
         x[0] = (down ? sx : ex) - FIXED_ONE / 2;
         x[1] = (down ? ex : sx) - FIXED_ONE / 2;
         x[2] = (down ? ex : sx) + FIXED_ONE / 2;
         x[3] = (down ? sx : ex) + FIXED_ONE / 2;
         y[0] = y[3] = down ? sy : ey;
         y[1] = y[2] = down ? ey : sy;
         if (!down)
            SWAP(v1, v2);
      } else {
         const float dydx = dy / dx;
         const bool right = ex > sx;

         info.dx *= 1.0f + dydx * dydx;
         info.dy = 0.0f;
         x[0] = x[3] = right ? ex : sx;
         x[1] = x[2] = right ? sx : ex;
         y[0] = (right ? ey : sy) - FIXED_ONE / 2;
         y[1] = (right ? sy : ey) - FIXED_ONE / 2;
         y[2] = (right ? sy : ey) + FIXED_ONE / 2;
         y[3] = (right ? ey : sy) + FIXED_ONE / 2;
         if (right)
            SWAP(v1, v2);
      }
   } else if (setup->rectangular_lines) {
      float scale = (setup->line_width * 0.5f) / sqrtf(area);
      int tx = subpixel_snap(-dy * scale);
      int ty = subpixel_snap(+dx * scale);

      x[0] = subpixel_snap(v1[0][0] - pixel_offset) - tx;
      x[1] = subpixel_snap(v2[0][0] - pixel_offset) - tx;
      x[2] = subpixel_snap(v2[0][0] - pixel_offset) + tx;
      x[3] = subpixel_snap(v1[0][0] - pixel_offset) + tx;

      y[0] = subpixel_snap(v1[0][1] - pixel_offset) - ty;
      y[1] = subpixel_snap(v2[0][1] - pixel_offset) - ty;
      y[2] = subpixel_snap(v2[0][1] - pixel_offset) + ty;
      y[3] = subpixel_snap(v1[0][1] - pixel_offset) + ty;
   } else {
      float x_offset = 0, y_offset=0;
      float x_offset_end = 0, y_offset_end = 0;

      /* FIXME: not taking into account setup->pixel_offset here is wrong. */
      float x1diff = v1[0][0] - floorf(v1[0][0]) - 0.5f;
      float y1diff = v1[0][1] - floorf(v1[0][1]) - 0.5f;
      float x2diff = v2[0][0] - floorf(v2[0][0]) - 0.5f;
      float y2diff = v2[0][1] - floorf(v2[0][1]) - 0.5f;

      /* linewidth should be interpreted as integer */
      int fixed_width = util_iround(width) * FIXED_ONE;

      bool draw_start;
      bool draw_end;

      if (fabsf(dx) >= fabsf(dy)) {
         const float dydx = dy / dx;

         /* X-MAJOR LINE */

         if (y2diff == -0.5f && dy < 0.0f) {
            y2diff = 0.5f;
         }

         /*
          * Diamond exit rule test for starting point
          */
         if (fabsf(x1diff) + fabsf(y1diff) < 0.5f) {
            draw_start = true;
         } else if (sign(x1diff) == sign(-dx)) {
            draw_start = false;
         } else if (sign(-y1diff) != sign(dy)) {
            draw_start = true;
         } else {
            /* do intersection test */
            float yintersect = fracf(v1[0][1]) + x1diff * dydx;
            draw_start = (yintersect < 1.0f && yintersect > 0.0f);
         }

         /*
          * Diamond exit rule test for ending point
          */
         if (fabsf(x2diff) + fabsf(y2diff) < 0.5f) {
            draw_end = false;
         } else if (sign(x2diff) != sign(-dx)) {
            draw_end = false;
         } else if (sign(-y2diff) == sign(dy)) {
            draw_end = true;
         } else {
            /* do intersection test */
            float yintersect = fracf(v2[0][1]) + x2diff * dydx;
            draw_end = (yintersect < 1.0f && yintersect > 0.0f);
         }

         /* Are we already drawing start/end? */
         bool will_draw_start;
         bool will_draw_end;

         /* interpolate using the preferred wide-lines formula */
         info.dx *= 1.0f + dydx * dydx;
         info.dy = 0.0f;

         if (dx < 0.0f) {
            /* if v2 is to the right of v1, swap pointers */
            SWAP(v1, v2);

            /* Otherwise shift planes appropriately */
            /* left edge */
            will_draw_start = x1diff <= 0.f;
            if (will_draw_start != draw_start) {
               x_offset_end = -x1diff - 0.5f;
               y_offset_end = x_offset_end * dydx;

            }
            /* right edge */
            will_draw_end = x2diff > 0.f;
            if (will_draw_end != draw_end) {
               x_offset = -x2diff - 0.5f;
               y_offset = x_offset * dydx;
            }
         } else {
            /* Otherwise shift planes appropriately */
            /* right edge */
            will_draw_start = x1diff > 0.f;
            if (will_draw_start != draw_start) {
               x_offset = -x1diff + 0.5f;
               y_offset = x_offset * dydx;
            }
            /* left edge */
            will_draw_end = x2diff <= 0.f;
            if (will_draw_end != draw_end) {
               x_offset_end = -x2diff + 0.5f;
               y_offset_end = x_offset_end * dydx;
            }
         }

         /* x/y positions in fixed point */
         x[0] = subpixel_snap(v1[0][0] + x_offset     - pixel_offset);
         x[1] = subpixel_snap(v2[0][0] + x_offset_end - pixel_offset);
         x[2] = subpixel_snap(v2[0][0] + x_offset_end - pixel_offset);
         x[3] = subpixel_snap(v1[0][0] + x_offset     - pixel_offset);

         y[0] = subpixel_snap(v1[0][1] + y_offset     - pixel_offset) - fixed_width/2;
         y[1] = subpixel_snap(v2[0][1] + y_offset_end - pixel_offset) - fixed_width/2;
         y[2] = subpixel_snap(v2[0][1] + y_offset_end - pixel_offset) + fixed_width/2;
         y[3] = subpixel_snap(v1[0][1] + y_offset     - pixel_offset) + fixed_width/2;
      } else {
         const float dxdy = dx / dy;

         /* Y-MAJOR LINE */

         if (x2diff == -0.5f && dx < 0.0f) {
            x2diff = 0.5f;
         }

         /*
          * Diamond exit rule test for starting point
          */
         if (fabsf(x1diff) + fabsf(y1diff) < 0.5f) {
            draw_start = true;
         } else if (sign(-y1diff) == sign(dy)) {
            draw_start = false;
         } else if (sign(x1diff) != sign(-dx)) {
            draw_start = true;
         } else {
            /* do intersection test */
            float xintersect = fracf(v1[0][0]) + y1diff * dxdy;
            draw_start = (xintersect < 1.0f && xintersect > 0.0f);
         }

         /*
          * Diamond exit rule test for ending point
          */
         if (fabsf(x2diff) + fabsf(y2diff) < 0.5f) {
            draw_end = false;
         } else if (sign(-y2diff) != sign(dy)) {
            draw_end = false;
         } else if (sign(x2diff) == sign(-dx)) {
            draw_end = true;
         } else {
            /* do intersection test */
            float xintersect = fracf(v2[0][0]) + y2diff * dxdy;
            draw_end = (xintersect < 1.0f && xintersect >= 0.0f);
         }

         /*
          * Are we already drawing start/end?
          * FIXME: this needs to be done with fixed point arithmetic (otherwise
          * the comparisons against zero are not mirroring what actually happens
          * when rasterizing using the plane equations).
          */

         bool will_draw_start;
         bool will_draw_end;

         /* interpolate using the preferred wide-lines formula */
         info.dx = 0.0f;
         info.dy *= 1.0f + dxdy * dxdy;

         if (dy > 0.0f) {
            /* if v2 is on top of v1, swap pointers */
            SWAP(v1, v2);

            if (setup->bottom_edge_rule) {
               will_draw_start = y1diff >= 0.f;
               will_draw_end = y2diff < 0.f;
            } else {
               will_draw_start = y1diff > 0.f;
               will_draw_end = y2diff <= 0.f;
            }

            /* Otherwise shift planes appropriately */
            /* bottom edge */
            if (will_draw_start != draw_start) {
               y_offset_end = -y1diff + 0.5f;
               x_offset_end = y_offset_end * dxdy;
            }
            /* top edge */
            if (will_draw_end != draw_end) {
               y_offset = -y2diff + 0.5f;
               x_offset = y_offset * dxdy;
            }
         } else {
            if (setup->bottom_edge_rule) {
               will_draw_start = y1diff < 0.f;
               will_draw_end = y2diff >= 0.f;
            } else {
               will_draw_start = y1diff <= 0.f;
               will_draw_end = y2diff > 0.f;
            }

            /* Otherwise shift planes appropriately */
            /* top edge */
            if (will_draw_start != draw_start) {
               y_offset = -y1diff - 0.5f;
               x_offset = y_offset * dxdy;
            }
            /* bottom edge */
            if (will_draw_end != draw_end) {
               y_offset_end = -y2diff - 0.5f;
               x_offset_end = y_offset_end * dxdy;
            }
         }

         /* x/y positions in fixed point */
         x[0] = subpixel_snap(v1[0][0] + x_offset     - pixel_offset) - fixed_width/2;
         x[1] = subpixel_snap(v2[0][0] + x_offset_end - pixel_offset) - fixed_width/2;
         x[2] = subpixel_snap(v2[0][0] + x_offset_end - pixel_offset) + fixed_width/2;
         x[3] = subpixel_snap(v1[0][0] + x_offset     - pixel_offset) + fixed_width/2;

         y[0] = subpixel_snap(v1[0][1] + y_offset     - pixel_offset);
         y[1] = subpixel_snap(v2[0][1] + y_offset_end - pixel_offset);
         y[2] = subpixel_snap(v2[0][1] + y_offset_end - pixel_offset);
         y[3] = subpixel_snap(v1[0][1] + y_offset     - pixel_offset);
      }
   }

   /* Bounding rectangle (in pixels) */
   struct u_rect bbox, bboxpos;
   if (aliased) {
      const int minor0 = MIN2(first[1], last[1]), minor1 = MAX2(first[1], last[1]);

      bbox.x0 = y_major ? minor0 : first[0];
      bbox.x1 = y_major ? minor1 : last[0];
      bbox.y0 = y_major ? first[0] : minor0;
      bbox.y1 = y_major ? last[0] : minor1;
   } else {
      /* Yes this is necessary to accurately calculate bounding boxes
       * with the two fill-conventions we support.  GL (normally) ends
       * up needing a bottom-left fill convention, which requires
       * slightly different rounding.
       */
      int adj = (setup->bottom_edge_rule != 0) ? 1 : 0;

      bbox.x0 = (MIN4(x[0], x[1], x[2], x[3]) + (FIXED_ONE-1)) >> FIXED_ORDER;
      bbox.x1 = (MAX4(x[0], x[1], x[2], x[3]) + (FIXED_ONE-1)) >> FIXED_ORDER;
      bbox.y0 = (MIN4(y[0], y[1], y[2], y[3]) + (FIXED_ONE-1) + adj) >> FIXED_ORDER;
      bbox.y1 = (MAX4(y[0], y[1], y[2], y[3]) + (FIXED_ONE-1) + adj) >> FIXED_ORDER;

      /* Inclusive coordinates:
       */
      bbox.x1--;
      bbox.y1--;
   }

   if (!u_rect_test_intersection(&setup->draw_regions[viewport_index], &bbox)) {
      if (0) debug_printf("no intersection\n");
      LP_COUNT(nr_culled_tris);
      return true;
   }

   int max_szorig = ((bbox.x1 - (bbox.x0 & ~3)) |
                     (bbox.y1 - (bbox.y0 & ~3)));
   bboxpos = bbox;

   /* Can safely discard negative regions:
    */
   bboxpos.x0 = MAX2(bboxpos.x0, 0);
   bboxpos.y0 = MAX2(bboxpos.y0, 0);

   int nr_planes = 4;
   /*
    * Determine how many scissor planes we need, that is drop scissor
    * edges if the bounding box of the tri is fully inside that edge.
    */
   const struct u_rect *scissor = &setup->draw_regions[viewport_index];

   bool s_planes[4];
   scissor_planes_needed(s_planes, &bboxpos, scissor);
   nr_planes += s_planes[0] + s_planes[1] + s_planes[2] + s_planes[3];

   struct lp_rast_triangle *line = lp_setup_alloc_triangle(scene,
                                                           key->num_inputs,
                                                           nr_planes);
   if (!line)
      return false;

#if MESA_DEBUG
   line->v[0][0] = v1[0][0];
   line->v[1][0] = v2[0][0];
   line->v[0][1] = v1[0][1];
   line->v[1][1] = v2[0][1];
#endif

   LP_COUNT(nr_tris);

   /* calculate the deltas */
   struct lp_rast_plane *plane = GET_PLANES(line);
   plane[0].dcdy = x[0] - x[1];
   plane[1].dcdy = x[1] - x[2];
   plane[2].dcdy = x[2] - x[3];
   plane[3].dcdy = x[3] - x[0];

   plane[0].dcdx = y[0] - y[1];
   plane[1].dcdx = y[1] - y[2];
   plane[2].dcdx = y[2] - y[3];
   plane[3].dcdx = y[3] - y[0];

   int cap[2][2] = { { x[1], y[1] }, { x[3], y[3] } };
   if (aliased) {
      /* The long edges keep the direction of the line; the short ones pass
       * halfway between the last pixel and the next. */
      const unsigned axis = y_major ? 1 : 0;

      cap[0][axis] = (y_major ? last[0] : first[0]) * FIXED_ONE + (y_major ? 1 : -1) * FIXED_ONE / 2;
      cap[1][axis] = (y_major ? first[0] : last[0]) * FIXED_ONE - (y_major ? 1 : -1) * FIXED_ONE / 2;
   }

   if (draw_will_inject_frontface(lp_context->draw) &&
       setup->face_slot > 0) {
      line->inputs.frontfacing = v1[setup->face_slot][0];
   } else {
      line->inputs.frontfacing = true;
   }

   /* Setup parameter interpolants:
    */
   info.a0 = GET_A0(&line->inputs);
   info.dadx = GET_DADX(&line->inputs);
   info.dady = GET_DADY(&line->inputs);
   info.frontfacing = line->inputs.frontfacing;
   setup_line_coefficients(setup, &info);

   line->inputs.disable = false;
   line->inputs.layer = layer;
   line->inputs.viewport_index = viewport_index;
   line->inputs.view_index = setup->view_index;

   /*
    * XXX: this code is mostly identical to the one in lp_setup_tri, except it
    * uses 4 planes instead of 3. Could share the code (including the sse
    * assembly, in fact we'd get the 4th plane for free).  The only difference
    * apart from storing the 4th plane would be some different shuffle for
    * calculating dcdx/dcdy.
    */
   for (unsigned i = 0; i < 4; i++) {
      /* half-edge constants, will be iterated over the whole render
       * target.
       */
      const int px = i & 1 ? cap[i / 2][0] : x[i];
      const int py = i & 1 ? cap[i / 2][1] : y[i];
      plane[i].c = IMUL64(plane[i].dcdx, px) - IMUL64(plane[i].dcdy, py);

      if (aliased) {
         /* a centre on the lower edge of the diamond above belongs to it */
         if (i == (y_major || !setup->bottom_edge_rule ? 0 : 2))
            plane[i].c++;
      /* correct for top-left vs. bottom-left fill convention.
       */
      } else if (plane[i].dcdx < 0) {
         /* both fill conventions want this - adjust for left edges */
         plane[i].c++;
      } else if (plane[i].dcdx == 0) {
         if (setup->bottom_edge_rule == 0) {
            /* correct for top-left fill convention:
             */
            if (plane[i].dcdy > 0) plane[i].c++;
         } else {
            /* correct for bottom-left fill convention:
             */
            if (plane[i].dcdy < 0) plane[i].c++;
         }
      }

      /* find trivial reject offsets for each edge for a single-pixel
       * sized block.  These will be scaled up at each recursive level to
       * match the active blocksize.  Scaling in this way works best if
       * the blocks are square.
       */
      plane[i].eo = 0;
      if (plane[i].dcdx < 0) plane[i].eo -= plane[i].dcdx;
      if (plane[i].dcdy > 0) plane[i].eo += plane[i].dcdy;
   }

   if (nr_planes > 4) {
      lp_setup_add_scissor_planes(scissor, &plane[4], s_planes);
   }

   return lp_setup_bin_triangle(setup, line, max_szorig, false,
                                &bboxpos, nr_planes, viewport_index);
}


static void
lp_setup_line_discard(struct lp_setup_context *setup,
                      const float (*v0)[4],
                      const float (*v1)[4])
{
}


static void
lp_setup_line(struct lp_setup_context *setup,
              const float (*v0)[4],
              const float (*v1)[4])
{
   if (!try_setup_line(setup, v0, v1)) {
      if (!lp_setup_flush_and_restart(setup))
         return;

      if (!try_setup_line(setup, v0, v1))
         return;
   }
}


void
lp_setup_choose_line(struct lp_setup_context *setup)
{
   if (setup->rasterizer_discard) {
      setup->line = lp_setup_line_discard;
   } else {
      setup->line = lp_setup_line;
   }
}
