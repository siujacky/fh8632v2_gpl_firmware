/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Clean-room MIPI CSI-2 / D-PHY initialization library for Fullhan FH8632V2
 * (FH8833 / 0x46488302).
 *
 * Includes the FH8632V2-specific PMU+0x2C (mipi_pix_clk divider) setup that
 * OpenIPC's FH8856 libmipi.so omits.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "mipi/mipi_ctrl.h"

#define PMU_PHYS_BASE       0xF0000000u
#define MIPI_WRAP_PHYS_BASE 0xF1000000u
#define MIPI_CSI_PHYS_BASE  0xF1100000u

static int mipi_mm_fd = -1;
static volatile uint32_t *pmu_base = NULL;
static volatile uint32_t *wrap_base = NULL;
static volatile uint32_t *csi_base = NULL;
static void *pmu_map_base = NULL, *wrap_map_base = NULL, *csi_map_base = NULL;
static size_t pmu_map_len = 0, wrap_map_len = 0, csi_map_len = 0;

static int map_region(uint32_t phys, size_t len, volatile uint32_t **out,
		      void **out_base, size_t *out_len)
{
	void *p;
	size_t page = (size_t)sysconf(_SC_PAGESIZE);
	uint32_t aligned = phys & ~(uint32_t)(page - 1);
	uint32_t off = phys - aligned;

	if (mipi_mm_fd < 0) {
		mipi_mm_fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
		if (mipi_mm_fd < 0) {
			perror("mipi: open(/dev/mem)");
			return -1;
		}
	}
	/* Bypass majestic's 32-bit uClibc mmap() interposer by invoking SYS_mmap2 directly */
	p = (void *)(uintptr_t)syscall(SYS_mmap2, NULL, off + len,
				       PROT_READ | PROT_WRITE, MAP_SHARED,
				       mipi_mm_fd, (unsigned long)(aligned >> 12));
	if (p == MAP_FAILED || (uintptr_t)p > (uintptr_t)-4096u) {
		perror("mipi: SYS_mmap2");
		return -1;
	}
	*out_base = p;
	*out_len = off + len;
	*out = (volatile uint32_t *)((uintptr_t)p + off);
	return 0;
}

static inline uint32_t r32(volatile uint32_t *b, uint32_t off)
{
	return b[off >> 2];
}

static inline void w32(volatile uint32_t *b, uint32_t off, uint32_t v)
{
	b[off >> 2] = v;
}

char *FH_MIPI_Version(unsigned int print_en)
{
	static char ver[] = "[mipi] FH8632V2 clean-room libmipi v1.0";
	if (print_en)
		puts(ver);
	return ver;
}

char *get_mipi_version(unsigned int print_en)
{
	return FH_MIPI_Version(print_en);
}

int mipi_mm_close(void)
{
	if (pmu_map_base)  { munmap(pmu_map_base,  pmu_map_len);  pmu_map_base = NULL;  pmu_map_len = 0;  pmu_base = NULL; }
	if (wrap_map_base) { munmap(wrap_map_base, wrap_map_len); wrap_map_base = NULL; wrap_map_len = 0; wrap_base = NULL; }
	if (csi_map_base)  { munmap(csi_map_base,  csi_map_len);  csi_map_base = NULL;  csi_map_len = 0;  csi_base = NULL; }
	if (mipi_mm_fd >= 0) { close(mipi_mm_fd); mipi_mm_fd = -1; }
	return 0;
}

int mipi_mm_init(void)
{
	if (pmu_base && wrap_base && csi_base)
		return 0;
	if (!pmu_base && map_region(PMU_PHYS_BASE, 0x100, &pmu_base, &pmu_map_base, &pmu_map_len) != 0)
		goto fail;
	if (!wrap_base && map_region(MIPI_WRAP_PHYS_BASE, 0x100, &wrap_base, &wrap_map_base, &wrap_map_len) != 0)
		goto fail;
	if (!csi_base && map_region(MIPI_CSI_PHYS_BASE, 0x200, &csi_base, &csi_map_base, &csi_map_len) != 0)
		goto fail;
	return 0;
fail:
	mipi_mm_close();
	return -1;
}

void mipi_init(struct mipi_conf *conf)
{
	uint32_t v, lanes;

	if (!conf)
		return;
	if (mipi_mm_init() != 0)
		return;

	/* 1. PMU clock & MIPI pad setup (FH8632V2 exact sequence) */
	v = r32(pmu_base, 0x0c);
	v |= (1u << 16);
	w32(pmu_base, 0x0c, v);

	/* Ungate MIPI DPHY + ISP clocks in PMU_CLK_GATE (+0x1c) */
	v = r32(pmu_base, 0x1c);
	v &= ~(1u << 20); /* mipi_dphy_clk */
	v &= ~(1u << 22); /* pix_clk */
	v &= ~(1u << 0);  /* isp_aclk */
	w32(pmu_base, 0x1c, v);

	/* Select MIPI pixel clock source in PMU_CLK_SEL (+0x20) */
	v = r32(pmu_base, 0x20);
	v &= ~(0xFF000030u);
	v |= 0x20u;
	w32(pmu_base, 0x20, v);

	/* FH8632V2 mipi_pix_clk divider in PMU_CLK_DIV2 (+0x2c) = 1 */
	v = r32(pmu_base, 0x2c);
	v &= ~0x0F000000u;
	v |= 0x01000000u;
	w32(pmu_base, 0x2c, v);
	usleep(100);

	/* 2. Synopsys DWC MIPI CSI-2 Host + D-PHY test-interface programming */
	w32(csi_base, 0x54, 0x0);
	w32(csi_base, 0x50, 0x1);
	w32(csi_base, 0x40, 0x1);
	w32(csi_base, 0x44, 0x1);
	w32(csi_base, 0x08, 0xFFFFFFFFu);

	/* Test reg 0x34 = 0x14, test reg 0x44 = (frq_range << 1) */
	w32(csi_base, 0x50, 0x0);
	w32(csi_base, 0x50, 0x0);
	w32(csi_base, 0x54, 0x00010034u);
	w32(csi_base, 0x50, 0x2);
	w32(csi_base, 0x50, 0x0);
	w32(csi_base, 0x54, 0x14u);
	w32(csi_base, 0x50, 0x2);
	w32(csi_base, 0x50, 0x0);
	w32(csi_base, 0x54, 0x00010044u);
	w32(csi_base, 0x50, 0x2);
	w32(csi_base, 0x50, 0x0);
	w32(csi_base, 0x54, ((uint32_t)conf->frq_range) << 1);
	w32(csi_base, 0x50, 0x2);
	w32(csi_base, 0x50, 0x0);
	usleep(100);

	/* Lane count (N_LANES register +0x04: 0=1lane, 1=2lanes, 3=4lanes) */
	lanes = 1;
	if (conf->lane_num == 1)
		lanes = 0;
	else if (conf->lane_num == 2)
		lanes = 1;
	else if (conf->lane_num == 4)
		lanes = 3;
	w32(csi_base, 0x04, lanes);

	/* Mask CSI-2 interrupts */
	w32(csi_base, 0xe4, 0xFFFFFFFFu);
	w32(csi_base, 0xf4, 0xFFFFFFFFu);
	w32(csi_base, 0x104, 0xFFFFFFFFu);
	w32(csi_base, 0x114, 0xFFFFFFFFu);
	w32(csi_base, 0x124, 0xFFFFFFFFu);
	w32(csi_base, 0x134, 0xFFFFFFFFu);

	/* 3. Fullhan MIPI wrapper (+0xF1000000) */
	v = r32(wrap_base, 0x00);
	if (conf->lf_vc_id == 0xff) {
		v &= ~0x7u;
		v |= ((uint32_t)conf->raw_type & 0x3u);
		v |= (((uint32_t)conf->sensor_mode & 0x1u) << 2);
	} else {
		uint32_t vc_en = (conf->lf_vc_id != 0) ? 0x10000u : 0u;
		v &= 0x3f8u;
		v |= ((uint32_t)conf->raw_type & 0x3u);
		v |= (((uint32_t)conf->sensor_mode & 0x1u) << 2);
		v |= (((uint32_t)conf->sf_vc_id & 0x3u) << 12);
		v |= vc_en;
	}
	w32(wrap_base, 0x00, v);
	w32(wrap_base, 0x04, 1u);

	fprintf(stderr, "[fh8632-mipi] init ok: lanes=%d raw=%d mode=%d frq=%d pmu2c=0x%08x wrap0=0x%08x\n",
		(int)conf->lane_num, (int)conf->raw_type, (int)conf->sensor_mode,
		(int)conf->frq_range, r32(pmu_base, 0x2c), r32(wrap_base, 0x00));
}
