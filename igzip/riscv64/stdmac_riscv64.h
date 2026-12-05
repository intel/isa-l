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
#ifndef __STDMAC_RISCV64_H__
#define __STDMAC_RISCV64_H__

#ifdef __ASSEMBLY__

# Save ra + s2..s7 only. 64-byte frame, 16-byte aligned.
# For leaf functions that use no other callee-saved registers.
.macro push_stack_light
	addi	sp, sp, -64
	sd	ra,  56(sp)
	sd	s2,  48(sp)
	sd	s3,  40(sp)
	sd	s4,  32(sp)
	sd	s5,  24(sp)
	sd	s6,  16(sp)
	sd	s7,  8(sp)
.endm

.macro pop_stack_light
	ld	ra,  56(sp)
	ld	s2,  48(sp)
	ld	s3,  40(sp)
	ld	s4,  32(sp)
	ld	s5,  24(sp)
	ld	s6,  16(sp)
	ld	s7,  8(sp)
	addi	sp, sp, 64
.endm

#endif /* __ASSEMBLY__ */
#endif /* __STDMAC_RISCV64_H__ */
