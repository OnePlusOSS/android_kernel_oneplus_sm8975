/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mru_workaround.h — Dummy-copy workaround for hardware literal-string
 *                    termination bug.
 *
 * Background
 * ----------
 * The QPaCE hardware compressor forces termination of a literal string when
 * it reaches the maximum length (~333 bytes).  The forced termination emits a
 * dummy copy (MRU-I) token to break the string, but this token is not always
 * properly masked from the decompressed output, causing data corruption.
 *
 * Workaround
 * ----------
 * Before compression, replicate buf[i-1] → buf[i] at every position
 * i = 332, 664, 996, … (stride 332, 0-indexed).  This guarantees the encoder
 * always finds an MRU-I match before the literal string reaches the maximum
 * length, so the hardware forced-termination path is never exercised.
 *
 * The original bytes at the clobbered positions are saved into a small array
 * (at most 12 bytes for a 4096-byte page) and restored after decompression,
 * making the workaround fully transparent to the caller.
 *
 * Stride choice: 332 (not 333)
 * -----------------------------
 * Using stride 332 satisfies the ≤333-byte constraint and has the additional
 * property that for every clobbered position i, both buf[i-1] and buf[i] lie
 * in the same 8-byte aligned word and the same 64-byte cache line.  With
 * stride 333, position 1664 (= 26×64) would cross a cache-line boundary.
 */

#pragma once
#include <asm/page.h>
#include <linux/sizes.h>
#include <linux/types.h>

/* Maximum number of clobbered bytes per page (stride 332, varies by PAGE_SIZE). */
#if PAGE_SIZE == SZ_4K
#define MRU_WORKAROUND_MAX_SAVED 12
#elif PAGE_SIZE == SZ_16K
#define MRU_WORKAROUND_MAX_SAVED 49
#else
#define MRU_WORKAROUND_MAX_SAVED 0
#endif

/* Stride between clobbered positions (must be ≤ 333). */
#define MRU_WORKAROUND_STRIDE 332

/*
 * mru_workaround_apply() — clobber bytes and save originals.
 *
 * For each position i = (STRIDE-1), (2*STRIDE-1), … that is < size:
 *   saved[n++] = buf[i];
 *   buf[i]     = buf[i-1];
 */
static inline void mru_workaround_apply(u8 *buf, int size, u8 *saved)
{
	int n = 0;
	int i;

	for (i = MRU_WORKAROUND_STRIDE - 1; i < size; i += MRU_WORKAROUND_STRIDE) {
		saved[n++] = buf[i];
		buf[i]     = buf[i - 1];
	}
}

/*
 * mru_workaround_restore() — put back the original bytes.
 *
 * Must be called with the same buf and size as the matching apply() call.
 */
static inline void mru_workaround_restore(u8 *buf, int size, const u8 *saved)
{
	int n = 0;
	int i;

	for (i = MRU_WORKAROUND_STRIDE - 1; i < size; i += MRU_WORKAROUND_STRIDE)
		buf[i] = saved[n++];
}
