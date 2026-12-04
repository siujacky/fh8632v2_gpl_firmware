/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * Clean-room Fullhan FH8632V2 (FH8833 / 0x46488302) ISP v1 userspace library
 * (libisp.so) for OpenIPC majestic + Fullhan FH8632_IPC_V1.1 isp.ko.
 *
 * Implements the ISP v1 hardware pipeline (ISPP @ 0xE8400000, ISPF @ 0xE8500000,
 * mode=0 triple-buffered circular ISPP + 2-block 1040x1080 ISPF with 160-px
 * horizontal overlap, Package DMA descriptors, NR3D ECDC, and clean-room AE/AWB).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "isp/isp_api.h"
#include "isp/isp_common.h"
#include "isp/isp_sensor_if.h"
#include "types/bufCtrl.h"

/* Hardware base addresses (FH8632V2 ISP v1) */
#define ISPP_PHYS_BASE       0xE8400000u
#define ISPP_MAP_SIZE        0x2300u
#define ISPF_PHYS_BASE       0xE8500000u
#define ISPF_MAP_SIZE        0xA000u

/* /dev/isp ioctl commands (Fullhan FH8632_IPC_V1.1 isp.ko) */
#define ISP_IOC_GET_STAT_OFF 0x80046905u
#define ISP_IOC_WAIT_ISPF    0x40046907u
#define ISP_IOC_WAIT_ISPP    0x40046908u
#define ISP_IOC_START        0x0000690au
#define ISP_IOC_SWAP         0x0000690bu
#define ISP_IOC_GET_FRMRATE  0x8010690eu
#define ISP_IOC_SET_CIS_CLK  0x4004690fu
#define ISP_IOC_SET_MEM      0x40016921u
#define ISP_IOC_SET_MODE     0x40016922u
#define ISP_IOC_STOP         0x00006923u
#define ISP_IOC_GET_MOD_SEL  0x80206927u

#define STAT_UNIT_SIZE       0x4940u  /* 18,752 bytes per stat slot */
#define STAT_SLOTS_MODE0     5u       /* 5 * 0x4940 = 0x16e40 bytes */
#define LSC_BUF_SIZE         0x8600u  /* 34,304 bytes, 64 KiB aligned */

typedef struct {
	uint32_t paddr;
	void    *vaddr;
	uint32_t size;
} isp_buf_t;

typedef struct {
	int                  isp_fd;
	int                  mem_fd;
	volatile uint32_t   *ispp;
	volatile uint32_t   *ispf;
	void                *ispp_map_base;
	size_t               ispp_map_len;
	void                *ispf_map_base;
	size_t               ispf_map_len;

	MEM_DESC             vmm_pool;
	uint32_t             pool_off;
	int                  vmm_allocated;

	isp_buf_t            ispp_pkg;
	isp_buf_t            ispf_pkg;
	isp_buf_t            ipb_pkg0;
	isp_buf_t            ipb_pkg1;
	isp_buf_t            stat_buf;
	isp_buf_t            ispp_vbuf[3];
	isp_buf_t            nr3d_data[2];
	isp_buf_t            nr3d_coeff[2];
	isp_buf_t            lsc_buf;

	uint32_t             max_w;
	uint32_t             max_h;
	uint32_t             mode;       /* 0 = circular 2-block mode */
	uint32_t             comp_bits;  /* 6 = ECDC 6-bit */
	uint32_t             num_vbufs;  /* 3 = triple circular buffer */
	uint32_t             mod_sel[8];

	struct isp_sensor_if *sensor;
	ISP_VI_ATTR_S        vi_attr;
	int                  vi_mode;    /* 5 = MIPI */
	int                  inited;
	int                  started;
	int                  paused;

	/* Tuning blob storage (supports both 2292-byte ISP v1 & 2640-byte hex) */
	uint8_t              param_buf[4096];
	uint32_t             param_size;

	/* Clean-room 3A state */
	uint32_t             ae_intt;    /* integration lines (1..1115) */
	uint32_t             ae_gain;    /* U10.6 gain (0x40 = 1x) */
	uint32_t             ae_target;  /* target 10-bit luma (default 140) */
	int                  ae_en;
	uint32_t             wb_r;       /* Q9 gain (0x200 = 1.0x) */
	uint32_t             wb_g;
	uint32_t             wb_b;
	uint32_t             frame_cnt;
	ISP_SAT_CFG          sat_cfg;
	int                  mirror;
	int                  flip;
} ispv1_ctx_t;

static ispv1_ctx_t g_isp = {
	.isp_fd    = -1,
	.mem_fd    = -1,
	.max_w     = 1920,
	.max_h     = 1080,
	.mode      = 0,
	.comp_bits = 6,
	.num_vbufs = 3,
	.vi_mode   = 5,
	.ae_intt   = 600u << 4, /* MIS2008 U28.4 fixed-point (lines << 4) */
	.ae_gain   = 0x80,      /* 2.0x initial gain (0x40 = 1.0x) */
	.ae_target = 60,        /* linear 8-bit target (~240/1023 linear -> ~125/255 sRGB 2.2) */
	.ae_en     = 1,
	.wb_r      = 0x200,
	.wb_g      = 0x200,
	.wb_b      = 0x200,
};

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static inline uint32_t r32(volatile uint32_t *base, uint32_t off)
{
	return base[off >> 2];
}

static inline void w32(volatile uint32_t *base, uint32_t off, uint32_t val)
{
	base[off >> 2] = val;
}

static inline uint32_t *p32(void *base, uint32_t off)
{
	return (uint32_t *)((uintptr_t)base + off);
}

static int ispv1_mmap_io(uint32_t phys, size_t size,
			 volatile uint32_t **out_ptr,
			 void **out_map_base, size_t *out_map_len)
{
	size_t page = (size_t)sysconf(_SC_PAGESIZE);
	uint32_t aligned = phys & ~(uint32_t)(page - 1);
	uint32_t off = phys - aligned;
	void *p;

	if (g_isp.mem_fd < 0) {
		g_isp.mem_fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
		if (g_isp.mem_fd < 0) {
			perror("[fh8632-ispv1] open(/dev/mem)");
			return -1;
		}
	}
	/* Bypass majestic's 32-bit uClibc mmap() interposer by invoking SYS_mmap2 directly */
	p = (void *)(uintptr_t)syscall(SYS_mmap2, NULL, off + size,
				       PROT_READ | PROT_WRITE, MAP_SHARED,
				       g_isp.mem_fd, (unsigned long)(aligned >> 12));
	if (p == MAP_FAILED || (uintptr_t)p > (uintptr_t)-4096u) {
		perror("[fh8632-ispv1] SYS_mmap2");
		return -1;
	}
	*out_map_base = p;
	*out_map_len = off + size;
	*out_ptr = (volatile uint32_t *)((uintptr_t)p + off);
	return 0;
}

static int ispv1_pool_alloc(isp_buf_t *out, uint32_t size, uint32_t align)
{
	uint64_t off = g_isp.pool_off;
	if (align < 1)
		align = 1;
	off = (off + (uint64_t)align - 1u) & ~((uint64_t)align - 1u);
	if (off > g_isp.vmm_pool.size || (uint64_t)size > (uint64_t)g_isp.vmm_pool.size - off) {
		fprintf(stderr, "[fh8632-ispv1] VMM pool overflow: need 0x%llx > 0x%x\n",
			(unsigned long long)(off + size), g_isp.vmm_pool.size);
		return -1;
	}
	out->paddr = g_isp.vmm_pool.base + (uint32_t)off;
	out->vaddr = (void *)((uintptr_t)g_isp.vmm_pool.vbase + (size_t)off);
	out->size  = size;
	memset(out->vaddr, 0, size);
	g_isp.pool_off = (uint32_t)(off + size);
	return 0;
}

/* ============================================================================
 * FH8632V2 ISP v1 Hardware Pipeline Initialization (ISPP + ISPF + Package DMA)
 * ============================================================================ */

static void ispv1_pkg_init(void)
{
	uint32_t *ispp_p = (uint32_t *)g_isp.ispp_pkg.vaddr;
	uint32_t *ispf_p = (uint32_t *)g_isp.ispf_pkg.vaddr;
	uint32_t *ipb0_p = (uint32_t *)g_isp.ipb_pkg0.vaddr;
	uint32_t *ipb1_p = (uint32_t *)g_isp.ipb_pkg1.vaddr;

	/* ISPP self-loop package link */
	*p32(ispp_p, 0x004) = g_isp.ispp_pkg.paddr;
	w32(g_isp.ispp, 0x048, g_isp.ispp_pkg.paddr);

	/* Mode 0 (2-block circular): IPF links ispf_pkg <-> ipb_pkg0 */
	*p32(ispf_p, 0x004) = g_isp.ipb_pkg0.paddr;
	w32(g_isp.ispf, 0x048, g_isp.ipb_pkg0.paddr);
	*p32(ipb0_p, 0x004) = g_isp.ispf_pkg.paddr;

	/* IPB links (ispf_pkg + 0x220) <-> ipb_pkg1 */
	*p32(ispf_p, 0x224) = g_isp.ipb_pkg1.paddr;
	w32(g_isp.ispf, 0x620, g_isp.ipb_pkg1.paddr);
	*p32(ipb1_p, 0x004) = g_isp.ispf_pkg.paddr + 0x220u;

	/* ISPP package headers (8-byte aligned!): (cont<<31)|(nwords<<24)|(reg_off>>2) */
	*p32(ispp_p, 0x000) = 0xa8000012u; /* 40 words @ 0x048 (0xa0 B, data at +0x004) */
	*p32(ispp_p, 0x0a8) = 0x890000c9u; /*  9 words @ 0x324 (0x24 B, data at +0x0ac) */
	*p32(ispp_p, 0x0d0) = 0x8a000100u; /* 10 words @ 0x400 (0x28 B, data at +0x0d4) */
	*p32(ispp_p, 0x100) = 0x21000180u; /* 33 words @ 0x600 (0x84 B, data at +0x104, LAST) */

	/* ISPF IPF package headers (ispf_pkg + 0x000..0x21c) */
	*p32(ispf_p, 0x000) = 0x8b000012u; /* 11 words @ 0x048 */
	*p32(ispf_p, 0x030) = 0xa1000040u; /* 33 words @ 0x100 (0x84 B) */
	*p32(ispf_p, 0x0b8) = 0x9e000080u; /* 30 words @ 0x200 (0x78 B) */
	*p32(ispf_p, 0x138) = 0x960000c0u; /* 22 words @ 0x300 (0x58 B) */
	*p32(ispf_p, 0x198) = 0x21000100u; /* 33 words @ 0x400 (0x84 B, LAST IPF) */

	/* ISPF IPB package headers (ispf_pkg + 0x220..0x504) */
	*p32(ispf_p, 0x220) = 0xb5000188u; /* 53 words @ 0x620 (0xd4 B) */
	*p32(ispf_p, 0x2f8) = 0xb70001c0u; /* 55 words @ 0x700 (0xdc B) */
	*p32(ispf_p, 0x3d8) = 0xa6000240u; /* 38 words @ 0x900 (0x98 B) */
	*p32(ispf_p, 0x478) = 0x22000380u; /* 34 words @ 0xe00 (0x88 B, LAST IPB) */

	/* Right-block delta IPF package (ipb_pkg0, 72 bytes) */
	*p32(ipb0_p, 0x000) = 0x81000012u; /* 1 word  @ 0x048 */
	*p32(ipb0_p, 0x008) = 0x82000014u; /* 2 words @ 0x050..0x054 */
	*p32(ipb0_p, 0x018) = 0x82000096u; /* 2 words @ 0x258..0x25c */
	*p32(ipb0_p, 0x028) = 0x81000101u; /* 1 word  @ 0x404 */
	*p32(ipb0_p, 0x030) = 0x8100010fu; /* 1 word  @ 0x43c */
	*p32(ipb0_p, 0x038) = 0x81000115u; /* 1 word  @ 0x454 */
	*p32(ipb0_p, 0x040) = 0x01000120u; /* 1 word  @ 0x480 (LAST) */

	/* Right-block delta IPB package (ipb_pkg1, 8 bytes) */
	*p32(ipb1_p, 0x000) = 0x01000188u; /* 1 word  @ 0x620 (LAST) */
}

static void ispv1_ispp_init(void)
{
	volatile uint32_t *p = g_isp.ispp;

	w32(p, 0x014, 0x00007e0fu);
	w32(p, 0x010, 0x003bffebu);
	w32(p, 0x01c, 0x10000000u);
	w32(p, 0x020, 0x40404010u);
	w32(p, 0x024, 0x40404040u);
	w32(p, 0x028, 0x30101010u);
	w32(p, 0x02c, 0x30303030u);
	w32(p, 0x030, 0x30303030u);
	w32(p, 0x034, 0x20000010u);
	w32(p, 0x038, 0x00000000u);
	w32(p, 0x03c, 0x00000000u);
	w32(p, 0x040, 0x10000000u);
	w32(p, 0x324, 0x4e48003cu);
	w32(p, 0x328, 0xea609c54u);
	w32(p, 0x32c, 0x0000001eu);
	w32(p, 0x330, 0x00007530u);
	w32(p, 0x334, 0x0000c33cu);
	w32(p, 0x338, 0x0000ea42u);
	w32(p, 0x33c, 0x000c0004u);
	w32(p, 0x340, 0x00040008u);
	w32(p, 0x344, 0x00030004u);
	/* MIS2008 10-bit RAW black level pedestal (16) */
	w32(p, 0x094, 0x00100010u);
	w32(p, 0x098, 0x00100010u);
	w32(p, 0x09c, 0x02000200u);
	w32(p, 0x0a0, 0x02000200u);
	w32(p, 0x0a4, 0x00000000u);
	w32(p, 0x0a8, 0x00000000u);
	w32(p, 0x64c, 0x00009015u);
}

static void ispv1_ispf_init(void)
{
	volatile uint32_t *f = g_isp.ispf;
	uint32_t v;

	/* ECDC compression mode regs */
	v = (0x03ff250au & ~0x1f00u) | ((g_isp.comp_bits & 0x1fu) << 8);
	if (g_isp.comp_bits == 10u)
		v |= 0x80u;
	w32(f, 0x408, v);
	w32(f, 0x458, v);

	/* AXI QoS / burst */
	w32(f, 0x020, 0x30282814u);
	w32(f, 0x024, 0x30303030u);
	w32(f, 0x028, 0x2e1e1e0au);
	w32(f, 0x02c, 0x3838382eu);
	w32(f, 0x030, 0x70383838u);
	w32(f, 0x034, 0x1000140au);
	w32(f, 0x038, 0x00000a00u);
	w32(f, 0x03c, 0x38000000u);
	w32(f, 0x040, 0x10000000u);

	/* AWB0 / AWB1 color-space bounds */
	w32(f, 0x758, 0x00000400u);
	w32(f, 0x75c, 0x3ffffbffu);
	w32(f, 0x760, 0x3ff00001u);
	w32(f, 0x764, 0x3feffc00u);
	w32(f, 0x768, 0x000ffbfeu);
	w32(f, 0x77c, 0x001403e0u);
	w32(f, 0x780, 0x00000400u);
	w32(f, 0x784, 0x3ffffbffu);
	w32(f, 0x788, 0x3ff00001u);
	w32(f, 0x78c, 0x3feffc00u);
	w32(f, 0x790, 0x000ffbfeu);

	/* IPB WB gains (1.0x Q9 = 0x200) & offsets */
	w32(f, 0x638, 0x02000200u);
	w32(f, 0x63c, 0x02000200u);
	w32(f, 0x640, 0x00000000u);
	w32(f, 0x644, 0x00000000u);
	w32(f, 0x630, 0x00000000u);
	w32(f, 0x634, 0x00000000u);

	/* APC / YNR / Sharpen defaults */
	w32(f, 0x938, 0x00011010u);
	w32(f, 0x93c, 0x01801808u);
	w32(f, 0x940, 0x7e780808u);
	w32(f, 0x944, 0x007e7e7eu);
	w32(f, 0x948, 0x03000000u);
	w32(f, 0x94c, 0x1c0c0404u);
	w32(f, 0x950, 0x1c481c0cu);
	w32(f, 0x954, 0x08081c48u);
	w32(f, 0x958, 0x03ff0000u);
	w32(f, 0x95c, 0x01801002u);
	w32(f, 0x960, 0x7f7b0202u);
	w32(f, 0x964, 0x007f7f7fu);
	w32(f, 0x968, 0x01000000u);
	w32(f, 0x96c, 0x4b30030cu);
	w32(f, 0x970, 0x4b484b30u);
	w32(f, 0x974, 0x08084b48u);
	w32(f, 0x978, 0x03ff0000u);

	/* NR3D defaults */
	w32(f, 0x200, 0x11206020u);
	w32(f, 0x204, 0x80150182u);
	w32(f, 0x260, 0x00081010u);
	w32(f, 0x264, 0x00000010u);
	w32(f, 0x268, 0x0000a005u);
	w32(f, 0x26c, 0x00c80028u);
	w32(f, 0x270, 0x000003ffu);
	w32(f, 0x274, 0x0f000000u);
	w32(f, 0x208, 0x8001271eu);
	w32(f, 0x20c, 0x8001271eu);
	w32(f, 0x210, 0x8001271eu);
	w32(f, 0x214, 0x8001271eu);
	w32(f, 0x218, 0x80002002u);
	w32(f, 0x21c, 0x80002002u);
	w32(f, 0x220, 0x80002002u);
	w32(f, 0x224, 0x80002002u);
	w32(f, 0x228, 0x0018a48fu);
	w32(f, 0x22c, 0x1fff1fffu);
	w32(f, 0x230, 0x7a5d2303u);
	w32(f, 0x234, 0x00041002u);
	w32(f, 0x238, 0x46302a1eu);
	w32(f, 0x23c, 0x01f00050u);
	w32(f, 0x240, 0x0ea00420u);
	w32(f, 0x244, 0x2a221c16u);
	w32(f, 0x248, 0x46403a32u);

	/* Demosaic / YNR / CNR defaults */
	w32(f, 0x900, 0x00070007u);
	w32(f, 0x904, 0x01004010u);
	w32(f, 0x908, 0x01004010u);
	w32(f, 0x90c, 0x01004010u);
	w32(f, 0x910, 0x01004010u);
	w32(f, 0x914, 0x01004010u);
	w32(f, 0x918, 0x04010010u);
	w32(f, 0x91c, 0x00400040u);
	w32(f, 0x920, 0x00400040u);
	w32(f, 0x924, 0x140a2814u);
	w32(f, 0x928, 0x0f0a0f0au);
	w32(f, 0x92c, 0x10004078u);
	w32(f, 0x930, 0x0018000cu);
	w32(f, 0x934, 0x00010101u);

	/* IPF WB gains & identity CCM */
	w32(f, 0x060, 0x02000200u);
	w32(f, 0x064, 0x02000200u);
	w32(f, 0x068, 0x00000000u);
	w32(f, 0x06c, 0x00000000u);
	w32(f, 0x664, 0x00000200u);
	w32(f, 0x668, 0x00000000u);
	w32(f, 0x66c, 0x00000200u);
	w32(f, 0x670, 0x00000000u);
	w32(f, 0x674, 0x00000200u);
	w32(f, 0x678, 0x00000000u);

	/* RGBB / LTM / CFA block */
	w32(f, 0x17c, 0x01000001u);
	w32(f, 0x180, 0x01000100u);
	w32(f, 0xe00, 0x000081e4u);
	w32(f, 0xe04, 0x00000000u);
	w32(f, 0xe08, 0x00d60262u);
	w32(f, 0xe0c, 0x02000100u);
	w32(f, 0xe10, 0x02000100u);
	w32(f, 0xe14, 0x014c016du);
	w32(f, 0xe18, 0x00000200u);
	w32(f, 0xe1c, 0x1ed00000u);
	w32(f, 0xe20, 0x02000000u);
	w32(f, 0xe24, 0x1f700000u);
	w32(f, 0xe28, 0x00000000u);
	w32(f, 0xe2c, 0x1ec00200u);
	w32(f, 0xe30, 0x00000000u);
	w32(f, 0xe34, 0x02000000u);
	w32(f, 0xe38, 0x00000200u);
	w32(f, 0xe3c, 0x00000000u);
	w32(f, 0xe40, 0x02000000u);
	w32(f, 0xe44, 0x00000000u);
	w32(f, 0xe48, 0x00000000u);
	w32(f, 0xe4c, 0x00000200u);
	w32(f, 0xe50, 0x00000000u);
	w32(f, 0xe54, 0x02000000u);
	w32(f, 0xe58, 0x80808080u);
	w32(f, 0xe5c, 0x80808080u);
	w32(f, 0xe60, 0x80808080u);
	w32(f, 0xe64, 0x80808080u);
	w32(f, 0xe68, 0x40506070u);
	w32(f, 0xe6c, 0x00102030u);
	w32(f, 0xe70, 0x007a0006u);
	w32(f, 0xe74, 0x0024011au);
	w32(f, 0xe78, 0x0384000au);
	w32(f, 0xe7c, 0x000c0c0cu);
	w32(f, 0xe80, 0x00000000u);
	w32(f, 0xe84, 0x02000000u);
	w32(f, 0x154, 0x8000005cu);
	w32(f, 0x158, 0x1555612cu);

	/* BT.601 RGB -> YUV matrix + post-gain / saturation */
	v = (r32(f, 0x660) & 0xffff0000u) | 0x0a00u;
	w32(f, 0x660, v);
	w32(f, 0x67c, 0x02590132u);
	w32(f, 0x680, 0x0f530075u);
	w32(f, 0x684, 0x02000eadu);
	w32(f, 0x688, 0x0e530200u);
	w32(f, 0x68c, 0x00000fadu);
	w32(f, 0x690, 0x04000400u);
	w32(f, 0x694, 0x3ff3ff31u);

	/* IRQ enable & IPF/IPB control (mode == 0) */
	w32(f, 0x018, 0x00000010u); /* 0x11 & 0xfe */
	w32(f, 0x614, 0x00000020u); /* 0x21 & 0xfe */
	w32(f, 0x014, 0x00000e20u);
	/* IPB bypass mask (1=bypass, 0=active):
	 * Bit8=0 (enable IPB WB gains 0x638/0x63c with GRBG Bayer map),
	 * Bit10=0 (enable CCM 0x664..0x678), Bit12=0 (enable RGB sRGB 2.2 Gamma 0x9000..0x95ff),
	 * Bit13=1 (bypass Y-Gamma so gamma is not applied twice),
	 * Bit14=0 (enable YNR 2D luma denoise -> cleaner low-light & ~20% lower bitrate),
	 * Bits15..19=1 (bypass uninitialized CNR/APC LUT blocks). */
	w32(f, 0x610, 0x06ffa028u);
	w32(f, 0x008, 0x00000000u); /* mode == 0 -> circular */
	w32(f, 0x050, r32(g_isp.ispp, 0x0e0));

	/* Program 160-node hardware Gamma LUTs (ISPF+0x9000/9200/9400 = R/G/B, 0x9600 = Y):
	 * Hardware breakpoints: 0..63 step 1, 64..111 step 4, 112..159 step 16 (2 x uint16 per word). */
	{
		uint16_t srgb[160], lin[160];
		for (int i = 0; i < 160; i++) {
			uint32_t x;
			if (i < 64)       x = (uint32_t)i;
			else if (i < 112) x = 64u + (uint32_t)(i - 64) * 4u;
			else              x = 256u + (uint32_t)(i - 112) * 16u;
			lin[i] = (uint16_t)x;
			double u = (double)x / 1023.0;
			double y = (u <= 0.0031308) ? (12.92 * u)
						    : (1.055 * pow(u, 1.0 / 2.4) - 0.055);
			int v10 = (int)(y * 1023.0 + 0.5);
			if (v10 < 0) v10 = 0;
			if (v10 > 1023) v10 = 1023;
			srgb[i] = (uint16_t)v10;
		}
		for (int i = 0; i < 80; i++) {
			uint32_t w_rgb = (uint32_t)srgb[2 * i] | ((uint32_t)srgb[2 * i + 1] << 16);
			uint32_t w_y   = (uint32_t)lin[2 * i]  | ((uint32_t)lin[2 * i + 1] << 16);
			w32(f, 0x9000u + (uint32_t)(i * 4), w_rgb);
			w32(f, 0x9200u + (uint32_t)(i * 4), w_rgb);
			w32(f, 0x9400u + (uint32_t)(i * 4), w_rgb);
			w32(f, 0x9600u + (uint32_t)(i * 4), w_y);
		}
	}
}

/* Exact FH8632V2 NR3D ECDC table calculation for (w_blk, h, comp_bits) */
static void ispv1_ecdc_setup(uint32_t w_blk, uint32_t h, uint32_t comp_bits)
{
	uint32_t enc[16], dec[13];
	int w1 = (int)w_blk - 1;
	int h1 = (int)h - 1;
	int bit_depth = 10;
	int line_bits = (int)((double)(w1 + 1) * bit_depth * (int)comp_bits / bit_depth + 0.5);
	int a_hi = (int)((double)((line_bits * 3) / 2) + 0.5);
	int a_lo = (int)((double)((line_bits * 31) / 32) + 0.5);
	int b_hi = (int)((double)line_bits * 30.5 / 32.0 + 0.5);
	int v24  = (int)((double)(w1 * 2) * (int)comp_bits + 0.5);
	int v20  = (int)((double)(h1 + 1) * (int)comp_bits / bit_depth + 0.5);
	uint32_t clip_reg = (0xfe01u << 16) | 0x01ffu;

	memset(enc, 0, sizeof(enc));
	memset(dec, 0, sizeof(dec));

	enc[3]  = (18u << 16) | 2u;    dec[3]  = enc[3];
	enc[4]  = (276u << 16) | 67u;  dec[4]  = enc[4];
	enc[5]  = (64u << 16) | 64u;   dec[5]  = enc[5];
	enc[6]  = clip_reg;            dec[6]  = clip_reg;
	enc[7]  = (3u << 16) | 4u;     dec[7]  = enc[7];
	enc[8]  = (0u << 16) | 1u;     dec[8]  = enc[8];
	enc[9]  = 0;                   dec[9]  = 0;
	enc[10] = ((uint32_t)a_hi << 16) | ((uint32_t)line_bits & 0xffffu);
	enc[11] = ((uint32_t)v24 << 8) | 1u;
	enc[12] = ((uint32_t)b_hi << 16) | ((uint32_t)a_lo & 0xffffu);
	enc[13] = (32u << 16) | 4u;    dec[10] = enc[13];
	enc[14] = (384u << 16) | 128u; dec[11] = enc[14];
	enc[15] = (uint32_t)v20 & 0xffffu; dec[12] = enc[15];

	/* 449bc..44a80: write enc[3..15] to ISPF+0x40c..0x43c (+32 on 0x43c) */
	for (int i = 0; i < 13; i++)
		w32(g_isp.ispf, 0x40cu + (uint32_t)(i * 4), enc[3 + i]);
	w32(g_isp.ispf, 0x43cu, enc[15] + 32u);

	/* 44a8c..44b3c: write dec[3..12] to ISPF+0x45c..0x480 (+32 on 0x480) */
	for (int i = 0; i < 10; i++)
		w32(g_isp.ispf, 0x45cu + (uint32_t)(i * 4), dec[3 + i]);
	w32(g_isp.ispf, 0x480u, dec[12] + 32u);
}

static void ispv1_in_pic_cfg(void)
{
	volatile uint32_t *p = g_isp.ispp;
	volatile uint32_t *f = g_isp.ispf;
	uint32_t in_w  = g_isp.vi_attr.u16InputWidth;
	uint32_t in_h  = g_isp.vi_attr.u16InputHeight;
	uint32_t ox    = g_isp.vi_attr.u16OffsetX;
	uint32_t oy    = g_isp.vi_attr.u16OffsetY;
	uint32_t pic_w = g_isp.vi_attr.u16PicWidth & ~3u;
	uint32_t pic_h = g_isp.vi_attr.u16PicHeight & ~3u;
	if (in_w < 128u) in_w = 1920u;
	if (in_h < 128u) in_h = 1080u;
	if (pic_w < 128u || pic_w > g_isp.max_w) pic_w = g_isp.max_w & ~3u;
	if (pic_h < 128u || pic_h > g_isp.max_h) pic_h = g_isp.max_h & ~3u;
	uint32_t bayer = ((uint32_t)g_isp.vi_attr.enBayerType) & 3u;
	uint32_t bayer_inv_lsb = (bayer & 1u) ? 0u : 1u;

	/* 1. Sensor input size, crop, active pic size */
	w32(p, 0x088, ((in_h - 1u) << 16) | (in_w - 1u));
	w32(p, 0x08c, (oy << 16) | ox);
	w32(p, 0x090, ((pic_h - 1u) << 16) | (pic_w - 1u));

	/* 2. RAW10 stride = ((pic_w + 7) & ~7) * 10 / 8 (2400 bytes for 1920) */
	uint32_t stride = (((pic_w + 7u) & ~7u) * 10u) >> 3;
	w32(f, 0x054, stride);
	w32(p, 0x0dc, stride << 16);

	/* ISPP+0x04c: bits[31:16] = 2*max_h (cir_depth), bit 8 = 1 (non-cir triple-buf), bits[5:4] = mode */
	uint32_t depth_lines = (g_isp.max_h & 0xfffu) << 1;
	w32(p, 0x04c, (depth_lines << 16) | (1u << 8) | ((g_isp.mode & 3u) << 4));

	/* LSC grid step registers */
	w32(p, 0x0d4, 0x00001e1eu);
	uint32_t lsc_y = ((pic_h >> 1) > 66u) ? ((((pic_h >> 1) - 63u) / 3u) - 1u) : 1u;
	uint32_t lsc_x = ((pic_w >> 1) > 66u) ? ((((pic_w >> 1) - 63u) / 3u) - 1u) : 1u;
	w32(p, 0x0d0, 0x1e1e0000u | ((lsc_y & 0xffu) << 8) | (lsc_x & 0xffu));

	/* 3. Mode 0: two-block split w_blk = pic_w / 2 + 80 = 1040, h = 1080 */
	uint32_t w_blk = (pic_w / 2u) + 80u;
	uint32_t h_blk = pic_h;

	w32(f, 0x044, 0x10u); /* (0x10>>4)+1 = 2 blocks */
	w32(f, 0x400, ((h_blk - 1u) << 16) | (w_blk - 1u));
	w32(f, 0x450, ((h_blk - 1u) << 16) | (w_blk - 1u));

	/* NR3D coeff stride (4547c..454b8) */
	uint32_t nr3d_cs = (((((w_blk >> 2) * 3u) + 7u) >> 3) + 7u) & ~7u;
	w32(f, 0x254, nr3d_cs);

	/* IPF & IPB block picture size */
	w32(f, 0x058, ((h_blk - 1u) << 16) | (w_blk - 1u));
	w32(f, 0x624, ((h_blk - 1u) << 16) | (w_blk - 1u));

	/* AE / AWB0 / AWB1 stat windows inside each 1040x1080 block (x0=79, step=(w_blk-80)/4) */
	uint32_t wx_step = (w_blk - 80u) / 4u;
	uint32_t wy_step = h_blk / 4u;
	uint32_t win_x0 = ((wx_step - 1u) << 16) | 79u;
	uint32_t win_x1 = (((wx_step * 3u) - 1u) << 16) | ((wx_step * 2u) - 1u);
	uint32_t win_y0 = ((wy_step - 1u) << 16) | 0u;
	uint32_t win_y1 = (((wy_step * 3u) - 1u) << 16) | ((wy_step * 2u) - 1u);

	/* AE window (0x300..0x30c) */
	w32(f, 0x300, win_x0);
	w32(f, 0x304, win_x1);
	w32(f, 0x308, win_y0);
	w32(f, 0x30c, win_y1);

	/* AWB0 window (0x744..0x750) */
	w32(f, 0x744, win_x0);
	w32(f, 0x748, win_x1);
	w32(f, 0x74c, win_y0);
	w32(f, 0x750, win_y1);

	/* AWB1 window (0x76c..0x778) */
	w32(f, 0x76c, win_x0);
	w32(f, 0x770, win_x1);
	w32(f, 0x774, win_y0);
	w32(f, 0x778, win_y1);

	/* Global stat 16x16 grid (0x648..0x650) */
	uint32_t gx = (((w_blk - 80u) + 31u) >> 5) - 1u;
	uint32_t gy = ((h_blk + 31u) >> 5) - 1u;
	w32(f, 0x648, 0x0f0f0000u | ((gy & 0xffu) << 8) | (gx & 0xffu));
	w32(f, 0x64c, 80u);
	w32(f, 0x650, 0u);

	/* LTM block grid (0x15c..0x178) */
	uint32_t mw = (w_blk + 15u) >> 4;
	uint32_t hw = w_blk >> 1;
	uint32_t hh = h_blk >> 1;
	w32(f, 0x15c, (mw << 16) | 0u);
	w32(f, 0x160, (((hw * 3u) >> 3) << 16) | ((hw * 2u) >> 3));
	w32(f, 0x164, (((hw * 5u) >> 3) << 16) | ((hw * 5u) >> 3));
	w32(f, 0x168, (((hw * 8u) >> 3) << 16) | ((hw * 10u) >> 3));
	w32(f, 0x16c, (hw - 1u));
	w32(f, 0x170, (((hh * 2u) >> 3) << 16) | (hh >> 3));
	w32(f, 0x174, ((hh - 1u) << 16) | ((hh * 3u) >> 3));
	w32(f, 0x178, 0u);

	/* ECDC NR3D compression regs */
	ispv1_ecdc_setup(w_blk, h_blk, g_isp.comp_bits);

	/* 4. Bayer pattern configuration (MIS2008 = BAYER_GRBG = 1) */
	w32(p, 0x010, (r32(p, 0x010) & ~0x6u) | (bayer << 1));
	w32(f, 0x014, (r32(f, 0x014) & ~0x6u) | (bayer << 1));
	w32(f, 0x610, (r32(f, 0x610) & ~0x6u) | (bayer << 1));
	w32(f, 0x408, (r32(f, 0x408) & ~0x20u) | (bayer_inv_lsb << 5));
	w32(f, 0x458, (r32(f, 0x458) & ~0x20u) | (bayer_inv_lsb << 5));
	w32(f, 0xe00, (r32(f, 0xe00) & ~0xc00fu) | (bayer << 14));
	w32(f, 0x17c, (r32(f, 0x17c) & ~0x7u));
}

static void ispv1_mmio_memcpy(void *dst, volatile uint32_t *src_base,
			      uint32_t src_off, uint32_t bytes)
{
	uint32_t *d = (uint32_t *)dst;
	uint32_t n = bytes >> 2;
	for (uint32_t i = 0; i < n; i++)
		d[i] = r32(src_base, src_off + (i << 2));
}

static void ispv1_copy_ispp_to_pkg(void)
{
	uint8_t *dst = (uint8_t *)g_isp.ispp_pkg.vaddr + 0x04;
	ispv1_mmio_memcpy(dst, g_isp.ispp, 0x048, 0xa0); dst += 0xa0 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispp, 0x324, 0x24); dst += 0x24 + 4;
	ispv1_mmio_memcpy(dst, g_isp.ispp, 0x400, 0x28); dst += 0x28 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispp, 0x600, 0x84);
}

static void ispv1_copy_ispf_to_pkg(void)
{
	uint8_t *dst = (uint8_t *)g_isp.ispf_pkg.vaddr + 0x08;
	uint32_t *ipb0 = (uint32_t *)g_isp.ipb_pkg0.vaddr;

	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x04c, 0x24); dst += 0x24 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x100, 0x84); dst += 0x84 + 4;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x200, 0x78); dst += 0x78 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x300, 0x58); dst += 0x58 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x400, 0x84); dst += 0x84 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x624, 0xd0); dst += 0xd0 + 4;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x700, 0xdc); dst += 0xdc + 4;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0x900, 0x98); dst += 0x98 + 8;
	ispv1_mmio_memcpy(dst, g_isp.ispf, 0xe00, 0x88);

	/* Sync Right-block delta package (ipb_pkg0) */
	*p32(ipb0, 0x00c) = r32(g_isp.ispf, 0x050);
	*p32(ipb0, 0x010) = r32(g_isp.ispf, 0x054);
	*p32(ipb0, 0x01c) = r32(g_isp.ispf, 0x258);
	*p32(ipb0, 0x020) = r32(g_isp.ispf, 0x258);
	*p32(ipb0, 0x02c) = r32(g_isp.ispf, 0x454);
	*p32(ipb0, 0x034) = r32(g_isp.ispf, 0x43c);
	*p32(ipb0, 0x03c) = r32(g_isp.ispf, 0x454);
	*p32(ipb0, 0x044) = r32(g_isp.ispf, 0x480);
}

static void ispv1_pkg_enable(void)
{
	volatile uint32_t *p = g_isp.ispp;
	volatile uint32_t *f = g_isp.ispf;
	uint32_t *ispp_p = (uint32_t *)g_isp.ispp_pkg.vaddr;
	uint32_t *ipb0_p = (uint32_t *)g_isp.ipb_pkg0.vaddr;

	ispv1_copy_ispp_to_pkg();
	ispv1_copy_ispf_to_pkg();

	/* Right-block input RAW10 offset = (pic_w/2 * 10 - 800) / 8 = 1100 B for 1920 */
	uint32_t pic_w = (r32(p, 0x090) & 0xfffu) + 1u;
	uint32_t right_off = (((pic_w >> 1) * 10u) - 800u) >> 3;
	*p32(ipb0_p, 0x00c) = r32(f, 0x050) + right_off;

	/* Enable ISPP & ISPF pipeline + package DMA + IPB */
	w32(p, 0x010, r32(p, 0x010) | 1u);
	w32(f, 0x014, r32(f, 0x014) | 1u);
	w32(p, 0x004, r32(p, 0x004) | 1u);
	w32(f, 0x004, r32(f, 0x004) | 1u);
	w32(f, 0x600, r32(f, 0x600) | 0x10u);

	/* Enable VI capture interface in ISPP+0x064 (and sync to ispp_pkg+0x20) */
	uint32_t r64 = r32(p, 0x064);
	r64 |= ((uint32_t)g_isp.vi_attr.u16WndHeight << 4);
	r64 |= ((uint32_t)(g_isp.vi_attr.u16InputWidth & 0xfffu) << 18);
	r64 |= ((uint32_t)g_isp.vi_mode & 0xfu);
	w32(p, 0x064, r64);
	*p32(ispp_p, 0x020) = r64;

	/* Post-startup bypass tweaks (3e740): clear ISPP+0x010 bit20, set ISPF+0x014 bit8 */
	w32(p, 0x010, r32(p, 0x010) & ~(1u << 20));
	w32(f, 0x014, r32(f, 0x014) | (1u << 8));
}

static void ispv1_apply_wb_gains(uint32_t r_gain, uint32_t g_gain, uint32_t b_gain)
{
	/* Exact FH8632V2 Bayer-to-channel slot map (R, Gr, B, Gb -> slots 0..3):
	 *   0=RGGB: [R, Gr, Gb, B]
	 *   1=GRBG: [Gr, R, B, Gb]   <-- MIS2008!
	 *   2=GBRG: [B, Gb, R, Gr]
	 *   3=BGGR: [Gb, B, Gr, R] */
	static const uint8_t bayer_map[4][4] = {
		{ 0, 1, 3, 2 }, /* RGGB */
		{ 1, 0, 2, 3 }, /* GRBG */
		{ 3, 2, 0, 1 }, /* GBRG */
		{ 2, 3, 1, 0 }, /* BGGR */
	};
	uint32_t slot[4];
	uint32_t bayer;

	if (!g_isp.ispf || !g_isp.ispf_pkg.vaddr)
		return;
	if (r_gain < 0x100) r_gain = 0x100;
	if (r_gain > 0x7ff) r_gain = 0x7ff;
	if (g_gain < 0x100) g_gain = 0x100;
	if (g_gain > 0x7ff) g_gain = 0x7ff;
	if (b_gain < 0x100) b_gain = 0x100;
	if (b_gain > 0x7ff) b_gain = 0x7ff;

	bayer = ((uint32_t)g_isp.vi_attr.enBayerType) & 3u;
	slot[bayer_map[bayer][0]] = r_gain & 0x1fffu;
	slot[bayer_map[bayer][1]] = g_gain & 0x1fffu;
	slot[bayer_map[bayer][2]] = b_gain & 0x1fffu;
	slot[bayer_map[bayer][3]] = g_gain & 0x1fffu;

	uint32_t w0 = (slot[1] << 16) | slot[0];
	uint32_t w1 = (slot[3] << 16) | slot[2];

	/* Write IPB WB gains directly & into ispf_pkg (0x638 is at pkg+0x23c, 0x63c at pkg+0x240). */
	w32(g_isp.ispf, 0x638, w0);
	w32(g_isp.ispf, 0x63c, w1);

	*p32(g_isp.ispf_pkg.vaddr, 0x23c) = w0;
	*p32(g_isp.ispf_pkg.vaddr, 0x240) = w1;
}

/* ============================================================================
 * Public Fullhan API_ISP_* Entry Points (matches OpenIPC openfullhan headers)
 * ============================================================================ */

FH_SINT32 API_ISP_MemInit(FH_UINT32 width, FH_UINT32 height)
{
	pthread_mutex_lock(&g_lock);
	g_isp.max_w = width ? width : 1920;
	g_isp.max_h = height ? height : 1080;
	if (g_isp.max_w < 128u || g_isp.max_w > 4096u || g_isp.max_h < 128u || g_isp.max_h > 4096u) {
		fprintf(stderr, "[fh8632-ispv1] MemInit invalid dimensions: %ux%u\n", g_isp.max_w, g_isp.max_h);
		pthread_mutex_unlock(&g_lock);
		return -1;
	}

	if (g_isp.isp_fd < 0) {
		g_isp.isp_fd = open("/dev/isp", O_RDWR | O_CLOEXEC);
		if (g_isp.isp_fd < 0) {
			perror("[fh8632-ispv1] open(/dev/isp)");
			pthread_mutex_unlock(&g_lock);
			return -1;
		}
	}

	/* Read hardware capability struct from isp_fh8632v1.ko */
	memset(g_isp.mod_sel, 0, sizeof(g_isp.mod_sel));
	if (ioctl(g_isp.isp_fd, ISP_IOC_GET_MOD_SEL, g_isp.mod_sel) == 0) {
		g_isp.num_vbufs = 3u; /* API_ISP_Init always allocates 3 non-circular ISPP vbufs */
		g_isp.comp_bits = (g_isp.mod_sel[5] == 6u) ? 6u : 5u;
		g_isp.mode      = 0u; /* circular 2-block mode */
	} else {
		g_isp.num_vbufs = 3u;
	}

	if (!g_isp.vmm_allocated) {
		uint64_t stride10 = ((((uint64_t)g_isp.max_w + 7u) & ~7ULL) * 10u) >> 3;
		uint64_t frame10  = stride10 * (uint64_t)g_isp.max_h;
		uint64_t total64  = (frame10 * (uint64_t)g_isp.num_vbufs)
				  + (2ULL * 0xe0000ULL)  /* 2 x nr3d_data (896 KB each > 842 KB @ 6-bit) */
				  + (2ULL * 131072ULL)   /* 2 x nr3d_coeff (128 KB each > 112 KB) */
				  + (uint64_t)(STAT_SLOTS_MODE0 * STAT_UNIT_SIZE)
				  + 0x40000ULL;          /* pkgs + lsc + alignment slack */
		total64 = (total64 + 0xffffULL) & ~0xffffULL;
		if (total64 > (uint64_t)0x10000000ULL) {
			pthread_mutex_unlock(&g_lock);
			return -1;
		}
		uint32_t total = (uint32_t)total64;

		memset(&g_isp.vmm_pool, 0, sizeof(g_isp.vmm_pool));
		if (buffer_malloc_withname(&g_isp.vmm_pool, (int)total, 65536, "isp_v1") != 0) {
			fprintf(stderr, "[fh8632-ispv1] buffer_malloc_withname(%u) FAILED!\n", total);
			pthread_mutex_unlock(&g_lock);
			return -1;
		}
		g_isp.pool_off = 0;
		g_isp.vmm_allocated = 1;
		fprintf(stderr, "[fh8632-ispv1] MemInit(%ux%u) VMM pool paddr=0x%08x vaddr=%p size=%u KB (vbufs=%u comp=%u)\n",
			g_isp.max_w, g_isp.max_h, g_isp.vmm_pool.base,
			g_isp.vmm_pool.vbase, total >> 10, g_isp.num_vbufs, g_isp.comp_bits);
	}

	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_GetBuffSize(unsigned int width, unsigned int height)
{
	if (width > 4096u || height > 4096u)
		return -1;
	uint64_t stride10 = ((((uint64_t)width + 7u) & ~7ULL) * 10u) >> 3;
	return (FH_SINT32)(stride10 * (uint64_t)height * 3ULL + 0x280000ULL);
}

FH_SINT32 API_ISP_SensorRegCb(FH_UINT32 u32SensorId, struct isp_sensor_if *pstSensorFunc)
{
	(void)u32SensorId;
	pthread_mutex_lock(&g_lock);
	g_isp.sensor = pstSensorFunc;
	fprintf(stderr, "[fh8632-ispv1] SensorRegCb: %s\n",
		(pstSensorFunc && pstSensorFunc->name) ? pstSensorFunc->name : "(null)");
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SensorUnRegCb(FH_UINT32 u32SensorId)
{
	(void)u32SensorId;
	pthread_mutex_lock(&g_lock);
	g_isp.sensor = NULL;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SensorInit(FH_VOID)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	fprintf(stderr, "[fh8632-ispv1] SensorInit() enter sensor=%p init=%p\n",
		(void *)g_isp.sensor, g_isp.sensor ? (void *)(uintptr_t)g_isp.sensor->init : NULL);
	if (g_isp.sensor && g_isp.sensor->init) {
		ret = g_isp.sensor->init();
		if (g_isp.sensor->get_vi_mode)
			g_isp.sensor->get_vi_mode(&g_isp.vi_mode);
	}
	fprintf(stderr, "[fh8632-ispv1] SensorInit() = %d (vi_mode=%d)\n", ret, g_isp.vi_mode);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_SetSensorFmt(FH_UINT32 format)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->set_sns_fmt)
		ret = g_isp.sensor->set_sns_fmt((int)format);
	if (ret == 0 && g_isp.sensor && g_isp.sensor->get_vi_attr)
		g_isp.sensor->get_vi_attr(&g_isp.vi_attr);
	fprintf(stderr, "[fh8632-ispv1] SetSensorFmt(0x%x) = %d (%ux%u wnd=%ux%u bayer=%d)\n",
		format, ret, g_isp.vi_attr.u16PicWidth, g_isp.vi_attr.u16PicHeight,
		g_isp.vi_attr.u16WndWidth, g_isp.vi_attr.u16WndHeight,
		(int)g_isp.vi_attr.enBayerType);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_GetViAttr(ISP_VI_ATTR_S *pstViAttr)
{
	if (!pstViAttr)
		return -1;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->get_vi_attr)
		g_isp.sensor->get_vi_attr(&g_isp.vi_attr);
	*pstViAttr = g_isp.vi_attr;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SetViAttr(const ISP_VI_ATTR_S *pstViAttr)
{
	if (!pstViAttr)
		return -1;
	pthread_mutex_lock(&g_lock);
	g_isp.vi_attr = *pstViAttr;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SetCisClk(FH_UINT32 cisClk)
{
	uint32_t hz = cisClk;
	if (g_isp.isp_fd >= 0) {
		if (hz < 1000u) {
			/* Enum index fallback */
			static const uint32_t tbl[9] = {
				18000000u, 24000000u, 27000000u, 36000000u,
				43200000u, 45000000u, 54000000u, 72000000u, 108000000u
			};
			hz = (hz < 9u) ? tbl[hz] : 27000000u;
		}
		ioctl(g_isp.isp_fd, ISP_IOC_SET_CIS_CLK, &hz);
	}
	return 0;
}

FH_SINT32 API_ISP_CisClkEn(FH_BOOL bEn)
{
	(void)bEn;
	return 0;
}

FH_SINT32 API_ISP_Init(FH_VOID)
{
	uint32_t mem_cfg[18];
	uint32_t mode = 0;
	uint32_t frame10;
	int ret = 0;

	pthread_mutex_lock(&g_lock);

	if (g_isp.isp_fd < 0 || !g_isp.vmm_allocated) {
		pthread_mutex_unlock(&g_lock);
		if (API_ISP_MemInit(1920, 1080) != 0)
			return -1;
		pthread_mutex_lock(&g_lock);
	}

	if (g_isp.sensor && g_isp.sensor->get_vi_attr)
		g_isp.sensor->get_vi_attr(&g_isp.vi_attr);
	if (g_isp.vi_attr.u16PicWidth == 0) {
		g_isp.vi_attr.u16WndWidth    = 2560;
		g_isp.vi_attr.u16WndHeight   = 1125;
		g_isp.vi_attr.u16InputWidth  = 1920;
		g_isp.vi_attr.u16InputHeight = 1080;
		g_isp.vi_attr.u16PicWidth    = 1920;
		g_isp.vi_attr.u16PicHeight   = 1080;
		g_isp.vi_attr.enBayerType    = BAYER_GRBG;
	}

	/* 1. Tell isp_fh8632v1.ko mode = 0 (2-block circular) */
	mode = g_isp.mode;
	ret = ioctl(g_isp.isp_fd, ISP_IOC_SET_MODE, &mode);
	fprintf(stderr, "[fh8632-ispv1] ioctl(SET_MODE=%u) = %d\n", mode, ret);
	if (ret < 0) {
		pthread_mutex_unlock(&g_lock);
		return -1;
	}

	/* 2. Map ISPP (0xE8400000) & ISPF (0xE8500000) */
	if (!g_isp.ispp) {
		if (ispv1_mmap_io(ISPP_PHYS_BASE, ISPP_MAP_SIZE,
				  &g_isp.ispp, &g_isp.ispp_map_base, &g_isp.ispp_map_len) != 0) {
			pthread_mutex_unlock(&g_lock);
			return -1;
		}
	}
	if (!g_isp.ispf) {
		if (ispv1_mmap_io(ISPF_PHYS_BASE, ISPF_MAP_SIZE,
				  &g_isp.ispf, &g_isp.ispf_map_base, &g_isp.ispf_map_len) != 0) {
			pthread_mutex_unlock(&g_lock);
			return -1;
		}
	}
	fprintf(stderr, "[fh8632-ispv1] MMIO mapped: ISPP=%p (ver=0x%08x) ISPF=%p (ver=0x%08x)\n",
		(void *)g_isp.ispp, r32(g_isp.ispp, 0x000),
		(void *)g_isp.ispf, r32(g_isp.ispf, 0x000));

	/* 3. Sub-allocate ISP DMA buffers from VMM pool (8-pixel aligned RAW10 stride) */
	g_isp.pool_off = 0;
	frame10 = ((((g_isp.max_w + 7u) & ~7u) * 10u) >> 3) * g_isp.max_h;
	if (ispv1_pool_alloc(&g_isp.lsc_buf,       LSC_BUF_SIZE, 65536) != 0 ||
	    ispv1_pool_alloc(&g_isp.ispp_pkg,      0x1000u,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ispf_pkg,      0xa000u,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ipb_pkg0,      0x80u,          128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ipb_pkg1,      0x80u,          128) != 0 ||
	    ispv1_pool_alloc(&g_isp.stat_buf,      STAT_SLOTS_MODE0 * STAT_UNIT_SIZE, 128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ispp_vbuf[0],  frame10,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ispp_vbuf[1],  frame10,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.ispp_vbuf[2],  frame10,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.nr3d_data[0],  0xe0000u,       128) != 0 ||
	    ispv1_pool_alloc(&g_isp.nr3d_data[1],  0xe0000u,       128) != 0 ||
	    ispv1_pool_alloc(&g_isp.nr3d_coeff[0], 131072u,        128) != 0 ||
	    ispv1_pool_alloc(&g_isp.nr3d_coeff[1], 131072u,        128) != 0) {
		pthread_mutex_unlock(&g_lock);
		return -1;
	}

	/* 4. Set ISPP+0x04c (non-cir bit8=1, cir_depth=2*max_h) before SET_MEM/START */
	{
		uint32_t depth_lines = (g_isp.max_h & 0xfffu) << 1;
		w32(g_isp.ispp, 0x04c, (depth_lines << 16) | (1u << 8));
	}

	/* 5. Pass 72-byte buffer map to isp_fh8632v1.ko */
	memset(mem_cfg, 0, sizeof(mem_cfg));
	mem_cfg[0]  = 0;
	mem_cfg[1]  = g_isp.ispp_pkg.paddr;
	mem_cfg[2]  = g_isp.ispf_pkg.paddr;
	mem_cfg[3]  = g_isp.ipb_pkg0.paddr;
	mem_cfg[4]  = g_isp.ipb_pkg1.paddr;
	mem_cfg[5]  = g_isp.stat_buf.paddr;
	mem_cfg[6]  = g_isp.ispp_vbuf[0].paddr;
	mem_cfg[7]  = g_isp.ispp_vbuf[1].paddr;
	mem_cfg[8]  = g_isp.ispp_vbuf[2].paddr;
	mem_cfg[9]  = g_isp.nr3d_data[0].paddr;
	mem_cfg[10] = g_isp.nr3d_data[1].paddr;
	mem_cfg[13] = g_isp.nr3d_coeff[0].paddr;
	mem_cfg[14] = g_isp.nr3d_coeff[1].paddr;
	mem_cfg[17] = g_isp.lsc_buf.paddr;

	ret = ioctl(g_isp.isp_fd, ISP_IOC_SET_MEM, mem_cfg);
	fprintf(stderr, "[fh8632-ispv1] ioctl(SET_MEM) = %d (ispp_vbuf0=0x%08x stat=0x%08x)\n",
		ret, g_isp.ispp_vbuf[0].paddr, g_isp.stat_buf.paddr);
	if (ret != 0) {
		pthread_mutex_unlock(&g_lock);
		return ret;
	}

	/* 6. Cleanly quiesce any prior ISPP/ISPF state & reset block phase before reprogramming */
	w32(g_isp.ispp, 0x064, 0u);
	w32(g_isp.ispp, 0x010, r32(g_isp.ispp, 0x010) & ~1u);
	w32(g_isp.ispf, 0x014, r32(g_isp.ispf, 0x014) & ~1u);
	w32(g_isp.ispp, 0x004, 0u);
	w32(g_isp.ispf, 0x004, 0u);
	w32(g_isp.ispf, 0x600, r32(g_isp.ispf, 0x600) & ~0x10u);
	usleep(60000);

	/* 7. Program hardware DMA base addresses (ISP v1 exact offsets!) */
	w32(g_isp.ispp, 0x0e0, g_isp.ispp_vbuf[0].paddr);
	w32(g_isp.ispf, 0x404, g_isp.nr3d_data[0].paddr);
	w32(g_isp.ispf, 0x454, g_isp.nr3d_data[1].paddr);
	w32(g_isp.ispf, 0x258, g_isp.nr3d_coeff[0].paddr);
	w32(g_isp.ispf, 0x25c, g_isp.nr3d_coeff[0].paddr);
	w32(g_isp.ispp, 0x0d8, g_isp.lsc_buf.paddr);

	/* 8. Program ISPP + ISPF + Package DMA + PicSize BEFORE ISP_IOC_START!
	 *    init_isp() inside ISP_IOC_START reads ISPP+0x04c (non_cir/cir_depth),
	 *    ISPP+0x090 (pic_w/pic_h), and ISPF+0x018 (IPF IRQ cfg). */
	ispv1_pkg_init();
	ispv1_ispp_init();
	ispv1_ispf_init();
	ispv1_in_pic_cfg();

	/* 9. Start ISP kernel IRQs + media_info hooks (#9, #16, #18) */
	uint32_t dummy = 0;
	ret = ioctl(g_isp.isp_fd, ISP_IOC_START, &dummy);
	fprintf(stderr, "[fh8632-ispv1] ioctl(ISP_START) = %d (ispp04c=0x%08x ispp090=0x%08x)\n",
		ret, r32(g_isp.ispp, 0x04c), r32(g_isp.ispp, 0x090));
	if (ret != 0) {
		pthread_mutex_unlock(&g_lock);
		return ret;
	}

	/* 10. Copy final regs into DMA packages and enable ISPP/ISPF + VI capture */
	ispv1_pkg_enable();

	/* Set reasonable initial exposure/gain on sensor */
	if (g_isp.sensor) {
		if (g_isp.sensor->set_intt)
			g_isp.sensor->set_intt(g_isp.ae_intt);
		if (g_isp.sensor->set_gain)
			g_isp.sensor->set_gain(g_isp.ae_gain);
	}

	g_isp.inited  = 1;
	g_isp.started = 1;
	g_isp.paused  = 0;
	fprintf(stderr, "[fh8632-ispv1] API_ISP_Init() SUCCESS! ISPP[0x64]=0x%08x ISPF[0x14]=0x%08x ISPF[0x600]=0x%08x\n",
		r32(g_isp.ispp, 0x064), r32(g_isp.ispf, 0x014), r32(g_isp.ispf, 0x600));
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SensorKick(FH_VOID)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->kick)
		ret = g_isp.sensor->kick();
	fprintf(stderr, "[fh8632-ispv1] SensorKick() = %d\n", ret);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_GetBinAddr(FH_UINT32 *u32BinAddr, FH_UINT32 *u32BinSize)
{
	if (u32BinAddr)
		*u32BinAddr = (FH_UINT32)(uintptr_t)g_isp.param_buf;
	if (u32BinSize)
		*u32BinSize = g_isp.param_size ? g_isp.param_size : 2292u;
	return 0;
}

FH_SINT32 API_ISP_LoadIspParam(char *isp_param_buff)
{
	if (!isp_param_buff)
		return 0;
	pthread_mutex_lock(&g_lock);
	memcpy(g_isp.param_buf, isp_param_buff, 2292u);
	g_isp.param_size = 2292u;
	fprintf(stderr, "[fh8632-ispv1] LoadIspParam(%p) stored\n", (void *)isp_param_buff);
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_Run(FH_VOID)
{
	uint32_t timeout_ms = 200u;
	uint32_t stat_off = 0;
	int fd;

	pthread_mutex_lock(&g_lock);
	if (!g_isp.inited || g_isp.paused || g_isp.isp_fd < 0) {
		pthread_mutex_unlock(&g_lock);
		usleep(20000);
		return 0;
	}
	fd = g_isp.isp_fd;
	pthread_mutex_unlock(&g_lock);

	/* Wait for ISPF frame-done interrupt (up to 200 ms).
	 * isp_fh8632v1.ko returns remaining jiffies (> 0) on wakeup, 0 on timeout, < 0 on error. */
	int wr = ioctl(fd, ISP_IOC_WAIT_ISPF, &timeout_ms);
	if (wr <= 0) {
		if (wr < 0)
			usleep(10000); /* avoid 100% CPU busy-spin on error/close */
		return 0;
	}

	pthread_mutex_lock(&g_lock);
	if (!g_isp.inited || g_isp.paused || g_isp.isp_fd < 0) {
		pthread_mutex_unlock(&g_lock);
		return 0;
	}

	/* Swap ping-pong stat buffer */
	ioctl(g_isp.isp_fd, ISP_IOC_SWAP, 0);
	(void)ioctl(g_isp.isp_fd, ISP_IOC_GET_STAT_OFF, &stat_off);

	g_isp.frame_cnt++;
	if (!g_isp.ae_en || !g_isp.ispf) {
		pthread_mutex_unlock(&g_lock);
		return 0;
	}

	/* Run clean-room AE/AWB every 2 frames (matches sensor exposure delay) */
	if ((g_isp.frame_cnt % 2u) != 0u) {
		pthread_mutex_unlock(&g_lock);
		return 0;
	}

	/* Read 9-zone AWB0 RGB statistics from ISPF+0x9b00 (9 zones x {R, G, B, cnt}).
	 * Weight center zone (z==4) 2x for center-weighted AE metering. */
	uint64_t r_tot = 0, g_tot = 0, b_tot = 0, rgb_cnt = 0;
	uint64_t luma_wsum = 0, luma_wtot = 0;
	for (int z = 0; z < 9; z++) {
		uint32_t base = 0x9b00u + (uint32_t)(z * 16);
		uint32_t rs = r32(g_isp.ispf, base + 0);
		uint32_t gs = r32(g_isp.ispf, base + 4);
		uint32_t bs = r32(g_isp.ispf, base + 8);
		uint32_t cn = r32(g_isp.ispf, base + 12);
		if (cn > 0) {
			r_tot += rs;
			g_tot += gs;
			b_tot += bs;
			rgb_cnt += cn;
			uint32_t zg = gs / cn;
			uint32_t w = (z == 4) ? 2u : 1u;
			luma_wsum += (uint64_t)zg * w;
			luma_wtot += w;
		}
	}

	if (rgb_cnt == 0 || luma_wtot == 0) {
		pthread_mutex_unlock(&g_lock);
		return 0;
	}

	/* Linear 10-bit RGB averages (0..1023); subtract residual pedestal for accurate AWB ratio */
	uint32_t r_avg = (uint32_t)(r_tot / rgb_cnt);
	uint32_t g_avg = (uint32_t)(g_tot / rgb_cnt);
	uint32_t b_avg = (uint32_t)(b_tot / rgb_cnt);
	uint32_t luma10 = (uint32_t)(luma_wsum / luma_wtot);
	uint32_t luma = luma10 >> 2;

	if (g_isp.frame_cnt <= 30u || (g_isp.frame_cnt % 100u) == 0u) {
		fprintf(stderr, "[fh8632-ispv1] frame=%u luma10=%u(8b=%u) RGB=(%u,%u,%u) lines=%u gain=0x%x wb=(0x%x,0x%x,0x%x)\n",
			g_isp.frame_cnt, luma10, luma, r_avg, g_avg, b_avg,
			g_isp.ae_intt >> 4, g_isp.ae_gain, g_isp.wb_r, g_isp.wb_g, g_isp.wb_b);
		fflush(stderr);
	}

	/* Proportional AE with deadband (+/- 10%) and smooth step clamp
	 * Note: MIS2008 set_intt expects U28.4 fixed point (lines << 4)! */
	uint32_t tgt = g_isp.ae_target;
	if (luma < (tgt * 9u) / 10u || luma > (tgt * 11u) / 10u) {
		uint32_t eff_luma = (luma < 4u) ? 4u : luma;
		double ratio = (double)tgt / (double)eff_luma;
		double step = 1.0 + 0.35 * (ratio - 1.0);
		if (step < 0.70) step = 0.70;
		if (step > 1.45) step = 1.45;

		double lines_cur = (double)(g_isp.ae_intt >> 4);
		double exp_cur = lines_cur * ((double)g_isp.ae_gain / 64.0);
		double exp_new = exp_cur * step;
		uint32_t max_lines = 1110u; /* 1125 - 15 lines for 1080p */
		uint32_t new_lines, new_intt, new_gain;

		if (exp_new < 4.0)
			exp_new = 4.0;
		if (exp_new > (double)max_lines * 32.0)
			exp_new = (double)max_lines * 32.0;

		if (exp_new <= (double)max_lines) {
			new_lines = (uint32_t)(exp_new + 0.5);
			if (new_lines < 1u) new_lines = 1u;
			new_gain = 0x40u;
		} else {
			new_lines = max_lines;
			new_gain = (uint32_t)((exp_new / (double)max_lines) * 64.0 + 0.5);
			if (new_gain < 0x40u) new_gain = 0x40u;
			if (new_gain > 0x800u) new_gain = 0x800u;
		}
		new_intt = new_lines << 4;

		if (new_intt != g_isp.ae_intt && g_isp.sensor && g_isp.sensor->set_intt) {
			g_isp.sensor->set_intt(new_intt);
			g_isp.ae_intt = new_intt;
		}
		if (new_gain != g_isp.ae_gain && g_isp.sensor && g_isp.sensor->set_gain) {
			g_isp.sensor->set_gain(new_gain);
			g_isp.ae_gain = new_gain;
		}
	}

	/* Clean-room damped Grey-World AWB when scene is not pitch black */
	if (r_avg > 16u && g_avg > 16u && b_avg > 16u) {
		uint32_t tgt_r = (g_avg * 0x200u) / r_avg;
		uint32_t tgt_b = (g_avg * 0x200u) / b_avg;
		if (tgt_r < 0x140u) tgt_r = 0x140u;
		if (tgt_r > 0x600u) tgt_r = 0x600u;
		if (tgt_b < 0x140u) tgt_b = 0x140u;
		if (tgt_b > 0x700u) tgt_b = 0x700u;
		g_isp.wb_r = (g_isp.wb_r * 3u + tgt_r) >> 2;
		g_isp.wb_g = 0x200u;
		g_isp.wb_b = (g_isp.wb_b * 3u + tgt_b) >> 2;
		ispv1_apply_wb_gains(g_isp.wb_r, g_isp.wb_g, g_isp.wb_b);
	}
	pthread_mutex_unlock(&g_lock);

	return 0;
}

FH_SINT32 API_ISP_Pause(FH_VOID)
{
	pthread_mutex_lock(&g_lock);
	g_isp.paused = 1;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_Resume(FH_VOID)
{
	pthread_mutex_lock(&g_lock);
	g_isp.paused = 0;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_Exit(FH_VOID)
{
	pthread_mutex_lock(&g_lock);
	g_isp.paused = 1;
	g_isp.inited = 0;
	g_isp.started = 0;
	if (g_isp.ispp && g_isp.ispf) {
		w32(g_isp.ispp, 0x064, 0u);
		if (g_isp.ispp_pkg.vaddr)
			*p32(g_isp.ispp_pkg.vaddr, 0x020) = 0u;
		usleep(120000);
		w32(g_isp.ispf, 0x200, r32(g_isp.ispf, 0x200) | 0x01000000u);
		w32(g_isp.ispp, 0x010, r32(g_isp.ispp, 0x010) & ~1u);
		w32(g_isp.ispf, 0x014, r32(g_isp.ispf, 0x014) & ~1u);
	}
	if (g_isp.isp_fd >= 0) {
		ioctl(g_isp.isp_fd, ISP_IOC_STOP, 0);
		close(g_isp.isp_fd);
		g_isp.isp_fd = -1;
	}
	if (g_isp.ispp_map_base) {
		munmap(g_isp.ispp_map_base, g_isp.ispp_map_len);
		g_isp.ispp_map_base = NULL;
		g_isp.ispp_map_len = 0;
		g_isp.ispp = NULL;
	}
	if (g_isp.ispf_map_base) {
		munmap(g_isp.ispf_map_base, g_isp.ispf_map_len);
		g_isp.ispf_map_base = NULL;
		g_isp.ispf_map_len = 0;
		g_isp.ispf = NULL;
	}
	if (g_isp.mem_fd >= 0) {
		close(g_isp.mem_fd);
		g_isp.mem_fd = -1;
	}
	pthread_mutex_unlock(&g_lock);
	return 0;
}

FH_SINT32 API_ISP_SoftReset(FH_VOID)
{
	return 0;
}

FH_SINT32 API_ISP_DetectPicSize(FH_VOID)
{
	return 0;
}

FH_SINT32 API_ISP_GetAeInfo(ISP_AE_INFO *pstAeInfo)
{
	if (!pstAeInfo)
		return -1;
	memset(pstAeInfo, 0, sizeof(*pstAeInfo));
	pstAeInfo->u32Intt       = g_isp.ae_intt;
	pstAeInfo->u32SensorGain = g_isp.ae_gain;
	pstAeInfo->u32IspGain    = 0x100u;
	pstAeInfo->u32TotalGain  = g_isp.ae_gain;
	return 0;
}

FH_SINT32 API_ISP_SetAeInfo(const ISP_AE_INFO *pstAeInfo)
{
	if (!pstAeInfo)
		return -1;
	g_isp.ae_intt = pstAeInfo->u32Intt ? pstAeInfo->u32Intt : g_isp.ae_intt;
	g_isp.ae_gain = pstAeInfo->u32SensorGain ? pstAeInfo->u32SensorGain : g_isp.ae_gain;
	return 0;
}

FH_SINT32 API_ISP_GetAeCfg(AE_DEFAULT_CFG *pstAeDefaultCfg)
{
	if (!pstAeDefaultCfg)
		return -1;
	memset(pstAeDefaultCfg, 0, sizeof(*pstAeDefaultCfg));
	return 0;
}

FH_SINT32 API_ISP_GetAeStat(ISP_AE_STAT *pstAeStat)
{
	if (!pstAeStat)
		return -1;
	memset(pstAeStat, 0, sizeof(*pstAeStat));
	return 0;
}

FH_SINT32 API_ISP_SetSaturation(ISP_SAT_CFG *pstSatCfg)
{
	if (!pstSatCfg)
		return -1;
	g_isp.sat_cfg = *pstSatCfg;
	return 0;
}

FH_SINT32 API_ISP_GetSaturation(ISP_SAT_CFG *pstSatCfg)
{
	if (!pstSatCfg)
		return -1;
	*pstSatCfg = g_isp.sat_cfg;
	return 0;
}

FH_SINT32 API_ISP_SetMirrorAndflip(FH_BOOL mirror, FH_BOOL flip)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	g_isp.mirror = mirror ? 1 : 0;
	g_isp.flip   = flip ? 1 : 0;
	/* Fullhan isp_sensor_if ABI: bit 0 = flip (vertical), bit 1 = mirror (horizontal) */
	if (g_isp.sensor && g_isp.sensor->set_flipmirror)
		ret = g_isp.sensor->set_flipmirror((FH_UINT32)((g_isp.mirror << 1) | g_isp.flip));
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_SetMirrorAndflipEx(FH_BOOL mirror, FH_BOOL flip, FH_UINT32 bayer)
{
	pthread_mutex_lock(&g_lock);
	g_isp.vi_attr.enBayerType = (ISP_BAYER_TYPE)(bayer & 3u);
	pthread_mutex_unlock(&g_lock);
	return API_ISP_SetMirrorAndflip(mirror, flip);
}

FH_SINT32 API_ISP_GetMirrorAndflip(FH_BOOL *mirror, FH_BOOL *flip)
{
	pthread_mutex_lock(&g_lock);
	if (mirror) *mirror = g_isp.mirror;
	if (flip)   *flip   = g_isp.flip;
	pthread_mutex_unlock(&g_lock);
	return 0;
}

/* Additional API_ISP_* symbols lazily imported by libadvapi.so / libdbi.so / libdci.so */
FH_SINT32 API_ISP_SetSensorIntt(FH_UINT32 intt)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	g_isp.ae_intt = intt;
	if (g_isp.sensor && g_isp.sensor->set_intt)
		ret = g_isp.sensor->set_intt(intt);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_SetSensorGain(FH_UINT32 gain)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	g_isp.ae_gain = gain;
	if (g_isp.sensor && g_isp.sensor->set_gain)
		ret = g_isp.sensor->set_gain(gain);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_SetSensorReg(FH_UINT16 addr, FH_UINT16 data)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->set_sns_reg)
		ret = g_isp.sensor->set_sns_reg(addr, data);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_GetSensorReg(FH_UINT16 addr, FH_UINT16 *data)
{
	int ret = 0;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->get_sns_reg)
		ret = g_isp.sensor->get_sns_reg(addr, data);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_SetSensorFrameRate(int multiple)
{
	int ret = 0;
	if (multiple <= 0)
		return -1;
	pthread_mutex_lock(&g_lock);
	if (g_isp.sensor && g_isp.sensor->set_frame_height)
		ret = g_isp.sensor->set_frame_height((FH_UINT32)multiple);
	pthread_mutex_unlock(&g_lock);
	return ret;
}

FH_SINT32 API_ISP_GetVIState(ISP_VI_STAT_S *pstStat)
{
	if (pstStat) {
		memset(pstStat, 0, sizeof(*pstStat));
		pstStat->u32FrmRate = 25;
		pstStat->u32PicWidth = g_isp.vi_attr.u16PicWidth;
		pstStat->u32PicHeight = g_isp.vi_attr.u16PicHeight;
	}
	return 0;
}

FH_SINT32 API_ISP_AEAlgEn(FH_BOOL bEn)
{
	g_isp.ae_en = bEn ? 1 : 0;
	return 0;
}

FH_SINT32 API_ISP_SetContrastCfg(ISP_CONTRAST_CFG *p) { (void)p; return 0; }
FH_SINT32 API_ISP_GetContrastCfg(ISP_CONTRAST_CFG *p) { if (p) memset(p, 0, sizeof(*p)); return 0; }
FH_SINT32 API_ISP_GetSmartIrCfg(SMART_IR_CFG *p) { if (p) memset(p, 0, sizeof(*p)); return 0; }
FH_SINT32 API_ISP_SetSmartIrCfg(SMART_IR_CFG *p) { (void)p; return 0; }
FH_SINT32 API_ISP_SetLtmCfg(ISP_LTM_CFG *p) { (void)p; return 0; }
FH_SINT32 API_ISP_GetLtmCfg(ISP_LTM_CFG *p) { if (p) memset(p, 0, sizeof(*p)); return 0; }
FH_SINT32 API_ISP_SetApcCfg(ISP_APC_CFG *p) { (void)p; return 0; }
FH_SINT32 API_ISP_GetApcCfg(ISP_APC_CFG *p) { if (p) memset(p, 0, sizeof(*p)); return 0; }
FH_SINT32 API_ISP_AWBSendCmd(FH_UINT32 cmd, FH_VOID *p)
{
	(void)cmd; (void)p;
	pthread_mutex_lock(&g_lock);
	ispv1_apply_wb_gains(g_isp.wb_r, g_isp.wb_g, g_isp.wb_b);
	pthread_mutex_unlock(&g_lock);
	return 0;
}
FH_SINT32 API_ISP_AESendCmd(FH_UINT32 cmd, FH_VOID *p) { (void)cmd; (void)p; return 0; }
FH_SINT32 API_ISP_GetAwb1Stat(const ISP_AWB_INFO *p) { (void)p; return 0; }
FH_SINT32 API_ISP_ReadMallocedMem(FH_SINT32 id, FH_UINT32 off, FH_UINT32 *buf) { (void)id; (void)off; if (buf) *buf = 0; return 0; }
FH_SINT32 API_ISP_WriteMallocedMem(FH_SINT32 id, FH_UINT32 off, FH_UINT32 *buf) { (void)id; (void)off; (void)buf; return 0; }
FH_SINT32 API_ISP_ImportMallocedMem(FH_SINT32 id, FH_UINT32 off, FH_UINT32 *buf, FH_UINT32 sz) { (void)id; (void)off; (void)buf; (void)sz; return 0; }
FH_SINT32 API_ISP_ExportMallocedMem(FH_SINT32 id, FH_UINT32 off, FH_UINT32 *buf, FH_UINT32 sz) { (void)id; (void)off; (void)buf; (void)sz; return 0; }
FH_SINT32 API_ISP_Dump_Param(FH_UINT32 *addr, FH_UINT32 *sz) { return API_ISP_GetBinAddr(addr, sz); }
FH_SINT32 API_ISP_GetIspMode(FH_UINT32 *mode) { if (mode) *mode = g_isp.mode; return 0; }
FH_SINT32 API_ISP_SetIspParam(ISP_DEFAULT_PARAM *p) { (void)p; return 0; }
FH_SINT32 API_ISP_EnableCircularErrStopFlow(FH_VOID) { return 0; }
FH_SINT32 API_ISP_DisableCircularErrStopFlow(FH_VOID) { return 0; }
FH_SINT32 API_ISP_CLEAN_CIRCLUAR_BUFF(FH_VOID) { return 0; }
