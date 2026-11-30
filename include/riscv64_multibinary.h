/**********************************************************************
  Copyright (c) 2025-2026 Institute of Software Chinese Academy of Sciences (ISCAS).

  Redistribution and use in source and binary forms, with or without
  modification, are permitted provided that the following conditions
  are met:
    * Redistributions of source code must retain the above copyright
      notice, this list of conditions and the following disclaimer.
    * Redistributions in binary form must reproduce the above copyright
      notice, this list of conditions and the following disclaimer in
      the documentation and/or other materials provided with the
      distribution.
    * Neither the name of ISCAS nor the names of its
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
#ifndef __RISCV_MULTIBINARY_H__
#define __RISCV_MULTIBINARY_H__
#ifndef __riscv
#error "This file is for riscv only"
#endif

#ifdef __ASSEMBLY__

/**
 * # mbin_interface : the wrapper layer for ISA-L API
 *
 * ## references:
 * * aarch64_multibinary.h
 * ## Usage:
 *
 * 	1. Define dispatcher function
 * 	2. name must be \name\()_dispatcher
 * 	3. Prototype should be *"void * \name\()_dispatcher"*
 * 	4. The dispatcher should return the right function pointer , revision and a string information .
 * 	5. The stack pointer sp must be 16-byte aligned under the standard RISC-V psABI.
 *     So we set aside 80 as multiple of 16-byte for stack alignment even we don't use all of them.
 **/
.macro mbin_interface name:req
	.section .data
	.align 3
	.global \name\()_dispatcher_info
	.type \name\()_dispatcher_info, @object
\name\()_dispatcher_info:
	.quad \name\()_mbinit
	.section .text
	.global \name\()_mbinit
\name\()_mbinit:
	addi        sp, sp, -80
	sd          ra, 64(sp)
	sd          a0, 0(sp)
	sd          a1, 8(sp)
	sd          a2, 16(sp)
	sd          a3, 24(sp)
	sd          a4, 32(sp)
	sd          a5, 40(sp)
	sd          a6, 48(sp)
	sd          a7, 56(sp)
	call        \name\()_dispatcher
	mv          t2, a0
	la          t0, \name\()_dispatcher_info
	sd          a0, 0(t0)
	ld          ra, 64(sp)
	ld          a0, 0(sp)
	ld          a1, 8(sp)
	ld          a2, 16(sp)
	ld          a3, 24(sp)
	ld          a4, 32(sp)
	ld          a5, 40(sp)
	ld          a6, 48(sp)
	ld          a7, 56(sp)
	addi        sp, sp, 80
	jr          t2
.global \name\()
.type \name,%function
\name\():
	la          t0, \name\()_dispatcher_info
	ld          t1, 0(t0)
	jr          t1
.size \name,. - \name
.endm

/**
 * mbin_interface_base is used for the interfaces which have only
 * noarch implementation
 */
.macro mbin_interface_base name:req, base:req
	.extern \base
	.data
	.align 3
	.global \name\()_dispatcher_info
	.type \name\()_dispatcher_info, @object
\name\()_dispatcher_info:
	.dword \base
	.text
	.global \name
	.type \name, @function
\name:
	la      t0, \name\()_dispatcher_info
	ld      t0, (t0)
	jr      t0
.endm
#else /* __ASSEMBLY__ */
#include <sys/auxv.h>
#if HAVE_SYS_HWPROBE_H
#include <sys/hwprobe.h>
#elif HAVE_ASM_HWPROBE_H
#include <asm/hwprobe.h>
#endif
#include <unistd.h>
#include <sys/syscall.h>
#include <string.h>
#define HWCAP_RV(letter) (1ul << ((letter) - 'A'))

#if HAVE_SYS_HWPROBE_H || HAVE_ASM_HWPROBE_H

	#if !HAVE_SYS_HWPROBE_H
		/* Define our own __riscv_hwprobe() wrapper when only asm/hwprobe.h is available */
		static inline int __riscv_hwprobe(struct riscv_hwprobe *pairs, size_t pair_count,
							size_t cpu_count, unsigned long *cpus,
							unsigned int flags)
		{
			return syscall(__NR_riscv_hwprobe, pairs, pair_count, cpu_count,
						cpus, flags);
		}
	#endif

	#define INIT_PROBE_STRUCT()    \
		(struct riscv_hwprobe){    \
			.key = RISCV_HWPROBE_KEY_IMA_EXT_0 \
		}

	#if HAVE_ZBC && HAVE_ZBB && HAVE_ZVBC
	#define EXT_CODE(ext) ( \
		strcmp(ext, "ZBC")  == 0 ? RISCV_HWPROBE_EXT_ZBC  : \
		strcmp(ext, "ZBB")  == 0 ? RISCV_HWPROBE_EXT_ZBB  : \
		strcmp(ext, "ZVBC") == 0 ? RISCV_HWPROBE_EXT_ZVBC : \
		-1)

	static inline int check_riscv_extensions(const char **extensions, size_t count)
	{
		struct riscv_hwprobe _probe = INIT_PROBE_STRUCT();
		__riscv_hwprobe(&_probe, 1, 0, NULL, 0);
		for (size_t i = 0; i < count; i++) {
			if (!(_probe.value & EXT_CODE(extensions[i]))) {
				return 0;
			}
		}
		return 1;
	}

	#define CHECK_RISCV_EXTENSIONS(...) \
		check_riscv_extensions((const char*[]){ __VA_ARGS__ }, \
								sizeof((const char*[]){ __VA_ARGS__ })/sizeof(const char*))
	#endif
#endif

#define DEFINE_INTERFACE_DISPATCHER(name)                               \
	void * name##_dispatcher(void)

#endif /* __ASSEMBLY__ */
#endif /* __RISCV_MULTIBINARY_H__ */
