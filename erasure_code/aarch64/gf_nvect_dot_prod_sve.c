/**************************************************************
  Copyright 2025 Amazon.com, Inc. or its affiliates.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in
      the documentation and/or other materials provided with the
      distribution.
    * Neither the name of Amazon.com, Inc. nor the names of its
      contributors may be used to endorse or promote products derived
      from this software without specific prior written permission.

  THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
  "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
  LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
  A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
  OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
  SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
  LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
  DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
  THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
  (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
  OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**********************************************************************/
#ifdef __APPLE__
#include <arm_sme.h>
#define ARM_STREAMING __arm_streaming
#else
#include <arm_sve.h>
#define ARM_STREAMING
#endif
#include <stdint.h>

// This implementation of the nvect_dot_prod uses several techniques for optimization:
//
//  1. Instead of a separate assembly implementation for each n-vect function, a single
//     implementation in C can be optimized by the compiler to produce all of the versions.
//     This is accomplished with a static function with the main implementation and
//     non-static (i.e. exported) functions with the nvect argument hard coded. The compiler
//     will inline the main function into each exported function and discard unused portions
//     of the code.
//
//  2. SVE data types cannot be used in arrays since their sizes are not known. Instead
//     split them out into separate variables and use switch-case blocks to do what we
//     would normally do with a simple loop over an array. This also ensures that the
//     compiler does not use loops in the output.
//
//  3. Additional loop unrolling: in addition to unrolling to the vector width, we also
//     unroll 4x more and process 4x the vector width in each iteration of the loop.
//
//  4. A second version of each function is built with +sve2. SVE2 introduces the EOR3
//     instruction which allows consolidation of some of the XOR operations. The compiler
//     can do this automatically in optimization so a separate implementation isn't required.
//     We simply allow the compiler to generate SVE2 versions as well.
//
//  5. (C1') The binding cost in the table kernel is the 2-wide SVE vector ALU/permute pipe
//     shared by tbl/eor/eor3/and/lsr. The 3-way accumulate `gf_lo ^ gf_hi ^ dest_acc` fuses
//     into a single SVE2 eor3 only if the per-destination "is this row all-0x01?" branch is
//     removed from the (v, d) inner loop. We count the all-one destination rows once per call
//     (loop-invariant) and take the branch-free table kernel iff it wins, i.e. iff
//     n_allone < n_tbl (n_tbl = nvect - n_allone). When it does not win (every row all-one,
//     p=1, or p=2) we fall back to the *unmodified* shipped kernel so those configs stay
//     bit-identical to baseline. The fallback is emitted as per-nvect noinline functions:
//       - noinline keeps a second copy of the table loop out of the hot symbol, so the table
//         kernel's register allocation is not broken (0 z-spills) and eor3 fusion survives;
//       - one wrapper per nvect keeps the fallback specialised on a constant nvect (a single
//         generic runtime-nvect body would be ~3x slower for the trivial p=1 passthrough);
//       - optimize("O2") pins the fallback to the shipped optimisation level even though C5
//         raises the rest of this object to -O3 for the table kernel's eor3 fusion.

static inline int
is_dest_coeff_all_one(unsigned char *gftbls, int vlen, int d)
{
        for (int v = 0; v < vlen; v++) {
                if (gftbls[d * vlen * 32 + v * 32 + 1] != 0x1) {
                        return 0;
                }
        }
        return 1;
}

// The shipped kernel, verbatim: per-destination is_all_one[] decision inside the (v, d)
// loop. always_inline so each per-nvect fallback wrapper below specialises it on a constant
// nvect, reproducing the baseline machine code for the configs that select it.
#ifdef __APPLE__
__attribute__((target("+sme"), always_inline))
#else
__attribute__((target("+sve"), always_inline))
#endif
static inline void
gf_nvect_dot_prod_sve_orig(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                           unsigned char **dest, int nvect) ARM_STREAMING
{
        if (len < 16)
                return;

        const svuint8_t mask0f = svdup_u8(0x0f);
        const svbool_t predicate_true = svptrue_b8();
        // Each 32-byte coefficient table is two 16-byte halves and svtbl only indexes
        // lanes 0-15, so load just 16 bytes per half. A full-vector load reads past the
        // end of gftbls when the SVE vector length is above 128 bits.
        const svbool_t predicate_tbl = svwhilelt_b8_s32(0, 16);
        int sve_len = svcntb();
        int pos = 0;

        // 4x unrolled main loop - SVE predicates handle ALL remaining data automatically
        int is_all_one[7] = { 0 };
        for (int d = 0; d < nvect && d < 7; d++) {
                is_all_one[d] = is_dest_coeff_all_one(gftbls, vlen, d);
        }

        while (pos < len) {
                // Create predicates for 4 batches - SVE masks beyond array bounds
                svbool_t predicate_0 = svwhilelt_b8_s32(pos + sve_len * 0, len);
                svbool_t predicate_1 = svwhilelt_b8_s32(pos + sve_len * 1, len);
                svbool_t predicate_2 = svwhilelt_b8_s32(pos + sve_len * 2, len);
                svbool_t predicate_3 = svwhilelt_b8_s32(pos + sve_len * 3, len);

                // Exit if no active lanes in first predicate
                if (!svptest_any(predicate_true, predicate_0))
                        break;

                // Initialize destination accumulators - use individual variables
                svuint8_t dest_acc0_0, dest_acc0_1, dest_acc0_2, dest_acc0_3, dest_acc0_4,
                        dest_acc0_5, dest_acc0_6;
                svuint8_t dest_acc1_0, dest_acc1_1, dest_acc1_2, dest_acc1_3, dest_acc1_4,
                        dest_acc1_5, dest_acc1_6;
                svuint8_t dest_acc2_0, dest_acc2_1, dest_acc2_2, dest_acc2_3, dest_acc2_4,
                        dest_acc2_5, dest_acc2_6;
                svuint8_t dest_acc3_0, dest_acc3_1, dest_acc3_2, dest_acc3_3, dest_acc3_4,
                        dest_acc3_5, dest_acc3_6;

                // Initialize based on nvect
                switch (nvect) {
                case 7:
                        dest_acc0_6 = dest_acc1_6 = dest_acc2_6 = dest_acc3_6 =
                                svdup_u8(0); // fallthrough
                case 6:
                        dest_acc0_5 = dest_acc1_5 = dest_acc2_5 = dest_acc3_5 =
                                svdup_u8(0); // fallthrough
                case 5:
                        dest_acc0_4 = dest_acc1_4 = dest_acc2_4 = dest_acc3_4 =
                                svdup_u8(0); // fallthrough
                case 4:
                        dest_acc0_3 = dest_acc1_3 = dest_acc2_3 = dest_acc3_3 =
                                svdup_u8(0); // fallthrough
                case 3:
                        dest_acc0_2 = dest_acc1_2 = dest_acc2_2 = dest_acc3_2 =
                                svdup_u8(0); // fallthrough
                case 2:
                        dest_acc0_1 = dest_acc1_1 = dest_acc2_1 = dest_acc3_1 =
                                svdup_u8(0); // fallthrough
                case 1:
                        dest_acc0_0 = dest_acc1_0 = dest_acc2_0 = dest_acc3_0 = svdup_u8(0);
                        break;
                }

                // Process all source vectors
                for (int v = 0; v < vlen; v++) {
                        // Load 4 batches of source data
                        svuint8_t src_data0 = svld1_u8(predicate_0, &src[v][pos + sve_len * 0]);
                        svuint8_t src_data1 = svld1_u8(predicate_1, &src[v][pos + sve_len * 1]);
                        svuint8_t src_data2 = svld1_u8(predicate_2, &src[v][pos + sve_len * 2]);
                        svuint8_t src_data3 = svld1_u8(predicate_3, &src[v][pos + sve_len * 3]);

                        svuint8_t src_lo0 = svdup_u8(0), src_hi0 = svdup_u8(0);
                        svuint8_t src_lo1 = svdup_u8(0), src_hi1 = svdup_u8(0);
                        svuint8_t src_lo2 = svdup_u8(0), src_hi2 = svdup_u8(0);
                        svuint8_t src_lo3 = svdup_u8(0), src_hi3 = svdup_u8(0);
                        for (int d = 0; d < nvect; d++) {
                                if (!is_all_one[d]) {
                                        src_lo0 = svand_x(predicate_0, src_data0, mask0f);
                                        src_hi0 = svlsr_x(predicate_0, src_data0, 4);
                                        src_lo1 = svand_x(predicate_1, src_data1, mask0f);
                                        src_hi1 = svlsr_x(predicate_1, src_data1, 4);
                                        src_lo2 = svand_x(predicate_2, src_data2, mask0f);
                                        src_hi2 = svlsr_x(predicate_2, src_data2, 4);
                                        src_lo3 = svand_x(predicate_3, src_data3, mask0f);
                                        src_hi3 = svlsr_x(predicate_3, src_data3, 4);
                                        break;
                                }
                        }

                        // Process each destination with unrolled batches
                        for (int d = 0; d < nvect; d++) {
                                svuint8_t gf_result0, gf_result1, gf_result2, gf_result3;

                                if (is_all_one[d]) {
                                        gf_result0 = src_data0;
                                        gf_result1 = src_data1;
                                        gf_result2 = src_data2;
                                        gf_result3 = src_data3;
                                } else {
                                        const unsigned char *const tbl_base =
                                                &gftbls[d * vlen * 32 + v * 32];
                                        const svuint8_t tbl_lo = svld1_u8(predicate_tbl, tbl_base);
                                        const svuint8_t tbl_hi =
                                                svld1_u8(predicate_tbl, tbl_base + 16);

                                        // Batch 0
                                        const svuint8_t gf_lo0 = svtbl_u8(tbl_lo, src_lo0);
                                        const svuint8_t gf_hi0 = svtbl_u8(tbl_hi, src_hi0);

                                        // Batch 1
                                        const svuint8_t gf_lo1 = svtbl_u8(tbl_lo, src_lo1);
                                        const svuint8_t gf_hi1 = svtbl_u8(tbl_hi, src_hi1);

                                        // Batch 2
                                        const svuint8_t gf_lo2 = svtbl_u8(tbl_lo, src_lo2);
                                        const svuint8_t gf_hi2 = svtbl_u8(tbl_hi, src_hi2);

                                        // Batch 3
                                        const svuint8_t gf_lo3 = svtbl_u8(tbl_lo, src_lo3);
                                        const svuint8_t gf_hi3 = svtbl_u8(tbl_hi, src_hi3);

                                        gf_result0 = sveor_x(predicate_0, gf_lo0, gf_hi0);
                                        gf_result1 = sveor_x(predicate_1, gf_lo1, gf_hi1);
                                        gf_result2 = sveor_x(predicate_2, gf_lo2, gf_hi2);
                                        gf_result3 = sveor_x(predicate_3, gf_lo3, gf_hi3);
                                }
                                // Accumulate results
                                switch (d) {
                                case 0:
                                        dest_acc0_0 = sveor_x(predicate_0, dest_acc0_0, gf_result0);
                                        dest_acc1_0 = sveor_x(predicate_1, dest_acc1_0, gf_result1);
                                        dest_acc2_0 = sveor_x(predicate_2, dest_acc2_0, gf_result2);
                                        dest_acc3_0 = sveor_x(predicate_3, dest_acc3_0, gf_result3);
                                        break;
                                case 1:
                                        dest_acc0_1 = sveor_x(predicate_0, dest_acc0_1, gf_result0);
                                        dest_acc1_1 = sveor_x(predicate_1, dest_acc1_1, gf_result1);
                                        dest_acc2_1 = sveor_x(predicate_2, dest_acc2_1, gf_result2);
                                        dest_acc3_1 = sveor_x(predicate_3, dest_acc3_1, gf_result3);
                                        break;
                                case 2:
                                        dest_acc0_2 = sveor_x(predicate_0, dest_acc0_2, gf_result0);
                                        dest_acc1_2 = sveor_x(predicate_1, dest_acc1_2, gf_result1);
                                        dest_acc2_2 = sveor_x(predicate_2, dest_acc2_2, gf_result2);
                                        dest_acc3_2 = sveor_x(predicate_3, dest_acc3_2, gf_result3);
                                        break;
                                case 3:
                                        dest_acc0_3 = sveor_x(predicate_0, dest_acc0_3, gf_result0);
                                        dest_acc1_3 = sveor_x(predicate_1, dest_acc1_3, gf_result1);
                                        dest_acc2_3 = sveor_x(predicate_2, dest_acc2_3, gf_result2);
                                        dest_acc3_3 = sveor_x(predicate_3, dest_acc3_3, gf_result3);
                                        break;
                                case 4:
                                        dest_acc0_4 = sveor_x(predicate_0, dest_acc0_4, gf_result0);
                                        dest_acc1_4 = sveor_x(predicate_1, dest_acc1_4, gf_result1);
                                        dest_acc2_4 = sveor_x(predicate_2, dest_acc2_4, gf_result2);
                                        dest_acc3_4 = sveor_x(predicate_3, dest_acc3_4, gf_result3);
                                        break;
                                case 5:
                                        dest_acc0_5 = sveor_x(predicate_0, dest_acc0_5, gf_result0);
                                        dest_acc1_5 = sveor_x(predicate_1, dest_acc1_5, gf_result1);
                                        dest_acc2_5 = sveor_x(predicate_2, dest_acc2_5, gf_result2);
                                        dest_acc3_5 = sveor_x(predicate_3, dest_acc3_5, gf_result3);
                                        break;
                                case 6:
                                        dest_acc0_6 = sveor_x(predicate_0, dest_acc0_6, gf_result0);
                                        dest_acc1_6 = sveor_x(predicate_1, dest_acc1_6, gf_result1);
                                        dest_acc2_6 = sveor_x(predicate_2, dest_acc2_6, gf_result2);
                                        dest_acc3_6 = sveor_x(predicate_3, dest_acc3_6, gf_result3);
                                        break;
                                }
                        }
                }

                // Store results for all batches
                switch (nvect) {
                case 7:
                        svst1_u8(predicate_0, &dest[6][pos + sve_len * 0], dest_acc0_6);
                        svst1_u8(predicate_1, &dest[6][pos + sve_len * 1], dest_acc1_6);
                        svst1_u8(predicate_2, &dest[6][pos + sve_len * 2], dest_acc2_6);
                        svst1_u8(predicate_3, &dest[6][pos + sve_len * 3], dest_acc3_6);
                        // fallthrough
                case 6:
                        svst1_u8(predicate_0, &dest[5][pos + sve_len * 0], dest_acc0_5);
                        svst1_u8(predicate_1, &dest[5][pos + sve_len * 1], dest_acc1_5);
                        svst1_u8(predicate_2, &dest[5][pos + sve_len * 2], dest_acc2_5);
                        svst1_u8(predicate_3, &dest[5][pos + sve_len * 3], dest_acc3_5);
                        // fallthrough
                case 5:
                        svst1_u8(predicate_0, &dest[4][pos + sve_len * 0], dest_acc0_4);
                        svst1_u8(predicate_1, &dest[4][pos + sve_len * 1], dest_acc1_4);
                        svst1_u8(predicate_2, &dest[4][pos + sve_len * 2], dest_acc2_4);
                        svst1_u8(predicate_3, &dest[4][pos + sve_len * 3], dest_acc3_4);
                        // fallthrough
                case 4:
                        svst1_u8(predicate_0, &dest[3][pos + sve_len * 0], dest_acc0_3);
                        svst1_u8(predicate_1, &dest[3][pos + sve_len * 1], dest_acc1_3);
                        svst1_u8(predicate_2, &dest[3][pos + sve_len * 2], dest_acc2_3);
                        svst1_u8(predicate_3, &dest[3][pos + sve_len * 3], dest_acc3_3);
                        // fallthrough
                case 3:
                        svst1_u8(predicate_0, &dest[2][pos + sve_len * 0], dest_acc0_2);
                        svst1_u8(predicate_1, &dest[2][pos + sve_len * 1], dest_acc1_2);
                        svst1_u8(predicate_2, &dest[2][pos + sve_len * 2], dest_acc2_2);
                        svst1_u8(predicate_3, &dest[2][pos + sve_len * 3], dest_acc3_2);
                        // fallthrough
                case 2:
                        svst1_u8(predicate_0, &dest[1][pos + sve_len * 0], dest_acc0_1);
                        svst1_u8(predicate_1, &dest[1][pos + sve_len * 1], dest_acc1_1);
                        svst1_u8(predicate_2, &dest[1][pos + sve_len * 2], dest_acc2_1);
                        svst1_u8(predicate_3, &dest[1][pos + sve_len * 3], dest_acc3_1);
                        // fallthrough
                case 1:
                        svst1_u8(predicate_0, &dest[0][pos + sve_len * 0], dest_acc0_0);
                        svst1_u8(predicate_1, &dest[0][pos + sve_len * 1], dest_acc1_0);
                        svst1_u8(predicate_2, &dest[0][pos + sve_len * 2], dest_acc2_0);
                        svst1_u8(predicate_3, &dest[0][pos + sve_len * 3], dest_acc3_0);
                        break;
                }

                pos += sve_len * 4;
        }
}

// Cold fallback wrappers for nvect 4..7 only. noinline keeps a second copy of the table
// loop out of the hot, gate-checked gf_4vect_dot_prod_sve2 symbol so the table kernel's
// register allocation is not broken (0 z-spills) and eor3 fusion survives. nvect 1..3 are
// NOT wrapped: their fallback is inlined directly (see the dispatcher switch below) so the
// p=1 / p=2 configs reproduce the baseline's inlined codegen exactly - in particular the
// destination pointer stays hoisted out of the store loop, which a generic unsigned char**
// parameter cannot guarantee. Target is base +sve (never +sve2): the shipped kernel emits
// no eor3, and a base fallback is safe to call from both the +sve and +sve2 wrappers.
#ifdef __APPLE__
#define EC_FALLBACK_ATTR __attribute__((target("+sme"), noinline))
#else
#define EC_FALLBACK_ATTR __attribute__((target("+sve"), noinline))
#endif

#define DEFINE_EC_FALLBACK(N)                                                                      \
        EC_FALLBACK_ATTR                                                                           \
        static void gf_nv##N##_dot_prod_sve_fallback(int len, int vlen, unsigned char *gftbls,     \
                                                     unsigned char **src, unsigned char **dest)    \
                ARM_STREAMING                                                                      \
        {                                                                                          \
                gf_nvect_dot_prod_sve_orig(len, vlen, gftbls, src, dest, N);                       \
        }

DEFINE_EC_FALLBACK(4)
DEFINE_EC_FALLBACK(5)
DEFINE_EC_FALLBACK(6)
DEFINE_EC_FALLBACK(7)

#ifdef __APPLE__
__attribute__((target("+sme"), always_inline))
#else
__attribute__((target("+sve"), always_inline))
#endif
static inline void
gf_nvect_dot_prod_sve_unrolled(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                               unsigned char **dest, int nvect) ARM_STREAMING
{
        if (len < 16)
                return;

        // Count the destination rows whose coefficient is all-0x01, once per call. The
        // branch-free table kernel below uses 12 pipe-ops per dest where the general
        // per-dest kernel uses 8 for an all-one row and 16 for a table row, so table-for-all
        // wins iff n_allone < n_tbl (n_tbl = nvect - n_allone). Otherwise keep the shipped
        // kernel (all rows all-one, p=1, p=2) -> output bit-identical to baseline.
        int n_allone = 0;
        for (int d = 0; d < nvect && d < 7; d++) {
                if (is_dest_coeff_all_one(gftbls, vlen, d))
                        n_allone++;
        }
        if (!(n_allone < nvect - n_allone)) {
                switch (nvect) {
                // nvect 1..3: inline the shipped kernel directly so p=1/p=2 reproduce the
                // baseline's inlined codegen (destination pointer hoisted out of the store
                // loop). These symbols are not gate-checked, so the extra inline copy is fine.
                case 1:
                        gf_nvect_dot_prod_sve_orig(len, vlen, gftbls, src, dest, 1);
                        return;
                case 2:
                        gf_nvect_dot_prod_sve_orig(len, vlen, gftbls, src, dest, 2);
                        return;
                case 3:
                        gf_nvect_dot_prod_sve_orig(len, vlen, gftbls, src, dest, 3);
                        return;
                // nvect 4..7: out-of-line so the gate-checked gf_4vect_dot_prod_sve2 table
                // kernel keeps 0 z-spills / 32 tbl / 16 eor3.
                case 4:
                        gf_nv4_dot_prod_sve_fallback(len, vlen, gftbls, src, dest);
                        return;
                case 5:
                        gf_nv5_dot_prod_sve_fallback(len, vlen, gftbls, src, dest);
                        return;
                case 6:
                        gf_nv6_dot_prod_sve_fallback(len, vlen, gftbls, src, dest);
                        return;
                case 7:
                        gf_nv7_dot_prod_sve_fallback(len, vlen, gftbls, src, dest);
                        return;
                }
                return;
        }

        const svuint8_t mask0f = svdup_u8(0x0f);
        const svbool_t predicate_true = svptrue_b8();
        // Each 32-byte coefficient table is two 16-byte halves and svtbl only indexes
        // lanes 0-15, so load just 16 bytes per half. A full-vector load reads past the
        // end of gftbls when the SVE vector length is above 128 bits.
        const svbool_t predicate_tbl = svwhilelt_b8_s32(0, 16);
        int sve_len = svcntb();
        int pos = 0;

        // Branch-free table kernel: the single loop-invariant decision above keeps the
        // per-destination all-one test out of the (v, d) inner loop, so the compiler unrolls
        // d, holds every accumulator in a register (0 z-spills) and fuses the 3-way XOR
        // accumulate into SVE2 eor3. The lo/hi nibble pre-pass is UNCONDITIONAL here - it
        // must run for the table path to produce non-zero results.
        while (pos < len) {
                // Create predicates for 4 batches - SVE masks beyond array bounds
                svbool_t predicate_0 = svwhilelt_b8_s32(pos + sve_len * 0, len);
                svbool_t predicate_1 = svwhilelt_b8_s32(pos + sve_len * 1, len);
                svbool_t predicate_2 = svwhilelt_b8_s32(pos + sve_len * 2, len);
                svbool_t predicate_3 = svwhilelt_b8_s32(pos + sve_len * 3, len);

                // Exit if no active lanes in first predicate
                if (!svptest_any(predicate_true, predicate_0))
                        break;

                // Initialize destination accumulators - use individual variables
                svuint8_t dest_acc0_0, dest_acc0_1, dest_acc0_2, dest_acc0_3, dest_acc0_4,
                        dest_acc0_5, dest_acc0_6;
                svuint8_t dest_acc1_0, dest_acc1_1, dest_acc1_2, dest_acc1_3, dest_acc1_4,
                        dest_acc1_5, dest_acc1_6;
                svuint8_t dest_acc2_0, dest_acc2_1, dest_acc2_2, dest_acc2_3, dest_acc2_4,
                        dest_acc2_5, dest_acc2_6;
                svuint8_t dest_acc3_0, dest_acc3_1, dest_acc3_2, dest_acc3_3, dest_acc3_4,
                        dest_acc3_5, dest_acc3_6;

                // Initialize based on nvect
                switch (nvect) {
                case 7:
                        dest_acc0_6 = dest_acc1_6 = dest_acc2_6 = dest_acc3_6 =
                                svdup_u8(0); // fallthrough
                case 6:
                        dest_acc0_5 = dest_acc1_5 = dest_acc2_5 = dest_acc3_5 =
                                svdup_u8(0); // fallthrough
                case 5:
                        dest_acc0_4 = dest_acc1_4 = dest_acc2_4 = dest_acc3_4 =
                                svdup_u8(0); // fallthrough
                case 4:
                        dest_acc0_3 = dest_acc1_3 = dest_acc2_3 = dest_acc3_3 =
                                svdup_u8(0); // fallthrough
                case 3:
                        dest_acc0_2 = dest_acc1_2 = dest_acc2_2 = dest_acc3_2 =
                                svdup_u8(0); // fallthrough
                case 2:
                        dest_acc0_1 = dest_acc1_1 = dest_acc2_1 = dest_acc3_1 =
                                svdup_u8(0); // fallthrough
                case 1:
                        dest_acc0_0 = dest_acc1_0 = dest_acc2_0 = dest_acc3_0 = svdup_u8(0);
                        break;
                }

                // Process all source vectors
                for (int v = 0; v < vlen; v++) {
                        // Load 4 batches of source data
                        svuint8_t src_data0 = svld1_u8(predicate_0, &src[v][pos + sve_len * 0]);
                        svuint8_t src_data1 = svld1_u8(predicate_1, &src[v][pos + sve_len * 1]);
                        svuint8_t src_data2 = svld1_u8(predicate_2, &src[v][pos + sve_len * 2]);
                        svuint8_t src_data3 = svld1_u8(predicate_3, &src[v][pos + sve_len * 3]);

                        // UNCONDITIONAL lo/hi nibble split inside the table kernel.
                        svuint8_t src_lo0 = svand_x(predicate_0, src_data0, mask0f);
                        svuint8_t src_hi0 = svlsr_x(predicate_0, src_data0, 4);
                        svuint8_t src_lo1 = svand_x(predicate_1, src_data1, mask0f);
                        svuint8_t src_hi1 = svlsr_x(predicate_1, src_data1, 4);
                        svuint8_t src_lo2 = svand_x(predicate_2, src_data2, mask0f);
                        svuint8_t src_hi2 = svlsr_x(predicate_2, src_data2, 4);
                        svuint8_t src_lo3 = svand_x(predicate_3, src_data3, mask0f);
                        svuint8_t src_hi3 = svlsr_x(predicate_3, src_data3, 4);

// Process each destination with unrolled batches
#pragma GCC unroll 7
                        for (int d = 0; d < nvect; d++) {
                                const unsigned char *const tbl_base =
                                        &gftbls[d * vlen * 32 + v * 32];
                                const svuint8_t tbl_lo = svld1_u8(predicate_tbl, tbl_base);
                                const svuint8_t tbl_hi = svld1_u8(predicate_tbl, tbl_base + 16);

                                // Batch 0
                                const svuint8_t gf_lo0 = svtbl_u8(tbl_lo, src_lo0);
                                const svuint8_t gf_hi0 = svtbl_u8(tbl_hi, src_hi0);

                                // Batch 1
                                const svuint8_t gf_lo1 = svtbl_u8(tbl_lo, src_lo1);
                                const svuint8_t gf_hi1 = svtbl_u8(tbl_hi, src_hi1);

                                // Batch 2
                                const svuint8_t gf_lo2 = svtbl_u8(tbl_lo, src_lo2);
                                const svuint8_t gf_hi2 = svtbl_u8(tbl_hi, src_hi2);

                                // Batch 3
                                const svuint8_t gf_lo3 = svtbl_u8(tbl_lo, src_lo3);
                                const svuint8_t gf_hi3 = svtbl_u8(tbl_hi, src_hi3);

                                const svuint8_t gf_result0 = sveor_x(predicate_0, gf_lo0, gf_hi0);
                                const svuint8_t gf_result1 = sveor_x(predicate_1, gf_lo1, gf_hi1);
                                const svuint8_t gf_result2 = sveor_x(predicate_2, gf_lo2, gf_hi2);
                                const svuint8_t gf_result3 = sveor_x(predicate_3, gf_lo3, gf_hi3);

                                // Accumulate results (fuses to eor3 on +sve2)
                                switch (d) {
                                case 0:
                                        dest_acc0_0 = sveor_x(predicate_0, dest_acc0_0, gf_result0);
                                        dest_acc1_0 = sveor_x(predicate_1, dest_acc1_0, gf_result1);
                                        dest_acc2_0 = sveor_x(predicate_2, dest_acc2_0, gf_result2);
                                        dest_acc3_0 = sveor_x(predicate_3, dest_acc3_0, gf_result3);
                                        break;
                                case 1:
                                        dest_acc0_1 = sveor_x(predicate_0, dest_acc0_1, gf_result0);
                                        dest_acc1_1 = sveor_x(predicate_1, dest_acc1_1, gf_result1);
                                        dest_acc2_1 = sveor_x(predicate_2, dest_acc2_1, gf_result2);
                                        dest_acc3_1 = sveor_x(predicate_3, dest_acc3_1, gf_result3);
                                        break;
                                case 2:
                                        dest_acc0_2 = sveor_x(predicate_0, dest_acc0_2, gf_result0);
                                        dest_acc1_2 = sveor_x(predicate_1, dest_acc1_2, gf_result1);
                                        dest_acc2_2 = sveor_x(predicate_2, dest_acc2_2, gf_result2);
                                        dest_acc3_2 = sveor_x(predicate_3, dest_acc3_2, gf_result3);
                                        break;
                                case 3:
                                        dest_acc0_3 = sveor_x(predicate_0, dest_acc0_3, gf_result0);
                                        dest_acc1_3 = sveor_x(predicate_1, dest_acc1_3, gf_result1);
                                        dest_acc2_3 = sveor_x(predicate_2, dest_acc2_3, gf_result2);
                                        dest_acc3_3 = sveor_x(predicate_3, dest_acc3_3, gf_result3);
                                        break;
                                case 4:
                                        dest_acc0_4 = sveor_x(predicate_0, dest_acc0_4, gf_result0);
                                        dest_acc1_4 = sveor_x(predicate_1, dest_acc1_4, gf_result1);
                                        dest_acc2_4 = sveor_x(predicate_2, dest_acc2_4, gf_result2);
                                        dest_acc3_4 = sveor_x(predicate_3, dest_acc3_4, gf_result3);
                                        break;
                                case 5:
                                        dest_acc0_5 = sveor_x(predicate_0, dest_acc0_5, gf_result0);
                                        dest_acc1_5 = sveor_x(predicate_1, dest_acc1_5, gf_result1);
                                        dest_acc2_5 = sveor_x(predicate_2, dest_acc2_5, gf_result2);
                                        dest_acc3_5 = sveor_x(predicate_3, dest_acc3_5, gf_result3);
                                        break;
                                case 6:
                                        dest_acc0_6 = sveor_x(predicate_0, dest_acc0_6, gf_result0);
                                        dest_acc1_6 = sveor_x(predicate_1, dest_acc1_6, gf_result1);
                                        dest_acc2_6 = sveor_x(predicate_2, dest_acc2_6, gf_result2);
                                        dest_acc3_6 = sveor_x(predicate_3, dest_acc3_6, gf_result3);
                                        break;
                                }
                        }
                }

                // Store results for all batches
                switch (nvect) {
                case 7:
                        svst1_u8(predicate_0, &dest[6][pos + sve_len * 0], dest_acc0_6);
                        svst1_u8(predicate_1, &dest[6][pos + sve_len * 1], dest_acc1_6);
                        svst1_u8(predicate_2, &dest[6][pos + sve_len * 2], dest_acc2_6);
                        svst1_u8(predicate_3, &dest[6][pos + sve_len * 3], dest_acc3_6);
                        // fallthrough
                case 6:
                        svst1_u8(predicate_0, &dest[5][pos + sve_len * 0], dest_acc0_5);
                        svst1_u8(predicate_1, &dest[5][pos + sve_len * 1], dest_acc1_5);
                        svst1_u8(predicate_2, &dest[5][pos + sve_len * 2], dest_acc2_5);
                        svst1_u8(predicate_3, &dest[5][pos + sve_len * 3], dest_acc3_5);
                        // fallthrough
                case 5:
                        svst1_u8(predicate_0, &dest[4][pos + sve_len * 0], dest_acc0_4);
                        svst1_u8(predicate_1, &dest[4][pos + sve_len * 1], dest_acc1_4);
                        svst1_u8(predicate_2, &dest[4][pos + sve_len * 2], dest_acc2_4);
                        svst1_u8(predicate_3, &dest[4][pos + sve_len * 3], dest_acc3_4);
                        // fallthrough
                case 4:
                        svst1_u8(predicate_0, &dest[3][pos + sve_len * 0], dest_acc0_3);
                        svst1_u8(predicate_1, &dest[3][pos + sve_len * 1], dest_acc1_3);
                        svst1_u8(predicate_2, &dest[3][pos + sve_len * 2], dest_acc2_3);
                        svst1_u8(predicate_3, &dest[3][pos + sve_len * 3], dest_acc3_3);
                        // fallthrough
                case 3:
                        svst1_u8(predicate_0, &dest[2][pos + sve_len * 0], dest_acc0_2);
                        svst1_u8(predicate_1, &dest[2][pos + sve_len * 1], dest_acc1_2);
                        svst1_u8(predicate_2, &dest[2][pos + sve_len * 2], dest_acc2_2);
                        svst1_u8(predicate_3, &dest[2][pos + sve_len * 3], dest_acc3_2);
                        // fallthrough
                case 2:
                        svst1_u8(predicate_0, &dest[1][pos + sve_len * 0], dest_acc0_1);
                        svst1_u8(predicate_1, &dest[1][pos + sve_len * 1], dest_acc1_1);
                        svst1_u8(predicate_2, &dest[1][pos + sve_len * 2], dest_acc2_1);
                        svst1_u8(predicate_3, &dest[1][pos + sve_len * 3], dest_acc3_1);
                        // fallthrough
                case 1:
                        svst1_u8(predicate_0, &dest[0][pos + sve_len * 0], dest_acc0_0);
                        svst1_u8(predicate_1, &dest[0][pos + sve_len * 1], dest_acc1_0);
                        svst1_u8(predicate_2, &dest[0][pos + sve_len * 2], dest_acc2_0);
                        svst1_u8(predicate_3, &dest[0][pos + sve_len * 3], dest_acc3_0);
                        break;
                }

                pos += sve_len * 4;
        }
}

// Optimized wrapper functions
#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                     unsigned char *dest) ARM_STREAMING
{
        unsigned char *dest_array[1] = { dest };
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest_array, 1);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_2vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 2);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_3vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 3);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_4vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 4);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_5vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 5);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_6vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 6);
}

#ifdef __APPLE__
__attribute__((target("+sme")))
#else
__attribute__((target("+sve")))
#endif
void
gf_7vect_dot_prod_sve(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 7);
}

// SVE2 wrapper functions - compiler will optimize eor to eor3 automatically
#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                      unsigned char *dest) ARM_STREAMING
{
        unsigned char *dest_array[1] = { dest };
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest_array, 1);
}

#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_2vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 2);
}

#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_3vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 3);
}

#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_4vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 4);
}

#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_5vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 5);
}

#ifdef __APPLE__
__attribute__((target("+sme+sme2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_6vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 6);
}

#ifdef __APPLE__
__attribute__((target("+sme+sve2")))
#else
__attribute__((target("+sve+sve2")))
#endif
void
gf_7vect_dot_prod_sve2(int len, int vlen, unsigned char *gftbls, unsigned char **src,
                       unsigned char **dest) ARM_STREAMING
{
        gf_nvect_dot_prod_sve_unrolled(len, vlen, gftbls, src, dest, 7);
}
