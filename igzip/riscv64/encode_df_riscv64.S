/**********************************************************************
  Copyright (c) 2026 ZTE Corporation.

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in
      the documentation and/or other materials provided with the
      distribution.
    * Neither the name of ZTE Corporation nor the names of its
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

	.text
	.align	2

#include "lz0a_const_riscv64.h"
#include "data_struct_riscv64.h"
#include "stdmac_riscv64.h"

#define next_in		a0
#define end_in		a1
#define bb		s2
#define hufftables	s3
#define out_buf		s4
#define out_end		s5
#define m_bits		s6
#define m_bit_count	s7

# temps: t0 lit_code_and_extra  t1 dist_lit  t2 dist_extra  t3 tmp0/m_bits_new
#        t4 byte_count  t5 l_length  t6 d_length  a4 code_sum  a5 count_sum  a6 d_extra
	.global	encode_deflate_icf_riscv64
	.type	encode_deflate_icf_riscv64, @function

encode_deflate_icf_riscv64:
	bgeu	next_in, end_in, .Ldone	/* next_in >= end_in -> done (no save)	*/
	push_stack_light
	mv	bb, a2				/* bb				*/
	mv	hufftables, a3			/* hufftables			*/
	ld	out_buf, _m_out_buf(bb)		/* bb_out_buf			*/
	ld	out_end, _m_out_end(bb)		/* bb_out_end			*/
	lwu	m_bit_count, _m_bit_count(bb)	/* bb_bit_count			*/
	ld	m_bits, _m_bits(bb)		/* bb_bits			*/

	.align 3
.Lloop:
	bltu	out_end, out_buf, .Lexit	/* is_full			*/
	lwu	t1, 0(next_in)			/* dist_lit = full token	*/
	addi	next_in, next_in, 4		/* next_in += 4			*/
	andi	t0, t1, 1023			/* lit_len = token & 0x3ff	*/
	srli	t2, t1, 19			/* dist_extra = token[19:31] (13 bits)	*/
	srli	t1, t1, 10			/* dist = token >> 10		*/
	addi	t0, t0, 31			/* lit_len + 31 (skip dist table)	*/
	andi	t1, t1, 0x1ff			/* & 0x1ff			*/

	slli	t3, t0, 2			/* tmp0 = &lit_len_entry	*/
	add	t3, hufftables, t3
	lwu	t0, 0(t3)			/* lit_len entry (overwrites idx)	*/
	lbu	t5, 3(t3)			/* l_length			*/
	slli	t0, t0, 40			/* keep low 24 bits on RV64 (== & 0xffffff)	*/
	srli	t0, t0, 40
	slli	a6, t1, 2			/* &dist_entry			*/
	add	a6, hufftables, a6
	lhu	a4, 0(a6)			/* code_sum = dist code		*/
	lbu	t6, 3(a6)			/* d_length			*/
	lbu	a6, 2(a6)			/* d_extra_bit_count		*/

	add	t5, t5, m_bit_count		/* l_length += bb_bit_count	*/
	sll	t3, t0, m_bit_count		/* tmp0 = code << bb_bit_count	*/
	add	m_bit_count, t6, t5		/* bb_bit_count = d_length + l_length	*/
	sll	a4, a4, t5			/* code_sum <<= l_length	*/
	or	a4, a4, t3
	add	a5, a6, m_bit_count		/* count_sum = extra + bb_bit_count	*/
	sll	t2, t2, m_bit_count		/* dist_extra << bb_bit_count	*/
	or	t3, a4, t2
	or	t3, t3, m_bits			/* m_bits_new			*/
	sd	t3, 0(out_buf)			/* speculative write to out buf	*/

	andi	t4, a5, -8			/* whole bytes, in bits		*/
	srl	t3, t3, t4			/* drop bits already written	*/
	srli	t4, t4, 3			/* byte count			*/
	add	out_buf, out_buf, t4
	andi	m_bit_count, a5, 7		/* remaining bits (< 8)		*/
	mv	m_bits, t3

	bgtu	end_in, next_in, .Lloop		/* end_in > next_in -> loop	*/

.Lexit:
	sd	m_bits, _m_bits(bb)
	sw	m_bit_count, _m_bit_count(bb)
	sd	out_buf, _m_out_buf(bb)
	pop_stack_light
.Ldone:
	ret
	.size	encode_deflate_icf_riscv64, .-encode_deflate_icf_riscv64
