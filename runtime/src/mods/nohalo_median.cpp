// The port's smoothed minimap pictures: a NoHalo upscale followed by a median filter, the recipe the owner found in
// GIMP (docs/pixel-art-upscaling.md). The Nohalo subdivision below is a port of N. Robidoux's/GEGL's nohalo sampler
// (LGPL-3.0-or-later, gegl/buffer/gegl-sampler-nohalo.c): this port uses Nohalo level 1 (subdivision + bilinear);
// GIMP's NoHalo adds the LBB finishing scheme, which differs by ~1.4/255 RMS here (the median hides it). The median
// follows GEGL's median-blur (circle, percentile and alpha percentile, alpha-weighted per-channel histograms).
#include "nohalo_median.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace game_layouts {
namespace {
// Nohalo subdivision (N. Robidoux, GEGL; LGPL-3.0-or-later): the 16 half-density values (4x4 stencil) around
// an anchor pixel from the 5x5-minus-corners neighbourhood. Ported from the GEGL sampler
// (gegl/buffer/gegl-sampler-nohalo.c); see THIRD_PARTY.md.

#define NOHALO_MINMOD(_a_,_b_,_a_times_a_,_a_times_b_) \
  ( (_a_times_b_) >= (float) 0. ? ( (_a_times_a_) <= (_a_times_b_) ? (_a_) : (_b_) ) : (float) 0. )
#define NOHALO_MIN(_x_,_y_) ( (_x_) <= (_y_) ? (_x_) : (_y_) )
#define NOHALO_MAX(_x_,_y_) ( (_x_) >= (_y_) ? (_x_) : (_y_) )
#define NOHALO_ABS(_x_)  ( (_x_) >= (float) 0. ? (_x_) : -(_x_) )
#define NOHALO_SIGN(_x_) ( (_x_) >= (float) 0. ? (float) 1. : (float) -1. )

static void
nohalo_subdivision (const float           uno_two,
                    const float           uno_thr,
                    const float           uno_fou,
                    const float           dos_one,
                    const float           dos_two,
                    const float           dos_thr,
                    const float           dos_fou,
                    const float           dos_fiv,
                    const float           tre_one,
                    const float           tre_two,
                    const float           tre_thr,
                    const float           tre_fou,
                    const float           tre_fiv,
                    const float           qua_one,
                    const float           qua_two,
                    const float           qua_thr,
                    const float           qua_fou,
                    const float           qua_fiv,
                    const float           cin_two,
                    const float           cin_thr,
                    const float           cin_fou,
                          float* __restrict uno_one_1,
                          float* __restrict uno_two_1,
                          float* __restrict uno_thr_1,
                          float* __restrict uno_fou_1,
                          float* __restrict dos_one_1,
                          float* __restrict dos_two_1,
                          float* __restrict dos_thr_1,
                          float* __restrict dos_fou_1,
                          float* __restrict tre_one_1,
                          float* __restrict tre_two_1,
                          float* __restrict tre_thr_1,
                          float* __restrict tre_fou_1,
                          float* __restrict qua_one_1,
                          float* __restrict qua_two_1,
                          float* __restrict qua_thr_1,
                          float* __restrict qua_fou_1)
{
  /*
   * nohalo_subdivision calculates the missing twelve float density
   * pixel values, and also returns the "already known" four, so that
   * the sixteen values which make up the stencil of LBB are
   * available.
   */
  /*
   * THE STENCIL OF INPUT VALUES:
   *
   * Pointer arithmetic is used to implicitly reflect the input
   * stencil about tre_thr---assumed closer to the sampling location
   * than other pixels (ties are OK)---in such a way that after
   * reflection the sampling point is to the bottom right of tre_thr.
   *
   * The following code and picture assumes that the stencil reflexion
   * has already been performed.
   *
   *               (ix-1,iy-2)  (ix,iy-2)    (ix+1,iy-2)
   *               =uno_two     = uno_thr    = uno_fou
   *
   *
   *
   *  (ix-2,iy-1)  (ix-1,iy-1)  (ix,iy-1)    (ix+1,iy-1)  (ix+2,iy-1)
   *  = dos_one    = dos_two    = dos_thr    = dos_fou    = dos_fiv
   *
   *
   *
   *  (ix-2,iy)    (ix-1,iy)    (ix,iy)      (ix+1,iy)    (ix+2,iy)
   *  = tre_one    = tre_two    = tre_thr    = tre_fou    = tre_fiv
   *                                    X
   *
   *
   *  (ix-2,iy+1)  (ix-1,iy+1)  (ix,iy+1)    (ix+1,iy+1)  (ix+2,iy+1)
   *  = qua_one    = qua_two    = qua_thr    = qua_fou    = qua_fiv
   *
   *
   *
   *               (ix-1,iy+2)  (ix,iy+2)    (ix+1,iy+2)
   *               = cin_two    = cin_thr    = cin_fou
   *
   *
   * The above input pixel values are the ones needed in order to make
   * available the following values, needed by LBB:
   *
   *  uno_one_1 =      uno_two_1 =  uno_thr_1 =      uno_fou_1 =
   *  (ix-1/2,iy-1/2)  (ix,iy-1/2)  (ix+1/2,iy-1/2)  (ix+1,iy-1/2)
   *
   *
   *
   *
   *  dos_one_1 =      dos_two_1 =  dos_thr_1 =      dos_fou_1 =
   *  (ix-1/2,iy)      (ix,iy)      (ix+1/2,iy)      (ix+1,iy)
   *
   *                             X
   *
   *
   *  tre_one_1 =      tre_two_1 =  tre_thr_1 =      tre_fou_1 =
   *  (ix-1/2,iy+1/2)  (ix,iy+1/2)  (ix+1/2,iy+1/2)  (ix+1,iy+1/2)
   *
   *
   *
   *
   *  qua_one_1 =      qua_two_1 =  qua_thr_1 =      qua_fou_1 =
   *  (ix-1/2,iy+1)    (ix,iy+1)    (ix+1/2,iy+1)    (ix+1,iy+1)
   *
   */

  /*
   * Computation of the nonlinear slopes: If two consecutive pixel
   * value differences have the same sign, the smallest one (in
   * absolute value) is taken to be the corresponding slope; if the
   * two consecutive pixel value differences don't have the same sign,
   * the corresponding slope is set to 0.
   *
   * In other words: Apply minmod to consecutive differences.
   */
  /*
   * Two vertical simple differences:
   */
  const float d_unodos_two = dos_two - uno_two;
  const float d_dostre_two = tre_two - dos_two;
  const float d_trequa_two = qua_two - tre_two;
  const float d_quacin_two = cin_two - qua_two;
  /*
   * Thr(ee) vertical differences:
   */
  const float d_unodos_thr = dos_thr - uno_thr;
  const float d_dostre_thr = tre_thr - dos_thr;
  const float d_trequa_thr = qua_thr - tre_thr;
  const float d_quacin_thr = cin_thr - qua_thr;
  /*
   * Fou(r) vertical differences:
   */
  const float d_unodos_fou = dos_fou - uno_fou;
  const float d_dostre_fou = tre_fou - dos_fou;
  const float d_trequa_fou = qua_fou - tre_fou;
  const float d_quacin_fou = cin_fou - qua_fou;
  /*
   * Dos horizontal differences:
   */
  const float d_dos_onetwo = dos_two - dos_one;
  const float d_dos_twothr = dos_thr - dos_two;
  const float d_dos_thrfou = dos_fou - dos_thr;
  const float d_dos_foufiv = dos_fiv - dos_fou;
  /*
   * Tre(s) horizontal differences:
   */
  const float d_tre_onetwo = tre_two - tre_one;
  const float d_tre_twothr = tre_thr - tre_two;
  const float d_tre_thrfou = tre_fou - tre_thr;
  const float d_tre_foufiv = tre_fiv - tre_fou;
  /*
   * Qua(ttro) horizontal differences:
   */
  const float d_qua_onetwo = qua_two - qua_one;
  const float d_qua_twothr = qua_thr - qua_two;
  const float d_qua_thrfou = qua_fou - qua_thr;
  const float d_qua_foufiv = qua_fiv - qua_fou;

  /*
   * Recyclable vertical products and squares:
   */
  const float d_unodos_times_dostre_two = d_unodos_two * d_dostre_two;
  const float d_dostre_two_sq           = d_dostre_two * d_dostre_two;
  const float d_dostre_times_trequa_two = d_dostre_two * d_trequa_two;
  const float d_trequa_times_quacin_two = d_quacin_two * d_trequa_two;
  const float d_quacin_two_sq           = d_quacin_two * d_quacin_two;

  const float d_unodos_times_dostre_thr = d_unodos_thr * d_dostre_thr;
  const float d_dostre_thr_sq           = d_dostre_thr * d_dostre_thr;
  const float d_dostre_times_trequa_thr = d_trequa_thr * d_dostre_thr;
  const float d_trequa_times_quacin_thr = d_trequa_thr * d_quacin_thr;
  const float d_quacin_thr_sq           = d_quacin_thr * d_quacin_thr;

  const float d_unodos_times_dostre_fou = d_unodos_fou * d_dostre_fou;
  const float d_dostre_fou_sq           = d_dostre_fou * d_dostre_fou;
  const float d_dostre_times_trequa_fou = d_trequa_fou * d_dostre_fou;
  const float d_trequa_times_quacin_fou = d_trequa_fou * d_quacin_fou;
  const float d_quacin_fou_sq           = d_quacin_fou * d_quacin_fou;
  /*
   * Recyclable horizontal products and squares:
   */
  const float d_dos_onetwo_times_twothr = d_dos_onetwo * d_dos_twothr;
  const float d_dos_twothr_sq           = d_dos_twothr * d_dos_twothr;
  const float d_dos_twothr_times_thrfou = d_dos_twothr * d_dos_thrfou;
  const float d_dos_thrfou_times_foufiv = d_dos_thrfou * d_dos_foufiv;
  const float d_dos_foufiv_sq           = d_dos_foufiv * d_dos_foufiv;

  const float d_tre_onetwo_times_twothr = d_tre_onetwo * d_tre_twothr;
  const float d_tre_twothr_sq           = d_tre_twothr * d_tre_twothr;
  const float d_tre_twothr_times_thrfou = d_tre_thrfou * d_tre_twothr;
  const float d_tre_thrfou_times_foufiv = d_tre_thrfou * d_tre_foufiv;
  const float d_tre_foufiv_sq           = d_tre_foufiv * d_tre_foufiv;

  const float d_qua_onetwo_times_twothr = d_qua_onetwo * d_qua_twothr;
  const float d_qua_twothr_sq           = d_qua_twothr * d_qua_twothr;
  const float d_qua_twothr_times_thrfou = d_qua_thrfou * d_qua_twothr;
  const float d_qua_thrfou_times_foufiv = d_qua_thrfou * d_qua_foufiv;
  const float d_qua_foufiv_sq           = d_qua_foufiv * d_qua_foufiv;

  /*
   * Minmod slopes and first level pixel values:
   */
  const float dos_thr_y = NOHALO_MINMOD( d_dostre_thr, d_unodos_thr,
                                          d_dostre_thr_sq,
                                          d_unodos_times_dostre_thr );
  const float tre_thr_y = NOHALO_MINMOD( d_dostre_thr, d_trequa_thr,
                                          d_dostre_thr_sq,
                                          d_dostre_times_trequa_thr );

  const float newval_uno_two =
    (float) 0.5
    *
    ( dos_thr + tre_thr + (float) 0.5 * ( dos_thr_y - tre_thr_y ) );

  const float qua_thr_y = NOHALO_MINMOD( d_quacin_thr, d_trequa_thr,
                                          d_quacin_thr_sq,
                                          d_trequa_times_quacin_thr );

  const float newval_tre_two =
    (float) 0.5
    *
    ( tre_thr + qua_thr + (float) 0.5 * ( tre_thr_y - qua_thr_y ) );

  const float tre_fou_y = NOHALO_MINMOD( d_dostre_fou, d_trequa_fou,
                                          d_dostre_fou_sq,
                                          d_dostre_times_trequa_fou );
  const float qua_fou_y = NOHALO_MINMOD( d_quacin_fou, d_trequa_fou,
                                          d_quacin_fou_sq,
                                          d_trequa_times_quacin_fou );

  const float newval_tre_fou =
    (float) 0.5
    *
    ( tre_fou + qua_fou + (float) 0.5 * ( tre_fou_y - qua_fou_y ) );

  const float dos_fou_y = NOHALO_MINMOD( d_dostre_fou, d_unodos_fou,
                                          d_dostre_fou_sq,
                                          d_unodos_times_dostre_fou );

  const float newval_uno_fou =
    (float) 0.5
    *
    ( dos_fou + tre_fou + (float) 0.5 * (dos_fou_y - tre_fou_y ) );

  const float tre_two_x = NOHALO_MINMOD( d_tre_twothr, d_tre_onetwo,
                                          d_tre_twothr_sq,
                                          d_tre_onetwo_times_twothr );
  const float tre_thr_x = NOHALO_MINMOD( d_tre_twothr, d_tre_thrfou,
                                          d_tre_twothr_sq,
                                          d_tre_twothr_times_thrfou );

  const float newval_dos_one =
    (float) 0.5
    *
    ( tre_two + tre_thr + (float) 0.5 * ( tre_two_x - tre_thr_x ) );

  const float tre_fou_x = NOHALO_MINMOD( d_tre_foufiv, d_tre_thrfou,
                                          d_tre_foufiv_sq,
                                          d_tre_thrfou_times_foufiv );

  const float tre_thr_x_minus_tre_fou_x =
    tre_thr_x - tre_fou_x;

  const float newval_dos_thr =
    (float) 0.5
    *
    ( tre_thr + tre_fou + (float) 0.5 * tre_thr_x_minus_tre_fou_x );

  const float qua_thr_x = NOHALO_MINMOD( d_qua_twothr, d_qua_thrfou,
                                          d_qua_twothr_sq,
                                          d_qua_twothr_times_thrfou );
  const float qua_fou_x = NOHALO_MINMOD( d_qua_foufiv, d_qua_thrfou,
                                          d_qua_foufiv_sq,
                                          d_qua_thrfou_times_foufiv );

  const float qua_thr_x_minus_qua_fou_x =
    qua_thr_x - qua_fou_x;

  const float newval_qua_thr =
    (float) 0.5
    *
    ( qua_thr + qua_fou + (float) 0.5 * qua_thr_x_minus_qua_fou_x );

  const float qua_two_x = NOHALO_MINMOD( d_qua_twothr, d_qua_onetwo,
                                          d_qua_twothr_sq,
                                          d_qua_onetwo_times_twothr );

  const float newval_qua_one =
    (float) 0.5
    *
    ( qua_two + qua_thr + (float) 0.5 * ( qua_two_x - qua_thr_x ) );

  const float newval_tre_thr =
    (float) 0.5
    *
    (
      newval_tre_two + newval_tre_fou
      +
      (float) 0.25 * ( tre_thr_x_minus_tre_fou_x + qua_thr_x_minus_qua_fou_x )
    );

  const float dos_thr_x = NOHALO_MINMOD( d_dos_twothr, d_dos_thrfou,
                                          d_dos_twothr_sq,
                                          d_dos_twothr_times_thrfou );
  const float dos_fou_x = NOHALO_MINMOD( d_dos_foufiv, d_dos_thrfou,
                                          d_dos_foufiv_sq,
                                          d_dos_thrfou_times_foufiv );

  const float newval_uno_thr =
    (float) 0.5
    *
    (
      newval_uno_two + newval_dos_thr
      +
      (float) 0.5
      *
      (
        dos_fou - tre_thr
        +
        (float) 0.5 * ( dos_fou_y - tre_fou_y + dos_thr_x - dos_fou_x )
      )
    );

  const float tre_two_y = NOHALO_MINMOD( d_dostre_two, d_trequa_two,
                                          d_dostre_two_sq,
                                          d_dostre_times_trequa_two );
  const float qua_two_y = NOHALO_MINMOD( d_quacin_two, d_trequa_two,
                                          d_quacin_two_sq,
                                          d_trequa_times_quacin_two );

  const float newval_tre_one =
    (float) 0.5
    *
    (
      newval_dos_one + newval_tre_two
      +
      (float) 0.5
      *
      (
        qua_two - tre_thr
        +
        (float) 0.5 * ( qua_two_x - qua_thr_x + tre_two_y - qua_two_y )
      )
    );


  const float dos_two_x = NOHALO_MINMOD( d_dos_twothr, d_dos_onetwo,
                                          d_dos_twothr_sq,
                                          d_dos_onetwo_times_twothr );
  const float dos_two_y = NOHALO_MINMOD( d_dostre_two, d_unodos_two,
                                          d_dostre_two_sq,
                                          d_unodos_times_dostre_two );

  const float newval_uno_one =
    (float) 0.25
    *
    (
      dos_two + dos_thr + tre_two + tre_thr
      +
      (float) 0.5
      *
      (
        dos_two_x - dos_thr_x + tre_two_x - tre_thr_x
        +
        dos_two_y + dos_thr_y - tre_two_y - tre_thr_y
      )
    );

  /*
   * Return the sixteen LBB stencil values:
   */
  *uno_one_1 = newval_uno_one;
  *uno_two_1 = newval_uno_two;
  *uno_thr_1 = newval_uno_thr;
  *uno_fou_1 = newval_uno_fou;
  *dos_one_1 = newval_dos_one;
  *dos_two_1 =        tre_thr;
  *dos_thr_1 = newval_dos_thr;
  *dos_fou_1 =        tre_fou;
  *tre_one_1 = newval_tre_one;
  *tre_two_1 = newval_tre_two;
  *tre_thr_1 = newval_tre_thr;
  *tre_fou_1 = newval_tre_fou;
  *qua_one_1 = newval_qua_one;
  *qua_two_1 =        qua_thr;
  *qua_thr_1 = newval_qua_thr;
  *qua_fou_1 =        qua_fou;
}



// ---- Nohalo level 1: a 2x double-density subdivision, then bilinear resampling ----
Image bilinear_to(const std::vector<float>& src, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh) {
    Image out;
    out.width = dw, out.height = dh, out.srgb = true;
    out.rgba.resize(size_t(dw) * dh * 4);
    for (uint32_t oy = 0; oy < dh; oy++)
        for (uint32_t ox = 0; ox < dw; ox++) {
            // the 2x image's texel k is the source position k/2 (its samples sit on the source's half grid), so the
            // target sample lands on (2*s) in its index space, not on the usual -0.5 of a plain image
            const float x = std::clamp((ox + 0.5f) * float(sw) / float(dw) - 1.0f, 0.0f, float(sw - 1));
            const float y = std::clamp((oy + 0.5f) * float(sh) / float(dh) - 1.0f, 0.0f, float(sh - 1));
            const uint32_t x0 = uint32_t(x), y0 = uint32_t(y);
            const uint32_t x1 = std::min(x0 + 1, sw - 1), y1 = std::min(y0 + 1, sh - 1);
            const float ax = x - float(x0), ay = y - float(y0);
            for (int c = 0; c < 4; c++) {
                const float top = src[(size_t(y0) * sw + x0) * 4 + c] +
                                  (src[(size_t(y0) * sw + x1) * 4 + c] - src[(size_t(y0) * sw + x0) * 4 + c]) * ax;
                const float bottom = src[(size_t(y1) * sw + x0) * 4 + c] +
                                     (src[(size_t(y1) * sw + x1) * 4 + c] - src[(size_t(y1) * sw + x0) * 4 + c]) * ax;
                const float v = top + (bottom - top) * ay;
                out.rgba[(size_t(oy) * dw + ox) * 4 + c] = uint8_t(std::lround(std::clamp(v, 0.0f, 255.0f)));
            }
        }
    return out;
}

Image nohalo_scale(const Image& in, uint32_t target) {
    const uint32_t w = in.width, h = in.height, longest = std::max(w, h);
    if (!w || !h || target < 2 || target <= longest) return in;
    const double scale = double(target) / double(longest);
    const uint32_t dw = std::max(1u, uint32_t(std::lround(w * scale)));
    const uint32_t dh = std::max(1u, uint32_t(std::lround(h * scale)));
    const uint32_t dw2 = w * 2, dh2 = h * 2;
    std::vector<float> two(size_t(dw2) * dh2 * 4);
    auto px = [&](int x, int y) {
        x = std::clamp(x, 0, int(w) - 1), y = std::clamp(y, 0, int(h) - 1);
        return &in.rgba[(size_t(y) * w + x) * 4];
    };
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            const uint8_t* p[21];
            p[0] = px(x - 1, y - 2), p[1] = px(x, y - 2), p[2] = px(x + 1, y - 2);
            p[3] = px(x - 2, y - 1), p[4] = px(x - 1, y - 1), p[5] = px(x, y - 1);
            p[6] = px(x + 1, y - 1), p[7] = px(x + 2, y - 1);
            p[8] = px(x - 2, y), p[9] = px(x - 1, y), p[10] = px(x, y);
            p[11] = px(x + 1, y), p[12] = px(x + 2, y);
            p[13] = px(x - 2, y + 1), p[14] = px(x - 1, y + 1), p[15] = px(x, y + 1);
            p[16] = px(x + 1, y + 1), p[17] = px(x + 2, y + 1);
            p[18] = px(x - 1, y + 2), p[19] = px(x, y + 2), p[20] = px(x + 1, y + 2);
            float v[4][4];  // the 2x2 cell to the bottom right of the anchor: anchor, +x, +y, +x+y
            for (int c = 0; c < 4; c++) {
                float o[16];
                nohalo_subdivision(p[0][c], p[1][c], p[2][c], p[3][c], p[4][c], p[5][c], p[6][c], p[7][c], p[8][c],
                                   p[9][c], p[10][c], p[11][c], p[12][c], p[13][c], p[14][c], p[15][c], p[16][c],
                                   p[17][c], p[18][c], p[19][c], p[20][c],
                                   &o[0], &o[1], &o[2], &o[3], &o[4], &o[5], &o[6], &o[7], &o[8], &o[9], &o[10],
                                   &o[11], &o[12], &o[13], &o[14], &o[15]);
                v[0][c] = o[5];   // dos_two_1 = (ix, iy), the anchor (the original pixel)
                v[1][c] = o[6];   // dos_thr_1 = (ix+1/2, iy)
                v[2][c] = o[9];   // tre_two_1 = (ix, iy+1/2)
                v[3][c] = o[10];  // tre_thr_1 = (ix+1/2, iy+1/2)
            }
            for (int j = 0; j < 2; j++)
                for (int i = 0; i < 2; i++)
                    for (int c = 0; c < 4; c++)
                        two[(size_t(2 * y + j) * dw2 + 2 * x + i) * 4 + c] = v[j * 2 + i][c];
        }
    return bilinear_to(two, dw2, dh2, dw, dh);
}

// ---- GEGL median-blur semantics: a circle, percentile and alpha percentile, alpha-weighted colour histograms ----
struct Window {
    int bins[4][256];
    int below[4], last[4];
    int colour_count, count;
    void clear() {
        std::memset(bins, 0, sizeof bins);
        std::memset(below, 0, sizeof below);
        std::memset(last, 0, sizeof last);
        colour_count = count = 0;
    }
    void add(int c, int bin, int weight) {
        bins[c][bin] += weight;
        if (bin <= last[c]) below[c] += weight;
    }
    void remove(int c, int bin, int weight) {
        bins[c][bin] -= weight;
        if (bin <= last[c]) below[c] -= weight;
    }
    void add_pixel(const uint8_t* p) {
        for (int c = 0; c < 3; c++) add(c, p[c], p[3]);
        add(3, p[3], 1);
        colour_count += p[3], count++;
    }
    void remove_pixel(const uint8_t* p) {
        for (int c = 0; c < 3; c++) remove(c, p[c], p[3]);
        remove(3, p[3], 1);
        colour_count -= p[3], count--;
    }
    int median(int c, int target) {
        if (target <= 0) return 0;
        while (below[c] < target) below[c] += bins[c][++last[c]];
        while (last[c] > 0 && below[c] - bins[c][last[c]] >= target) below[c] -= bins[c][last[c]--];
        return last[c];
    }
};

void median_blur(Image& im, int radius, double percentile, double alpha_percentile) {
    const int w = int(im.width), h = int(im.height);
    if (radius < 1 || w <= 0 || h <= 0) return;
    std::vector<int> outline(size_t(radius) + 1);
    for (int i = 0; i <= radius; i++) outline[size_t(i)] = int(std::sqrt((radius + 0.5) * (radius + 0.5) - i * i));
    const std::vector<uint8_t> src = im.rgba;  // the window reads the source, never the partly written result
    auto at = [&](int x, int y) { return &src[(size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)) * 4]; };
    Window win;
    for (int y = 0; y < h; y++) {
        win.clear();
        for (int dy = -radius; dy <= radius; dy++) {
            const int o = outline[size_t(std::abs(dy))];
            for (int dx = -o; dx <= o; dx++) win.add_pixel(at(dx, y + dy));
        }
        for (int x = 0; x < w; x++) {
            uint8_t* q = &im.rgba[(size_t(y) * w + x) * 4];
            const int colour_target = int(std::ceil(win.colour_count * percentile));
            const int alpha_target = int(std::ceil(win.count * alpha_percentile));
            for (int c = 0; c < 3; c++) q[c] = uint8_t(win.median(c, colour_target));
            q[3] = uint8_t(win.median(3, alpha_target));
            if (x + 1 < w)
                for (int dy = -radius; dy <= radius; dy++) {
                    const int o = outline[size_t(std::abs(dy))];
                    win.remove_pixel(at(x - o, y + dy));
                    win.add_pixel(at(x + 1 + o, y + dy));
                }
        }
    }
}
}  // namespace

Image nohalo_median(const Image& image, uint32_t target) {
    if (target <= std::max(image.width, image.height)) return image;  // already that large: no upscale, no blur
    Image out = nohalo_scale(image, target);
    median_blur(out, 6, 0.5, 0.5);  // GIMP's Median Blur at radius 6, percentile 50, alpha 50 (the owner's recipe)
    return out;
}

}  // namespace game_layouts
