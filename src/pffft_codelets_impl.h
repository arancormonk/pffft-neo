// SPDX-License-Identifier: GPL-2.0-or-later AND LicenseRef-PFFFT
/* Modifications: Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com> */
/* Copyright (c) 2013  Julien Pommier ( pommier@modartt.com )
   Copyright (c) 2020  Hayati Ayguen ( h_ayguen@web.de )
   Copyright (c) 2020  Dario Mambro ( dario.mambro@gmail.com )

   Based on original fortran 77 code from FFTPACKv4 from NETLIB
   (http://www.netlib.org/fftpack), authored by Dr Paul Swarztrauber
   of NCAR, in 1985.

   As confirmed by the NCAR fftpack software curators, the following
   FFTPACKv5 license applies to FFTPACKv4 sources. My changes are
   released under the same terms.

   FFTPACK license:

   http://www.cisl.ucar.edu/css/software/fftpack5/ftpk.html

   Copyright (c) 2004 the University Corporation for Atmospheric
   Research ("UCAR"). All rights reserved. Developed by NCAR's
   Computational and Information Systems Laboratory, UCAR,
   www.cisl.ucar.edu.

   Redistribution and use of the Software in source and binary forms,
   with or without modification, is permitted provided that the
   following conditions are met:

   - Neither the names of NCAR's Computational and Information Systems
   Laboratory, the University Corporation for Atmospheric Research,
   nor the names of its sponsors or contributors may be used to
   endorse or promote products derived from this Software without
   specific prior written permission.

   - Redistributions of source code must retain the above copyright
   notices, this list of conditions, and the disclaimer below.

   - Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions, and the disclaimer below in the
   documentation and/or other materials provided with the
   distribution.

   THIS SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
   EXPRESS OR IMPLIED, INCLUDING, BUT NOT LIMITED TO THE WARRANTIES OF
   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
   NONINFRINGEMENT. IN NO EVENT SHALL THE CONTRIBUTORS OR COPYRIGHT
   HOLDERS BE LIABLE FOR ANY CLAIM, INDIRECT, INCIDENTAL, SPECIAL,
   EXEMPLARY, OR CONSEQUENTIAL DAMAGES OR OTHER LIABILITY, WHETHER IN AN
   ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
   CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS WITH THE
   SOFTWARE.


   PFFFT : a Pretty Fast FFT.

   This file is largerly based on the original FFTPACK implementation, modified in
   order to take advantage of SIMD instructions of modern CPUs.
*/

/* The bodies of the eight complex pass codelets passf2/3/4/5 and, with
   PF_FUSED_LAYOUT, passf2/3/4/5_il: always inline, with the direction of the
   transform, fsign, as a parameter.

   pffft_passes_impl.h includes this file once or twice, with
   PF_INPLACE_CODELETS defined before and undefined after:
   - 0, always: the regular codelets, passf2_op_body, ...,
     passf5_il_op_body, with 'restrict'
   - 1, then, in builds with the fused layout and PFFFT_INPLACE_FIRST_PASS or
     PFFFT_DEPTH_FIRST: passf2_body, ..., passf5_il_body without 'restrict',
     for the in-place wrappers (passf2_ip_ps, ..., passf5_il_ip_ps). The
     function header changes, through PF_CODELET_NAME and
     PF_CODELET_RESTRICT, passf5 loads the leg that it reads again after
     storing to it, and nothing is prefetched (PF_PREFETCH is empty).
   Hence no include guard, as in pffft_passes_impl.h, whose vector macros
   and PF_PREFETCH the bodies use. */

#ifndef PF_INPLACE_CODELETS
#error "pffft_codelets_impl.h: the including file has to define PF_INPLACE_CODELETS to 0 or 1"
#endif

#if PF_INPLACE_CODELETS
#define PF_CODELET_NAME(name) name##_body
#define PF_CODELET_RESTRICT
#else
#define PF_CODELET_NAME(name) name##_op_body
#define PF_CODELET_RESTRICT   RESTRICT
#endif

/*
  passf2 and passb2 has been merged here, fsign = -1 for passf2, +1 for passb2
*/
static ALWAYS_INLINE(void) PF_CODELET_NAME(passf2)(int ido, int l1, const v4sf* PF_CODELET_RESTRICT cc,
                                                   v4sf* PF_CODELET_RESTRICT ch, const float* wa1, float fsign) {
    int k, i;
    int l1ido = l1 * ido;
    if (ido <= 2) {
        for (k = 0; k < l1ido; k += ido, ch += ido, cc += (ptrdiff_t)(2 * ido)) {
            VST(ch, 0, VADD(VLD(cc, 0), VLD(cc, ido + 0)));
            VST(ch, l1ido, VSUB(VLD(cc, 0), VLD(cc, ido + 0)));
            VST(ch, 1, VADD(VLD(cc, 1), VLD(cc, ido + 1)));
            VST(ch, l1ido + 1, VSUB(VLD(cc, 1), VLD(cc, ido + 1)));
        }
    } else {
        for (k = 0; k < l1ido; k += ido, ch += ido, cc += (ptrdiff_t)(2 * ido)) {
            for (i = 0; i < ido - 1; i += 2) {
                v4sf tr2 = VSUB(VLD(cc, i + 0), VLD(cc, i + ido + 0));
                v4sf ti2 = VSUB(VLD(cc, i + 1), VLD(cc, i + ido + 1));
                const float wr = wa1[i], wi = wa1[i + 1];
                VST(ch, i, VADD(VLD(cc, i + 0), VLD(cc, i + ido + 0)));
                VST(ch, i + 1, VADD(VLD(cc, i + 1), VLD(cc, i + ido + 1)));
                VCPLXMUL_FSIGN(tr2, ti2, wr, wi, fsign);
                VST(ch, i + l1ido, tr2);
                VST(ch, i + l1ido + 1, ti2);
            }
        }
    }
}

/*
  passf3 and passb3 has been merged here, fsign = -1 for passf3, +1 for passb3

  The radix-3/5 twiddle constants are written as full-precision double literals
  without an 'f' suffix, for when this file is compiled with '#define float double'.
  In the float build, the values round to the same floats as the old suffixed literals.
*/
static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf3)(int ido, int l1, const v4sf* PF_CODELET_RESTRICT cc, v4sf* PF_CODELET_RESTRICT ch,
                            const float* wa1, const float* wa2, float fsign) {
    static const float taur = (float)-0.5;              /* cos(2*pi/3)   */
    float taui = (float)0.86602540378443864676 * fsign; /* sin(2*pi/3) = sqrt(3)/2 */
    int i, k;
    v4sf tr2, ti2, cr2, ci2, cr3, ci3, dr2, di2, dr3, di3;
    int l1ido = l1 * ido;
    float wr1, wi1, wr2, wi2;
    assert(ido >= 2); /* ido == 2 (one complex element) is reached when SIMD_SZ == 1 */
    for (k = 0; k < l1ido; k += ido, cc += (ptrdiff_t)(3 * ido), ch += ido) {
        for (i = 0; i < ido - 1; i += 2) {
            PF_PREFETCH(ch + i, 1);
            PF_PREFETCH(ch + i + l1ido, 1);
            PF_PREFETCH(ch + i + (ptrdiff_t)(2 * l1ido), 1);
            tr2 = VADD(VLD(cc, i + ido), VLD(cc, i + 2 * ido));
            cr2 = SVMADD(taur, tr2, VLD(cc, i));
            VST(ch, i, VADD(VLD(cc, i), tr2));
            ti2 = VADD(VLD(cc, i + ido + 1), VLD(cc, i + 2 * ido + 1));
            ci2 = SVMADD(taur, ti2, VLD(cc, i + 1));
            VST(ch, i + 1, VADD(VLD(cc, i + 1), ti2));
            cr3 = SVMUL(taui, VSUB(VLD(cc, i + ido), VLD(cc, i + 2 * ido)));
            ci3 = SVMUL(taui, VSUB(VLD(cc, i + ido + 1), VLD(cc, i + 2 * ido + 1)));
            dr2 = VSUB(cr2, ci3);
            dr3 = VADD(cr2, ci3);
            di2 = VADD(ci2, cr3);
            di3 = VSUB(ci2, cr3);
            wr1 = wa1[i];
            wi1 = wa1[i + 1];
            wr2 = wa2[i];
            wi2 = wa2[i + 1];
            VCPLXMUL_FSIGN(dr2, di2, wr1, wi1, fsign);
            VST(ch, i + l1ido, dr2);
            VST(ch, i + l1ido + 1, di2);
            VCPLXMUL_FSIGN(dr3, di3, wr2, wi2, fsign);
            VST(ch, i + 2 * l1ido, dr3);
            VST(ch, i + 2 * l1ido + 1, di3);
        }
    }
} /* passf3 */

static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf4)(int ido, int l1, const v4sf* PF_CODELET_RESTRICT cc, v4sf* PF_CODELET_RESTRICT ch,
                            const float* wa1, const float* wa2, const float* wa3, float fsign) {
    /* fsign == -1 for forward transform and +1 for backward transform; tr4
       and ti4 are the differences that FFTPACK multiplies by it */

    int i, k;
    v4sf ci2, ci3, ci4, cr2, cr3, cr4, ti1, ti2, ti3, ti4, tr1, tr2, tr3, tr4;
    int l1ido = l1 * ido;
    if (ido == 2) {
        for (k = 0; k < l1ido; k += ido, ch += ido, cc += (ptrdiff_t)(4 * ido)) {
            PF_PREFETCH(ch, 1);
            PF_PREFETCH(ch + l1ido, 1);
            PF_PREFETCH(ch + (ptrdiff_t)(2 * l1ido), 1);
            PF_PREFETCH(ch + (ptrdiff_t)(3 * l1ido), 1);
            tr1 = VSUB(VLD(cc, 0), VLD(cc, 2 * ido + 0));
            tr2 = VADD(VLD(cc, 0), VLD(cc, 2 * ido + 0));
            ti1 = VSUB(VLD(cc, 1), VLD(cc, 2 * ido + 1));
            ti2 = VADD(VLD(cc, 1), VLD(cc, 2 * ido + 1));
            ti4 = VSUB(VLD(cc, 1 * ido + 0), VLD(cc, 3 * ido + 0));
            tr4 = VSUB(VLD(cc, 3 * ido + 1), VLD(cc, 1 * ido + 1));
            tr3 = VADD(VLD(cc, ido + 0), VLD(cc, 3 * ido + 0));
            ti3 = VADD(VLD(cc, ido + 1), VLD(cc, 3 * ido + 1));

            VST(ch, 0 * l1ido + 0, VADD(tr2, tr3));
            VST(ch, 0 * l1ido + 1, VADD(ti2, ti3));
            VST(ch, 1 * l1ido + 0, VADD_FSIGN(tr1, tr4, fsign));
            VST(ch, 1 * l1ido + 1, VADD_FSIGN(ti1, ti4, fsign));
            VST(ch, 2 * l1ido + 0, VSUB(tr2, tr3));
            VST(ch, 2 * l1ido + 1, VSUB(ti2, ti3));
            VST(ch, 3 * l1ido + 0, VSUB_FSIGN(tr1, tr4, fsign));
            VST(ch, 3 * l1ido + 1, VSUB_FSIGN(ti1, ti4, fsign));
        }
    } else {
        for (k = 0; k < l1ido; k += ido, ch += ido, cc += (ptrdiff_t)(4 * ido)) {
            for (i = 0; i < ido - 1; i += 2) {
                float wr1, wi1, wr2, wi2, wr3, wi3;
                PF_PREFETCH(ch + i, 1);
                PF_PREFETCH(ch + i + l1ido, 1);
                PF_PREFETCH(ch + i + (ptrdiff_t)(2 * l1ido), 1);
                PF_PREFETCH(ch + i + (ptrdiff_t)(3 * l1ido), 1);
                tr1 = VSUB(VLD(cc, i + 0), VLD(cc, i + 2 * ido + 0));
                tr2 = VADD(VLD(cc, i + 0), VLD(cc, i + 2 * ido + 0));
                ti1 = VSUB(VLD(cc, i + 1), VLD(cc, i + 2 * ido + 1));
                ti2 = VADD(VLD(cc, i + 1), VLD(cc, i + 2 * ido + 1));
                tr4 = VSUB(VLD(cc, i + 3 * ido + 1), VLD(cc, i + 1 * ido + 1));
                ti4 = VSUB(VLD(cc, i + 1 * ido + 0), VLD(cc, i + 3 * ido + 0));
                tr3 = VADD(VLD(cc, i + ido + 0), VLD(cc, i + 3 * ido + 0));
                ti3 = VADD(VLD(cc, i + ido + 1), VLD(cc, i + 3 * ido + 1));

                VST(ch, i, VADD(tr2, tr3));
                cr3 = VSUB(tr2, tr3);
                VST(ch, i + 1, VADD(ti2, ti3));
                ci3 = VSUB(ti2, ti3);

                cr2 = VADD_FSIGN(tr1, tr4, fsign);
                cr4 = VSUB_FSIGN(tr1, tr4, fsign);
                ci2 = VADD_FSIGN(ti1, ti4, fsign);
                ci4 = VSUB_FSIGN(ti1, ti4, fsign);
                wr1 = wa1[i];
                wi1 = wa1[i + 1];
                VCPLXMUL_FSIGN(cr2, ci2, wr1, wi1, fsign);
                wr2 = wa2[i];
                wi2 = wa2[i + 1];
                VST(ch, i + l1ido, cr2);
                VST(ch, i + l1ido + 1, ci2);

                VCPLXMUL_FSIGN(cr3, ci3, wr2, wi2, fsign);
                wr3 = wa3[i];
                wi3 = wa3[i + 1];
                VST(ch, i + 2 * l1ido, cr3);
                VST(ch, i + 2 * l1ido + 1, ci3);

                VCPLXMUL_FSIGN(cr4, ci4, wr3, wi3, fsign);
                VST(ch, i + 3 * l1ido, cr4);
                VST(ch, i + 3 * l1ido + 1, ci4);
            }
        }
    }
} /* passf4 */

/*
  passf5 and passb5 has been merged here, fsign = -1 for passf5, +1 for passb5
*/
static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf5)(int ido, int l1, const v4sf* PF_CODELET_RESTRICT cc, v4sf* PF_CODELET_RESTRICT ch,
                            const float* wa1, const float* wa2, const float* wa3, const float* wa4, float fsign) {
    static const float tr11 = (float)0.30901699437494742410;  /* cos(2*pi/5) = (sqrt(5)-1)/4 */
    const float ti11 = (float)0.95105651629515357212 * fsign; /* sin(2*pi/5) */
    static const float tr12 = (float)-0.80901699437494742410; /* cos(4*pi/5) = -(sqrt(5)+1)/4 */
    const float ti12 = (float)0.58778525229247312917 * fsign; /* sin(4*pi/5) */

    /* Local variables */
    int i, k;
    v4sf ci2, ci3, ci4, ci5, di3, di4, di5, di2, cr2, cr3, cr5, cr4, ti2, ti3, ti4, ti5, dr3, dr4, dr5, dr2, tr2, tr3,
        tr4, tr5;

    float wr1, wi1, wr2, wi2, wr3, wi3, wr4, wi4;

#define cc_idx(a_1, a_2) (((a_2) - 1) * ido + (a_1) + 1)
#define ch_idx(a_1, a_3) (((a_3) - 1) * l1 * ido + (a_1) + 1)
/* leg 1, read again after the first two stores; at l1 == 1 these store to
   the positions of leg 1, so in place it is loaded before them */
#if PF_INPLACE_CODELETS
#define cc_leg1r c1r
#define cc_leg1i c1i
#else
#define cc_leg1r VLD(cc, cc_idx(i - 1, 1))
#define cc_leg1i VLD(cc, cc_idx(i, 1))
#endif

    assert(ido >= 2); /* ido == 2 (one complex element) is reached when SIMD_SZ == 1 */
    for (k = 0; k < l1; ++k, cc += (ptrdiff_t)(5 * ido), ch += ido) {
        for (i = 0; i < ido - 1; i += 2) {
            ti5 = VSUB(VLD(cc, cc_idx(i, 2)), VLD(cc, cc_idx(i, 5)));
            ti2 = VADD(VLD(cc, cc_idx(i, 2)), VLD(cc, cc_idx(i, 5)));
            ti4 = VSUB(VLD(cc, cc_idx(i, 3)), VLD(cc, cc_idx(i, 4)));
            ti3 = VADD(VLD(cc, cc_idx(i, 3)), VLD(cc, cc_idx(i, 4)));
            tr5 = VSUB(VLD(cc, cc_idx(i - 1, 2)), VLD(cc, cc_idx(i - 1, 5)));
            tr2 = VADD(VLD(cc, cc_idx(i - 1, 2)), VLD(cc, cc_idx(i - 1, 5)));
            tr4 = VSUB(VLD(cc, cc_idx(i - 1, 3)), VLD(cc, cc_idx(i - 1, 4)));
            tr3 = VADD(VLD(cc, cc_idx(i - 1, 3)), VLD(cc, cc_idx(i - 1, 4)));
#if PF_INPLACE_CODELETS
            const v4sf c1r = VLD(cc, cc_idx(i - 1, 1)), c1i = VLD(cc, cc_idx(i, 1));
#endif
            VST(ch, ch_idx(i - 1, 1), VADD(VLD(cc, cc_idx(i - 1, 1)), VADD(tr2, tr3)));
            VST(ch, ch_idx(i, 1), VADD(VLD(cc, cc_idx(i, 1)), VADD(ti2, ti3)));
            cr2 = VADD(cc_leg1r, SVMADD(tr11, tr2, SVMUL(tr12, tr3)));
            ci2 = VADD(cc_leg1i, SVMADD(tr11, ti2, SVMUL(tr12, ti3)));
            cr3 = VADD(cc_leg1r, SVMADD(tr12, tr2, SVMUL(tr11, tr3)));
            ci3 = VADD(cc_leg1i, SVMADD(tr12, ti2, SVMUL(tr11, ti3)));
            cr5 = SVMADD(ti11, tr5, SVMUL(ti12, tr4));
            ci5 = SVMADD(ti11, ti5, SVMUL(ti12, ti4));
            cr4 = SVMSUB(ti11, tr4, SVMUL(ti12, tr5));
            ci4 = SVMSUB(ti11, ti4, SVMUL(ti12, ti5));
            dr3 = VSUB(cr3, ci4);
            dr4 = VADD(cr3, ci4);
            di3 = VADD(ci3, cr4);
            di4 = VSUB(ci3, cr4);
            dr5 = VADD(cr2, ci5);
            dr2 = VSUB(cr2, ci5);
            di5 = VSUB(ci2, cr5);
            di2 = VADD(ci2, cr5);
            wr1 = wa1[i];
            wi1 = wa1[i + 1];
            wr2 = wa2[i];
            wi2 = wa2[i + 1];
            wr3 = wa3[i];
            wi3 = wa3[i + 1];
            wr4 = wa4[i];
            wi4 = wa4[i + 1];
            VCPLXMUL_FSIGN(dr2, di2, wr1, wi1, fsign);
            VST(ch, ch_idx(i - 1, 2), dr2);
            VST(ch, ch_idx(i, 2), di2);
            VCPLXMUL_FSIGN(dr3, di3, wr2, wi2, fsign);
            VST(ch, ch_idx(i - 1, 3), dr3);
            VST(ch, ch_idx(i, 3), di3);
            VCPLXMUL_FSIGN(dr4, di4, wr3, wi3, fsign);
            VST(ch, ch_idx(i - 1, 4), dr4);
            VST(ch, ch_idx(i, 4), di4);
            VCPLXMUL_FSIGN(dr5, di5, wr4, wi4, fsign);
            VST(ch, ch_idx(i - 1, 5), dr5);
            VST(ch, ch_idx(i, 5), di5);
        }
    }
#undef cc_leg1i
#undef cc_leg1r
#undef ch_idx
#undef cc_idx
}

#ifdef PF_FUSED_LAYOUT
static ALWAYS_INLINE(void) PF_CODELET_NAME(passf2_il)(int ido, const v4sf* PF_CODELET_RESTRICT in,
                                                      v4sf* PF_CODELET_RESTRICT ch, const float* wa1, float fsign) {
    int i;
    v4sf c0r, c0i, c1r, c1i;
    if (ido <= 2) {
        PF_UNINTERLEAVE2(VLD(in, 0), VLD(in, 1), c0r, c0i);
        PF_UNINTERLEAVE2(VLD(in, ido), VLD(in, ido + 1), c1r, c1i);
        VST(ch, 0, VADD(c0r, c1r));
        VST(ch, ido, VSUB(c0r, c1r));
        VST(ch, 1, VADD(c0i, c1i));
        VST(ch, ido + 1, VSUB(c0i, c1i));
    } else {
        for (i = 0; i < ido - 1; i += 2) {
            v4sf tr2, ti2;
            float wr, wi;
            PF_UNINTERLEAVE2(VLD(in, i), VLD(in, i + 1), c0r, c0i);
            PF_UNINTERLEAVE2(VLD(in, i + ido), VLD(in, i + ido + 1), c1r, c1i);
            tr2 = VSUB(c0r, c1r);
            ti2 = VSUB(c0i, c1i);
            wr = wa1[i];
            wi = wa1[i + 1];
            VST(ch, i, VADD(c0r, c1r));
            VST(ch, i + 1, VADD(c0i, c1i));
            VCPLXMUL_FSIGN(tr2, ti2, wr, wi, fsign);
            VST(ch, i + ido, tr2);
            VST(ch, i + ido + 1, ti2);
        }
    }
}

static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf3_il)(int ido, const v4sf* PF_CODELET_RESTRICT in, v4sf* PF_CODELET_RESTRICT ch,
                               const float* wa1, const float* wa2, float fsign) {
    static const float taur = (float)-0.5;              /* cos(2*pi/3)   */
    float taui = (float)0.86602540378443864676 * fsign; /* sin(2*pi/3) = sqrt(3)/2 */
    int i;
    v4sf tr2, ti2, cr2, ci2, cr3, ci3, dr2, di2, dr3, di3;
    v4sf c0r, c0i, c1r, c1i, c2r, c2i;
    float wr1, wi1, wr2, wi2;
    assert(ido >= 2);
    for (i = 0; i < ido - 1; i += 2) {
        PF_PREFETCH(ch + i, 1);
        PF_PREFETCH(ch + i + ido, 1);
        PF_PREFETCH(ch + i + (ptrdiff_t)(2 * ido), 1);
        PF_UNINTERLEAVE2(VLD(in, i), VLD(in, i + 1), c0r, c0i);
        PF_UNINTERLEAVE2(VLD(in, i + ido), VLD(in, i + ido + 1), c1r, c1i);
        PF_UNINTERLEAVE2(VLD(in, i + 2 * ido), VLD(in, i + 2 * ido + 1), c2r, c2i);
        tr2 = VADD(c1r, c2r);
        cr2 = SVMADD(taur, tr2, c0r);
        VST(ch, i, VADD(c0r, tr2));
        ti2 = VADD(c1i, c2i);
        ci2 = SVMADD(taur, ti2, c0i);
        VST(ch, i + 1, VADD(c0i, ti2));
        cr3 = SVMUL(taui, VSUB(c1r, c2r));
        ci3 = SVMUL(taui, VSUB(c1i, c2i));
        dr2 = VSUB(cr2, ci3);
        dr3 = VADD(cr2, ci3);
        di2 = VADD(ci2, cr3);
        di3 = VSUB(ci2, cr3);
        wr1 = wa1[i];
        wi1 = wa1[i + 1];
        wr2 = wa2[i];
        wi2 = wa2[i + 1];
        VCPLXMUL_FSIGN(dr2, di2, wr1, wi1, fsign);
        VST(ch, i + ido, dr2);
        VST(ch, i + ido + 1, di2);
        VCPLXMUL_FSIGN(dr3, di3, wr2, wi2, fsign);
        VST(ch, i + 2 * ido, dr3);
        VST(ch, i + 2 * ido + 1, di3);
    }
}

#if !PF_INPLACE_CODELETS
/* radix-4 butterfly of passf4_ps on one element pair of each leg; writes
   the four results to (y[2m], y[2m+1]) */
static ALWAYS_INLINE(void) passf4_il_butterfly(v4sf c0r, v4sf c0i, v4sf c1r, v4sf c1i, v4sf c2r, v4sf c2i, v4sf c3r,
                                               v4sf c3i, float fsign, v4sf* y) {
    v4sf tr1 = VSUB(c0r, c2r);
    v4sf tr2 = VADD(c0r, c2r);
    v4sf ti1 = VSUB(c0i, c2i);
    v4sf ti2 = VADD(c0i, c2i);
    v4sf ti4 = VSUB(c1r, c3r);
    v4sf tr4 = VSUB(c3i, c1i);
    v4sf tr3 = VADD(c1r, c3r);
    v4sf ti3 = VADD(c1i, c3i);
    y[0] = VADD(tr2, tr3);
    y[1] = VADD(ti2, ti3);
    y[2] = VADD_FSIGN(tr1, tr4, fsign);
    y[3] = VADD_FSIGN(ti1, ti4, fsign);
    y[4] = VSUB(tr2, tr3);
    y[5] = VSUB(ti2, ti3);
    y[6] = VSUB_FSIGN(tr1, tr4, fsign);
    y[7] = VSUB_FSIGN(ti1, ti4, fsign);
}
#endif /* !PF_INPLACE_CODELETS */

static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf4_il)(int ido, const v4sf* PF_CODELET_RESTRICT in, v4sf* PF_CODELET_RESTRICT ch,
                               const float* wa1, const float* wa2, const float* wa3, float fsign) {
    int i;
    v4sf c0r, c0i, c1r, c1i, c2r, c2i, c3r, c3i;
    if (ido == 2) {
        v4sf y[8];
        PF_UNINTERLEAVE2(VLD(in, 0), VLD(in, 1), c0r, c0i);
        PF_UNINTERLEAVE2(VLD(in, ido), VLD(in, ido + 1), c1r, c1i);
        PF_UNINTERLEAVE2(VLD(in, (ptrdiff_t)(2 * ido)), VLD(in, 2 * ido + 1), c2r, c2i);
        PF_UNINTERLEAVE2(VLD(in, (ptrdiff_t)(3 * ido)), VLD(in, 3 * ido + 1), c3r, c3i);
        passf4_il_butterfly(c0r, c0i, c1r, c1i, c2r, c2i, c3r, c3i, fsign, y);
        VST(ch, 0 * ido + 0, y[0]);
        VST(ch, 0 * ido + 1, y[1]);
        VST(ch, 1 * ido + 0, y[2]);
        VST(ch, 1 * ido + 1, y[3]);
        VST(ch, 2 * ido + 0, y[4]);
        VST(ch, 2 * ido + 1, y[5]);
        VST(ch, 3 * ido + 0, y[6]);
        VST(ch, 3 * ido + 1, y[7]);
    } else {
        for (i = 0; i < ido - 1; i += 2) {
            v4sf ci2, ci3, ci4, cr2, cr3, cr4, ti1, ti2, ti3, ti4, tr1, tr2, tr3, tr4;
            float wr1, wi1, wr2, wi2, wr3, wi3;
            PF_PREFETCH(ch + i, 1);
            PF_PREFETCH(ch + i + ido, 1);
            PF_PREFETCH(ch + i + (ptrdiff_t)(2 * ido), 1);
            PF_PREFETCH(ch + i + (ptrdiff_t)(3 * ido), 1);
            PF_UNINTERLEAVE2(VLD(in, i), VLD(in, i + 1), c0r, c0i);
            PF_UNINTERLEAVE2(VLD(in, i + ido), VLD(in, i + ido + 1), c1r, c1i);
            PF_UNINTERLEAVE2(VLD(in, i + 2 * ido), VLD(in, i + 2 * ido + 1), c2r, c2i);
            PF_UNINTERLEAVE2(VLD(in, i + 3 * ido), VLD(in, i + 3 * ido + 1), c3r, c3i);
            tr1 = VSUB(c0r, c2r);
            tr2 = VADD(c0r, c2r);
            ti1 = VSUB(c0i, c2i);
            ti2 = VADD(c0i, c2i);
            tr4 = VSUB(c3i, c1i);
            ti4 = VSUB(c1r, c3r);
            tr3 = VADD(c1r, c3r);
            ti3 = VADD(c1i, c3i);

            VST(ch, i, VADD(tr2, tr3));
            cr3 = VSUB(tr2, tr3);
            VST(ch, i + 1, VADD(ti2, ti3));
            ci3 = VSUB(ti2, ti3);

            cr2 = VADD_FSIGN(tr1, tr4, fsign);
            cr4 = VSUB_FSIGN(tr1, tr4, fsign);
            ci2 = VADD_FSIGN(ti1, ti4, fsign);
            ci4 = VSUB_FSIGN(ti1, ti4, fsign);
            wr1 = wa1[i];
            wi1 = wa1[i + 1];
            VCPLXMUL_FSIGN(cr2, ci2, wr1, wi1, fsign);
            wr2 = wa2[i];
            wi2 = wa2[i + 1];
            VST(ch, i + ido, cr2);
            VST(ch, i + ido + 1, ci2);

            VCPLXMUL_FSIGN(cr3, ci3, wr2, wi2, fsign);
            wr3 = wa3[i];
            wi3 = wa3[i + 1];
            VST(ch, i + 2 * ido, cr3);
            VST(ch, i + 2 * ido + 1, ci3);

            VCPLXMUL_FSIGN(cr4, ci4, wr3, wi3, fsign);
            VST(ch, i + 3 * ido, cr4);
            VST(ch, i + 3 * ido + 1, ci4);
        }
    }
}

static ALWAYS_INLINE(void)
    PF_CODELET_NAME(passf5_il)(int ido, const v4sf* PF_CODELET_RESTRICT in, v4sf* PF_CODELET_RESTRICT ch,
                               const float* wa1, const float* wa2, const float* wa3, const float* wa4, float fsign) {
    static const float tr11 = (float)0.30901699437494742410;  /* cos(2*pi/5) = (sqrt(5)-1)/4 */
    const float ti11 = (float)0.95105651629515357212 * fsign; /* sin(2*pi/5) */
    static const float tr12 = (float)-0.80901699437494742410; /* cos(4*pi/5) = -(sqrt(5)+1)/4 */
    const float ti12 = (float)0.58778525229247312917 * fsign; /* sin(4*pi/5) */
    int i, j;
    v4sf ci2, ci3, ci4, ci5, di3, di4, di5, di2, cr2, cr3, cr5, cr4, ti2, ti3, ti4, ti5, dr3, dr4, dr5, dr2, tr2, tr3,
        tr4, tr5;
    float wr1, wi1, wr2, wi2, wr3, wi3, wr4, wi4;

    assert(ido >= 2);
    for (i = 0; i < ido - 1; i += 2) {
        v4sf xr[6], xi[6]; /* legs 1..5 as in passf5_ps */
        for (j = 1; j <= 5; ++j) {
            PF_UNINTERLEAVE2(VLD(in, (j - 1) * ido + i), VLD(in, (j - 1) * ido + i + 1), xr[j], xi[j]);
        }
        ti5 = VSUB(xi[2], xi[5]);
        ti2 = VADD(xi[2], xi[5]);
        ti4 = VSUB(xi[3], xi[4]);
        ti3 = VADD(xi[3], xi[4]);
        tr5 = VSUB(xr[2], xr[5]);
        tr2 = VADD(xr[2], xr[5]);
        tr4 = VSUB(xr[3], xr[4]);
        tr3 = VADD(xr[3], xr[4]);
        VST(ch, i, VADD(xr[1], VADD(tr2, tr3)));
        VST(ch, i + 1, VADD(xi[1], VADD(ti2, ti3)));
        cr2 = VADD(xr[1], SVMADD(tr11, tr2, SVMUL(tr12, tr3)));
        ci2 = VADD(xi[1], SVMADD(tr11, ti2, SVMUL(tr12, ti3)));
        cr3 = VADD(xr[1], SVMADD(tr12, tr2, SVMUL(tr11, tr3)));
        ci3 = VADD(xi[1], SVMADD(tr12, ti2, SVMUL(tr11, ti3)));
        cr5 = SVMADD(ti11, tr5, SVMUL(ti12, tr4));
        ci5 = SVMADD(ti11, ti5, SVMUL(ti12, ti4));
        cr4 = SVMSUB(ti11, tr4, SVMUL(ti12, tr5));
        ci4 = SVMSUB(ti11, ti4, SVMUL(ti12, ti5));
        dr3 = VSUB(cr3, ci4);
        dr4 = VADD(cr3, ci4);
        di3 = VADD(ci3, cr4);
        di4 = VSUB(ci3, cr4);
        dr5 = VADD(cr2, ci5);
        dr2 = VSUB(cr2, ci5);
        di5 = VSUB(ci2, cr5);
        di2 = VADD(ci2, cr5);
        wr1 = wa1[i];
        wi1 = wa1[i + 1];
        wr2 = wa2[i];
        wi2 = wa2[i + 1];
        wr3 = wa3[i];
        wi3 = wa3[i + 1];
        wr4 = wa4[i];
        wi4 = wa4[i + 1];
        VCPLXMUL_FSIGN(dr2, di2, wr1, wi1, fsign);
        VST(ch, ido + i, dr2);
        VST(ch, ido + i + 1, di2);
        VCPLXMUL_FSIGN(dr3, di3, wr2, wi2, fsign);
        VST(ch, 2 * ido + i, dr3);
        VST(ch, 2 * ido + i + 1, di3);
        VCPLXMUL_FSIGN(dr4, di4, wr3, wi3, fsign);
        VST(ch, 3 * ido + i, dr4);
        VST(ch, 3 * ido + i + 1, di4);
        VCPLXMUL_FSIGN(dr5, di5, wr4, wi4, fsign);
        VST(ch, 4 * ido + i, dr5);
        VST(ch, 4 * ido + i + 1, di5);
    }
}
#endif /* PF_FUSED_LAYOUT */

#undef PF_CODELET_NAME
#undef PF_CODELET_RESTRICT
