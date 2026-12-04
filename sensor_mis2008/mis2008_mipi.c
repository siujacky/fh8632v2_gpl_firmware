/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * MIS2008 MIPI 1080p sensor library for OpenIPC FH8833/FH8632v2 (fh8852v100 ISP).
 * Register tables, MIPI PHY timing, gain/exposure formulas, and Bayer order
 * match the verified FH8632V2 hardware dump while targeting OpenIPC's fh8852v100
 * 104-byte struct isp_sensor_if ABI and FORMAT_1080P{15,20,25,30} enums.
 */

#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fh_defs.h"
#include "isp_func_def.h"
#include "isp_sensor_if.h"
#include "sensor_ops.h"
#include "isp_enum.h"
#include "mipi_ctrl.h"
#include "mis2008_mipi.h"

extern unsigned int NAME(ImageParam)[4], NAME(contrast)[12],
	NAME(saturation)[12], NAME(sharpness)[12],
	NAME(MirrorFlipBayerFormat)[4], NAME(AwbGain)[4][3],
	NAME(LtmMapping00)[128], NAME(LtmMapping01)[128],
	NAME(LtmMapping02)[128], NAME(LtmMapping03)[128],
	NAME(LtmMapping04)[128], NAME(LtmMapping05)[128],
	NAME(LtmMapping06)[128], NAME(LtmMapping07)[128],
	NAME(LtmMapping08)[128], NAME(LtmMapping09)[128],
	NAME(LtmMapping10)[128];

static FH_UINT16 mis2008_i2c_addr = MIS2008_I2C_ADDR_8BIT;
static FH_UINT32 inited;
static FH_UINT32 wdr_flag;
static FH_UINT32 m_gain = 0x40;
static FH_UINT32 m_intt = 0x1d0;
static FH_UINT32 sensor_fmt = FORMAT_1080P25;

static int fmt_frame_width(FH_UINT32 format)
{
	switch (format) {
	case FORMAT_1080P15:
		return MIS2008_FRAME_W_15;
	case FORMAT_1080P20:
		return MIS2008_FRAME_W_20;
	case FORMAT_1080P25:
		return MIS2008_FRAME_W_25;
	case FORMAT_1080P30:
		return MIS2008_FRAME_W_30;
	default:
		return 0;
	}
}

static int GetSensorViAttr(ISP_VI_ATTR_S *vi_attr)
{
	int wnd_w;

	if (vi_attr == NULL)
		return FH_ERR_NULL_POINTER;

	wnd_w = fmt_frame_width(sensor_fmt);
	if (!wnd_w)
		return FH_ERR_ISP_NO_SUPPORT_FORMAT;

	vi_attr->u16WndHeight = MIS2008_FRAME_H;
	vi_attr->u16WndWidth = (FH_UINT16)wnd_w;
	vi_attr->u16InputHeight = MIS2008_ACTIVE_H;
	vi_attr->u16InputWidth = MIS2008_ACTIVE_W;
	vi_attr->u16OffsetX = 0;
	vi_attr->u16OffsetY = 0;
	vi_attr->u16PicHeight = MIS2008_ACTIVE_H;
	vi_attr->u16PicWidth = MIS2008_ACTIVE_W;
	vi_attr->enBayerType = BAYER_GRBG;
	return 0;
}

static void SensorReset(void)
{
}

static int GetSensorGain(FH_UINT32 *u32Gain)
{
	FH_UINT16 reg_gain;

	if (u32Gain == NULL)
		return FH_ERR_NULL_POINTER;

	*u32Gain = m_gain;
	reg_gain = Sensor_Read(0x3102);
	if (reg_gain <= 0x1f)
		Sensor_Write(0x3a02, 0x0b);
	else
		Sensor_Write(0x3a02, 0x0a);
	return 0;
}

/*
 * MIS2008 gain encoding (U10.6 input, 0x40 = 1x):
 *   0x3102 = (again_coarse << 5) | again_fine
 *   0x3700 = dgain_coarse
 *   0x3701 = dgain_fine
 */
static int SetSensorGain(FH_UINT32 gain)
{
	FH_UINT8 ag_c = 0, ag_f = 0, dg_c = 0, dg_f = 0xa0;

	if (gain < 0x40)
		gain = 0x40;
	m_gain = gain;

	if (gain <= 0x7f) {
		ag_c = 0;
		ag_f = (FH_UINT8)((gain >> 1) - 0x20);
		dg_c = 0;
		dg_f = 0xa0;
	} else if (gain <= 0xff) {
		ag_c = 1;
		ag_f = (FH_UINT8)((gain >> 2) - 0x20);
		dg_c = 0;
		dg_f = 0xa0;
	} else if (gain <= 0x1ff) {
		ag_c = 2;
		ag_f = (FH_UINT8)((gain >> 3) - 0x20);
		dg_c = 0;
		dg_f = 0xa0;
	} else if (gain <= 0x3ff) {
		ag_c = 3;
		ag_f = (FH_UINT8)((gain >> 4) - 0x20);
		dg_c = 0;
		dg_f = 0xa0;
	} else if (gain <= 0x7ff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 0;
		dg_f = (FH_UINT8)(0x80u + ((gain - 0x400u) >> 3));
	} else if (gain <= 0xfff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 1;
		dg_f = (FH_UINT8)((gain - 0x800) >> 3);
	} else if (gain <= 0x17ff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 2;
		dg_f = (FH_UINT8)((gain - 0x1000) >> 3);
	} else if (gain <= 0x1fff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 3;
		dg_f = (FH_UINT8)((gain - 0x1800) >> 3);
	} else if (gain <= 0x27ff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 4;
		dg_f = (FH_UINT8)((gain - 0x2000) >> 3);
	} else if (gain <= 0x2fff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 5;
		dg_f = (FH_UINT8)((gain - 0x2800) >> 3);
	} else if (gain <= 0x37ff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 6;
		dg_f = (FH_UINT8)((gain - 0x3000) >> 3);
	} else if (gain <= 0x3fff) {
		ag_c = 3;
		ag_f = 31;
		dg_c = 7;
		dg_f = (FH_UINT8)((gain - 0x3800) >> 3);
	} else {
		ag_c = 3;
		ag_f = 31;
		dg_c = 7;
		dg_f = 0xff;
	}

	Sensor_Write(0x3102, (FH_UINT16)(((FH_UINT16)ag_c << 5) | ag_f));
	Sensor_Write(0x3700, dg_c);
	Sensor_Write(0x3701, dg_f);
	return 0;
}

static int GetSensorIntt(FH_UINT32 *intt)
{
	if (intt == NULL)
		return FH_ERR_NULL_POINTER;
	*intt = m_intt << 4;
	return 0;
}

static int SetSensorIntt(FH_UINT32 intt)
{
	FH_UINT32 lines = intt >> 4;

	if (lines == 0)
		lines = 1;
	if (lines > 0xffffu)
		lines = 0xffffu;
	Sensor_Write(0x3100, (FH_UINT16)((lines >> 8) & 0xff));
	Sensor_Write(0x3101, (FH_UINT16)(lines & 0xff));
	m_intt = lines;
	return 0;
}

static int SetSensorFrameHeight(FH_UINT32 multiple)
{
	ISP_VI_ATTR_S attr;
	FH_UINT32 height;

	if (multiple == 0 || multiple > 58u)
		return -1;
	if (GetSensorViAttr(&attr) != 0)
		return -1;
	height = (FH_UINT32)attr.u16WndHeight * multiple;
	if (height > 0xffffu)
		height = 0xffffu;
	Sensor_Write(0x3201, (FH_UINT16)(height & 0xff));
	Sensor_Write(0x3200, (FH_UINT16)((height >> 8) & 0xff));
	return 0;
}

static int Sensor_Isconnect(void)
{
	static const FH_UINT16 candidates[2] = { 0x60, 0x64 };
	int i;

	for (i = 0; i < 2; i++) {
		FH_UINT16 pid1, pid2;

		if (SensorDevice_Init(candidates[i] >> 1, 2) != 0)
			continue;
		pid1 = Sensor_Read(0x3000);
		if (pid1 != MIS2008_CHIP_ID_H) {
			SensorDevice_Close();
			continue;
		}
		pid2 = Sensor_Read(0x3001);
		SensorDevice_Close();
		if (pid1 == MIS2008_CHIP_ID_H && pid2 == MIS2008_CHIP_ID_L) {
			mis2008_i2c_addr = candidates[i];
			return 1;
		}
	}
	return 0;
}

static void SetSensorMipiCfg(void)
{
	struct mipi_conf config;

	memset(&config, 0, sizeof(config));
	config.frq_range = R_450_499;
	config.sensor_mode = NON_WDR;
	config.raw_type = RAW12;
	config.lf_vc_id = 0xff;
	config.sf_vc_id = 0;
	config.lane_num = 2;
	mipi_init(&config);
}

static int Sensor_Init(void)
{
	SetSensorMipiCfg();
	if (!Sensor_Isconnect())
		return -1;
	if (SensorDevice_Init(mis2008_i2c_addr >> 1, 2) != 0)
		return -1;
	SensorReset();
	m_gain = 0x40;
	m_intt = 0x1d0;
	inited = 1;
	return 0;
}

static int Sensor_DeInit(void)
{
	SensorReset();
	inited = 0;
	return SensorDevice_Close();
}

static int SetSensorFmt(int format)
{
	const int n = (int)(sizeof(Sensor_Cfg_MIS2008_MIPI_1080P30) /
			    sizeof(Sensor_Cfg_MIS2008_MIPI_1080P30[0]) / 2);
	int wnd_w;
	int i;

	wnd_w = fmt_frame_width((FH_UINT32)format);
	if (!wnd_w)
		return FH_ERR_ISP_NO_SUPPORT_FORMAT;

	sensor_fmt = (FH_UINT32)format;
	wdr_flag = ((FH_UINT32)format >> 16) & 1u;

	if (!inited)
		return 0;

	for (i = 0; i < n; i++) {
		FH_UINT16 reg = Sensor_Cfg_MIS2008_MIPI_1080P30[2 * i];
		FH_UINT16 val = Sensor_Cfg_MIS2008_MIPI_1080P30[2 * i + 1];

		if (reg == 0x3202)
			val = (FH_UINT16)((wnd_w >> 8) & 0xff);
		else if (reg == 0x3203)
			val = (FH_UINT16)(wnd_w & 0xff);

		Sensor_Write(reg, val);
		usleep(1000);
	}
	return 0;
}

/* OpenIPC majestic calls API_ISP_SensorKick() and requires kick != NULL */
static int Sensor_Kick(void)
{
	Sensor_Write(0x3006, 0x00);
	return 0;
}

static int SetSensorReg(unsigned short addr, unsigned short data)
{
	Sensor_Write(addr, data);
	return 0;
}

static int GetSensorReg(unsigned short addr, unsigned short *data)
{
	if (data == NULL)
		return FH_ERR_NULL_POINTER;
	*data = Sensor_Read(addr);
	return 0;
}

static int SetSensorFlipMirror(FH_UINT32 sensor_en_stat)
{
	FH_UINT32 mirror = (sensor_en_stat >> 1) & 1u;
	FH_UINT32 flip = sensor_en_stat & 1u;

	Sensor_Write(0x3007, (FH_UINT16)((flip << 1) | mirror));
	return 0;
}

static int GetSensorFlipMirror(FH_UINT32 *sensor_en_stat)
{
	FH_UINT16 v;

	if (sensor_en_stat == NULL)
		return FH_ERR_NULL_POINTER;
	v = Sensor_Read(0x3007);
	*sensor_en_stat = ((FH_UINT32)(v & 1u) << 1) | ((FH_UINT32)(v >> 1) & 1u);
	return 0;
}

static int SetExposureRatio(FH_UINT32 exposure_ratio)
{
	(void)exposure_ratio;
	return 0;
}

static int GetExposureRatio(FH_UINT32 *exposure_ratio)
{
	if (exposure_ratio == NULL)
		return FH_ERR_NULL_POINTER;
	*exposure_ratio = 16;
	return 0;
}

static int GetSensorAttribute(char *name, FH_UINT32 *value)
{
	if (name && value && strcmp(name, "WDR") == 0) {
		*value = wdr_flag;
		return 0;
	}
	return -1;
}

static int GetViMode(int *vi_mode)
{
	if (vi_mode == NULL)
		return FH_ERR_NULL_POINTER;
	*vi_mode = 5; /* MIPI */
	return 0;
}

FH_UINT32 *NAME(GetDefaultParam)(void)
{
	return NAME(ImageParam);
}

FH_UINT32 *NAME(GetContrast)(void)
{
	return NAME(contrast);
}

FH_UINT32 *NAME(GetSaturation)(void)
{
	return NAME(saturation);
}

FH_UINT32 *NAME(GetSharpness)(void)
{
	return NAME(sharpness);
}

FH_UINT32 *NAME(GetMirrorFlipBayerFormat)(void)
{
	return NAME(MirrorFlipBayerFormat);
}

FH_UINT32 *NAME(GetSensorAwbGain)(int idx)
{
	if (idx < 0 || idx >= 4)
		idx = 0;
	return NAME(AwbGain)[idx];
}

FH_UINT32 *NAME(GetSensorLtmCurve)(int idx)
{
	static unsigned int *const curves[] = {
		NAME(LtmMapping00), NAME(LtmMapping01), NAME(LtmMapping02),
		NAME(LtmMapping03), NAME(LtmMapping04), NAME(LtmMapping05),
		NAME(LtmMapping06), NAME(LtmMapping07), NAME(LtmMapping08),
		NAME(LtmMapping09), NAME(LtmMapping10),
	};

	if (idx < 0 || idx >= (int)(sizeof(curves) / sizeof(curves[0])))
		idx = 0;
	return curves[idx];
}

#define SENSOR_MIS2008_MIPI "mis2008_mipi"
struct isp_sensor_if mis2008_mipi;

struct isp_sensor_if *NAME(Sensor_Create)(void)
{
	memset(&mis2008_mipi, 0, sizeof(struct isp_sensor_if));
	mis2008_mipi.name = SENSOR_MIS2008_MIPI;
	mis2008_mipi.init = Sensor_Init;
	mis2008_mipi.get_vi_attr = GetSensorViAttr;
	mis2008_mipi.set_sns_fmt = SetSensorFmt;
	mis2008_mipi.kick = Sensor_Kick;
	mis2008_mipi.get_vi_mode = GetViMode;
	mis2008_mipi.set_gain = SetSensorGain;
	mis2008_mipi.get_gain = GetSensorGain;
	mis2008_mipi.reset = SensorReset;
	mis2008_mipi.get_intt = GetSensorIntt;
	mis2008_mipi.set_intt = SetSensorIntt;
	mis2008_mipi.set_sns_reg = SetSensorReg;
	mis2008_mipi.set_frame_height = SetSensorFrameHeight;
	mis2008_mipi.set_flipmirror = SetSensorFlipMirror;
	mis2008_mipi.get_flipmirror = GetSensorFlipMirror;
	mis2008_mipi.set_exposure_ratio = SetExposureRatio;
	mis2008_mipi.get_exposure_ratio = GetExposureRatio;
	mis2008_mipi.get_sensor_attribute = GetSensorAttribute;
	mis2008_mipi.get_sns_reg = GetSensorReg;
	mis2008_mipi.deinit = Sensor_DeInit;
	return &mis2008_mipi;
}

void NAME(Sensor_Destory)(struct isp_sensor_if *s_if)
{
	(void)s_if;
	memset(&mis2008_mipi, 0, sizeof(struct isp_sensor_if));
}

void NAME(Sensor_Destroy)(struct isp_sensor_if *s_if)
{
	NAME(Sensor_Destory)(s_if);
}
