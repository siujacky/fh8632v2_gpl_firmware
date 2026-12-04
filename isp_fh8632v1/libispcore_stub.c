/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Minimal libispcore.so companion for Fullhan FH8632V2 ISP v1.
 * Satisfies majestic's DT_NEEDED: libispcore.so while the full ISP v1
 * implementation lives cleanly in libisp.so.
 */
#include <stdio.h>

const char *isp_core_version(int print_en)
{
	static const char ver[] = "[ispcore] FH8632V2 ISP v1 clean-room core 1.0";
	if (print_en)
		puts(ver);
	return ver;
}
