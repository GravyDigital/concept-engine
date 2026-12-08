/**************************************************************************/
/*  cpu_feature_validation.c                                              */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include <windows.h>
#ifdef _MSC_VER
#include <intrin.h> // For builtin __cpuid.
#else
void __cpuid(int *r_cpuinfo, int p_info) {
	// Note: Some compilers have a buggy `__cpuid` intrinsic, using inline assembly (based on LLVM-20 implementation) instead.
	__asm__ __volatile__(
			"xchgq %%rbx, %q1;"
			"cpuid;"
			"xchgq %%rbx, %q1;"
			: "=a"(r_cpuinfo[0]), "=r"(r_cpuinfo[1]), "=c"(r_cpuinfo[2]), "=d"(r_cpuinfo[3])
			: "0"(p_info));
}
#endif

#ifndef PF_SSE4_2_INSTRUCTIONS_AVAILABLE
#define PF_SSE4_2_INSTRUCTIONS_AVAILABLE 38
#endif

#ifdef WINDOWS_SUBSYSTEM_CONSOLE
extern int WINAPI mainCRTStartup();
#else
extern int WINAPI WinMainCRTStartup();
#endif

#if defined(__GNUC__) || defined(__clang__)
extern int WINAPI ShimMainCRTStartup() __attribute__((used));
#endif

#ifdef GODOT_REQUIRE_AVX2
#ifdef _MSC_VER
#define GODOT_XGETBV0() _xgetbv(0)
#else
static unsigned long long GODOT_XGETBV0(void) {
	unsigned int eax, edx;
	__asm__ __volatile__("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
	return ((unsigned long long)edx << 32) | eax;
}
#endif

#ifndef _MSC_VER
static void __cpuidex(int *r_cpuinfo, int p_info, int p_subleaf) {
	__asm__ __volatile__(
			"xchgq %%rbx, %q1;"
			"cpuid;"
			"xchgq %%rbx, %q1;"
			: "=a"(r_cpuinfo[0]), "=r"(r_cpuinfo[1]), "=c"(r_cpuinfo[2]), "=d"(r_cpuinfo[3])
			: "0"(p_info), "2"(p_subleaf));
}
#endif

// Everything an /arch:AVX2 (or -mavx2 -mfma -mbmi -mbmi2 -mf16c -mlzcnt -mmovbe) build may use,
// plus the OS saving the YMM registers.
static BOOL godot_cpu_has_avx2_baseline(void) {
	int info[4];
	__cpuid(info, 0);
	const int max_leaf = info[0];
	if (max_leaf < 7) {
		return FALSE;
	}
	__cpuid(info, 1);
	const int ecx1 = info[2];
	const BOOL fma = (ecx1 & (1 << 12)) != 0;
	const BOOL movbe = (ecx1 & (1 << 22)) != 0;
	const BOOL popcnt = (ecx1 & (1 << 23)) != 0;
	const BOOL osxsave = (ecx1 & (1 << 27)) != 0;
	const BOOL avx = (ecx1 & (1 << 28)) != 0;
	const BOOL f16c = (ecx1 & (1 << 29)) != 0;
	if (!(fma && movbe && popcnt && osxsave && avx && f16c)) {
		return FALSE;
	}
	if ((GODOT_XGETBV0() & 0x6) != 0x6) {
		return FALSE; // OS does not save XMM/YMM state.
	}
	__cpuidex(info, 7, 0);
	const int ebx7 = info[1];
	const BOOL bmi1 = (ebx7 & (1 << 3)) != 0;
	const BOOL avx2 = (ebx7 & (1 << 5)) != 0;
	const BOOL bmi2 = (ebx7 & (1 << 8)) != 0;
	if (!(bmi1 && avx2 && bmi2)) {
		return FALSE;
	}
	__cpuid(info, 0x80000000);
	if ((unsigned int)info[0] < 0x80000001u) {
		return FALSE;
	}
	__cpuid(info, 0x80000001);
	return (info[2] & (1 << 5)) != 0; // LZCNT (ABM).
}
#endif

extern int WINAPI ShimMainCRTStartup() {
	BOOL win_sse42_supported = FALSE;
	BOOL cpuid_sse42_supported = FALSE;

	int cpuinfo[4];
	__cpuid(cpuinfo, 0x01);

	win_sse42_supported = IsProcessorFeaturePresent(PF_SSE4_2_INSTRUCTIONS_AVAILABLE);
	cpuid_sse42_supported = cpuinfo[2] & (1 << 20);

#ifdef GODOT_REQUIRE_AVX2
	if (!godot_cpu_has_avx2_baseline()) {
		MessageBoxW(NULL, L"This build needs a CPU with AVX2 (Intel 4th generation Core / AMD Ryzen or newer).", L"Godot Engine", MB_OK | MB_ICONEXCLAMATION | MB_TASKMODAL);
		return -1;
	}
#endif

	if (win_sse42_supported || cpuid_sse42_supported) {
#ifdef WINDOWS_SUBSYSTEM_CONSOLE
		return mainCRTStartup();
#else
		return WinMainCRTStartup();
#endif
	} else {
		MessageBoxW(NULL, L"A CPU with SSE4.2 instruction set support is required.", L"Godot Engine", MB_OK | MB_ICONEXCLAMATION | MB_TASKMODAL);
		return -1;
	}
}
