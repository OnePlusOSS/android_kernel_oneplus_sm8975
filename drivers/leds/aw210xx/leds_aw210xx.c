/*
 * leds-aw210xx.c
 *
 * Copyright (c) 2021 AWINIC Technology CO., LTD
 *
 *  Author: hushanping <hushanping@awinic.com>
 *
 * This program is free software; you can redistribute  it and/or modify it
 * under  the terms of  the GNU General  Public License as published by the
 * Free Software Foundation;  either version 2 of the  License, or (at your
 * option) any later version.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/i2c.h>
#include <linux/of_gpio.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/version.h>
#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/debugfs.h>
#include <linux/miscdevice.h>
#include <linux/uaccess.h>
#include <linux/leds.h>
#include <linux/pm.h>
#include <linux/pinctrl/consumer.h>
#include <linux/workqueue.h>
#include <linux/regulator/consumer.h>
#include <linux/pm_wakeup.h>
#include <soc/oplus/boot/boot_mode.h>
#ifdef CONFIG_OPLUS_CHARGER_MTK
#include <mt-plat/mtk_boot_common.h>
#endif

#include "leds_aw210xx.h"
#include "leds_aw210xx_wave_data.h"
#include "Dcs/DcsReport.h"
#include "aw_breath_algorithm.h"
//#include "leds_aw210xx_reg.h"

#define DLED_NUM 2
#define DLED_RGB_NUM 3

static struct aw210xx *aw210xx_g_chip[DLED_NUM][DLED_RGB_NUM] = {{NULL,NULL,NULL}, {NULL,NULL,NULL}};
struct aw210xx *aw210xx_glo;
static int max_led = 0;
static int workqueue_flag = 0;
//static int dec_flag = 1;
static int ledbri[5] = {0};
//static int led_esd_color[3][4] = {0};
static int load_num = 0;
static int music_rate = 300;
static int music_timer = 0;
static int brightness_ratio = 255;
static int aw210xx_hw_enable(struct aw210xx *aw210xx, bool flag);
static int aw210xx_led_init(struct aw210xx *aw210xx);
static void aw210xx_abnormal_check_stop(struct aw210xx *aw);
static void aw210xx_abnormal_check_kick(struct aw210xx *aw);
static void aw210xx_group_apply_effect(struct aw210xx *aw210xx);
static void abnormal_reset_check_work_func(struct work_struct *work);
static bool aw210xx_esd_check(struct aw210xx *ic,
			      struct aw210xx_fault_regs *regs);
static int aw210xx_led_change_mode(struct aw210xx *led, enum AW2023_LED_MODE mode);
static int aw210xx_read_chipid(struct aw210xx *aw210xx);
static void reset_led(void);
static bool aw210xx_group_check_led_enabled(struct aw210xx *aw210xx);
static void aw210xx_music_stop(struct aw210xx *aw210xx);
static void aw210xx_music_work_routine(struct work_struct *work);
static bool aw210xx_sys_bus_blocked(struct aw210xx *aw);
static void aw210xx_group_stop_effect_flow(struct aw210xx *aw210xx);
static void aw210xx_runtime_quiesce(struct aw210xx *aw);
static void aw210xx_runtime_restore(struct aw210xx *aw);

/******************************************************
 *
 * Marco
 *
 ******************************************************/
#define AW210XX_DRIVER_VERSION "V0.4.0"
#define AW_I2C_RETRIES 5
#define AW_I2C_RETRY_DELAY 1
#define AW_READ_CHIPID_RETRIES 2
#define AW_READ_CHIPID_RETRY_DELAY 1
#define AW_START_TO_BREATH 200
#define AW210XX_GROUP_FLOW_FRAME_MS 20
#define AW210XX_MUSIC_BR_MAX			255
#define LED_ESD_WORK_TIME					3

#define R_ISNK_ON_MASK					0x04
#define G_ISNK_ON_MASK					0x02
#define B_ISNK_ON_MASK					0x01

#define LED_SUPPORT_TYPE					"support"
// #define BLINK_USE_AW210XX
static int workqueue_flow_flag = 0;
static bool force_check_error;
module_param(force_check_error, bool, 0644);
MODULE_PARM_DESC(force_check_error, "Force abnormal reset check error for debug");
struct aw210xx *led_default;

static void run_flow_effect(struct aw210xx *aw210xx);
static void run_rainbow_effect(struct aw210xx *aw210xx);

static bool oplus_boot_mode_is_power_off_charging(void)
{
#ifdef CONFIG_OPLUS_CHARGER_MTK
	if (get_boot_mode() == KERNEL_POWER_OFF_CHARGING_BOOT) {
		return true;
	} else {
		return false;
	}
#else
	return qpnp_is_power_off_charging();
#endif
}

/******************************************************
 *
 * aw210xx i2c write/read
 *
 ******************************************************/

static int aw210xx_i2c_write(struct aw210xx *aw210xx,
		unsigned char reg_addr, unsigned char reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	if (aw210xx == NULL) {
		AW_ERR("aw210xx_i2c_write aw210xx is NULL \n");
		return 0;
	}

	/* R2/S2: symmetric with read — no GENI access across system suspend. */
	if (aw210xx_sys_bus_blocked(aw210xx))
		return -EBUSY;

	while (cnt < AW_I2C_RETRIES) {
		ret = i2c_smbus_write_byte_data(aw210xx->i2c,
				reg_addr, reg_data);
		if (ret < 0)
			AW_ERR("i2c_write fail cnt=%d ret=%d addr=0x%x data=0x%x id:%x rgbid:%d \n", cnt, ret, reg_addr, reg_data, aw210xx->aw210xx_led_id, aw210xx->id);
		else
			break;
		cnt++;
		usleep_range(AW_I2C_RETRY_DELAY * 1000,
				AW_I2C_RETRY_DELAY * 1000 + 500);
	}
	return ret;
}

int aw210xx_i2c_read(struct aw210xx *aw210xx,
		unsigned char reg_addr, unsigned char *reg_data)
{
	int ret = -1;
	unsigned char cnt = 0;

	if (aw210xx == NULL) {
		AW_ERR("aw210xx_i2c_read aw210xx is NULL \n");
		return 0;
	}

	/* R2/S2: block while system_suspended (set in runtime_quiesce). */
	if (aw210xx_sys_bus_blocked(aw210xx))
		return -EBUSY;

	while (cnt < AW_I2C_RETRIES) {
		ret = i2c_smbus_read_byte_data(aw210xx->i2c, reg_addr);
		if (ret < 0) {
			AW_ERR("i2c_read fail cnt=%d ret=%d addr=0x%x id:%x \n", cnt, ret, reg_addr, aw210xx->aw210xx_led_id);
		} else {
			*reg_data = ret;
			break;
		}
		cnt++;
		usleep_range(AW_I2C_RETRY_DELAY * 1000,
				AW_I2C_RETRY_DELAY * 1000 + 500);
	}

	return ret;
}

static int aw210xx_i2c_write_bits(struct aw210xx *aw210xx,
		unsigned char reg_addr, unsigned int mask,
		unsigned char reg_data)
{
	unsigned char reg_val = 0;
	int ret;

	ret = aw210xx_i2c_read(aw210xx, reg_addr, &reg_val);
	if (ret < 0)
		return ret;
	reg_val &= mask;
	reg_val |= (reg_data & (~mask));
	return aw210xx_i2c_write(aw210xx, reg_addr, reg_val);
}

static void aw210xx_uvlo_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_UVCR,
				AW210XX_BIT_UVPD_MASK,
				AW210XX_BIT_UVPD_DISENA);
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_UVCR,
				AW210XX_BIT_UVDIS_MASK,
				AW210XX_BIT_UVDIS_DISENA);
	} else {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_UVCR,
				AW210XX_BIT_UVPD_MASK,
				AW210XX_BIT_UVPD_ENABLE);
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_UVCR,
				AW210XX_BIT_UVDIS_MASK,
				AW210XX_BIT_UVDIS_ENABLE);
	}
}

static void aw210xx_sbmd_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR2,
				AW210XX_BIT_SBMD_MASK,
				AW210XX_BIT_SBMD_ENABLE);
		aw210xx->sdmd_flag = 1;
	} else {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR2,
				AW210XX_BIT_SBMD_MASK,
				AW210XX_BIT_SBMD_DISENA);
		aw210xx->sdmd_flag = 0;
	}
}

static void aw210xx_rgbmd_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR2,
				AW210XX_BIT_RGBMD_MASK,
				AW210XX_BIT_RGBMD_ENABLE);
		aw210xx->rgbmd_flag = 1;
	} else {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR2,
				AW210XX_BIT_RGBMD_MASK,
				AW210XX_BIT_RGBMD_DISENA);
		aw210xx->rgbmd_flag = 0;
	}
}

static void aw210xx_apse_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_APSE_MASK,
				AW210XX_BIT_APSE_ENABLE);
	} else {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_APSE_MASK,
				AW210XX_BIT_APSE_DISENA);
	}
}

/*****************************************************
* aw210xx led function set
*****************************************************/
static int32_t aw210xx_osc_pwm_set(struct aw210xx *aw210xx)
{
	switch (aw210xx->osc_clk) {
	case CLK_FRQ_16M:
		AW_LOG("osc is 16MHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_16MHz);
		break;
	case CLK_FRQ_8M:
		AW_LOG("osc is 8MHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_8MHz);
		break;
	case CLK_FRQ_1M:
		AW_LOG("osc is 1MHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_1MHz);
		break;
	case CLK_FRQ_512k:
		AW_LOG("osc is 512KHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_512kHz);
		break;
	case CLK_FRQ_256k:
		AW_LOG("osc is 256KHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_256kHz);
		break;
	case CLK_FRQ_125K:
		AW_LOG("osc is 125KHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_125kHz);
		break;
	case CLK_FRQ_62_5K:
		AW_LOG("osc is 62.5KHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_62_5kHz);
		break;
	case CLK_FRQ_31_25K:
		AW_LOG("osc is 31.25KHz!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CLKFRQ_MASK,
				AW210XX_BIT_CLKFRQ_31_25kHz);
		break;
	default:
		AW_LOG("this clk_pwm is unsupported!\n");
		return -AW210XX_CLK_MODE_UNSUPPORT;
	}

	return 0;
}

static int32_t aw210xx_br_res_set(struct aw210xx *aw210xx)
{
	switch (aw210xx->br_res) {
	case BR_RESOLUTION_8BIT:
		AW_LOG("br resolution select 8bit!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_PWMRES_MASK,
				AW210XX_BIT_PWMRES_8BIT);
		break;
	case BR_RESOLUTION_9BIT:
		AW_LOG("br resolution select 9bit!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_PWMRES_MASK,
				AW210XX_BIT_PWMRES_9BIT);
		break;
	case BR_RESOLUTION_12BIT:
		AW_LOG("br resolution select 12bit!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_PWMRES_MASK,
				AW210XX_BIT_PWMRES_12BIT);
		break;
	case BR_RESOLUTION_9_AND_3_BIT:
		AW_LOG("br resolution select 9+3bit!\n");
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_PWMRES_MASK,
				AW210XX_BIT_PWMRES_9_AND_3_BIT);
		break;
	default:
		AW_LOG("this br_res is unsupported!\n");
		return -AW210XX_CLK_MODE_UNSUPPORT;
	}

	return 0;
}

/*****************************************************
* aw210xx debug interface set
*****************************************************/
static void aw210xx_update(struct aw210xx *aw210xx)
{
	aw210xx_i2c_write(aw210xx, AW210XX_REG_UPDATE, AW210XX_UPDATE_BR_SL);
}

static void aw210xx_global_set(struct aw210xx *aw210xx)
{
	if (aw210xx->light_sensor_state) {
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCCR, aw210xx->glo_current_max);
	}
	else {
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCCR, aw210xx->glo_current_min);
	}
}

static void aw210xx_current_set(struct aw210xx *aw210xx)
{
	if (aw210xx->light_sensor_state) {
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCCR, aw210xx->glo_current_min);
	}
	else {
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCCR, aw210xx->glo_current_max);
	}
}

/*********************************************************
 *
 * light effect
 *
 ********************************************************/
 /*初始化四颗灯，每科灯需要的结构体数据*/
static void aw210xx_rgb_multi_breath_init(const AW_MULTI_BREATH_DATA_STRUCT *data, effect_select_t effect)
{
	unsigned char i;

	aw210xx_interface[effect].getBrightnessfunc = aw210xx_get_breath_brightness_algo_func(BREATH_ALGO_GAMMA_CORRECTION);//leds_aw210xx.h定义AW_COLORFUL_INTERFACE_STRUCT aw210xx_interface；aw_breath_algorithm.h中定义了该函数getBrightnessfunc
	algo_data[effect].cur_frame = 0;//aw_lamp_interface.h中定义了algo_data
	algo_data[effect].total_frames = 20;
	for (i = 0; i < 3; i++) {
		algo_data[effect].data_start[i] = 0;
		algo_data[effect].data_end[i] = 0;
	}
	aw210xx_interface[effect].p_algo_data = &algo_data[effect];
	AW_ERR("MTC_LOG: enter %s\n", __func__);

	for (i = 0; i < RGB_NUM; i++) { //RGB_NUM is 4，表示4颗RGB灯
		colorful_cur_frame[effect][i] = 0;//leds_aw210xx.h中定义了
		colorful_total_frames[effect][i] = 20;//leds_aw210xx.h中定义了
		colorful_cur_color_index[effect][i] = 0;//leds_aw210xx.h中定义了
		colorful_cur_phase[effect][i] = 0;//leds_aw210xx.h中定义了
		colorful_phase_nums[effect][i] = 5;
		breath_cur_phase[effect][i] = 0;
		breath_phase_nums[effect][i] = 6;
		aw210xx_algo_data[effect][i].cur_frame = 0;//leds_aw210xx.h中定义ALGO_DATA_STRUCT aw210xx_algo_data[RGB_NUM]，每一颗灯有有一个该变量
		aw210xx_algo_data[effect][i].total_frames = (data[i].time[0] + data[i].frame_factor - 1) / data[i].frame_factor + 1;
		aw210xx_algo_data[effect][i].data_start[0] = data[i].fadel[0].r;
		aw210xx_algo_data[effect][i].data_end[0] = data[i].fadeh[0].r;
		aw210xx_algo_data[effect][i].data_start[1] = data[i].fadel[0].g;
		aw210xx_algo_data[effect][i].data_end[1] = data[i].fadeh[0].g;
		aw210xx_algo_data[effect][i].data_start[2] = data[i].fadel[0].b;
		aw210xx_algo_data[effect][i].data_end[2] = data[i].fadeh[0].b;
		source_color[effect][i].r = 0x00;
		source_color[effect][i].g = 0x00;
		source_color[effect][i].b = 0x00;
		destination_color[effect][i].r = 0x00;
		destination_color[effect][i].g = 0x00;
		destination_color[effect][i].b = 0x00;
		loop_end[effect][i] = 0;
		breath_cur_loop[effect][i]=0;
	}
}

static void aw210xx_update_frame_idx( AW_MULTI_BREATH_DATA_STRUCT *data, effect_select_t effect)
{
	unsigned char i;
	int update_frame_idx = 0;
    int index,dest_index;
    
	//AW_ERR("MTC_LOG: enter %s\n", __func__);
	for (i = 0; i < RGB_NUM; i++) {
		update_frame_idx = 1;
		if (loop_end[effect][i] == 1) //leds_aw210xx.h中定义
			continue;

		aw210xx_algo_data[effect][i].cur_frame++;
		if (aw210xx_algo_data[effect][i].cur_frame >= aw210xx_algo_data[effect][i].total_frames) {
			aw210xx_algo_data[effect][i].cur_frame = 0;
			breath_cur_phase[effect][i]++;//leds_aw210xx.h中定义了该变量
			if(data[i].color_nums == 5){
				if(breath_cur_phase[effect][i] == 6){
					if(0 == data[i].repeat_nums){
							breath_cur_phase[effect][i] = 0;
							breath_cur_loop[effect][i] = 0;
						}
						else if(breath_cur_loop[effect][i] < data[i].repeat_nums - 1){
							breath_cur_phase[effect][i] = 0;
							breath_cur_loop[effect][i]++;
						}
				}
			}else{
				if(breath_cur_phase[effect][i] == 5){
					if(0 == data[i].repeat_nums){
						breath_cur_phase[effect][i] = 1;
						breath_cur_loop[effect][i] = 0;//leds_aw210xx.h中定义了该变量
					}
					else if(breath_cur_loop[effect][i] < data[i].repeat_nums - 1){
						breath_cur_phase[effect][i] = 1;
						breath_cur_loop[effect][i]++;
					}
				}
			}
			if (breath_cur_phase[effect][i] >= breath_phase_nums[effect][i]) {
				breath_cur_phase[effect][i] = 0;
				update_frame_idx = 0;
			}

			if (update_frame_idx) {
				aw210xx_algo_data[effect][i].total_frames =
					(data[i].time[breath_cur_phase[effect][i]])/data[i].frame_factor + 1;
				if(aw210xx_algo_data[effect][i].total_frames == 1){
					continue;
				}
				if (breath_cur_phase[effect][i] == 1) {
					aw210xx_algo_data[effect][i].data_start[0] = data[i].fadel[0].r;
					aw210xx_algo_data[effect][i].data_end[0] = data[i].fadeh[0].r;
					aw210xx_algo_data[effect][i].data_start[1] = data[i].fadel[0].g;
					aw210xx_algo_data[effect][i].data_end[1] = data[i].fadeh[0].g;
					aw210xx_algo_data[effect][i].data_start[2] = data[i].fadel[0].b;
					aw210xx_algo_data[effect][i].data_end[2] = data[i].fadeh[0].b;
				} else if (breath_cur_phase[effect][i] == 2) {
					aw210xx_algo_data[effect][i].data_start[0] = data[i].fadeh[0].r;
					aw210xx_algo_data[effect][i].data_end[0] = data[i].fadeh[0].r;
					aw210xx_algo_data[effect][i].data_start[1] = data[i].fadeh[0].g;
					aw210xx_algo_data[effect][i].data_end[1] = data[i].fadeh[0].g;
					aw210xx_algo_data[effect][i].data_start[2] = data[i].fadeh[0].b;
					aw210xx_algo_data[effect][i].data_end[2] = data[i].fadeh[0].b;
				} else if (breath_cur_phase[effect][i] == 3) {
					aw210xx_algo_data[effect][i].data_start[0] = data[i].fadeh[0].r;
					aw210xx_algo_data[effect][i].data_end[0] = data[i].fadel[0].r;
					aw210xx_algo_data[effect][i].data_start[1] = data[i].fadeh[0].g;
					aw210xx_algo_data[effect][i].data_end[1] = data[i].fadel[0].g;
					aw210xx_algo_data[effect][i].data_start[2] = data[i].fadeh[0].b;
					aw210xx_algo_data[effect][i].data_end[2] = data[i].fadel[0].b;
				} else {
					aw210xx_algo_data[effect][i].data_start[0] = data[i].fadel[0].r;
					aw210xx_algo_data[effect][i].data_end[0] = data[i].fadel[0].r;
					aw210xx_algo_data[effect][i].data_start[1] = data[i].fadel[0].g;
					aw210xx_algo_data[effect][i].data_end[1] = data[i].fadel[0].g;
					aw210xx_algo_data[effect][i].data_start[2] = data[i].fadel[0].b;
					aw210xx_algo_data[effect][i].data_end[2] = data[i].fadel[0].b;
				}
				/* breath_cur_phase[i]++; */
			} else {
				aw210xx_algo_data[effect][i].cur_frame = 0;
				aw210xx_algo_data[effect][i].total_frames = 1;
				aw210xx_algo_data[effect][i].data_start[0] = 0;
				aw210xx_algo_data[effect][i].data_end[0] = 0;
				aw210xx_algo_data[effect][i].data_start[1] = 0;
				aw210xx_algo_data[effect][i].data_end[1] = 0;
				aw210xx_algo_data[effect][i].data_start[2] = 0;
				aw210xx_algo_data[effect][i].data_end[2] = 0;
				loop_end[effect][i] = 1;
			}
		}

		if(data[i].color_nums == 1){
			source_color[effect][i].r = destination_color[effect][i].r;
			source_color[effect][i].g = destination_color[effect][i].g;
			source_color[effect][i].b = destination_color[effect][i].b;
			destination_color[effect][i].r = data[i].rgb_color_list[0].r;
			destination_color[effect][i].g = data[i].rgb_color_list[0].g;
			destination_color[effect][i].b = data[i].rgb_color_list[0].b;		
			
		}else if(data[i].color_nums == 9){
			/*source_color[i].r = data[i].rgb_color_list[breath_cur_loop[i]].r;
			source_color[i].g = data[i].rgb_color_list[breath_cur_loop[i]].g;
			source_color[i].b = data[i].rgb_color_list[breath_cur_loop[i]].b;
			destination_color[i].r = data[i].rgb_color_list[breath_cur_loop[i]+1].r;
			destination_color[i].g = data[i].rgb_color_list[breath_cur_loop[i]+1].g;
			destination_color[i].b = data[i].rgb_color_list[breath_cur_loop[i]+1].b;*/
			index = (i+breath_cur_loop[effect][i])% (RGB_NUM);
			dest_index = (index+1)%RGB_NUM;
			source_color[effect][i].r = data[i].rgb_color_list[index].r;
			source_color[effect][i].g = data[i].rgb_color_list[index].g;
			source_color[effect][i].b = data[i].rgb_color_list[index].b;
			destination_color[effect][i].r = data[i].rgb_color_list[dest_index].r;
			destination_color[effect][i].g = data[i].rgb_color_list[dest_index].g;
			destination_color[effect][i].b = data[i].rgb_color_list[dest_index].b;
		}else{
			source_color[effect][i].r = destination_color[effect][i].r;
			source_color[effect][i].g = destination_color[effect][i].g;
			source_color[effect][i].b = destination_color[effect][i].b;
			if(breath_cur_loop[effect][i] < data[i].color_nums)
			{
				destination_color[effect][i].r = data[i].rgb_color_list[breath_cur_loop[effect][i]].r;
				destination_color[effect][i].g = data[i].rgb_color_list[breath_cur_loop[effect][i]].g;
				destination_color[effect][i].b = data[i].rgb_color_list[breath_cur_loop[effect][i]].b;
			}else
			{
				destination_color[effect][i].r = data[i].rgb_color_list[breath_cur_loop[effect][i]%data[i].color_nums].r;
				destination_color[effect][i].g = data[i].rgb_color_list[breath_cur_loop[effect][i]%data[i].color_nums].g;
				destination_color[effect][i].b = data[i].rgb_color_list[breath_cur_loop[effect][i]%data[i].color_nums].b;
			}
			
		}

//		AW_ERR(" rgb = %d, ufi = %d, breath_cur_phase[%d] = %d, breath_cur_loop = %d, \n",i,update_frame_idx, i, breath_cur_phase[i], breath_cur_loop[i]);
//		AW_ERR(" rgb = %d, cur_frame = %d, total_frames = %d, data_start = %d, data_end= %d \n",i,aw210xx_algo_data[i].cur_frame, aw210xx_algo_data[i].total_frames, aw210xx_algo_data[i].data_start, aw210xx_algo_data[i].data_end);
		
	}
}

static void aw210xx_frame_display(effect_select_t effect)
{
	unsigned char i = 0;
	unsigned char brightness[3] = {0};
	//AW_ERR("MTC_LOG: enter %s\n", __func__);

	for (i = 0; i < RGB_NUM; i++) {
		aw210xx_interface[effect].p_color_1 = &source_color[effect][i];////aw_lamp_interface.h中定义aw210xx_interface,leds_aw210xx_reg.h中定义soruce_color
		aw210xx_interface[effect].p_color_2 = &destination_color[effect][i];//leds_aw210xx.h中定义
		aw210xx_interface[effect].cur_frame = aw210xx_algo_data[effect][i].cur_frame;
		aw210xx_interface[effect].total_frames = aw210xx_algo_data[effect][i].total_frames;
		if(aw210xx_interface[effect].total_frames > 1){
			aw210xx_set_colorful_rgb_data(i, dim_data[effect], &aw210xx_interface[effect]);//aw_lamp_interface.h中定义
			if (breath_cur_phase[effect][i] == 0)
			{
				brightness[0] = 0;
				brightness[1] = 0;
				brightness[2] = 0;
			}
			else {
				brightness[0] = aw210xx_interface[effect].getBrightnessfunc(&aw210xx_algo_data[effect][i],0);//返回一个start_index，貌似是初始亮度
				brightness[1] = aw210xx_interface[effect].getBrightnessfunc(&aw210xx_algo_data[effect][i],1);//返回一个start_index，貌似是初始亮度
				brightness[2] = aw210xx_interface[effect].getBrightnessfunc(&aw210xx_algo_data[effect][i],2);//返回一个start_index，貌似是初始亮度
			}
			aw210xx_set_rgb_brightness(i, fade_data[effect], brightness);//aw_lamp_interface.h中定义
			//AW_ERR("MTC_LOG:aw210xx_frame_display, num is %d, dim_data is 0x%x, fade_data is 0x%x\n", i, dim_data[i], fade_data[i]);
		}
	}
}

static void aw210xx_update_effect(struct aw210xx *aw210xx,effect_select_t effect)
{
	unsigned char i = 0,j=0;
	int ret = -1;

	ret = aw210xx_read_chipid(aw210xx);
	if (ret < 0) {
		reset_led();
		AW_ERR("aw210xx_led retry over\n");
	}

	//AW_ERR("MTC_LOG:pepare to aw210xx_update\n");
	for (i = 0,j=0; i < RGB_NUM; i+=2,j++) {
		/*aw210xx_col_data[j * 3 + 0] = dim_data[i * 3 + 0];
		aw210xx_br_data[j * 3 + 0] = fade_data[i * 3 + 0];
		aw210xx_col_data[j * 3 + 1] = dim_data[i * 3 + 1];
		aw210xx_br_data[j * 3 + 1] = fade_data[i * 3 + 1];
		aw210xx_col_data[j * 3 + 2] = dim_data[i * 3 + 2];
		aw210xx_br_data[j * 3 + 2] = fade_data[i * 3 + 2];*/
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 0], dim_data[effect][i * 3 + 0]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 1], fade_data[effect][i * 3 + 0]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 2], dim_data[effect][i * 3 + 1]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 3], fade_data[effect][i * 3 + 1]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 4], dim_data[effect][i * 3 + 2]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 5], fade_data[effect][i * 3 + 2]);
	}
	/*
	for (i = 0,j=0; i < RGB_NUM; i+=2,j++)  {
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 1], aw210xx_br_data[j * 3 + 0]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 3], aw210xx_br_data[j * 3 + 1]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 5], aw210xx_br_data[j * 3 + 2]);
	}

	for (i = 0,j=0; i < RGB_NUM; i+=2,j++) {
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 0], aw210xx_col_data[j * 3 + 0]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 2], aw210xx_col_data[j * 3 + 1]);
		aw210xx_i2c_write(aw210xx, aw210xx_reg_map[i * 6 + 4], aw210xx_col_data[j * 3 + 2]);
	}*/

	for (i = 1,j=0; i < RGB_NUM; i+=2,j++) {
/*		aw210xx_col_data[j * 3 + 0] = dim_data[i * 3 + 0];
		aw210xx_br_data[j * 3 + 0] = fade_data[i * 3 + 0];
		aw210xx_col_data[j * 3 + 1] = dim_data[i * 3 + 1];
		aw210xx_br_data[j * 3 + 1] = fade_data[i * 3 + 1];
		aw210xx_col_data[j * 3 + 2] = dim_data[i * 3 + 2];
		aw210xx_br_data[j * 3 + 2] = fade_data[i * 3 + 2
*/
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 0], dim_data[effect][i * 3 + 0]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 1], fade_data[effect][i * 3 + 0]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 2], dim_data[effect][i * 3 + 1]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 3], fade_data[effect][i * 3 + 1]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 4], dim_data[effect][i * 3 + 2]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 5], fade_data[effect][i * 3 + 2]);
	}
/*
	for (i = 1,j=0; i < RGB_NUM; i+=2,j++)  {
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 1], aw210xx_br_data[j * 3 + 0]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 3], aw210xx_br_data[j * 3 + 1]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 5], aw210xx_br_data[j * 3 + 2]);
	}

	for (i = 1,j=0; i < RGB_NUM; i+=2,j++) {
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 0], aw210xx_col_data[j * 3 + 0]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 2], aw210xx_col_data[j * 3 + 1]);
		aw210xx_i2c_write(aw210xx_g_chip[1][0], aw210xx_reg_map[i * 6 + 4], aw210xx_col_data[j * 3 + 2]);
	}
*/
	aw210xx_update(aw210xx);
	aw210xx_update(aw210xx_g_chip[1][0]);
}

static int aw210xx_start_next_effect( effect_select_t effect,struct aw210xx *aw210xx){
		int i=0;
		unsigned char size = aw210xx_cfg_array[effect].count/RGB_NUM;
		//AW_ERR("MTC_LOG: enter %s\n", __func__);
		for(i=0;i<RGB_NUM;i++){
			if(loop_end[effect][i]==0){
				break;
			}else{
				effect_stop_val[effect]++;
			}
		}
		if( effect_stop_val[effect] >= RGB_NUM && num[effect] < size){
			num[effect]++;
			if(num[effect] >= size){
				num[effect] = 0;
				return -1;
			}
			effect_data[effect] += RGB_NUM;
			aw210xx_rgb_multi_breath_init(effect_data[effect],effect);
			aw210xx_frame_display(effect);
			aw210xx_update_effect(aw210xx,effect);
		}
		effect_stop_val[effect] = 0;
		return 0;
}

static void brightness_sbmd_setup(br_pwm_t br_pwm, bool enable) {
	static bool br_enable = true;
	int led_groups_num = aw210xx_g_chip[0][0]->pdata->led->led_groups_num;

	//AW_ERR("  entry br_pwm = %d\n", br_pwm);
	if( (aw210xx_g_chip[0][0]->br_res == br_pwm ) && (br_enable == enable) ){
		//AW_ERR(" already set\n");
		return;
	}
	else {
		//AW_ERR(" not set\n");
		br_enable = enable;
	}

	if(br_pwm == BR_RESOLUTION_8BIT) {

		aw210xx_g_chip[0][0]->br_res = BR_RESOLUTION_8BIT;
		aw210xx_br_res_set(aw210xx_g_chip[0][0]);
		/* sbmd disable */
		aw210xx_sbmd_set(aw210xx_g_chip[0][0], enable);

		if (led_groups_num == 8) {
			aw210xx_g_chip[1][0]->br_res = BR_RESOLUTION_8BIT;
			aw210xx_br_res_set(aw210xx_g_chip[1][0]);
				/* sbmd disable */
			aw210xx_sbmd_set(aw210xx_g_chip[1][0], enable);
		}
	}
	else if(br_pwm == BR_RESOLUTION_9_AND_3_BIT){
		aw210xx_g_chip[0][0]->br_res = BR_RESOLUTION_9_AND_3_BIT;
		aw210xx_br_res_set(aw210xx_g_chip[0][0]);
		/* sbmd disable */
		aw210xx_sbmd_set(aw210xx_g_chip[0][0], enable);

		if (led_groups_num == 8) {
			aw210xx_g_chip[1][0]->br_res = BR_RESOLUTION_9_AND_3_BIT;
			aw210xx_br_res_set(aw210xx_g_chip[1][0]);
			aw210xx_sbmd_set(aw210xx_g_chip[1][0], enable);
		}
	}
	else{
		//not yet required
		AW_ERR("br_pwm no requirement");
	}
}

static void run_alwayson_effect(struct aw210xx *aw210xx){

	struct aw210xx *aw210xx_id1 = aw210xx_g_chip[1][0];
	struct aw210xx *led = aw210xx_g_chip[0][0];
	int i =0;
	//AW_ERR(" effect_state.data[AW210XX_LED_NEW_ALWAYSON] = %d, last_run_effect = %d", effect_state.data[AW210XX_LED_NEW_ALWAYSON], last_run_effect);
	if( (effect_state.data[AW210XX_LED_NEW_ALWAYSON] == 1) || (last_run_effect != AW210XX_LED_NEW_ALWAYSON)) {
		effect_state.data[AW210XX_LED_NEW_ALWAYSON] = 0;
		for (i=0; i<3; i++)
		{
			AW_ERR(" new_always_on_color = %d,%d,%d,%d,%d,%d,%d,%d,%d",new_always_on_color[i][0],new_always_on_color[i][1],new_always_on_color[i][2],new_always_on_color[i][3],
			new_always_on_color[i][4],new_always_on_color[i][5],new_always_on_color[i][6],new_always_on_color[i][7],new_always_on_color[i][8]);
			AW_ERR(" frame entry \n");
		}

		brightness_sbmd_setup(BR_RESOLUTION_8BIT , false);
		for(i=0;i<3;i++){
			aw210xx_i2c_write(led, AW210XX_REG_BR00L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR03L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR06L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR09L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);

			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09L + 2*i, new_always_on_color[i][8]);

			aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, new_always_on_color[i][0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, new_always_on_color[i][1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, new_always_on_color[i][2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, new_always_on_color[i][3]);

			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + i, new_always_on_color[i][4]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + i, new_always_on_color[i][5]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + i, new_always_on_color[i][6]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + i, new_always_on_color[i][7]);
		}

		aw210xx_update(led);
		aw210xx_update(aw210xx_id1);
	}
}

static void run_horseracelamp_effect(struct aw210xx *aw210xx){

	struct aw210xx *aw210xx_id1 = aw210xx_g_chip[1][0];
	struct aw210xx *led = aw210xx_g_chip[0][0];
	int i =0;
	// AW_ERR("zsf effect_state.data[AW210XX_LED_HORSE_RACE_LAMP] = %d, last_run_effect = %d", effect_state.data[AW210XX_LED_HORSE_RACE_LAMP], last_run_effect);
	if( (effect_state.data[AW210XX_LED_HORSE_RACE_LAMP] == 1) || (last_run_effect != AW210XX_LED_HORSE_RACE_LAMP)) {
		effect_state.data[AW210XX_LED_HORSE_RACE_LAMP] = 0;
		for (i=0; i<3; i++)
		{
			AW_ERR(" new_always_on_color = %d,%d,%d,%d,%d,%d,%d,%d,%d",new_always_on_color[i][0],new_always_on_color[i][1],new_always_on_color[i][2],new_always_on_color[i][3],
			new_always_on_color[i][4],new_always_on_color[i][5],new_always_on_color[i][6],new_always_on_color[i][7],new_always_on_color[i][8]);
			AW_ERR(" frame entry \n");
		}

		brightness_sbmd_setup(BR_RESOLUTION_8BIT , false);
		for(i=0;i<3;i++){
			aw210xx_i2c_write(led, AW210XX_REG_BR00L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR03L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR06L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(led, AW210XX_REG_BR09L + 2*i, new_always_on_color[i][8]*brightness_ratio/255);

			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06L + 2*i, new_always_on_color[i][8]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09L + 2*i, new_always_on_color[i][8]);

			aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, new_always_on_color[i][0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, new_always_on_color[i][1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, new_always_on_color[i][2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, new_always_on_color[i][3]);

			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + i, new_always_on_color[i][4]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + i, new_always_on_color[i][5]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + i, new_always_on_color[i][6]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + i, new_always_on_color[i][7]);
		}

		aw210xx_update(led);
		aw210xx_update(aw210xx_id1);
	}
}


static void run_music_effect(struct aw210xx *aw210xx){

	struct aw210xx *aw210xx_id1 = aw210xx_g_chip[1][0];
	struct aw210xx *led = aw210xx_g_chip[0][0];
	int i =0,brightness[3];
	//AW_ERR(" effect_state.data[AW210XX_LED_MUSICMODE] = %d, last_run_effect = %d", effect_state.data[AW210XX_LED_MUSICMODE], last_run_effect);
	if((effect_state.data[AW210XX_LED_MUSICMODE] == 1) || (last_run_effect != AW210XX_LED_MUSICMODE)) {
		effect_state.data[AW210XX_LED_MUSICMODE] = 0;
		for (i=0; i<3; i++)
		{
			AW_ERR(" music_color = %d,%d,%d,%d,%d,%d,%d,%d,%d",music_color[i][0],music_color[i][1],music_color[i][2],music_color[i][3],
			music_color[i][4],music_color[i][5],music_color[i][6],music_color[i][7],music_color[i][8]);
			if (music_color[i][8] > 16) {
				brightness[i] = (music_color[i][8] * music_color[i][8]) / 16;
			}
			else {
				brightness[i] = music_color[i][8];
			}
		}
		AW_ERR(" frame entry \n");
		brightness_sbmd_setup(BR_RESOLUTION_9_AND_3_BIT , false);
		for(i=0;i<3;i++){
			aw210xx_i2c_write(led, AW210XX_REG_BR00H + 2 * i, 0xff & (brightness[i] >> 8));
			aw210xx_i2c_write(led, AW210XX_REG_BR00L + 2 * i, 0xff & brightness[i]);
			aw210xx_i2c_write(led, AW210XX_REG_BR03H + 2 * i, 0xff & (brightness[i] >> 8));
			aw210xx_i2c_write(led, AW210XX_REG_BR03L + 2 * i, 0xff & brightness[i]);
			aw210xx_i2c_write(led, AW210XX_REG_BR06H + 2 * i, 0xff & (brightness[i] >> 8));
			aw210xx_i2c_write(led, AW210XX_REG_BR06L + 2 * i, 0xff & brightness[i]);
			aw210xx_i2c_write(led, AW210XX_REG_BR09H + 2 * i, 0xff & (brightness[i] >> 8));
			aw210xx_i2c_write(led, AW210XX_REG_BR09L + 2 * i, 0xff & brightness[i]);
			aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x01);

				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00H + 2 * i, 0xff & (brightness[i] >> 8));
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00L + 2 * i, 0xff & brightness[i]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03H + 2 * i, 0xff & (brightness[i] >> 8));
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03L + 2 * i, 0xff & brightness[i]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06H + 2 * i, 0xff & (brightness[i] >> 8));
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06L + 2 * i, 0xff & brightness[i]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09H + 2 * i, 0xff & (brightness[i] >> 8));
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09L + 2 * i, 0xff & brightness[i]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x01);

			aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, music_color[i][0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, music_color[i][1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, music_color[i][2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, music_color[i][3]);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x40);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + i, music_color[i][4]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + i, music_color[i][5]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + i, music_color[i][6]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + i, music_color[i][7]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GCFG, 0x40);
		}
		aw210xx_update(led);
		aw210xx_update(aw210xx_id1);
	}
}
static void run_notify_effect_autonomous(struct aw210xx *aw210xx){

	struct aw210xx *aw210xx_id1 = aw210xx_g_chip[1][0];
	struct aw210xx *led = aw210xx_g_chip[0][0];
	int i=0;

	int notify_color[3];
	notify_color[0] = rgb_notify_list[0].r;
	notify_color[1] = rgb_notify_list[0].g;
	notify_color[2] = rgb_notify_list[0].b;
	//AW_ERR(" effect_state.data[AW210XX_LED_MUSICMODE] = %d, last_run_effect = %d", effect_state.data[AW210XX_LED_MUSICMODE], last_run_effect);
	if((effect_state.data[AW210XX_LED_NOTIFY_MODE] == 1) || (last_run_effect != AW210XX_LED_NOTIFY_MODE)) {
		effect_state.data[AW210XX_LED_NOTIFY_MODE] = 0;
		AW_ERR(" entry \n");
		brightness_sbmd_setup(BR_RESOLUTION_8BIT , true);

/*		aw210xx_i2c_write(led, AW210XX_REG_GSLR, rgb_notify_list[0].r);
		aw210xx_i2c_write(led, AW210XX_REG_GSLG, rgb_notify_list[0].g);
		aw210xx_i2c_write(led, AW210XX_REG_GSLB, rgb_notify_list[0].b);
*/
        for(i=0;i<3;i++) {
            aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, notify_color[i]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, notify_color[i]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, notify_color[i]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, notify_color[i]);
        }

		aw210xx_i2c_write(led, AW210XX_REG_GBRH, br_notify_fadeh[0].r | br_notify_fadeh[0].g | br_notify_fadeh[0].b);
		aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0x00);

		aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
		aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x03);
		aw210xx_i2c_write(led, AW210XX_REG_ABMT0 , notify_breath_cycle[0]);
		aw210xx_i2c_write(led, AW210XX_REG_ABMT1 , notify_breath_cycle[1]);

		aw210xx_update(led);

		if (led->pdata->led->led_groups_num == 8 && aw210xx_id1 != NULL) {
			for(i=0;i<12;i++)
			{
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00+i, 0x00);
			}
			aw210xx_update(aw210xx_id1);
		}

		aw210xx_i2c_write(led, AW210XX_REG_ABMGO, 0x01);

/*
		if (led->pdata->led->led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMGO, 0x01);
		}
*/

	}
}

static void initiate_effect(struct aw210xx *aw210xx, effect_select_t effect) {
	effect_data[effect] = aw210xx_cfg_array[effect].p;
	effect_stop_val[effect] = 0;
	num[effect] = 0;
	aw210xx_rgb_multi_breath_init(effect_data[effect],effect);
	aw210xx_frame_display(effect);
	aw210xx_update_effect(aw210xx,effect);
}

static int update_next_frame(struct aw210xx *aw210xx, effect_select_t effect){
		//AW_ERR("MTC_LOG: while %s\n", __func__);
		int ret =0;
		aw210xx_update_frame_idx(effect_data[effect], effect);

		aw210xx_frame_display(effect);

		aw210xx_update_effect(aw210xx, effect);

		ret = aw210xx_start_next_effect(effect,aw210xx);

		if(ret != 0){
			AW_ERR("exit2 \n");
			return 1;
		}
		return 0;
}

static void run_poweron_effect(struct aw210xx *aw210xx){
	int ret=0;
	brightness_sbmd_setup(BR_RESOLUTION_8BIT , false);
	//effect_state.state  = 0 stopped, 1 initial, 2 running, 3 pause,
	if (effect_state.state[AW210XX_LED_POWERON_MODE] == 1){
		AW_ERR(" AW210XX_LED_POWERON_MODE enter \n" );
		initiate_effect(aw210xx, POWERON_EFFECT);
		if(effect_state.state[AW210XX_LED_POWERON_MODE] != 0) // TBD protect by lock for syncronization
			effect_state.state[AW210XX_LED_POWERON_MODE] = 2;
	}
	if(effect_state.state[AW210XX_LED_POWERON_MODE] == 2){
		ret = update_next_frame(aw210xx, POWERON_EFFECT);
		if(ret == 1) // current effect cycle is completed
		{
			effect_state.state[AW210XX_LED_POWERON_MODE] = 0;
		}
	}
}

static void run_incall_effect(struct aw210xx *aw210xx){
	int ret=0;
	brightness_sbmd_setup(BR_RESOLUTION_8BIT, false);
	//effect_state.state  = 0 stopped, 1 initial, 2 running, 3 pause,
	if (effect_state.state[AW210XX_LED_INCALL_MODE] == 1){
		AW_ERR(" AW210XX_LED_INCALL_MODE enter \n" );
		initiate_effect(aw210xx, INCALL_EFFECT);
		if(effect_state.state[AW210XX_LED_INCALL_MODE] != 0) // TBD protect by lock for syncronization
			effect_state.state[AW210XX_LED_INCALL_MODE] = 2;
	}
	if(effect_state.state[AW210XX_LED_INCALL_MODE] == 2){
		ret = update_next_frame(aw210xx, INCALL_EFFECT);
		if(ret == 1) // current effect cycle is completed
		{
			if(effect_state.state[AW210XX_LED_INCALL_MODE] != 0) // if effect is not stopped then restart
				effect_state.state[AW210XX_LED_INCALL_MODE] = 1;
		}
	}
}

static void run_game_effect(struct aw210xx *aw210xx){
	int ret=0;
	brightness_sbmd_setup(BR_RESOLUTION_8BIT, false);
	//effect_state.state  = 0 stopped, 1 initial, 2 running, 3 pause,
	if (effect_state.state[AW210XX_LED_GAMEMODE] == 1){
		AW_ERR(" AW210XX_LED_GAMEMODE enter \n" );
		initiate_effect(aw210xx, GAME_ENTER_EFFECT);
		if(effect_state.state[AW210XX_LED_GAMEMODE] != 0) // TBD protect by lock for syncronization
			effect_state.state[AW210XX_LED_GAMEMODE] = 2;
	}
	if(effect_state.state[AW210XX_LED_GAMEMODE] == 2){
		ret = update_next_frame(aw210xx, GAME_ENTER_EFFECT);
		if(ret == 1) // current effect cycle is completed
		{
			effect_state.state[AW210XX_LED_GAMEMODE] = 0;
		}
	}
}

static void run_charger_effect(struct aw210xx *aw210xx){
	int ret=0;
	brightness_sbmd_setup(BR_RESOLUTION_8BIT, false);
	//effect_state.state  = 0 disable, 1 init, 2 running, 3 pause, 4 second stage init (for charger),5 second stage running, 6 100% recover  stage (for charger)
	if (effect_state.state[AW210XX_LED_CHARGE_MODE] == 1){
		AW_ERR(" AW210XX_LED_CHARGE_MODE enter \n" );
		initiate_effect(aw210xx, CHARGE_EFFECT);
		if(effect_state.state[AW210XX_LED_CHARGE_MODE] != 0) // TBD protect by lock for syncronization
			effect_state.state[AW210XX_LED_CHARGE_MODE] = 2;
	}
	if(effect_state.state[AW210XX_LED_CHARGE_MODE] == 2){
		ret = update_next_frame(aw210xx, CHARGE_EFFECT);
		if(ret == 1) // current effect cycle is completed
		{
			if(effect_state.state[AW210XX_LED_CHARGE_MODE] != 0)
			{
				effect_state.state[AW210XX_LED_CHARGE_MODE] = 4;
				blevel = -1;
			}
		}
	}
	if(effect_state.state[AW210XX_LED_CHARGE_MODE] == 4){
		AW_ERR(" AW210XX_LED_CHARGE_MODE stage 2 \n" );
		charge_ongoing_frame = 0;
		initiate_effect(aw210xx, CHARGE_STAGE2_EFFECT);
		if(effect_state.state[AW210XX_LED_CHARGE_MODE] != 0) // TBD protect by lock for syncronization
			effect_state.state[AW210XX_LED_CHARGE_MODE] = 5;
	}
	if(effect_state.state[AW210XX_LED_CHARGE_MODE] == 5){
		if(charge_ongoing_frame < charge_frame_map[effect_state.data[AW210XX_LED_CHARGE_MODE]] ) {
			charge_ongoing_frame++;
			ret = update_next_frame(aw210xx, CHARGE_STAGE2_EFFECT);
			if(ret == 1) // current effect cycle is completed
			{
				effect_state.state[AW210XX_LED_CHARGE_MODE] = 0;
				charge_ongoing_frame =0;
			}
		}
		else if(last_run_effect != AW210XX_LED_CHARGE_MODE) {
			aw210xx_update_effect(aw210xx, CHARGE_STAGE2_EFFECT);
		}
	}

}

static void reset_led(void){

	struct aw210xx *led = aw210xx_g_chip[0][0];
/*
	struct aw210xx *aw210xx_id1 = aw210xx_g_chip[1][0];
	aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0x00);
	aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0xff);
	aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x00);
	aw210xx_i2c_write(led, AW210XX_REG_ABMGO, 0x00);
	if (led->pdata->led->led_groups_num == 8 && aw210xx_id1 != NULL) {
		aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRH, 0x00);
		aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRL, 0xff);
		aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x00);
		aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMGO, 0x00);
	}
*/
	AW_LOG("enter");
	led->pdata->led->power_change_state |= (1 << 0);
	mutex_lock(&led->pdata->led->lock);
	if (aw210xx_hw_enable(led->pdata->led, false)) {
		AW_LOG("aw210xx hw disable failed");
	}
	usleep_range(10000,10500);

	if (aw210xx_hw_enable(led->pdata->led, true)) {
		AW_LOG("aw210xx hw enable failed");
	}
	mutex_unlock(&led->pdata->led->lock);
	led->pdata->led->power_change_state &= ~(1 << 0);
}

static void run_effect(struct aw210xx *aw210xx)
{
	while (1)
	{
		if(effect_state.state[AW210XX_LED_POWERON_MODE] != 0) {
			run_poweron_effect(aw210xx);
			last_run_effect = AW210XX_LED_POWERON_MODE;
			usleep_range(20000,20500);
			continue;
		}
		else if (effect_state.state[AW210XX_LED_NEW_ALWAYSON] != 0){
			run_alwayson_effect(aw210xx);
			last_run_effect = AW210XX_LED_NEW_ALWAYSON;
			usleep_range(20000,20500);
			continue;
		}
		else if (effect_state.state[AW210XX_LED_HORSE_RACE_LAMP] != 0){
			run_horseracelamp_effect(aw210xx);
			last_run_effect = AW210XX_LED_HORSE_RACE_LAMP;
			usleep_range(20000,20500);
			continue;
		}
		else if (effect_state.state[AW210XX_LED_INCALL_MODE] != 0){
			if(last_run_effect == AW210XX_LED_NOTIFY_MODE ){
				reset_led();
			}
			run_incall_effect(aw210xx);
			last_run_effect = AW210XX_LED_INCALL_MODE;
			usleep_range(6500,7000);
			continue;
		}
		else if (effect_state.state[AW210XX_LED_MUSICMODE] != 0){
			run_music_effect(aw210xx);
			last_run_effect = AW210XX_LED_MUSICMODE;
			usleep_range(3000,5000);
			continue;
		}
		else if(effect_state.state[AW210XX_LED_GAMEMODE] != 0) {
			run_game_effect(aw210xx);
			last_run_effect = AW210XX_LED_GAMEMODE;
			usleep_range(4500,5000);
			continue;
		}
		else if(effect_state.state[AW210XX_LED_NOTIFY_MODE] != 0) {
			run_notify_effect_autonomous(aw210xx);
			last_run_effect = AW210XX_LED_NOTIFY_MODE;
			usleep_range(20000,20500);
			continue;
		}
		else if(effect_state.state[AW210XX_LED_CHARGE_MODE] != 0) {
			if(last_run_effect == AW210XX_LED_NOTIFY_MODE ){
				reset_led();
			}
			run_charger_effect(aw210xx);
			last_run_effect = AW210XX_LED_CHARGE_MODE;
			usleep_range(20000,20500);
			continue;
		}
		break; // no effect running
	}
}

static void aw210xx_brightness(struct aw210xx *led)
{
	int i = 0;
	int j = 0;
	int color[DLED_RGB_NUM][LED_MAX_NUM] = {0};
	int led_brightness = 0;
	struct aw210xx *aw210xx_id1 = NULL;
	int led_groups_num = led->pdata->led->led_groups_num;
	int breath_rise_time = 0,breath_fall_time = 0;

	AW_LOG("id = %d brightness = %d, boot_mode = %d \n", led->id, led->cdev.brightness,get_boot_mode());
	if (led->id > 5) {
		AW_LOG("id = %d ,return\n", led->id);
		return ;
	}

	if (oplus_boot_mode_is_power_off_charging()) {
		AW_LOG("boot_mode is power_off_charging");
		return;
	}

	if (led_groups_num == 8) {
		if (aw210xx_g_chip[1][0] == NULL) {
			AW_LOG("aw210xx_g_chip[1][%d] is NULL \n", led->id);
		} else {
			aw210xx_id1 = aw210xx_g_chip[1][0];
		}
	}

	switch(led->id) {
	case AW210xx_LED_RED:
		ledbri[0] = led->cdev.brightness;
		if (led->cdev.brightness > 0)
			led->pdata->led->rgb_isnk_on |= R_ISNK_ON_MASK;
		else
			led->pdata->led->rgb_isnk_on &= ~R_ISNK_ON_MASK;
		break;
	case AW210xx_LED_GREEN:
		ledbri[1] = led->cdev.brightness;
		if (led->cdev.brightness > 0)
			led->pdata->led->rgb_isnk_on |= G_ISNK_ON_MASK;
		else
			led->pdata->led->rgb_isnk_on &= ~G_ISNK_ON_MASK;
		break;
	case AW210xx_LED_BLUE:
		ledbri[2] = led->cdev.brightness;
		if (led->cdev.brightness > 0)
			led->pdata->led->rgb_isnk_on |= B_ISNK_ON_MASK;
		else
			led->pdata->led->rgb_isnk_on &= ~B_ISNK_ON_MASK;
		break;
	default:
		AW_LOG("no define id = %d brightness = %d\n", led->id, led->cdev.brightness);
		return;
	}
	AW_LOG("rgb_isnk_on = 0x%x\n", led->pdata->led->rgb_isnk_on);
	if (led->cdev.brightness > 0) {
		led->pdata->led->power_change_state |= (1 << (led->id));
		mutex_lock(&led->pdata->led->lock);
		if (!led->pdata->led->hw_enabled && led->pdata->led->rgb_isnk_on) {
			if (aw210xx_hw_enable(led->pdata->led, true)) {
				AW_LOG("aw210xx hw enable failed");
			}
		}
		mutex_unlock(&led->pdata->led->lock);
		led->pdata->led->power_change_state &= ~(1 << (led->id));
	} else {
		led->pdata->led->power_change_state |= (1 << (led->id));
		mutex_lock(&led->pdata->led->lock);
		if (led->pdata->led->hw_enabled && !(led->pdata->led->rgb_isnk_on)) {
			if (aw210xx_hw_enable(led->pdata->led, false)) {
				AW_LOG("aw210xx hw disable failed");
			}
		}
		mutex_unlock(&led->pdata->led->lock);
		led->pdata->led->power_change_state &= ~(1 << (led->id));
	}

	if (led->cdev.brightness == 0) {
		usleep_range(10000, 10500);
	}

	if (!led->pdata->led->hw_enabled) {
		AW_LOG("aw210xx hw is disable");
		goto out;
	}
	switch(led->pdata->led_mode) {
		case AW210XX_LED_INCALL_MODE:
		case AW210XX_LED_NOTIFY_MODE:
		case AW210XX_LED_CHARGE_MODE:
		case AW210XX_LED_POWERON_MODE:
		case AW210XX_LED_GAMEMODE:
		case AW210XX_LED_NEW_ALWAYSON:
		case AW210XX_LED_MUSICMODE:
		case AW210XX_LED_HORSE_RACE_LAMP:
			AW_ERR("initial effect mode %d enter \n",led->pdata->led_mode );
			led->br_res = BR_RESOLUTION_8BIT;
			aw210xx_br_res_set(led);
			/* sbmd enable */
			aw210xx_sbmd_set(led, false);
			if ((led_groups_num == 8) && (aw210xx_id1 != NULL)) {
				aw210xx_id1->br_res = BR_RESOLUTION_8BIT;
				aw210xx_br_res_set(aw210xx_id1);
				/* sbmd enable */
				aw210xx_sbmd_set(aw210xx_id1, false);
			}
			/*light effect*/
			run_effect(led);
			AW_ERR("effect mode %d exit \n", led->pdata->led_mode );
			goto out;
		default:
			break;
	}

#if 0
	/*aw210xx led music mode set up*/
	if (led->pdata->led_mode == AW210XX_LED_MUSICMODE ) {
		led->br_res = BR_RESOLUTION_9_AND_3_BIT;
		aw210xx_br_res_set(led);
		/* sbmd disable */
		aw210xx_sbmd_set(led, false);
		
		if (led_groups_num == 8) {
			led->br_res = BR_RESOLUTION_9_AND_3_BIT;
			aw210xx_br_res_set(aw210xx_id1);
			aw210xx_sbmd_set(aw210xx_id1, false);
		}
		if (led->cdev.brightness > 16) {
			led_brightness = (led->cdev.brightness * led->cdev.brightness) / 16;
		} else {
			led_brightness = led->cdev.brightness;
		}

		aw210xx_i2c_write(led, AW210XX_REG_BR00H + 2 * led->id, 0xff & (led_brightness >> 8));
		aw210xx_i2c_write(led, AW210XX_REG_BR00L + 2 * led->id, 0xff & led_brightness);
		aw210xx_i2c_write(led, AW210XX_REG_BR03H + 2 * led->id, 0xff & (led_brightness >> 8));
		aw210xx_i2c_write(led, AW210XX_REG_BR03L + 2 * led->id, 0xff & led_brightness);
		aw210xx_i2c_write(led, AW210XX_REG_BR06H + 2 * led->id, 0xff & (led_brightness >> 8));
		aw210xx_i2c_write(led, AW210XX_REG_BR06L + 2 * led->id, 0xff & led_brightness);
		aw210xx_i2c_write(led, AW210XX_REG_BR09H + 2 * led->id, 0xff & (led_brightness >> 8));
		aw210xx_i2c_write(led, AW210XX_REG_BR09L + 2 * led->id, 0xff & led_brightness);
		aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x01);

		if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00H + 2 * led->id, 0xff & (led_brightness >> 8));
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR00L + 2 * led->id, 0xff & led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03H + 2 * led->id, 0xff & (led_brightness >> 8));
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR03L + 2 * led->id, 0xff & led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06H + 2 * led->id, 0xff & (led_brightness >> 8));
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR06L + 2 * led->id, 0xff & led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09H + 2 * led->id, 0xff & (led_brightness >> 8));
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_BR09L + 2 * led->id, 0xff & led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x01);
		}


		/*red led, green led max current is 20ma, blue led max current is 10ma*/
		
		for (i = 0; i < led_groups_num; i++) {
			if (led->id == 0) {
				color[i] = (led->pdata->color[i]) / 3;
				AW_LOG("id = %d set color[%d] = %d\n", led->id, i, color[i]);
			} else if (led->id == 1) {
				color[i] = (led->pdata->color[i]) / 3;
				AW_LOG("id = %d set color[%d] = %d\n", led->id, i, color[i]);
			} else if (led->id == 2) {
				color[i] = (led->pdata->color[i]) / 3;
				AW_LOG("id = %d set color[%d] = %d\n", led->id, i, color[i]);
			}
		}
		if (led_groups_num == 2) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, color[0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, color[1]);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x40);
			AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
		} else if (led_groups_num == 4) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, color[0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, color[1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, color[2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, color[3]);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x40);
			AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
		} else if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, color[0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, color[1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, color[2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, color[3]);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x40);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + led->id, color[4]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + led->id, color[5]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + led->id, color[6]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + led->id, color[7]);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GCFG, 0x40);
			AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
		} else {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, color[0]);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, color[1]);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, color[2]);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, color[3]);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x40);
			AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
		}
	}
	else
#endif
	if (led->pdata->led_mode == AW210XX_LED_INDIVIDUAL_CTL_BREATH) {
		/*red led, green led max current is 20ma, blue led max current is 10ma*/
		for (j = 0; j < led_groups_num; j++) {
			for (i = 0; i < DLED_RGB_NUM; i++) {
				color[i][j] = ((led->pdata->color[j] >> 8*(DLED_RGB_NUM - 1 - i)) & 0xff);
				AW_LOG("id = %d set color[%d][%d] = %x\n", led->id, i, j, color[i][j]);
			}
		}

		led->br_res = BR_RESOLUTION_8BIT;
		aw210xx_br_res_set(led);
		/* sbmd enable */
		aw210xx_sbmd_set(led, true);

		if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_id1->br_res = BR_RESOLUTION_8BIT;
			aw210xx_br_res_set(aw210xx_id1);
			aw210xx_sbmd_set(aw210xx_id1, true);
		}

		for (i = 0; i < DLED_RGB_NUM; i++) {
			if (led_groups_num == 2) {
				aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, color[i][0]);
				aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, color[i][1]);
				aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x47);
				AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
			} else if (led_groups_num == 4) {
				aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, color[i][0]);
				aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, color[i][1]);
				aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, color[i][2]);
				aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, color[i][3]);
				aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
				AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
			} else if (led_groups_num == 8 && aw210xx_id1 != NULL) {
				aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, color[i][0]);
				aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, color[i][1]);
				aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, color[i][2]);
				aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, color[i][3]);
				aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + i, color[i][4]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + i, color[i][5]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + i, color[i][6]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + i, color[i][7]);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GCFG, 0x4F);
				AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
			} else {
				aw210xx_i2c_write(led, AW210XX_REG_SL00 + i, color[i][0]);
				aw210xx_i2c_write(led, AW210XX_REG_SL03 + i, color[i][1]);
				aw210xx_i2c_write(led, AW210XX_REG_SL06 + i, color[i][2]);
				aw210xx_i2c_write(led, AW210XX_REG_SL09 + i, color[i][3]);
				aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
				AW_LOG("id = %d led_groups_num = %d \n", led->id, led_groups_num);
			}
		}
	} else {
		if (led->id == 0) {
			led_brightness = (led->cdev.brightness) * led->color_ratio[0] / led->color_ratio[1];
			AW_LOG("id = %d set brightness = %d\n", led->id, led_brightness);
		} else if (led->id == 1) {
			led_brightness = (led->cdev.brightness) * led->color_ratio[0] / led->color_ratio[1];
			AW_LOG("id = %d set brightness = %d\n", led->id, led_brightness);
		} else if (led->id == 2) {
			led_brightness = (led->cdev.brightness) * led->color_ratio[0] / led->color_ratio[1];
			AW_LOG("id = %d set brightness = %d\n", led->id, led_brightness);
		}
		led->br_res = BR_RESOLUTION_8BIT;
		aw210xx_br_res_set(led);
		/* sbmd enable */
		aw210xx_sbmd_set(led, true);

		if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_id1->br_res = BR_RESOLUTION_8BIT;
			aw210xx_br_res_set(aw210xx_id1);
			aw210xx_sbmd_set(aw210xx_id1, true);
		}

		if (led_groups_num == 2) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x47);
			AW_LOG("id = %d led_groups_num = %d\n", led->id, led_groups_num);
		} else if (led_groups_num == 4) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
			AW_LOG("id = %d led_groups_num = %d\n", led->id, led_groups_num);
		} else if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL00 + led->id, led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL03 + led->id, led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL06 + led->id, led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_SL09 + led->id, led_brightness);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GCFG, 0x4F);
			AW_LOG("id = %d led_groups_num = %d\n", led->id, led_groups_num);
		} else {
			aw210xx_i2c_write(led, AW210XX_REG_SL00 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL03 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL06 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_SL09 + led->id, led_brightness);
			aw210xx_i2c_write(led, AW210XX_REG_GCFG, 0x4F);
			AW_LOG("id = %d led_groups_num = %d\n", led->id, led_groups_num);
		}
	}

	/*aw210xx led cc mode set up*/
	if (led->pdata->led_mode == AW210XX_LED_CCMODE) {
		aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0x00);
		aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0xff);
		aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x00);
		if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRH, 0x00);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRL, 0xff);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x00);
		}
	}

	/*aw210xx led breath set up*/
	if (led->pdata->led_mode == AW210XX_LED_BREATHMODE || led->pdata->led_mode == AW210XX_LED_INDIVIDUAL_CTL_BREATH) {
		if(led->pdata->led_mode == AW210XX_LED_BREATHMODE){
			aw210xx_i2c_write(led, AW210XX_REG_ABMT0,
					(led->pdata->rise_time_ms << 4 | led->pdata->hold_time_ms));
			aw210xx_i2c_write(led, AW210XX_REG_ABMT1,
					(led->pdata->fall_time_ms << 4 | led->pdata->off_time_ms));
				aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0xff);
		} else {
			if (led->pdata->rise_time_ms*0xff / brightness_ratio > 0xf) {
				breath_rise_time = 0x0f;
			} else {
				breath_rise_time = led->pdata->rise_time_ms*0xff / brightness_ratio;
			}
			if (led->pdata->fall_time_ms*0xff / brightness_ratio > 0xf) {
				breath_fall_time = 0x0f;
			} else {
				breath_fall_time = led->pdata->fall_time_ms*0xff / brightness_ratio;
			}

			aw210xx_i2c_write(led, AW210XX_REG_ABMT0, (breath_rise_time << 4 | led->pdata->hold_time_ms));
			aw210xx_i2c_write(led, AW210XX_REG_ABMT1, (breath_fall_time << 4 | led->pdata->hold_time_ms));
			aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0xff*brightness_ratio / 255);
			AW_LOG("%s:breath_rise_time=%d, breath_fall_time=%d\n", __func__, breath_rise_time, breath_fall_time);
		}
		aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0x00);
		aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x03);

		if (led_groups_num == 8 && aw210xx_id1 != NULL) {
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMT0,
					(led->pdata->rise_time_ms << 4 | led->pdata->hold_time_ms));
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMT1,
					(led->pdata->fall_time_ms << 4 | led->pdata->off_time_ms));

			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRH, 0xff);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRL, 0x00);
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x03);
		}

		for (i = 0; i < max_led; i++)
			cancel_delayed_work(&(&aw210xx_glo[i])->breath_work);

		schedule_delayed_work(&led->breath_work, msecs_to_jiffies(AW_START_TO_BREATH));
	}

	/*aw210xx led blink time*/
	if (led->pdata->led_mode == AW210XX_LED_BLINKMODE) {
		#ifdef BLINK_USE_AW210XX
			aw210xx_i2c_write(led, AW210XX_REG_ABMT0 , 0x04);
			aw210xx_i2c_write(led, AW210XX_REG_ABMT1 , 0x04);

			aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0xff);
			aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0x00);

			aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x03);

			if (led_groups_num == 8 && aw210xx_id1 != NULL) {
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMT0 , 0x04);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMT1 , 0x04);

				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRH, 0xff);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRL, 0x00);

				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x03);
			}

			for (i = 0; i < max_led; i++)
				cancel_delayed_work(&(&aw210xx_glo[i])->breath_work);

			schedule_delayed_work(&led->breath_work, msecs_to_jiffies(AW_START_TO_BREATH));
		#else
			aw210xx_i2c_write(led, AW210XX_REG_GBRH, 0x00);
			aw210xx_i2c_write(led, AW210XX_REG_GBRL, 0xff);
			aw210xx_i2c_write(led, AW210XX_REG_ABMCFG, 0x00);
			if (led_groups_num == 8 && aw210xx_id1 != NULL) {
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRH, 0x00);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_GBRL, 0xff);
				aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMCFG, 0x00);
			}
		#endif
	}
	/* update */
	aw210xx_update(led);
	if (led_groups_num == 8 && aw210xx_id1 != NULL) {
		aw210xx_update(aw210xx_id1);
	}

	AW_LOG("%s:  brightness[%d]=%x led_mode[%d]=%x \n",__func__,led->id,led_brightness,led->id,led->pdata->led_mode);

out:
	if((effect_state.state[AW210XX_LED_FLOW_CTL_MODE]==1 || effect_state.state[AW210XX_LED_RAINBOW_CTL_MODE]==1)&& !workqueue_flow_flag){
		AW_LOG("workqueue_flow_flag=1\n");
		workqueue_flow_flag = 1;
		queue_delayed_work(led_default->aw210_led_flow, &led_default->flow_led_work,0);
	} else if (((effect_state.state[AW210XX_LED_FLOW_CTL_MODE]==0 &&effect_state.state[AW210XX_LED_RAINBOW_CTL_MODE]==0)||led->cdev.brightness == 0)&&workqueue_flow_flag){
		AW_LOG("workqueue_flow_flag=0\n");
		workqueue_flow_flag = 0;
		cancel_delayed_work(&led_default->flow_led_work);
	}
	if (led->cdev.brightness > 0 && !workqueue_flag) {
		queue_delayed_work(led_default->aw210_led_wq, &led_default->aw210_led_work,LED_ESD_WORK_TIME * HZ);
		workqueue_flag = 1;
		AW_LOG("%s: queue_delayed_work brightness[%d]\n",__func__,led->id);
	} else if ((led->cdev.brightness == 0) && (!led_default->esd_flag) && (workqueue_flag == 1)) {
		if ((ledbri[0] == 0) && (ledbri[1] == 0) && (ledbri[2] == 0)) {
			cancel_delayed_work(&led_default->aw210_led_work);
			workqueue_flag = 0;
			AW_LOG("%s: cancel_delayed_work brightness[%d]\n",__func__,led->id);
		}
	}
}

static void aw210_work_func(struct work_struct *aw210_work)
{
	u8 ret = 0,val = 0;
	struct aw210xx *led = container_of(aw210_work, struct aw210xx,aw210_led_work.work);

	AW_LOG("aw210_work_func enter\n");

	/* R2/S3: do not touch I2C or rearm across system suspend. */
	if (aw210xx_sys_bus_blocked(led)) {
		AW_LOG("aw210_work_func skip: system suspending/suspended\n");
		return;
	}

	if (!led->pdata->led->power_change_state && led->pdata->led->hw_enabled) {
		ret = aw210xx_i2c_read(led, AW210XX_REG_GCCR, &val);
		if (ret < 0) {
			AW_ERR("aw210_work_func read GCCR failed\n");
			goto rearm;
		}
		if(!val) {
			dev_notice(&led->i2c->dev, "%s AW210_REG_STATUS[%d]:[0x%x]\n",__func__,led->id,val);
			led_default->esd_flag = true;
			AW_LOG("aw210xx_led_init enter\n");
			ret = aw210xx_led_init(led_default);
			if (ret) {
				dev_err(&led->i2c->dev, "%s reset failed :[%d]\n",__func__,ret);
			}
			aw210xx_brightness(aw210xx_g_chip[0][0]);
		} else {
			led_default->esd_flag = false;
		}
	} else {
		AW_LOG("led is power off: power_change_state = 0x%x hw_enabled = %d, brightness= %d, esd_flag=%d, wq_flag = %d\n", led->pdata->led->power_change_state, led->pdata->led->hw_enabled, led->cdev.brightness, led_default->esd_flag, workqueue_flag);
	}

rearm:
	if (aw210xx_sys_bus_blocked(led))
		return;
	queue_delayed_work(led->aw210_led_wq, &led->aw210_led_work,3 * HZ);
}

static void flow_work_func(struct work_struct *aw210_work)
{
	struct aw210xx *led = container_of(aw210_work, struct aw210xx,flow_led_work.work);

	AW_LOG("flow_work_func enter music_rate=%d\n",music_rate);
	if (aw210xx_sys_bus_blocked(led)) {
		AW_LOG("flow_work_func skip: system suspending/suspended\n");
		return;
	}
	if(effect_state.state[AW210XX_LED_FLOW_CTL_MODE]==1) {
		AW_LOG("flow_work_func enter AW210XX_LED_FLOW_CTL_MODE\n");
		run_flow_effect(led);
	} else if(effect_state.state[AW210XX_LED_RAINBOW_CTL_MODE]==1) {
		AW_LOG("flow_work_func enter AW210XX_LED_RAINBOW_CTL_MODE\n");
		run_rainbow_effect(led);
	}
	aw210xx_update(led);
	if (aw210xx_sys_bus_blocked(led))
		return;
	queue_delayed_work(led->aw210_led_flow, &led->flow_led_work,msecs_to_jiffies(music_rate));
}
static void aw210xx_breath_func(struct work_struct *work)
{
	struct aw210xx *led = container_of(work, struct aw210xx, breath_work.work);
	struct aw210xx *aw210xx_id1 = NULL;
	int led_groups_num = led->pdata->led->led_groups_num;

	if (aw210xx_sys_bus_blocked(led))
		return;

	if (led_groups_num == 8) {
		if (aw210xx_g_chip[1][0] == NULL) {
			AW_LOG("aw210xx_g_chip[1][0] is NULL \n");
		} else {
			aw210xx_id1 = aw210xx_g_chip[1][0];
			aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_ABMGO, 0x01);
		}
	}
	aw210xx_i2c_write(led, AW210XX_REG_ABMGO, 0x00);
	aw210xx_i2c_write(led, AW210XX_REG_ABMGO, 0x01);
}

static void aw210xx_brightness_work(struct work_struct *work)
{
	struct aw210xx *aw210xx = container_of(work, struct aw210xx,
			brightness_work);

	AW_LOG("aw210xx_brightness_work enter\n");
	if (aw210xx_sys_bus_blocked(aw210xx))
		return;
	aw210xx_brightness(aw210xx);
}

static void aw210xx_set_brightness(struct led_classdev *cdev,
		enum led_brightness brightness)
{
	struct aw210xx *aw210xx = container_of(cdev, struct aw210xx, cdev);

	aw210xx->cdev.brightness = brightness;

	if(aw210xx->cdev.trigger != NULL)
	{
		if(strcmp(aw210xx->cdev.trigger->name,"timer") == 0)
		{
			aw210xx_led_change_mode(aw210xx, AW210XX_LED_BLINKMODE);
			AW_LOG("%s[%d]:  trigger = %s\n",__func__,aw210xx->id,aw210xx->cdev.trigger->name);
		}
	}

	schedule_work(&aw210xx->brightness_work);
}

/*****************************************************
* aw210xx basic function set
*****************************************************/
static void aw210xx_chipen_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CHIPEN_MASK,
				AW210XX_BIT_CHIPEN_ENABLE);
	} else {
		aw210xx_i2c_write_bits(aw210xx,
				AW210XX_REG_GCR,
				AW210XX_BIT_CHIPEN_MASK,
				AW210XX_BIT_CHIPEN_DISENA);
	}
}

static struct aw210xx *aw210xx_get_slave_chip(struct aw210xx *aw210xx)
{
	if (aw210xx->led_groups_num != 8)
		return NULL;

	if (aw210xx_g_chip[1][0] == NULL) {
		AW_LOG("aw210xx_g_chip[1][0] is NULL \n");
		return NULL;
	}

	return aw210xx_g_chip[1][0];
}

static void aw210xx_dual_set_enable_gpio(struct aw210xx *aw210xx,
	struct aw210xx *aw210xx_id1, int value)
{
	gpio_set_value_cansleep(aw210xx->enable_gpio, value);
	if (aw210xx_id1)
		gpio_set_value_cansleep(aw210xx_id1->enable_gpio, value);
}

static void aw210xx_dual_chip_reset_init(struct aw210xx *aw210xx,
	struct aw210xx *aw210xx_id1)
{
	aw210xx_i2c_write(aw210xx, AW210XX_REG_RESET, 0x00);
	if (aw210xx_id1)
		aw210xx_i2c_write(aw210xx_id1, AW210XX_REG_RESET, 0x00);
	usleep_range(2000, 2500);
	aw210xx_led_init(aw210xx);
	if (aw210xx_id1)
		aw210xx_led_init(aw210xx_id1);
}

static int aw210xx_hw_enable_by_gpio(struct aw210xx *aw210xx,
	struct aw210xx *aw210xx_id1, bool flag)
{
	if (flag) {
		gpio_set_value_cansleep(aw210xx->vbled_enable_gpio, 1);
		usleep_range(50, 60);
		aw210xx_dual_set_enable_gpio(aw210xx, aw210xx_id1, 1);
		aw210xx_dual_chip_reset_init(aw210xx, aw210xx_id1);
		aw210xx->hw_enabled = true;
	} else {
		aw210xx_dual_set_enable_gpio(aw210xx, aw210xx_id1, 0);
		gpio_set_value_cansleep(aw210xx->vbled_enable_gpio, 0);
		aw210xx->hw_enabled = false;
	}
	return 0;
}

static int aw210xx_hw_enable_by_regulator(struct aw210xx *aw210xx,
	struct aw210xx *aw210xx_id1, bool flag)
{
	int ret;

	if (flag) {
		aw210xx_dual_set_enable_gpio(aw210xx, aw210xx_id1, 1);
		AW_ERR("Enable the Regulator vbled.\n");
		ret = regulator_enable(aw210xx->vbled);
		if (ret) {
			AW_ERR("Regulator vbled enable failed ret = %d\n", ret);
			aw210xx_dual_set_enable_gpio(aw210xx, aw210xx_id1, 0);
			return ret;
		}
		aw210xx_dual_chip_reset_init(aw210xx, aw210xx_id1);
		aw210xx->hw_enabled = true;
	} else {
		aw210xx_dual_set_enable_gpio(aw210xx, aw210xx_id1, 0);
		AW_ERR("Disable the Regulator vbled.\n");
		ret = regulator_disable(aw210xx->vbled);
		if (ret) {
			AW_ERR("Regulator vbled disable failed ret = %d\n", ret);
			return ret;
		}
		aw210xx->hw_enabled = false;
	}
	return 0;
}

static int aw210xx_hw_enable(struct aw210xx *aw210xx, bool flag)
{
	struct aw210xx *aw210xx_id1;

	if (aw210xx == NULL) {
		AW_LOG("aw210xx is NULL\n");
		return -1;
	}

	AW_LOG("enter flag=%d hw_enabled=%d\n", flag, aw210xx->hw_enabled);

	/*
	 * Power off only when no group is still lit.
	 * (group_info_list may be NULL on non-group / early probe path)
	 */
	if (!flag && aw210xx->group_info_list &&
	    aw210xx_group_check_led_enabled(aw210xx)) {
		AW_LOG("other group still on, keep hw\n");
		return 0;
	}

	/* Idempotent: avoid double regulator_disable / gpio toggle */
	if (aw210xx->hw_enabled == flag)
		return 0;

	aw210xx_id1 = aw210xx_get_slave_chip(aw210xx);

	if (gpio_is_valid(aw210xx->enable_gpio) &&
	    gpio_is_valid(aw210xx->vbled_enable_gpio))
		return aw210xx_hw_enable_by_gpio(aw210xx, aw210xx_id1, flag);

	if (gpio_is_valid(aw210xx->enable_gpio) &&
	    !IS_ERR_OR_NULL(aw210xx->vbled))
		return aw210xx_hw_enable_by_regulator(aw210xx, aw210xx_id1, flag);

	AW_ERR("failed\n");
	return -EINVAL;
}

static int aw210xx_led_init(struct aw210xx *aw210xx)
{
	AW_LOG("enter\n");

	aw210xx->sdmd_flag = 0;
	aw210xx->rgbmd_flag = 0;
	/* chip enable */
	aw210xx_chipen_set(aw210xx, true);
	/* sbmd enable */
	aw210xx_sbmd_set(aw210xx, true);
	/* rgbmd enable */
	aw210xx_rgbmd_set(aw210xx, false);
	/* clk_pwm selsect */
	aw210xx_osc_pwm_set(aw210xx);
	/* br_res select */
	aw210xx_br_res_set(aw210xx);
	/* 2. check id */
	/*aw_i2c_read_one_byte(REG_RESET, &val);*/ /* 0x7f 0x18 */
	/*if (val != AW210XX_CHIPID)
	AW_LOG("%s:read chip id failed. val = %#x\n", __func__, val);*/

	/* global set */
	aw210xx_global_set(aw210xx);
	/* under voltage lock out */
	aw210xx_uvlo_set(aw210xx, false);
	/* apse enable */
	aw210xx_apse_set(aw210xx, false);
	return 0;
}

/* delayed work lives on group slot when groups exist, else on chip0. */
struct aw210xx *aw210xx_abnormal_check_owner(struct aw210xx *aw)
{
	struct aw210xx *base = i2c_get_clientdata(aw->i2c);

	return (base->groups_num > 0) ? &base[base->num_leds] : base;
}

/* True when driver must not touch the I2C bus (R2/S2). */
static bool aw210xx_sys_bus_blocked(struct aw210xx *aw)
{
	struct aw210xx *g;

	if (!aw)
		return true;

	/*
	 * Do not call pm_suspending(): it is unavailable in this kernel/DDK
	 * tree and breaks module build (-Wimplicit-function-declaration).
	 * Bus gate relies on system_suspended, set at the start of
	 * aw210xx_runtime_quiesce() before sync-canceling I2C works.
	 */
	if (!aw->i2c || !i2c_get_clientdata(aw->i2c))
		return false;

	g = aw210xx_abnormal_check_owner(aw);
	return READ_ONCE(g->system_suspended);
}

/*
 * True when called from abnormal_reset_check_work_func (or its callees).
 * Must not cancel_delayed_work_sync() that same work in this context.
 */
static bool aw210xx_in_abnormal_check_work(struct aw210xx *g)
{
	return current_work() == &g->abnormal_reset_check_work.work;
}

static bool aw210xx_abnormal_check_stopped_in_work(struct aw210xx *aw)
{
	struct aw210xx *g;

	if (!aw)
		return false;

	g = aw210xx_abnormal_check_owner(aw);
	return aw210xx_in_abnormal_check_work(g) &&
		!READ_ONCE(g->abnormal_reset_check_enabled);
}

static void aw210xx_abnormal_check_stop(struct aw210xx *aw)
{
	struct aw210xx *g;

	if (aw->aw210xx_led_id != 0)
		return;

	g = aw210xx_abnormal_check_owner(aw);
	WRITE_ONCE(g->abnormal_reset_check_enabled, false);
	if (aw210xx_in_abnormal_check_work(g))
		return;

	cancel_delayed_work(&g->abnormal_reset_check_work);
}

static void aw210xx_abnormal_check_kick(struct aw210xx *aw)
{
	struct aw210xx *g;

	if (aw->aw210xx_led_id != 0)
		return;

	g = aw210xx_abnormal_check_owner(aw);
	if (g->check_period <= 0)
		return;
	if (READ_ONCE(g->system_suspended))
		return;

	WRITE_ONCE(g->abnormal_reset_check_enabled, true);
	if (aw210xx_in_abnormal_check_work(g))
		return;

	mod_delayed_work(system_wq, &g->abnormal_reset_check_work,
			msecs_to_jiffies(g->check_period));
}


static bool aw210xx_esd_color_match(const struct aw210xx_fault_regs *regs,
				    unsigned char exp_r, unsigned char exp_g,
				    unsigned char exp_b)
{
	if (!regs)
		return false;

	if (regs->r8b == 0x0f) {
		if (regs->r88 != exp_r || regs->r89 != exp_g || regs->r8a != exp_b) {
			AW_ERR("ESD check:0x88-0x8A false(expect %02x%02x%02x got %02x%02x%02x), try to rewrite\n",
				exp_r, exp_g, exp_b, regs->r88, regs->r89, regs->r8a);
			return false;
		}
		return true;
	}
	if (regs->r8b == 0x40) {
		if (regs->r46 != exp_r || regs->r47 != exp_g || regs->r48 != exp_b) {
			AW_ERR("ESD check:0x46-0x48 false(expect %02x%02x%02x got %02x%02x%02x), try to rewrite\n",
				exp_r, exp_g, exp_b, regs->r46, regs->r47, regs->r48);
			return false;
		}
		return true;
	}
	AW_ERR("reg_8B incorrect, skip esd check\n");
	return true;
}

/*
 * Shared ESD/DCS register snapshot.
 * with_ot_uv: also read OTCR/UVCR (for DCS / GCR fail); periodic ESD check skips them.
 * Stops on first I2C failure to avoid hammering a dead/suspending bus (scheme B).
 */
void aw210xx_fault_regs_read(struct aw210xx *aw210xx,
			     struct aw210xx_fault_regs *regs,
			     bool with_ot_uv)
{
	if (!aw210xx || !regs)
		return;

	memset(regs, 0, sizeof(*regs));

	if (aw210xx_sys_bus_blocked(aw210xx))
		return;

	if (aw210xx_i2c_read(aw210xx, AW210XX_REG_SL00, &regs->r46) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_SL01, &regs->r47) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_SL02, &regs->r48) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GSLR, &regs->r88) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GSLG, &regs->r89) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GSLB, &regs->r8a) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_BR00L, &regs->r21) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_BR00H, &regs->r22) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_BR01L, &regs->r23) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GBRH, &regs->r86) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GBRL, &regs->r87) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GCR, &regs->r20) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_ABMCFG, &regs->r80) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GCFG, &regs->r8b) < 0 ||
	    aw210xx_i2c_read(aw210xx, AW210XX_REG_GCCR, &regs->r58) < 0)
		return;

	if (with_ot_uv) {
		if (aw210xx_i2c_read(aw210xx, AW210XX_REG_OTCR, &regs->r5e) < 0 ||
		    aw210xx_i2c_read(aw210xx, AW210XX_REG_UVCR, &regs->r60) < 0)
			return;
	}
}

/*
 * true = pass; on fail *regs holds the snapshot used for judgement.
 * Expect color = group_rgb frozen at last group_cfg apply (not live store).
 */
static bool aw210xx_esd_check(struct aw210xx *ic, struct aw210xx_fault_regs *regs)
{
	unsigned int rgb;
	unsigned char exp_r, exp_g, exp_b;

	if (!ic || !regs)
		return false;

	if (!ic->hw_enabled) {
		AW_LOG("ESD check skip: hw_enabled=0\n");
		return true;
	}

	if (!ic->esd_expect_rgb) {
		AW_LOG("ESD check skip: no cfg-applied group_rgb\n");
		return true;
	}

	rgb = ic->esd_expect_rgb & 0xFFFFFF;
	exp_r = (rgb >> 16) & 0xFF;
	exp_g = (rgb >> 8) & 0xFF;
	exp_b = rgb & 0xFF;

	aw210xx_fault_regs_read(ic, regs, false);

	AW_LOG("ESD check: expect rgb=0x%06x (from last cfg apply), 0x20=%02x 0x80=%02x 0x8B=%02x, 0x58=%02x\n",
		rgb, regs->r20, regs->r80, regs->r8b, regs->r58);
	AW_LOG("ESD check: 0x46=%02x 0x47=%02x 0x48=%02x, 0x88=%02x 0x89=%02x 0x8A=%02x, 0x21=%02x 0x22=%02x 0x23=%02x, 0x86=%02x 0x87=%02x\n",
		regs->r46, regs->r47, regs->r48, regs->r88, regs->r89, regs->r8a,
		regs->r21, regs->r22, regs->r23, regs->r86, regs->r87);

	return aw210xx_esd_color_match(regs, exp_r, exp_g, exp_b);
}

/* Full recovery: chip reset + re-init + restore enabled group effects. */
static void aw210xx_abnormal_recovery(struct aw210xx *ic)
{
	int g;
	int ret;

	AW_LOG("abnormal recovery: attempting to reset and restore effect\n");
	ret = aw210xx_i2c_write(ic, AW210XX_REG_RESET, 0x00);
	if (ret < 0)
		AW_ERR("abnormal recovery: write REG_RESET(0x70)=0x00 failed ret=%d\n", ret);
	usleep_range(2000, 2500);
	ret = aw210xx_led_init(ic);
	if (ret)
		AW_ERR("abnormal recovery: aw210xx_led_init failed ret=%d\n", ret);

	if (!ic->groups_num || !ic->group_info_list) {
		AW_LOG("abnormal recovery: no group config, skip effect restore\n");
	} else {
		for (g = 0; g < ic->groups_num; g++) {
			if (!ic->group_info_list[g].led_enabled)
				continue;
			ic->group_id = g;
			aw210xx_group_apply_effect(ic);
		}
	}

	AW_LOG("abnormal recovery done, abnormal_reset_check_count=%u gcr_count=%u esd_count=%u\n",
		ic->abnormal_reset_check_count,
		ic->gcr_abnormal_count, ic->esd_abnormal_count);
}

enum aw210xx_abnormal_reason {
	AW210XX_ABNORMAL_GCR = 0,
	AW210XX_ABNORMAL_ESD,
};

static void aw210xx_abnormal_handle_fail(struct aw210xx *ic,
					 unsigned char reg_gcr,
					 enum aw210xx_abnormal_reason reason,
					 struct aw210xx_fault_regs *regs)
{
	struct aw210xx_fault_regs snap;

	if (aw210xx_sys_bus_blocked(ic))
		return;

	ic->abnormal_reset_check_count++;
	if (reason == AW210XX_ABNORMAL_GCR)
		ic->gcr_abnormal_count++;
	else
		ic->esd_abnormal_count++;

	if (!regs) {
		aw210xx_fault_regs_read(ic, &snap, true);
		regs = &snap;
	} else {
		/* ESD path already has check snapshot; only append OTCR/UVCR */
		(void)aw210xx_i2c_read(ic, AW210XX_REG_OTCR, &regs->r5e);
		(void)aw210xx_i2c_read(ic, AW210XX_REG_UVCR, &regs->r60);
	}
	regs->r20 = reg_gcr;

	if (reason == AW210XX_ABNORMAL_GCR) {
		AW_ERR("abnormal regs: GCR(0x20)=0x%02x OTCR(0x5E)=0x%02x UVCR(0x60)=0x%02x\n",
			regs->r20, regs->r5e, regs->r60);
		AW_ERR("GCR check fail: abnormal_reset_check_count=%u gcr_count=%u esd_count=%u\n",
			ic->abnormal_reset_check_count,
			ic->gcr_abnormal_count, ic->esd_abnormal_count);

		if (!force_check_error) {
			OPLUS_LED_DCS_ERR("GCR check Error! REG_GCR: 0x%02x\n", reg_gcr);
		} else {
			AW_LOG("[DEBUG] force_check_error:%d Force triggering check error!\n",
				force_check_error);
			force_check_error = false;
		}
	} else {
		AW_ERR("ESD check fail: abnormal_reset_check_count=%u gcr_count=%u esd_count=%u, reset and rewrite effect\n",
			ic->abnormal_reset_check_count,
			ic->gcr_abnormal_count, ic->esd_abnormal_count);
	}

	oplus_handle_led_fault(ic,
		(reason == AW210XX_ABNORMAL_GCR) ?
			LED_GCR_CHECK_ERR_ID : LED_ESD_CHECK_ERR_ID,
		false, regs);

	aw210xx_abnormal_recovery(ic);
}

static void aw210xx_abnormal_rearm_timer(struct aw210xx *ic)
{
	if (READ_ONCE(ic->abnormal_reset_check_enabled) &&
	    (ic->check_period > 0) && ic->hw_enabled) {
		AW_LOG("redo_timer: schedule next check in %u ms\n",
			ic->check_period);
		schedule_delayed_work(&ic->abnormal_reset_check_work,
			msecs_to_jiffies(ic->check_period));
	} else {
		AW_LOG("redo_timer: skip schedule, enabled=%d hw_enabled=%d period_ms=%u\n",
			READ_ONCE(ic->abnormal_reset_check_enabled),
			ic->hw_enabled,
			ic->check_period);
	}
}

/*
 * REG_GCR (0x20) periodic check:
 *  !hw_enabled             → stop chain (no reschedule, until kick);
 *  I2C read fail           → re-arm timer only;
 *  GCR abnormal            → count++, DCS led_gcr_check_err, full recovery;
 *  GCR ok & ESD fail       → count++, DCS led_esd_check_err, full recovery;
 *  all pass                → re-arm timer.
 */
static void abnormal_reset_check_work_func(struct work_struct *work)
{
	struct aw210xx *ic = container_of(work, struct aw210xx,
			abnormal_reset_check_work.work);
	struct aw210xx_fault_regs esd_regs;
	unsigned char reg_m = 0;
	int ret;

	AW_ERR("enter abnormal_reset_check_work_func\n");

	if (!READ_ONCE(ic->abnormal_reset_check_enabled)) {
		AW_LOG("check skip: abnormal check disabled\n");
		return;
	}

	/*
	 * System suspend race: light may stay on (hw_enabled=1) during s2idle.
	 * Do not touch I2C / rearm while suspending or suspended (scheme A+B).
	 */
	if (aw210xx_sys_bus_blocked(ic)) {
		AW_LOG("check skip: system suspending/suspended\n");
		return;
	}

	/*
	 * In standby/sleep the device may be power-gated and REG_GCR defaults to 0.
	 * Skip abnormal judgement until hardware is enabled again.
	 */
	if (!ic->hw_enabled) {
		AW_LOG("check skip: standby/sleep (hw_enabled=0), ignore REG_GCR\n");
		return;
	}

	ret = aw210xx_i2c_read(ic, AW210XX_REG_GCR, &reg_m);
	if (ret < 0) {
		AW_ERR("read REG_GCR failed (master)\n");
		/* Bus already going down: do not rearm into suspend window. */
		if (aw210xx_sys_bus_blocked(ic))
			return;
		goto rearm;
	}

	if (((reg_m & 0x01) != AW210XX_GCR_CHECK_EXPECT) || force_check_error) {
		aw210xx_abnormal_handle_fail(ic, reg_m, AW210XX_ABNORMAL_GCR, NULL);
		goto rearm;
	}

	if (!aw210xx_esd_check(ic, &esd_regs)) {
		aw210xx_abnormal_handle_fail(ic, reg_m, AW210XX_ABNORMAL_ESD, &esd_regs);
		goto rearm;
	}

	AW_LOG("ESD check pass: REG_GCR(0x20)=0x%02x, abnormal_reset_check_count=%u gcr_count=%u esd_count=%u\n",
		reg_m, ic->abnormal_reset_check_count,
		ic->gcr_abnormal_count, ic->esd_abnormal_count);

rearm:
	if (aw210xx_sys_bus_blocked(ic))
		return;
	aw210xx_abnormal_rearm_timer(ic);
}

static int32_t aw210xx_group_gcfg_set(struct aw210xx *aw210xx, bool flag)
{
	if (flag) {
		switch (aw210xx->chipid) {
		case AW21018_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21018_GROUP_ENABLE);
			return 0;
		case AW21012_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21012_GROUP_ENABLE);
			return 0;
		case AW21009_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21009_GROUP_ENABLE);
			return 0;
		default:
			AW_LOG("%s: chip is unsupported device!\n",
			       __func__);
			return -AW210XX_CHIPID_FAILD;
		}
	} else {
		switch (aw210xx->chipid) {
		case AW21018_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21018_GROUP_DISABLE);
			return 0;
		case AW21012_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21012_GROUP_DISABLE);
			return 0;
		case AW21009_CHIPID:
			aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG,
					  AW21009_GROUP_DISABLE);
			return 0;
		default:
			AW_LOG("%s: chip is unsupported device!\n",
			       __func__);
			return -AW210XX_CHIPID_FAILD;
		}
	}
}

static void aw210xx_singleled_set(struct aw210xx *aw210xx,
		uint32_t rgb_reg,
		uint32_t rgb_sl,
		uint32_t rgb_br)
{
	/* chip enable */
	aw210xx_chipen_set(aw210xx, true);
	/* global set */
	aw210xx->set_current = rgb_br;
	aw210xx_current_set(aw210xx);
	/* group set disable */
	aw210xx_group_gcfg_set(aw210xx, false);

	aw210xx_sbmd_set(aw210xx, true);
	aw210xx_rgbmd_set(aw210xx, false);
	aw210xx_uvlo_set(aw210xx, true);

	/* set sl */
	aw210xx->rgbcolor = rgb_sl & 0xff;
	aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + rgb_reg,
			  aw210xx->rgbcolor);

	/* br set */
	if (aw210xx->sdmd_flag == 1) {
		if (aw210xx->rgbmd_flag == 1) {
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00L + rgb_reg,
					  rgb_br);
		} else {
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00L + rgb_reg,
					  rgb_br);
		}
	} else {
		if (aw210xx->rgbmd_flag == 1) {
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00L + rgb_reg,
					  rgb_br);
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00H + rgb_reg,
					  rgb_br);
		} else {
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00L + rgb_reg,
					  rgb_br);
			aw210xx_i2c_write(aw210xx,
					  AW210XX_REG_BR00H + rgb_reg,
					  rgb_br);
		}
	}
	/* update */
	aw210xx_update(aw210xx);
}

/*****************************************************
* open short detect
*****************************************************/
static void aw210xx_open_detect_cfg(struct aw210xx *aw210xx)
{
	/*enable open detect*/
	aw210xx_i2c_write(aw210xx, AW210XX_REG_OSDCR, AW210XX_OPEN_DETECT_EN);
	/*set DCPWM = 1*/
	aw210xx_i2c_write_bits(aw210xx, AW210XX_REG_SSCR,
							AW210XX_DCPWM_SET_MASK,
							AW210XX_DCPWM_SET);
	/*set Open threshold = 0.2v*/
	aw210xx_i2c_write_bits(aw210xx,
							AW210XX_REG_OSDCR,
							AW210XX_OPEN_THRESHOLD_SET_MASK,
							AW210XX_OPEN_THRESHOLD_SET);
}

static void aw210xx_short_detect_cfg(struct aw210xx *aw210xx)
{

	/*enable short detect*/
	aw210xx_i2c_write(aw210xx, AW210XX_REG_OSDCR, AW210XX_SHORT_DETECT_EN);
	/*set DCPWM = 1*/
	aw210xx_i2c_write_bits(aw210xx, AW210XX_REG_SSCR,
							AW210XX_DCPWM_SET_MASK,
							AW210XX_DCPWM_SET);
	/*set Short threshold = 1v*/
	aw210xx_i2c_write_bits(aw210xx,
							AW210XX_REG_OSDCR,
							AW210XX_SHORT_THRESHOLD_SET_MASK,
							AW210XX_SHORT_THRESHOLD_SET);
}

static void aw210xx_open_short_dis(struct aw210xx *aw210xx)
{
	aw210xx_i2c_write(aw210xx, AW210XX_REG_OSDCR, AW210XX_OPEN_SHORT_DIS);
	/*SET DCPWM = 0*/
	aw210xx_i2c_write_bits(aw210xx, AW210XX_REG_SSCR,
							AW210XX_DCPWM_SET_MASK,
							AW210XX_DCPWM_CLEAN);
}

static void aw210xx_open_short_detect(struct aw210xx *aw210xx,
										int32_t detect_flg, u8 *reg_val)
{
	/*config for open shor detect*/
	if (detect_flg == AW210XX_OPEN_DETECT)
		aw210xx_open_detect_cfg(aw210xx);
	else if (detect_flg == AW210XX_SHORT_DETECT)
		aw210xx_short_detect_cfg(aw210xx);
	/*read detect result*/
	aw210xx_i2c_read(aw210xx, AW210XX_REG_OSST0, &reg_val[0]);
	aw210xx_i2c_read(aw210xx, AW210XX_REG_OSST1, &reg_val[1]);
	aw210xx_i2c_read(aw210xx, AW210XX_REG_OSST2, &reg_val[2]);
	/*close for open short detect*/
	aw210xx_open_short_dis(aw210xx);
}

/******************************************************
 *
 * sys group attribute: reg
 *
 ******************************************************/
static ssize_t aw210xx_reg_store(struct device *dev,
		struct device_attribute *attr, const char *buf,
		size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	uint32_t databuf[2] = { 0, 0 };

	AW_LOG("aw210xx_reg_store: buf=%s, len=%zu\n", buf, len);
	if (sscanf(buf, "%x %x", &databuf[0], &databuf[1]) == 2) {
		if (aw210xx_reg_access[(uint8_t)databuf[0]] & REG_WR_ACCESS) {
			AW_LOG("aw210xx_reg_store: write reg=0x%x, val=0x%x\n", (uint8_t)databuf[0], (uint8_t)databuf[1]);
			aw210xx_i2c_write(aw210xx, (uint8_t)databuf[0], (uint8_t)databuf[1]);
		} else {
			AW_LOG("aw210xx_reg_store: write reg=0x%x, val=0x%x, access denied\n", (uint8_t)databuf[0], (uint8_t)databuf[1]);
		}
	} else {
		AW_LOG("aw210xx_reg_store: invalid param, usage: <reg> <val>\n");
	}

	AW_LOG("aw210xx_reg_store: complete\n");
	return len;
}

static ssize_t aw210xx_reg_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	unsigned int i = 0;
	unsigned char reg_val = 0;
	uint8_t br_max = 0;
	uint8_t sl_val = 0;

	aw210xx_i2c_read(aw210xx, AW210XX_REG_GCR, &reg_val);
	len += snprintf(buf + len, PAGE_SIZE - len,
			"reg:0x%02x=0x%02x\n", AW210XX_REG_GCR, reg_val);
	switch (aw210xx->chipid) {
	case AW21018_CHIPID:
		br_max = AW210XX_REG_BR17H;
		sl_val = AW210XX_REG_SL17;
		break;
	case AW21012_CHIPID:
		br_max = AW210XX_REG_BR11H;
		sl_val = AW210XX_REG_SL11;
		break;
	case AW21009_CHIPID:
		br_max = AW210XX_REG_BR08H;
		sl_val = AW210XX_REG_SL08;
		break;
	default:
		AW_LOG("chip is unsupported device!\n");
		return len;
	}

	for (i = AW210XX_REG_BR00L; i <= br_max; i++) {
		if (!(aw210xx_reg_access[i] & REG_RD_ACCESS))
			continue;
		aw210xx_i2c_read(aw210xx, i, &reg_val);
		len += snprintf(buf + len, PAGE_SIZE - len,
				"reg:0x%02x=0x%02x\n", i, reg_val);
	}
	for (i = AW210XX_REG_SL00; i <= sl_val; i++) {
		if (!(aw210xx_reg_access[i] & REG_RD_ACCESS))
			continue;
		aw210xx_i2c_read(aw210xx, i, &reg_val);
		len += snprintf(buf + len, PAGE_SIZE - len,
				"reg:0x%02x=0x%02x\n", i, reg_val);
	}
	for (i = AW210XX_REG_GCCR; i <= AW210XX_REG_GCFG; i++) {
		if (!(aw210xx_reg_access[i] & REG_RD_ACCESS))
			continue;
		aw210xx_i2c_read(aw210xx, i, &reg_val);
		len += snprintf(buf + len, PAGE_SIZE - len,
				"reg:0x%02x=0x%02x\n", i, reg_val);
	}

	return len;
}

static ssize_t aw210xx_hwen_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	int rc;
	unsigned int val = 0;

	rc = kstrtouint(buf, 0, &val);
	if (rc < 0)
		return rc;

	if (val > 0)
		aw210xx_hw_enable(aw210xx, true);
	else
		aw210xx_hw_enable(aw210xx, false);

	return len;
}

static ssize_t aw210xx_hwen_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;

	len += snprintf(buf + len, PAGE_SIZE - len, "hwen=%d\n",
			gpio_get_value(aw210xx->enable_gpio));
	return len;
}

static ssize_t aw210xx_rgbcolor_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	uint32_t rgb_num = 0;
	uint32_t rgb_data = 0;

	if (sscanf(buf, "%x %x", &rgb_num, &rgb_data) == 2) {
		aw210xx_chipen_set(aw210xx, true);
		aw210xx_sbmd_set(aw210xx, true);
		aw210xx_rgbmd_set(aw210xx, true);
		aw210xx_global_set(aw210xx);
		aw210xx_uvlo_set(aw210xx, true);

		/* set sl */
		aw210xx->rgbcolor = (rgb_data & 0xff0000) >> 16;
		aw210xx_i2c_write(aw210xx,
				AW210XX_REG_SL00 + (uint8_t)rgb_num * 3,
				aw210xx->rgbcolor);

		aw210xx->rgbcolor = (rgb_data & 0x00ff00) >> 8;
		aw210xx_i2c_write(aw210xx,
				AW210XX_REG_SL00 + (uint8_t)rgb_num * 3 + 1,
				aw210xx->rgbcolor);

		aw210xx->rgbcolor = (rgb_data & 0x0000ff);
		aw210xx_i2c_write(aw210xx,
				AW210XX_REG_SL00 + (uint8_t)rgb_num * 3 + 2,
				aw210xx->rgbcolor);

		/* br set */
		aw210xx_i2c_write(aw210xx,
				AW210XX_REG_BR00L + (uint8_t)rgb_num,
				AW210XX_GLOBAL_DEFAULT_SET);

		/* update */
		aw210xx_update(aw210xx);
	}

	return len;
}

static ssize_t aw210xx_singleled_store(struct device *dev,
		struct device_attribute *attr,
		const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	uint32_t led_num = 0;
	uint32_t rgb_data = 0;
	uint32_t rgb_brightness = 0;

	if (sscanf(buf, "%x %x %x", &led_num, &rgb_data, &rgb_brightness) == 3) {
		if (aw210xx->chipid == AW21018_CHIPID) {
			if (led_num > AW21018_LED_NUM)
				led_num = AW21018_LED_NUM;
		} else if (aw210xx->chipid == AW21012_CHIPID) {
			if (led_num > AW21012_LED_NUM)
				led_num = AW21012_LED_NUM;
		} else {
			if (led_num > AW21009_LED_NUM)
				led_num = AW21009_LED_NUM;
		}
		aw210xx_singleled_set(aw210xx, led_num, rgb_data, rgb_brightness);
	}

	return len;
}

static ssize_t aw210xx_opdetect_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i = 0;
	uint8_t reg_val[3] = {0};

	aw210xx_open_short_detect(aw210xx, AW210XX_OPEN_DETECT, reg_val);
	for (i = 0; i < sizeof(reg_val); i++)
		len += snprintf(buf + len, PAGE_SIZE - len,
					"OSST%d:%#x\n", i, reg_val[i]);

	return len;
}

static ssize_t aw210xx_stdetect_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i = 0;
	uint8_t reg_val[3] = {0};

	aw210xx_open_short_detect(aw210xx, AW210XX_SHORT_DETECT, reg_val);
	for (i = 0; i < sizeof(reg_val); i++)
		len += snprintf(buf + len, PAGE_SIZE - len,
					"OSST%d:%#x\n", i, reg_val[i]);
	return len;
}

static ssize_t aw210xx_led_br_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d,%d,%d,%d (max:4095)\n",led->pdata->br_brightness[0],led->pdata->br_brightness[1],
			led->pdata->br_brightness[2], led->pdata->br_brightness[3]);
}

static ssize_t aw210xx_led_br_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);
	char *delim = ",";
	char *str = NULL;
	char *p_buf, *tmp_buf;
	int i = 0, led_br[4] = {0}, led_order[4] = {0};
	ssize_t ret = -EINVAL;

	AW_LOG("br input is %s\n", buf);

	p_buf = kstrdup(buf, GFP_KERNEL);
	tmp_buf = p_buf;
	led_order[0] = led->pdata->led->led_allocation_order[0];
	led_order[1] = led->pdata->led->led_allocation_order[1];
	led_order[2] = led->pdata->led->led_allocation_order[2];
	led_order[3] = led->pdata->led->led_allocation_order[3];
	AW_LOG("[%d]: led_order=%d,%d,%d,%d.\n",
		led->id, led_order[0], led_order[1], led_order[2], led_order[3]);

	for (i = 0; i < 4; i++) {
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			break;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			kfree(p_buf);
			return ret;
		}
		AW_LOG("[%d]: led_color=%lu, i=%d.\n",led->id ,data, i);
		led_br[i] = data;
	}

	if (i == 4) {
		AW_LOG("[%d]: led_color=%d,%d,%d,%d.\n",
			led->id, led_br[0], led_br[1], led_br[2], led_br[3]);
		mutex_lock(&led->pdata->led->lock);
		led->pdata->br_brightness[led_order[0]] = led_br[0];
		led->pdata->br_brightness[led_order[1]] = led_br[1];
		led->pdata->br_brightness[led_order[2]] = led_br[2];
		led->pdata->br_brightness[led_order[3]] = led_br[3];
		mutex_unlock(&led->pdata->led->lock);
		AW_LOG("[%d]: led_br_brightness=%d,%d,%d,%d\n",led->id, led->pdata->br_brightness[0], led->pdata->br_brightness[1],
			led->pdata->br_brightness[2], led->pdata->br_brightness[3]);
	} else {
		AW_LOG("[%d]: input error.\n",led->id);
	}
	kfree(p_buf);
	return cnt;
}

static ssize_t aw210xx_led_color_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d,%d,%d,%d,%d,%d,%d,%d (max:255)\n",led->pdata->color[0], led->pdata->color[1], led->pdata->color[2],
			led->pdata->color[3], led->pdata->color[4], led->pdata->color[5], led->pdata->color[6], led->pdata->color[7]);
}

static ssize_t aw210xx_led_color_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);
	char *delim = ",";
	char *str = NULL;
	char *p_buf, *tmp_buf;
	int i = 0, j = 0, led_color[LED_MAX_NUM] = {0};
	int *led_order;
	int led_groups_num = led->pdata->led->led_groups_num;
	ssize_t ret = -EINVAL;

	AW_LOG("color input is %s\n", buf);

	p_buf = kstrdup(buf, GFP_KERNEL);
	tmp_buf = p_buf;
	led_order = led->pdata->led->led_allocation_order;

	AW_LOG("[%d]: led_order=%d,%d,%d,%d,%d,%d,%d,%d.\n",
		led->id, led_order[0], led_order[1], led_order[2], led_order[3], led_order[4], led_order[5], led_order[6], led_order[7]);

	for (i = 0; i < LED_MAX_NUM; i++) {
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			break;
		}
		ret = kstrtoul(str, 16, &data);
		if (ret) {
			kfree(p_buf);
			return ret;
		}

		led_color[i] = data;
	}

	if (i == LED_MAX_NUM) {
		AW_LOG("[%d]: led_color=%x,%x,%x,%x,%x,%x,%x,%x.\n",
			led->id, led_color[0], led_color[1], led_color[2], led_color[3], led_color[4], led_color[5], led_color[6], led_color[7]);
		mutex_lock(&led->pdata->led->lock);
		for (j = 0; j < led_groups_num; j++) {
			led->pdata->color[led_order[j]] = led_color[j];
		}
		mutex_unlock(&led->pdata->led->lock);
		AW_LOG("[%d]: led_color=%x,%x,%x,%x,%x,%x,%x,%x (max:ffffff)\n", led->id, led->pdata->color[0], led->pdata->color[1], led->pdata->color[2],
				led->pdata->color[3], led->pdata->color[4], led->pdata->color[5], led->pdata->color[6], led->pdata->color[7]);
	} else {
		AW_LOG("[%d]: input error.\n",led->id);
	}
	kfree(p_buf);
	return cnt;
}

static void store_effect_data(char *tmp_buf)
{
	unsigned long data = 0;
	char *delim = ",";
	char *str = NULL;
	int i = 0;
	int effectindex=0, dataindex=0;
	int ret =0;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	effectindex = data;
	AW_LOG("effectindex = %d \n",effectindex);
	if(effectindex > MAX_EFFECT)
	{
		return;
	}

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	dataindex=data;
	AW_LOG("dataindex = %d \n",dataindex);
	if(dataindex >= aw210xx_cfg_array[effectindex].count)
	{
		return;
	}
	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	if(data>=1)
	{
		aw210xx_cfg_array[effectindex].p[dataindex].frame_factor = data;
	}
	for (i = 0; i < 6; i++) {
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			break;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			return;
		}
		aw210xx_cfg_array[effectindex].p[dataindex].time[i] = data;
		AW_LOG("time[%d] = %lu \n",i, data);
	}
	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].repeat_nums = data;
	AW_LOG("repeat_nums = %lu \n", data);

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].color_nums = data;
	AW_LOG("color_nums = %lu \n", data);
	for (i=0;i<aw210xx_cfg_array[effectindex].p[dataindex].color_nums;i++){
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			return;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			return;
		}
		aw210xx_cfg_array[effectindex].p[dataindex].rgb_color_list[i].r = data;
		AW_LOG("rgb_color_list[%d].r = %lu \n",i,data);
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			return;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			return;
		}
		aw210xx_cfg_array[effectindex].p[dataindex].rgb_color_list[i].g = data;
		AW_LOG("rgb_color_list[%d].g = %lu \n", i,data);
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			return;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			return;
		}
		aw210xx_cfg_array[effectindex].p[dataindex].rgb_color_list[i].b = data;
		AW_LOG("rgb_color_list[%d].b = %lu \n",i, data);
	}

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].r = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].g = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].b = data;
	AW_LOG("fadeh.r = %d, fadeh.g =%d, fadeh.b = %d \n", aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].r, aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].g, aw210xx_cfg_array[effectindex].p[dataindex].fadeh[0].b);

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	} 
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].r = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	} 
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].g = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		return;
	} 
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		return;
	}
	aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].b = data;
	AW_LOG("fadel.r = %d, fadel.g = %d, fadel.b = %d \n", aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].r, aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].g, aw210xx_cfg_array[effectindex].p[dataindex].fadel[0].b);

}

static void store_effect_color_and_brightness(char *tmp_buf)
{
	unsigned long data = 0;
	char *delim = ",";
	char *str = NULL;
	int i = 0,ret=0;
	int gli=0;
	int effect_index=0;
	unsigned int br_rgb = 0;
	unsigned int rgb = 0,prev_rgb = 0;

	int *led_order = aw210xx_g_chip[0][0]->pdata->led->led_allocation_order;
	/*
	store datatype,effect_index , br_rgb(in hexadecimal), rgb(in hexadecimal),...
	0,0,br_rgb,rgb    // incall
	0,1,br_rgb,rgb    // poweron
	0,2,br_rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb  // music mode
	0,3,br_rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb  // game mode
	0,4,br_rgb,rgb    // notify
	0,5,br_rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb,rgb // always on mode
	*/

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		AW_ERR("error in parsing 1.1");
		return;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		AW_ERR("error in parsing 1.2");
		return;
	}
	effect_index = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		AW_ERR("error in parsing 1.1");
		return;
	}
	ret = kstrtoul(str, 16, &data);
	if (ret) {
		AW_ERR("error in parsing 1.2");
		return;
	}
	br_rgb = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		AW_ERR("error in parsing 1.1");
		return;
	}
	ret = kstrtoul(str, 16, &data);
	if (ret) {
		AW_ERR("error in parsing 1.2");
		return;
	}
	rgb = data;

	switch(effect_index) {
		case INCALL_EFFECT:
			rgb_incall_list[0].r = (rgb >> 16) & 0xff; rgb_incall_list[0].g = (rgb >> 8) & 0xff; rgb_incall_list[0].b = rgb & 0xff;
			br_incall_fadeh[0].r = (br_rgb >> 16) & 0xff; br_incall_fadeh[0].g = (br_rgb >> 8) & 0xff; br_incall_fadeh[0].b = br_rgb & 0xff;
			break;
		case POWERON_EFFECT:
			rgb_poweron_list[0].r = (rgb >> 16) & 0xff; rgb_poweron_list[0].g = (rgb >> 8) & 0xff; rgb_poweron_list[0].b = rgb & 0xff;
			br_poweron_fadeh[0].r = (br_rgb >> 16) & 0xff; br_poweron_fadeh[0].g = (br_rgb >> 8) & 0xff; br_poweron_fadeh[0].b = br_rgb & 0xff;
			break;
		case CHARGE_EFFECT:
			rgb_green_list[0].r = (rgb >> 16) & 0xff; rgb_green_list[0].g = (rgb >> 8) & 0xff; rgb_green_list[0].b = rgb & 0xff;
			br_green_fadeh[0].r = (br_rgb >> 16) & 0xff; br_green_fadeh[0].g = (br_rgb >> 8) & 0xff; br_green_fadeh[0].b = br_rgb & 0xff;
			break;
		case GAME_ENTER_EFFECT:
			br_game_fadeh[0].r = (br_rgb >> 16) & 0xff; br_game_fadeh[0].g = (br_rgb >> 8) & 0xff; br_game_fadeh[0].b = br_rgb & 0xff;
			rgb_multi_game_racing[0].r = (rgb >> 16) & 0xff; rgb_multi_game_racing[0].g = (rgb >> 8) & 0xff; rgb_multi_game_racing[0].b = rgb & 0xff;
			rgb_multi_game_lap[0].r = (rgb >> 16) & 0xff; rgb_multi_game_lap[0].g = (rgb >> 8) & 0xff; rgb_multi_game_lap[0].b = rgb & 0xff;
			gli = 1;
			prev_rgb = rgb;
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				rgb_multi_game_racing[i].r = (rgb >> 16) & 0xff; rgb_multi_game_racing[i].g = (rgb >> 8) & 0xff; rgb_multi_game_racing[i].b = rgb & 0xff;
				if ((rgb != prev_rgb) && (gli < sizeof(rgb_multi_game_lap)/sizeof(AW_COLOR_STRUCT) ))
				{
					rgb_multi_game_lap[gli].r = (rgb >> 16) & 0xff; rgb_multi_game_lap[gli].g = (rgb >> 8) & 0xff; rgb_multi_game_lap[gli].b = rgb & 0xff;
					gli++;
					prev_rgb = rgb;
				}
			}
			for(i=gli;i< sizeof(rgb_multi_game_lap)/sizeof(AW_COLOR_STRUCT); i++)
			{
				rgb_multi_game_lap[i].r = rgb_multi_game_lap[i%gli].r; 
				rgb_multi_game_lap[i].g = rgb_multi_game_lap[i%gli].g;
				rgb_multi_game_lap[i].b = rgb_multi_game_lap[i%gli].b;
			}
			break;
		case NOTIFY_EFFECT:
			effect_state.data[AW210XX_LED_NOTIFY_MODE] = 1;
			rgb_notify_list[0].r = (rgb >> 16) & 0xff; rgb_notify_list[0].g = (rgb >> 8) & 0xff; rgb_notify_list[0].b = rgb & 0xff;
			br_notify_fadeh[0].r = (br_rgb >> 16) & 0xff; br_notify_fadeh[0].g = (br_rgb >> 8) & 0xff; br_notify_fadeh[0].b = br_rgb & 0xff;
			break;
		case NEWALWAYSON_EFFECT:
			effect_state.data[AW210XX_LED_NEW_ALWAYSON] = 1;
			new_always_on_color[0][8] = (br_rgb >> 16) & 0xff; new_always_on_color[1][8]= (br_rgb >> 8) & 0xff; new_always_on_color[2][8] = br_rgb & 0xff;
			new_always_on_color[0][led_order[0]] = (rgb >> 16) & 0xff; 
			new_always_on_color[1][led_order[0]] = (rgb >>8) & 0xff; 
			new_always_on_color[2][led_order[0]] = rgb & 0xff; 
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				if(led_order[i] <8) {
					new_always_on_color[0][led_order[i]] = (rgb >> 16) & 0xff;
					new_always_on_color[1][led_order[i]] = (rgb >>8) & 0xff;
					new_always_on_color[2][led_order[i]] = rgb & 0xff;
				}
				else {
					AW_ERR("led_order[i]  is out of index");
				}
			}
			break;
		case HORSERACELAMP_EFFECT:
			effect_state.data[AW210XX_LED_HORSE_RACE_LAMP] = 1;
			new_always_on_color[0][8] = (br_rgb >> 16) & 0xff; new_always_on_color[1][8]= (br_rgb >> 8) & 0xff; new_always_on_color[2][8] = br_rgb & 0xff;
			new_always_on_color[0][led_order[0]] = (rgb >> 16) & 0xff;
			new_always_on_color[1][led_order[0]] = (rgb >>8) & 0xff;
			new_always_on_color[2][led_order[0]] = rgb & 0xff;
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				if(led_order[i] <8) {
					new_always_on_color[0][led_order[i]] = (rgb >> 16) & 0xff;
					new_always_on_color[1][led_order[i]] = (rgb >>8) & 0xff;
					new_always_on_color[2][led_order[i]] = rgb & 0xff;
				}
				else {
					AW_ERR("led_order[i]  is out of index");
				}
			}
			break;
		case FLOW_EFFECT:
			effect_state.data[AW210XX_LED_FLOW_CTL_MODE] = 1;
			flow_color[0][8] = (br_rgb >> 16) & 0xff; flow_color[1][8]= (br_rgb >> 8) & 0xff; flow_color[2][8] = br_rgb & 0xff;
			flow_color[0][led_order[0]] = (rgb >> 16) & 0xff;
			flow_color[1][led_order[0]] = (rgb >>8) & 0xff;
			flow_color[2][led_order[0]] = rgb & 0xff;
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				if(led_order[i] <8) {
					flow_color[0][led_order[i]] = (rgb >> 16) & 0xff;
					flow_color[1][led_order[i]] = (rgb >>8) & 0xff;
					flow_color[2][led_order[i]] = rgb & 0xff;
				}
				else {
					AW_ERR("led_order[i]  is out of index");
				}
			}
			break;
		case RAINBOW_EFFECT:
			effect_state.data[AW210XX_LED_RAINBOW_CTL_MODE] = 1;
			bainbow_color[0][8] = (br_rgb >> 16) & 0xff; bainbow_color[1][8]= (br_rgb >> 8) & 0xff; bainbow_color[2][8] = br_rgb & 0xff;
			bainbow_color[0][led_order[0]] = (rgb >> 16) & 0xff;
			bainbow_color[1][led_order[0]] = (rgb >>8) & 0xff;
			bainbow_color[2][led_order[0]] = rgb & 0xff;
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				if(led_order[i] <8) {
					bainbow_color[0][led_order[i]] = (rgb >> 16) & 0xff;
					bainbow_color[1][led_order[i]] = (rgb >>8) & 0xff;
					bainbow_color[2][led_order[i]] = rgb & 0xff;
				}
				else {
					AW_ERR("led_order[i]  is out of index");
				}
			}
			break;
		case MUSIC_EFFECT:
			effect_state.data[AW210XX_LED_MUSICMODE] = 1;
			music_color[0][8] = (br_rgb >> 16) & 0xff; music_color[1][8]= (br_rgb >> 8) & 0xff; music_color[2][8] = br_rgb & 0xff;
			music_color[0][led_order[0]] = (rgb >> 16) & 0xff;
			music_color[1][led_order[0]] = (rgb >>8) & 0xff;
			music_color[2][led_order[0]] = rgb & 0xff;
			for(i=1;i<8;i++)
			{
				str = strsep(&tmp_buf, delim);
				if (str == NULL) {
					AW_ERR("error in parsing 1.1");
					return;
				}
				ret = kstrtoul(str, 16, &data);
				if (ret) {
					AW_ERR("error in parsing 1.2");
					return;
				}
				rgb = data;
				if(led_order[i] <8) {
					music_color[0][led_order[i]] = (rgb >> 16) & 0xff;
					music_color[1][led_order[i]] = (rgb >>8) & 0xff;
					music_color[2][led_order[i]] = rgb & 0xff;
				}
				else {
					AW_ERR("led_order[i]  is out of index");
				}
			}
			break;
		default:
			break;
	}
}

static ssize_t aw210xx_effectdata_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	char *delim = ",";
	char *str = NULL;
	char *p_buf, *tmp_buf;

	ssize_t ret = -EINVAL;

	AW_LOG("effectdata raw %s\n", buf);

	p_buf = kstrdup(buf, GFP_KERNEL);
	tmp_buf = p_buf;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		goto errout;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		goto errout;
	}

	if(data == 0){
		store_effect_color_and_brightness(tmp_buf);
	}
	else {
		store_effect_data(tmp_buf);
	}

errout:
	kfree(p_buf);
	return cnt;
}

static ssize_t aw210xx_l_type_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	int i=0;
	int len =0;

	for(i=0;i<AW210XX_LED_MAXMODE; i++)
	{
		len += snprintf(buf, PAGE_SIZE - len, " %d = %d, ",i, effect_state.state[i]);
	}
	len += snprintf(buf, PAGE_SIZE - len, " (max:%d)", AW210XX_LED_MAXMODE -1 );
	return len;
}

static ssize_t aw210xx_l_type_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	char *delim = ",";
	char *str = NULL;
	char *p_buf, *tmp_buf;
	//int i = 0;
	int lmode=0,val=0;

	ssize_t ret = -EINVAL;

	AW_LOG("l_type raw %s\n", buf);

	p_buf = kstrdup(buf, GFP_KERNEL);
	tmp_buf = p_buf;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		goto errout;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		goto errout;
	}
	lmode = data;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		goto errout;
	}
	ret = kstrtoul(str, 10, &data);
	if (ret) {
		goto errout;
	}
	val = data;

	if(lmode >=0 &&  lmode<AW210XX_LED_MAXMODE)
	{
		str = strsep(&tmp_buf, delim);
		if (str == NULL) {
			goto errout;
		}
		ret = kstrtoul(str, 10, &data);
		if (ret) {
			goto errout;
		}

		if( lmode == AW210XX_LED_CHARGE_MODE ){
			if( data <= 4 ) {  /* remove (data >=0) as data is unsigned so always >=0 to avoid coverity issue  */
				effect_state.data[AW210XX_LED_CHARGE_MODE] = data;
			}
			if( val == 0)
				effect_state.state[lmode] = val;

			if(effect_state.state[lmode] != 0) {
				AW_ERR("skip charger state setting state = %d\n", effect_state.state[lmode] );
				goto errout;
			}
		}
		effect_state.state[lmode] = val;
	}

errout:
	kfree(p_buf);
	return cnt;
}

static ssize_t aw210xx_light_sensor_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	u32 value;
	aw210xx = aw210xx->pdata->led;

	if (sscanf(buf, "%d", &value) != 1) {
		AW_ERR("invaild arguments\n");
		return cnt;
	}
	aw210xx->light_sensor_state = value;
	aw210xx_global_set(aw210xx);
	if ((aw210xx->led_groups_num == 8) && (aw210xx_g_chip[1][0] != NULL)) {
		aw210xx_g_chip[1][0]->light_sensor_state = value;
		aw210xx_global_set(aw210xx_g_chip[1][0]);
	}

	AW_ERR("light_sensor value %d\n", value);
	return cnt;
}

static ssize_t aw210xx_light_sensor_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	aw210xx = aw210xx->pdata->led;
	len += snprintf(buf + len, PAGE_SIZE - len, "light_sensor: %d\n", aw210xx->light_sensor_state);
	return len;
}

static ssize_t aw210xx_global_current_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);

	unsigned long data = 0;
	char *delim = ",";
	char *str = NULL;
	char *p_buf, *tmp_buf;
	ssize_t ret = -EINVAL;

	aw210xx = aw210xx->pdata->led;

	p_buf = kstrdup(buf, GFP_KERNEL);
	tmp_buf = p_buf;

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		goto errout;
	}
	ret = kstrtoul(str, 16, &data);
	if (ret) {
		goto errout;
	}
	if(data < 0x100) {
		aw210xx->glo_current_min = data;
	}
	else {
		aw210xx->glo_current_min = 0xff;
	}

	str = strsep(&tmp_buf, delim);
	if (str == NULL) {
		goto errout;
	}
	ret = kstrtoul(str, 16, &data);
	if (ret) {
		goto errout;
	}
	if(data < 0x100) {
		aw210xx->glo_current_max = data;
	}
	else {
		aw210xx->glo_current_max = 0xff;
	}

	aw210xx_global_set(aw210xx);
	if ((aw210xx->led_groups_num == 8) && (aw210xx_g_chip[1][0] != NULL)) {
		aw210xx_g_chip[1][0]->glo_current_min = aw210xx->glo_current_min;
		aw210xx_g_chip[1][0]->glo_current_max = aw210xx->glo_current_max;
		aw210xx_global_set(aw210xx_g_chip[1][0]);
	}

	AW_ERR("gccr values min = %x max = %x\n", aw210xx->glo_current_min, aw210xx->glo_current_max);

errout:
	kfree(p_buf);
	return cnt;
}

static ssize_t aw210xx_global_current_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	aw210xx = aw210xx->pdata->led;
	len += snprintf(buf + len, PAGE_SIZE - len, "gccr values min = %x max = %x\n", aw210xx->glo_current_min, aw210xx->glo_current_max);
	return len;
}

static ssize_t aw210xx_led_num_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d\n",led->pdata->led->led_groups_num);
}

static ssize_t aw210xx_led_color_ratio_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d,%d\n",led->color_ratio[0], led->color_ratio[1]);
}

static ssize_t aw210xx_led_ton_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d (max:15)\n",led->pdata->hold_time_ms);
}

static ssize_t aw210xx_led_ton_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	led->pdata->hold_time_ms = data;
	mutex_unlock(&led->pdata->led->lock);
	AW_LOG("[%d]: hold_time_ms=%d (max:15)\n",led->id,led->pdata->hold_time_ms);

	return cnt;
}

static ssize_t aw210xx_led_tr1_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d (max:15)\n",led->pdata->rise_time_ms);
}

static ssize_t aw210xx_led_tr1_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	led->pdata->rise_time_ms = data;
	mutex_unlock(&led->pdata->led->lock);

	AW_LOG("[%d]: rise_time_ms=%d (max:15)\n",led->id,led->pdata->rise_time_ms);

	return cnt;
}

static ssize_t aw210xx_led_tf1_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d (max:15)\n",led->pdata->fall_time_ms);

}

static ssize_t aw210xx_led_tf1_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	led->pdata->fall_time_ms = data;
	mutex_unlock(&led->pdata->led->lock);

	AW_LOG("[%d]: fall_time_ms=%d (max:15)\n",led->id,led->pdata->fall_time_ms);

	return cnt;
}

static ssize_t aw210xx_led_toff_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d (max:15)\n",led->pdata->off_time_ms);
}

static ssize_t aw210xx_led_toff_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	led->pdata->off_time_ms = data;
	mutex_unlock(&led->pdata->led->lock);
	AW_LOG("[%d]: off_time_ms=%d (max:15)\n",led->id,led->pdata->off_time_ms);

	return cnt;
}

static ssize_t aw210xx_led_brightness_ratio_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%x\n",brightness_ratio);

}

static ssize_t aw210xx_led_brightness_ratio_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);
	int i = 0;

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	brightness_ratio = data;
	for(i=0;i<3;i++){
		aw210xx_i2c_write(led, AW210XX_REG_BR00L + 2*i, brightness_ratio);
		aw210xx_i2c_write(led, AW210XX_REG_BR03L + 2*i, brightness_ratio);
		aw210xx_i2c_write(led, AW210XX_REG_BR06L + 2*i, brightness_ratio);
	}
	aw210xx_update(led);
	mutex_unlock(&led->pdata->led->lock);

	AW_LOG("[%d]: brightness_ratio=%x\n",led->id,brightness_ratio);

	return cnt;
}

static ssize_t aw210xx_led_music_rate_attr_show (struct device *dev,
	struct device_attribute *attr, char *buf)
{
	return snprintf(buf, PAGE_SIZE, "%x\n",music_rate);

}

static ssize_t aw210xx_led_music_rate_attr_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t cnt)
{
	unsigned long data = 0;
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	ssize_t ret = -EINVAL;

	ret = kstrtoul(buf, 10, &data);
	if (ret)
		return ret;

	mutex_lock(&led->pdata->led->lock);
	if(music_timer){
		music_timer--;
	}else {
		if(data > 4){
			music_rate = 50;
			music_timer = 5;
		}else if(data > 2 && data < 4){
			music_rate = 200;
		}else {
			music_rate = 400;
		}
	}
	mutex_unlock(&led->pdata->led->lock);

	AW_LOG("[%d]: music_rate=%d\n",led->id,music_rate);

	return cnt;
}
static void run_flow_effect(struct aw210xx *aw210xx)
{
	int i = 0;
	int Rotation_color[3][9];

	if(effect_state.data[AW210XX_LED_FLOW_CTL_MODE] == 1&&aw210xx->cdev.brightness != 0) {
		music_rate = 300;
		effect_state.data[AW210XX_LED_FLOW_CTL_MODE] = 0;
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x00);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_GCR2, 0x0c);
		for(i=0;i<3;i++){
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + 2*i, flow_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR03L + 2*i, flow_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR06L + 2*i, flow_color[i][8]*brightness_ratio/255);

			AW_LOG("[%d]: flow_color[0]= %x,flow_color[1]= %x,flow_color[2]= %x \n",i,flow_color[i][0],flow_color[i][1],flow_color[i][2]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + i, flow_color[i][0]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL03 + i, flow_color[i][1]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL06 + i, flow_color[i][2]);
		}
		for(i=0;i<3;i++){
			temp_color[0][i] = flow_color[0][i];
			temp_color[1][i] = flow_color[1][i];
			temp_color[2][i] = flow_color[2][i];
		}
	}

	for(i=0;i<3;i++){
		Rotation_color[0][i] = temp_color[0][i];
		Rotation_color[1][i] = temp_color[1][i];
		Rotation_color[2][i] = temp_color[2][i];
	}

	for(i=0;i<3;i++){
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL00+i,Rotation_color[i][0]);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL03+i,Rotation_color[i][1]);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL06+i,Rotation_color[i][2]);
	}

	for(i=0;i<3;i++){
		Rotation_color[0][i] = temp_color[0][(i+1)%3];
		Rotation_color[1][i] = temp_color[1][(i+1)%3];
		Rotation_color[2][i] = temp_color[2][(i+1)%3];
	}
	for(i=0;i<3;i++){
		temp_color[0][i] = Rotation_color[0][i];
		temp_color[1][i] = Rotation_color[1][i];
		temp_color[2][i] = Rotation_color[2][i];
	}

}


static void run_rainbow_effect(struct aw210xx *aw210xx)
{
	int i = 0;
	int Rotation_color[3][9];

	if(effect_state.data[AW210XX_LED_RAINBOW_CTL_MODE] == 1&&aw210xx->cdev.brightness != 0) {
		effect_state.data[AW210XX_LED_RAINBOW_CTL_MODE] = 0;
		aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x00);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_GCR2, 0x0c);
		for(i=0;i<3;i++){
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + 2*i, bainbow_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR03L + 2*i, bainbow_color[i][8]*brightness_ratio/255);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR06L + 2*i, bainbow_color[i][8]*brightness_ratio/255);

			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + i, bainbow_color[i][0]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL03 + i, bainbow_color[i][1]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL06 + i, bainbow_color[i][2]);
		}
		for(i=0;i<8;i++){
			temp_color[0][i] = bainbow_color[0][i];
			temp_color[1][i] = bainbow_color[1][i];
			temp_color[2][i] = bainbow_color[2][i];
		}
	}

	for(i=0;i<8;i++){
		Rotation_color[0][i] = temp_color[0][i];
		Rotation_color[1][i] = temp_color[1][i];
		Rotation_color[2][i] = temp_color[2][i];
	}

	for(i=0;i<3;i++){
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL00+i,Rotation_color[i][0]);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL03+i,Rotation_color[i][1]);
		aw210xx_i2c_write(aw210xx,AW210XX_REG_SL06+i,Rotation_color[i][2]);
	}

	for(i=0;i<8;i++){
		Rotation_color[0][i] = temp_color[0][(i+1)%8];
		Rotation_color[1][i] = temp_color[1][(i+1)%8];
		Rotation_color[2][i] = temp_color[2][(i+1)%8];
	}

	for(i=0;i<8;i++){
		temp_color[0][i] = Rotation_color[0][i];
		temp_color[1][i] = Rotation_color[1][i];
		temp_color[2][i] = Rotation_color[2][i];
	}

}

/*****************************************************
 *
 * Group LED control functions
 *
 *****************************************************/

/* predefined effect definitions */
static const struct aw210xx_effect_info aw210xx_effect_off = {
	.effect_id = AW210XX_GROUP_EFFECT_OFF,
};

static const struct aw210xx_effect_info aw210xx_effect_on = {
	.effect_id = AW210XX_GROUP_EFFECT_ON,
};

static const struct aw210xx_effect_info aw210xx_effect_breath1 = {
	.effect_id = AW210XX_GROUP_EFFECT_BREATH,
	/* T0/T1/T2/T3 = 6/3/8/0 -> 1040/380/2100/0 = 3520ms, slightly over 3.5s */
	.breath_abmt = {0x06, 0x03, 0x08, 0x00},
};

static const struct aw210xx_effect_info aw210xx_effect_blink1 = {
	.effect_id = AW210XX_GROUP_EFFECT_BLINK,
	.breath_abmt = {0x02, 0x00, 0x02, 0x00},
};
/*
 * Group flow effect data, aligned with AW_MULTI_BREATH_DATA_STRUCT.time[5]:
 * {delay, rise, hold, fall, off} in ms.
 * One entry per physical channel (flat index over led-channel-N), same as ON.
 */
static const struct aw210xx_group_flow_data aw210xx_group_flow_data_blink_chase[] = {
	{ {0, 300, 0, 300, 0} },
	{ {300, 300, 0, 300, 0} },
	{ {150, 300, 0, 300, 0} },
};

/* mutual_transmission - prepare: 3s cycle, C zone blinks first, then L/R zones */
static const struct aw210xx_group_flow_data aw210xx_group_flow_data_mutual_transmission_prepare[] = {
	{ {0, 500, 0, 500, 0} },
	{ {1000, 500, 0, 500, 0} },
	{ {1000, 500, 0, 500, 0} },
};

/* mutual_transmission - sender: 4.8s cycle */
static const struct aw210xx_group_flow_data aw210xx_group_flow_data_mutual_transmission_send[] = {
	{ {1600, 400, 0, 400, 2400} },
	{ {0, 400, 0, 400, 0} },
	{ {800, 400, 0, 400, 0} },
};

/* mutual_transmission - receiver: 4.8s cycle */
static const struct aw210xx_group_flow_data aw210xx_group_flow_data_mutual_transmission_recv[] = {
	{ {4000, 400, 0, 400, 0} },
	{ {2400, 400, 0, 400, 0} },
	{ {3200, 400, 0, 400, 0} },
};

static const struct aw210xx_group_flow_data aw210xx_group_flow_data_one_shooting[] = {
	{ {0, 50, 0, 450, 0} },
	{ {0, 0, 0, 0, 0} },
	{ {0, 0, 0, 0, 0} },
};

static const struct aw210xx_group_flow_data aw210xx_group_flow_data_fast_blink[] = {
	{ {0, 200, 0, 200, 0} },
	{ {0, 200, 0, 200, 0} },
	{ {0, 200, 0, 200, 0} },
};

static const struct aw210xx_group_br_frame_data aw210xx_effect_flow_br_data = {
	.frames = &aw210xx_effect_flow_br[0][0],
	.frame_num = ARRAY_SIZE(aw210xx_effect_flow_br),
	.ch_num = 3,
	.frame_ms = AW210XX_GROUP_FLOW_FRAME_MS,
};

static const struct aw210xx_group_br_frame_data aw210xx_effect_sharpshooter_br_data = {
	.frames = &aw210xx_effect_sharpshooter_br[0][0],
	.frame_num = ARRAY_SIZE(aw210xx_effect_sharpshooter_br),
	.ch_num = 3,
	.frame_ms = AW210XX_GROUP_FLOW_FRAME_MS,
};

static const struct aw210xx_effect_info aw210xx_effect_flow = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW,
	.br_frame_data = &aw210xx_effect_flow_br_data,
};

static const struct aw210xx_effect_info aw210xx_effect_sharpshooter = {
	.effect_id = AW210XX_GROUP_EFFECT_SHARPSHOOTER,
	.br_frame_data = &aw210xx_effect_sharpshooter_br_data,
};

static const struct aw210xx_effect_info aw210xx_effect_blink_chase = {
	.effect_id = AW210XX_GROUP_EFFECT_BLINK_CHASE,
	.flow_data = aw210xx_group_flow_data_blink_chase,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_blink_chase),
};

static const struct aw210xx_effect_info aw210xx_effect_music = {
	.effect_id = AW210XX_GROUP_EFFECT_MUSIC,
};

static const struct aw210xx_effect_info aw210xx_effect_flow_mt_prepare = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW_MT_PREPARE,
	.flow_data = aw210xx_group_flow_data_mutual_transmission_prepare,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_mutual_transmission_prepare),
};

static const struct aw210xx_effect_info aw210xx_effect_flow_mt_send = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW_MT_SEND,
	.flow_data = aw210xx_group_flow_data_mutual_transmission_send,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_mutual_transmission_send),
};

static const struct aw210xx_effect_info aw210xx_effect_flow_mt_recv = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW_MT_RECV,
	.flow_data = aw210xx_group_flow_data_mutual_transmission_recv,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_mutual_transmission_recv),
};

static const struct aw210xx_effect_info aw210xx_effect_flow_one_shooting = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW_ONE_SHOOTING,
	.flow_data = aw210xx_group_flow_data_one_shooting,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_one_shooting),
};

static const struct aw210xx_effect_info aw210xx_effect_flow_fast_blink = {
	.effect_id = AW210XX_GROUP_EFFECT_FLOW_FAST_BLINK,
	.flow_data = aw210xx_group_flow_data_fast_blink,
	.flow_data_num = ARRAY_SIZE(aw210xx_group_flow_data_fast_blink),
};

static const struct aw210xx_effect_info *aw210xx_effect_set0[] = {
	&aw210xx_effect_off,
	&aw210xx_effect_on,
	&aw210xx_effect_breath1,
	&aw210xx_effect_blink1,
	&aw210xx_effect_flow,
	&aw210xx_effect_music,
	&aw210xx_effect_flow_mt_prepare,
	&aw210xx_effect_flow_mt_send,
	&aw210xx_effect_flow_mt_recv,
	&aw210xx_effect_blink_chase,
	&aw210xx_effect_sharpshooter,
	&aw210xx_effect_flow_one_shooting,
	&aw210xx_effect_flow_fast_blink,
};

static const struct aw210xx_effect_map aw210xx_effect_maps[] = {
	{
		.num_effects = ARRAY_SIZE(aw210xx_effect_set0),
		.effects = aw210xx_effect_set0,
	},
};

/* group effect helper functions */
static bool aw210xx_group_check_led_enabled(struct aw210xx *aw210xx)
{
	int i;

	if (!aw210xx->group_info_list)
		return false;

	for (i = 0; i < aw210xx->groups_num; i++) {
		if (aw210xx->group_info_list[i].led_enabled)
			return true;
	}

	return false;
}

static void aw210xx_group_effect_off(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	int led_idx, ch_idx;

	AW_LOG("group[%d] effect=OFF\n", group->id);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x0f);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMCFG, 0x00);
	aw210xx_sbmd_set(aw210xx, false);
	aw210xx_rgbmd_set(aw210xx, true);

	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLR, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLG, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLB, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRH, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRL, 0x00);

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		for (ch_idx = 0; ch_idx < group->led_channel_num[led_idx]; ch_idx++) {
			int ch = group->led_channel_index[led_idx][ch_idx];

			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + ch, 0x00);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch, 0x00);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch * 2, 0x00);
		}
	}

	aw210xx_update(aw210xx);
	group->led_enabled = false;
}

/*
 * Unpack group_rgb / group_brightness.
 * Packed R/G/B map to LED0/1/2 in flat channel order (color[0]->LED0, ...).
 */
static void aw210xx_group_unpack_rgb_br(struct aw210xx_group_info *group,
	unsigned char color[3], unsigned char br[3])
{
	unsigned int rgb = group->rgb_value[0] & 0xFFFFFF;
	unsigned int brightness = group->group_brightness[0];

	color[0] = (rgb >> 16) & 0xFF;
	color[1] = (rgb >> 8) & 0xFF;
	color[2] = rgb & 0xFF;
	br[0] = (brightness >> 16) & 0xFF;
	br[1] = (brightness >> 8) & 0xFF;
	br[2] = brightness & 0xFF;
}

static void aw210xx_group_effect_on(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	unsigned char color[3];
	unsigned char br[3];
	unsigned int flat_idx = 0;
	int led_idx, ch_idx;

	aw210xx->br_res = BR_RESOLUTION_8BIT;
	aw210xx_br_res_set(aw210xx);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x40);
	aw210xx_sbmd_set(aw210xx, true);
	aw210xx_rgbmd_set(aw210xx, false);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMCFG, 0x00);

	aw210xx_group_unpack_rgb_br(group, color, br);

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		int ch_num = group->led_channel_num[led_idx];

		if (ch_num > 3)
			ch_num = 3;

		for (ch_idx = 0; ch_idx < ch_num; ch_idx++, flat_idx++) {
			unsigned int comp = flat_idx % 3;
			int ch = group->led_channel_index[led_idx][ch_idx];

			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + ch, color[comp]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch, br[comp]);
		}
	}
}

/*
 * Interpolate brightness for flow rise/fall phase.
 * Uses gamma breath algorithm between start and end over total_ms.
 */
static unsigned char aw210xx_group_effect_flow_breath_br(unsigned int start,
	unsigned int end, unsigned int cur_ms, unsigned int total_ms)
{
	ALGO_DATA_STRUCT algo;
	GetBrightnessFuncPtr get_brightness;

	get_brightness = aw210xx_get_breath_brightness_algo_func(
		BREATH_ALGO_GAMMA_CORRECTION);
	if (!get_brightness || !total_ms)
		return end;

	algo.cur_frame = cur_ms / AW210XX_GROUP_FLOW_FRAME_MS;
	algo.total_frames = total_ms / AW210XX_GROUP_FLOW_FRAME_MS + 1;
	algo.data_start[0] = start;
	algo.data_end[0] = end;

	return get_brightness(&algo, 0);
}

/* Return one full flow cycle length: max(delay+rise+hold+fall+off) over flow_data. */
static unsigned int aw210xx_group_effect_flow_period_ms(
	struct aw210xx_group_info *group)
{
	unsigned int period_ms = 0;
	unsigned int i;

	if (!group->flow_data || !group->flow_data_num)
		return 0;

	for (i = 0; i < group->flow_data_num; i++) {
		const unsigned int *t = group->flow_data[i].time;
		unsigned int cycle_ms = t[AW210XX_GROUP_FLOW_DELAY] +
			t[AW210XX_GROUP_FLOW_RISE] +
			t[AW210XX_GROUP_FLOW_HOLD] +
			t[AW210XX_GROUP_FLOW_FALL] +
			t[AW210XX_GROUP_FLOW_OFF];

		if (cycle_ms > period_ms)
			period_ms = cycle_ms;
	}

	return period_ms;
}

/*
 * Calc one channel brightness for the current flow frame.
 * Maps elapsed time in the period onto delay/rise/hold/fall/off.
 */
static unsigned char aw210xx_group_effect_flow_calc_br(unsigned int frame,
	unsigned int br_max, const unsigned int flow_time[AW210XX_GROUP_FLOW_TIME_NUM],
	unsigned int period_ms)
{
	unsigned int elapsed_ms, active_ms;
	unsigned int delay_ms, rise_ms, hold_ms, fall_ms, off_ms;

	if (!period_ms || !br_max)
		return 0;

	delay_ms = flow_time[AW210XX_GROUP_FLOW_DELAY];
	rise_ms = flow_time[AW210XX_GROUP_FLOW_RISE];
	hold_ms = flow_time[AW210XX_GROUP_FLOW_HOLD];
	fall_ms = flow_time[AW210XX_GROUP_FLOW_FALL];
	off_ms = flow_time[AW210XX_GROUP_FLOW_OFF];

	elapsed_ms = (frame * AW210XX_GROUP_FLOW_FRAME_MS) % period_ms;

	if (elapsed_ms < delay_ms)
		return 0;

	active_ms = elapsed_ms - delay_ms;

	if (active_ms < rise_ms)
		return aw210xx_group_effect_flow_breath_br(0, br_max, active_ms,
			rise_ms);

	active_ms -= rise_ms;
	if (active_ms < hold_ms)
		return br_max;

	active_ms -= hold_ms;
	if (active_ms < fall_ms)
		return aw210xx_group_effect_flow_breath_br(br_max, 0, active_ms,
			fall_ms);

	active_ms -= fall_ms;
	if (active_ms < off_ms)
		return 0;

	return 0;
}

static void aw210xx_group_effect_br_table_write_frame(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group,
	const struct aw210xx_group_br_frame_data *br_data)
{
	unsigned int frame =
		aw210xx->group_effect_flow_frame % br_data->frame_num;
	unsigned char color[3];
	unsigned char br[3];
	unsigned int flat_idx = 0;
	int led_idx, ch_idx;

	aw210xx_group_unpack_rgb_br(group, color, br);

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		int ch_num = group->led_channel_num[led_idx];

		if (ch_num > 3)
			ch_num = 3;

		for (ch_idx = 0; ch_idx < ch_num; ch_idx++, flat_idx++) {
			unsigned int comp = flat_idx % 3;
			unsigned int idx = flat_idx;
			int ch = group->led_channel_index[led_idx][ch_idx];
			unsigned char table_br, out_br;

			if (idx >= br_data->ch_num)
				idx = br_data->ch_num - 1;

			table_br = br_data->frames[frame * br_data->ch_num + idx];
			out_br = (unsigned char)((table_br * br[comp]) / 255);

			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + ch, color[comp]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch, out_br);
		}
	}

	aw210xx_update(aw210xx);
}

static void aw210xx_group_effect_flow_timing_write_frame(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group)
{
	unsigned int period_ms = aw210xx_group_effect_flow_period_ms(group);
	unsigned char color[3];
	unsigned char br[3];
	unsigned int flat_idx = 0;
	int led_idx, ch_idx;

	if (!group->flow_data || !group->flow_data_num)
		return;

	aw210xx_group_unpack_rgb_br(group, color, br);

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		int ch_num = group->led_channel_num[led_idx];

		if (ch_num > 3)
			ch_num = 3;

		for (ch_idx = 0; ch_idx < ch_num; ch_idx++, flat_idx++) {
			const struct aw210xx_group_flow_data *flow_led_data;
			unsigned int comp = flat_idx % 3;
			unsigned int idx = flat_idx;
			int ch = group->led_channel_index[led_idx][ch_idx];
			unsigned char flow_br;

			if (idx >= group->flow_data_num)
				idx = group->flow_data_num - 1;

			flow_led_data = &group->flow_data[idx];
			flow_br = aw210xx_group_effect_flow_calc_br(
				aw210xx->group_effect_flow_frame, br[comp],
				flow_led_data->time, period_ms);

			aw210xx_i2c_write(aw210xx, AW210XX_REG_SL00 + ch, color[comp]);
			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch, flow_br);
		}
	}

	aw210xx_update(aw210xx);
}

static bool aw210xx_group_br_frame_valid(
	const struct aw210xx_group_br_frame_data *br)
{
	return br && br->frames && br->frame_num && br->ch_num;
}

static void aw210xx_group_effect_flow_write_frame(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group =
		&aw210xx->group_info_list[aw210xx->group_id];
	const struct aw210xx_group_br_frame_data *br_data = group->br_frame_data;

	if (aw210xx_group_br_frame_valid(br_data))
		aw210xx_group_effect_br_table_write_frame(aw210xx, group, br_data);
	else
		aw210xx_group_effect_flow_timing_write_frame(aw210xx, group);
}

static bool aw210xx_group_is_flow_effect(unsigned int effect_id)
{
	switch (effect_id) {
	case AW210XX_GROUP_EFFECT_FLOW:
	case AW210XX_GROUP_EFFECT_FLOW_MT_PREPARE:
	case AW210XX_GROUP_EFFECT_FLOW_MT_SEND:
	case AW210XX_GROUP_EFFECT_FLOW_MT_RECV:
	case AW210XX_GROUP_EFFECT_BLINK_CHASE:
	case AW210XX_GROUP_EFFECT_SHARPSHOOTER:
	case AW210XX_GROUP_EFFECT_FLOW_ONE_SHOOTING:
	case AW210XX_GROUP_EFFECT_FLOW_FAST_BLINK:
		return true;
	default:
		return false;
	}
}

/*
 * Idempotent wakeup_source helpers for software frame (flow) effects.
 * stay_awake/relax must be paired via effect_wakeup_source_active to avoid imbalance.
 */
static void aw210xx_effect_wakeup_source_stay_awake(struct aw210xx *aw210xx)
{
	if (!aw210xx || !aw210xx->effect_wakeup_source)
		return;
	if (aw210xx->effect_wakeup_source_active)
		return;

	__pm_stay_awake(aw210xx->effect_wakeup_source);
	aw210xx->effect_wakeup_source_active = true;
	AW_LOG("effect_wakeup_source stay_awake\n");
}

static void aw210xx_effect_wakeup_source_relax(struct aw210xx *aw210xx)
{
	if (!aw210xx || !aw210xx->effect_wakeup_source)
		return;
	if (!aw210xx->effect_wakeup_source_active)
		return;

	__pm_relax(aw210xx->effect_wakeup_source);
	aw210xx->effect_wakeup_source_active = false;
	AW_LOG("effect_wakeup_source relax\n");
}

static void aw210xx_effect_wakeup_source_init(struct aw210xx *aw210xx)
{
	aw210xx->effect_wakeup_source_active = false;
	aw210xx->effect_wakeup_source =
		wakeup_source_register(aw210xx->dev, "aw210xx_effect_wakeup_source");
	if (!aw210xx->effect_wakeup_source)
		AW_ERR("failed to register effect_wakeup_source\n");
}

static void aw210xx_effect_wakeup_source_deinit(struct aw210xx *aw210xx)
{
	if (!aw210xx)
		return;

	aw210xx_effect_wakeup_source_relax(aw210xx);
	if (!aw210xx->effect_wakeup_source)
		return;

	wakeup_source_unregister(aw210xx->effect_wakeup_source);
	aw210xx->effect_wakeup_source = NULL;
}

static void aw210xx_group_effect_flow_work_func(struct work_struct *work)
{
	struct aw210xx *aw210xx = container_of(to_delayed_work(work),
		struct aw210xx, group_effect_flow_work);
	struct aw210xx_group_info *group;
	unsigned int interval_ms = AW210XX_GROUP_FLOW_FRAME_MS;

	if (!aw210xx->group_info_list || aw210xx->group_id >= aw210xx->groups_num) {
		aw210xx_effect_wakeup_source_relax(aw210xx);
		return;
	}

	/*
	 * Abort path must relax wakeup_source and must NOT reschedule, otherwise
	 * suspend can be blocked forever after effect stop / power-off.
	 */
	if (!aw210xx->hw_enabled) {
		AW_ERR("flow work abort: hw_enabled=0, relax\n");
		aw210xx_effect_wakeup_source_relax(aw210xx);
		return;
	}

	/* R2/S3: quiesce may race; do not I2C or rearm while bus blocked. */
	if (aw210xx_sys_bus_blocked(aw210xx)) {
		AW_LOG("flow work abort: system suspending/suspended, relax\n");
		aw210xx_effect_wakeup_source_relax(aw210xx);
		return;
	}

	group = &aw210xx->group_info_list[aw210xx->group_id];
	if (!group->led_enabled ||
	    !aw210xx_group_is_flow_effect(group->effect_id)) {
		AW_ERR("flow work abort: led_enabled=%d effect=%u\n",
			group->led_enabled, group->effect_id);
		aw210xx_effect_wakeup_source_relax(aw210xx);
		return;
	}

	aw210xx_effect_wakeup_source_stay_awake(aw210xx);

	if (aw210xx_group_br_frame_valid(group->br_frame_data) &&
	    group->br_frame_data->frame_ms)
		interval_ms = group->br_frame_data->frame_ms;

	aw210xx_group_effect_flow_write_frame(aw210xx);
	aw210xx->group_effect_flow_frame++;
	if (aw210xx_sys_bus_blocked(aw210xx)) {
		aw210xx_effect_wakeup_source_relax(aw210xx);
		return;
	}
	schedule_delayed_work(&aw210xx->group_effect_flow_work,
		msecs_to_jiffies(interval_ms));
}

static void aw210xx_group_stop_effect_flow(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group;

	cancel_delayed_work_sync(&aw210xx->group_effect_flow_work);
	aw210xx->group_effect_flow_frame = 0;
	if (aw210xx->group_info_list && aw210xx->group_id < aw210xx->groups_num) {
		group = &aw210xx->group_info_list[aw210xx->group_id];
		group->br_frame_data = NULL;
	}
	aw210xx_effect_wakeup_source_relax(aw210xx);
}

static void aw210xx_group_effect_flow(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	struct aw210xx_group_info *group =
		&aw210xx->group_info_list[aw210xx->group_id];

	if (!effect ||
	    (!aw210xx_group_br_frame_valid(effect->br_frame_data) &&
	     !(effect->flow_data && effect->flow_data_num))) {
		AW_ERR("group[%d] flow start rejected: empty payload id=%u\n",
			group->id, effect ? effect->effect_id : 0);
		return;
	}

	/* stop relaxes; stay_awake again only after start succeeds */
	aw210xx_group_stop_effect_flow(aw210xx);

	if (aw210xx_group_br_frame_valid(effect->br_frame_data)) {
		group->br_frame_data = effect->br_frame_data;
		group->flow_data = NULL;
		group->flow_data_num = 0;

		AW_LOG("group[%d] br-table start: frames=%u ch=%u period=%u ms rgb=0x%06x\n",
			group->id, group->br_frame_data->frame_num,
			group->br_frame_data->ch_num,
			group->br_frame_data->frame_num *
				(group->br_frame_data->frame_ms ?
				 group->br_frame_data->frame_ms :
				 AW210XX_GROUP_FLOW_FRAME_MS),
			group->rgb_value[0] & 0xFFFFFF);
	} else {
		group->flow_data = effect->flow_data;
		group->flow_data_num = effect->flow_data_num;
		group->br_frame_data = NULL;
		AW_LOG("group[%d] flow start: data_num=%u period=%u ms\n",
			group->id, group->flow_data_num,
			aw210xx_group_effect_flow_period_ms(group));
	}

	aw210xx->br_res = BR_RESOLUTION_8BIT;
	aw210xx_br_res_set(aw210xx);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x40);
	aw210xx_sbmd_set(aw210xx, true);
	aw210xx_rgbmd_set(aw210xx, false);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMCFG, 0x00);

	aw210xx->group_effect_flow_frame = 0;
	group->led_enabled = true;
	schedule_delayed_work(&aw210xx->group_effect_flow_work, 0);
}

static unsigned char aw210xx_group_calc_br_max(struct aw210xx_group_info *group)
{
	unsigned char br_max = 0;
	int led_idx, j;

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		unsigned int brightness = group->group_brightness[led_idx];
		unsigned char vals[3] = {
			(brightness >> 16) & 0xFF,
			(brightness >> 8) & 0xFF,
			brightness & 0xFF
		};

		for (j = 0; j < 3; j++) {
			if (vals[j] > br_max)
				br_max = vals[j];
		}
	}
	return br_max;
}

static void aw210xx_group_setup_color(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	unsigned int rgb = group->rgb_value[0];

	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLR, (rgb >> 16) & 0xFF);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLG, (rgb >> 8) & 0xFF);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GSLB, rgb & 0xFF);
}

static void aw210xx_group_abmgo_kick(struct aw210xx *aw210xx)
{
	if (aw210xx_sys_bus_blocked(aw210xx))
		return;
	msleep(AW_START_TO_BREATH);
	if (aw210xx_sys_bus_blocked(aw210xx))
		return;
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMGO, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMGO, 0x01);
}

/*
 * ABMT T0~T3 duration table (ms), matching datasheet PATT0/PATT1.
 * Whole T0~T3 period is brightness-dependent; software remaps gears for GBRH.
 */
static const unsigned int aw210xx_abmt_time_ms[16] = {
	0, 130, 260, 380, 510, 770, 1040, 1600,
	2100, 2600, 3100, 4200, 5200, 6200, 7300, 8300
};

/* Breath window: keep T0/T2 effect first, then stretch T1/T2/T3 to this period. */
#define AW210XX_GROUP_BREATH_PERIOD_MS	3500

/* Datasheet time at 0xFF, scaled by GBRH for period estimate / T0 T2 match. */
static inline unsigned int aw210xx_abmt_ramp_actual_ms(unsigned char code,
	unsigned char br)
{
	unsigned int ms = aw210xx_abmt_time_ms[code & 0x0f];

	if (!br)
		return 0;
	if (br >= 0xff)
		return ms;
	return ms * br / 0xff;
}

static inline unsigned int aw210xx_abmt_cycle_ms(unsigned char t0,
	unsigned char t1, unsigned char t2, unsigned char t3, unsigned char br)
{
	return aw210xx_abmt_ramp_actual_ms(t0, br) +
		aw210xx_abmt_time_ms[t1 & 0x0f] +
		aw210xx_abmt_ramp_actual_ms(t2, br) +
		aw210xx_abmt_time_ms[t3 & 0x0f];
}

/* Nearest gear whose scaled time matches target_ms at this brightness. */
static unsigned char aw210xx_abmt_pick_ramp_actual(unsigned int target_ms,
	unsigned char br)
{
	unsigned char best = 0;
	unsigned int best_diff = ~0U;
	int i;

	if (!br || !target_ms)
		return 0;

	for (i = 0; i < 16; i++) {
		unsigned int actual = aw210xx_abmt_ramp_actual_ms(i, br);
		unsigned int diff = (actual > target_ms) ?
			(actual - target_ms) : (target_ms - actual);

		if (diff < best_diff) {
			best_diff = diff;
			best = i;
		}
	}
	return best;
}

/* Smallest datasheet gear whose time >= target_ms; last-step period pad. */
static unsigned char aw210xx_abmt_pick_ceil_ms(unsigned int target_ms)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (aw210xx_abmt_time_ms[i] >= target_ms)
			return i;
	}
	return 0x0f;
}

/*
 * After T0/T2 are matched, stretch T1 then T2 then T3 so one cycle is
 * at least AW210XX_GROUP_BREATH_PERIOD_MS. T0 is left unchanged.
 */
static void aw210xx_abmt_stretch_period(unsigned char t0, unsigned char *t1,
	unsigned char *t2, unsigned char *t3, unsigned char br)
{
	unsigned int actual = aw210xx_abmt_cycle_ms(t0, *t1, *t2, *t3, br);
	unsigned char next;

	if (actual >= AW210XX_GROUP_BREATH_PERIOD_MS)
		return;

	next = aw210xx_abmt_pick_ramp_actual(
		aw210xx_abmt_time_ms[*t1] +
		(AW210XX_GROUP_BREATH_PERIOD_MS - actual), 0xff);
	if (next > *t1)
		*t1 = next;

	actual = aw210xx_abmt_cycle_ms(t0, *t1, *t2, *t3, br);
	if (actual >= AW210XX_GROUP_BREATH_PERIOD_MS)
		return;

	next = aw210xx_abmt_pick_ramp_actual(
		aw210xx_abmt_ramp_actual_ms(*t2, br) +
		(AW210XX_GROUP_BREATH_PERIOD_MS - actual), br);
	if (next > *t2)
		*t2 = next;

	actual = aw210xx_abmt_cycle_ms(t0, *t1, *t2, *t3, br);
	if (actual >= AW210XX_GROUP_BREATH_PERIOD_MS)
		return;

	next = aw210xx_abmt_pick_ceil_ms(
		aw210xx_abmt_time_ms[*t3] +
		(AW210XX_GROUP_BREATH_PERIOD_MS - actual));
	if (next > *t3)
		*t3 = next;
}

/*
 * Remap design T0~T3 for current brightness.
 * Always match T0/T2 effect first. keep_period then stretches T1/T2/T3.
 */
static void aw210xx_abmt_calc(const unsigned int breath_abmt[4],
	unsigned char brightness, unsigned int out_abmt[4], bool keep_period)
{
	unsigned char t0 = breath_abmt[0] & 0x0f;
	unsigned char t1 = breath_abmt[1] & 0x0f;
	unsigned char t2 = breath_abmt[2] & 0x0f;
	unsigned char t3 = breath_abmt[3] & 0x0f;

	t0 = aw210xx_abmt_pick_ramp_actual(aw210xx_abmt_time_ms[t0], brightness);
	t2 = aw210xx_abmt_pick_ramp_actual(aw210xx_abmt_time_ms[t2], brightness);
	if (keep_period && brightness)
		aw210xx_abmt_stretch_period(t0, &t1, &t2, &t3, brightness);

	out_abmt[0] = t0;
	out_abmt[1] = t1;
	out_abmt[2] = t2;
	out_abmt[3] = t3;
}

static void aw210xx_group_write_abmt(struct aw210xx *aw210xx,
	const unsigned int breath_abmt[4], unsigned char br_max)
{
	unsigned char t0 = breath_abmt[0] & 0x0f;
	unsigned char t1 = breath_abmt[1] & 0x0f;
	unsigned char t2 = breath_abmt[2] & 0x0f;
	unsigned char t3 = breath_abmt[3] & 0x0f;

	/* T0~T3 gears in ABMT0/1; period is remapped for current GBRH. */
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMT0, (t0 << 4) | t1);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMT1, (t2 << 4) | t3);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMT2, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMT3, 0x00);

	AW_LOG("abmt write: br_max=%u T0/T1/T2/T3=%u/%u/%u/%u actual=%u ABMT0/1=0x%02x/0x%02x\n",
		br_max, t0, t1, t2, t3,
		aw210xx_abmt_cycle_ms(t0, t1, t2, t3, br_max),
		(t0 << 4) | t1, (t2 << 4) | t3);
}

static void aw210xx_group_effect_breath(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	unsigned char br_max = aw210xx_group_calc_br_max(group);
	unsigned int abmt[4];

	aw210xx->br_res = BR_RESOLUTION_8BIT;
	aw210xx_br_res_set(aw210xx);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x0f);
	aw210xx_sbmd_set(aw210xx, false);
	aw210xx_rgbmd_set(aw210xx, true);
	aw210xx_group_setup_color(aw210xx);

	aw210xx_abmt_calc(effect->breath_abmt, br_max, abmt, true);
	aw210xx_group_write_abmt(aw210xx, abmt, br_max);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRH, br_max);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRL, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMCFG, 0x03);

	aw210xx_group_abmgo_kick(aw210xx);
}

static void aw210xx_group_effect_blink(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	unsigned char br_max = aw210xx_group_calc_br_max(group);
	unsigned int abmt[4];

	aw210xx->br_res = BR_RESOLUTION_8BIT;
	aw210xx_br_res_set(aw210xx);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GCFG, 0x0f);
	aw210xx_sbmd_set(aw210xx, false);
	aw210xx_rgbmd_set(aw210xx, true);
	aw210xx_group_setup_color(aw210xx);

	/* Blink remaps T0/T2 only; do not stretch to breath period. */
	aw210xx_abmt_calc(effect->breath_abmt, br_max, abmt, false);
	aw210xx_group_write_abmt(aw210xx, abmt, br_max);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRH, br_max);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_GBRL, 0x00);
	aw210xx_i2c_write(aw210xx, AW210XX_REG_ABMCFG, 0x03);

	aw210xx_group_abmgo_kick(aw210xx);
}

static void aw210xx_group_light_enable(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group, bool flag)
{
	mutex_lock(&aw210xx->lock);
	if (flag) {
		if (aw210xx_abnormal_check_stopped_in_work(aw210xx)) {
			AW_LOG("skip hw enable from stopped abnormal check work\n");
			mutex_unlock(&aw210xx->lock);
			return;
		}
		aw210xx_hw_enable(aw210xx, true);
	} else {
		/* OFF effect: stop abnormal check when no group is lit */
		group->led_enabled = false;
		if (!aw210xx_group_check_led_enabled(aw210xx))
			aw210xx_abnormal_check_stop(aw210xx);
		aw210xx_hw_enable(aw210xx, false);
	}
	mutex_unlock(&aw210xx->lock);
}

typedef void (*aw210xx_group_effect_handler)(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect);

static void aw210xx_group_effect_off_handler(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	aw210xx_group_effect_off(aw210xx);
}

static void aw210xx_group_effect_on_handler(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	(void)effect;
	aw210xx_group_effect_on(aw210xx);
}

static void aw210xx_music_set_all_leds_brightness(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group, unsigned int brightness)
{
	int led_idx, ch_idx;

	if (brightness > AW210XX_MUSIC_BR_MAX)
		brightness = AW210XX_MUSIC_BR_MAX;

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		int ch_num = group->led_channel_num[led_idx];

		if (ch_num > 3)
			ch_num = 3;
		for (ch_idx = 0; ch_idx < ch_num; ch_idx++) {
			int ch = group->led_channel_index[led_idx][ch_idx];

			aw210xx_i2c_write(aw210xx, AW210XX_REG_BR00L + ch,
					brightness);
		}
	}
}

/* Clear Automatic Gain brightness (min/max) and soft-step last brightness. */
static void aw210xx_music_reset_brightness_tracking(struct aw210xx *aw210xx)
{
	aw210xx->music_min_brightness = AW210XX_MUSIC_BR_MAX;
	aw210xx->music_max_brightness = 0;
	aw210xx->music_brightness_last = 0;
}

/* Music: only refresh BR; color already set by group_rgb via first ON. */
static void aw210xx_music_effect_update(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group)
{
	unsigned int input_brightness;
	unsigned int brightness;
	unsigned int brightness_last = aw210xx->music_brightness_last;

	if (!group)
		return;

	/* Brightness amplitude from B byte (same packing as aw22xxx). */
	input_brightness = group->group_brightness[0] & 0xFF;

	if (input_brightness < aw210xx->music_min_brightness)
		aw210xx->music_min_brightness = input_brightness;
	if (input_brightness > aw210xx->music_max_brightness)
		aw210xx->music_max_brightness = input_brightness;

	if (aw210xx->music_max_brightness == aw210xx->music_min_brightness)
		brightness = input_brightness;
	else
		brightness = ((input_brightness - aw210xx->music_min_brightness)
			* AW210XX_MUSIC_BR_MAX) /
			(aw210xx->music_max_brightness -
			 aw210xx->music_min_brightness);

	if (brightness > AW210XX_MUSIC_BR_MAX)
		brightness = AW210XX_MUSIC_BR_MAX;

	/* Soft step: visible intermediate levels (align aw22xxx). */
	if (brightness != brightness_last) {
		int last = (int)brightness_last;
		int diff = (int)brightness - last;
		int step1 = clamp_t(int, last + diff / 3, 0, AW210XX_MUSIC_BR_MAX);
		int step2 = clamp_t(int, last + diff * 2 / 3, 0, AW210XX_MUSIC_BR_MAX);

		aw210xx_music_set_all_leds_brightness(aw210xx, group, step1);
		aw210xx_update(aw210xx);
		usleep_range(10000, 11000);
		aw210xx_music_set_all_leds_brightness(aw210xx, group, step2);
		aw210xx_update(aw210xx);
		usleep_range(10000, 11000);
	}

	aw210xx_music_set_all_leds_brightness(aw210xx, group, brightness);
	aw210xx_update(aw210xx);
	aw210xx->music_brightness_last = brightness;
}

static void aw210xx_music_work_routine(struct work_struct *work)
{
	struct aw210xx *aw210xx = container_of(work, struct aw210xx, music_work);
	struct aw210xx_group_info *group;

	if (aw210xx_sys_bus_blocked(aw210xx))
		return;

	mutex_lock(&aw210xx->lock);
	if (!aw210xx->hw_enabled || !aw210xx->group_info_list ||
	    aw210xx->group_id >= aw210xx->groups_num) {
		mutex_unlock(&aw210xx->lock);
		return;
	}
	group = &aw210xx->group_info_list[aw210xx->group_id];
	if (group->effect_id != AW210XX_GROUP_EFFECT_MUSIC ||
	    !group->led_enabled) {
		mutex_unlock(&aw210xx->lock);
		return;
	}
	mutex_unlock(&aw210xx->lock);

	/* Soft-step usleep runs unlocked; stop uses cancel_work_sync. */
	if (aw210xx_sys_bus_blocked(aw210xx))
		return;
	aw210xx_music_effect_update(aw210xx, group);
}

static void aw210xx_music_stop(struct aw210xx *aw210xx)
{
	cancel_work_sync(&aw210xx->music_work);
	aw210xx_music_reset_brightness_tracking(aw210xx);
}

/*
 * Music first enter (full apply): ON fixes color; BR soft-step runs in work
 * after led_enabled is set (see apply_effect). Later frames: group_cfg fast
 * path → music_work.
 */
static void aw210xx_group_effect_music(struct aw210xx *aw210xx,
	const struct aw210xx_effect_info *effect)
{
	(void)effect;
	aw210xx_group_effect_on(aw210xx);
	aw210xx_music_reset_brightness_tracking(aw210xx);
}

static aw210xx_group_effect_handler aw210xx_group_effect_handlers[] = {
	[AW210XX_GROUP_EFFECT_OFF] = aw210xx_group_effect_off_handler,
	[AW210XX_GROUP_EFFECT_ON] = aw210xx_group_effect_on_handler,
	[AW210XX_GROUP_EFFECT_BREATH] = aw210xx_group_effect_breath,
	[AW210XX_GROUP_EFFECT_BLINK] = aw210xx_group_effect_blink,
	[AW210XX_GROUP_EFFECT_FLOW] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_MUSIC] = aw210xx_group_effect_music,
	[AW210XX_GROUP_EFFECT_FLOW_MT_PREPARE] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_FLOW_MT_SEND] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_FLOW_MT_RECV] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_BLINK_CHASE] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_SHARPSHOOTER] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_FLOW_ONE_SHOOTING] = aw210xx_group_effect_flow,
	[AW210XX_GROUP_EFFECT_FLOW_FAST_BLINK] = aw210xx_group_effect_flow,
};

/* Validate effect before prepare_hw / stop_flow / dispatch. */
static bool aw210xx_group_effect_is_valid(struct aw210xx_group_info *group,
	const struct aw210xx_effect_info *effect)
{
	unsigned int effect_id;

	(void)group;

	if (!effect)
		return false;

	effect_id = effect->effect_id;
	if (effect_id >= AW210XX_GROUP_EFFECT_MAX ||
	    !aw210xx_group_effect_handlers[effect_id]) {
		AW_ERR("unsupported effect_id=%d\n", effect_id);
		return false;
	}

	if (aw210xx_group_is_flow_effect(effect_id) &&
	    !aw210xx_group_br_frame_valid(effect->br_frame_data) &&
	    !(effect->flow_data && effect->flow_data_num)) {
		AW_ERR("flow effect_id=%d has no br_frame/flow_data\n",
			effect_id);
		return false;
	}

	return true;
}

static int aw210xx_group_dispatch_effect(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group,
	const struct aw210xx_effect_info *effect)
{
	unsigned int effect_id;

	if (!aw210xx_group_effect_is_valid(group, effect))
		return -EINVAL;

	effect_id = effect->effect_id;
	/* Set before handler: flow schedules work(0) that checks led_enabled. */
	group->led_enabled = true;
	aw210xx_group_effect_handlers[effect_id](aw210xx, effect);
	aw210xx_update(aw210xx);
	AW_LOG("aw210xx_group_apply_effect complete\n");
	return 1;
}

static const struct aw210xx_effect_info *
aw210xx_group_find_effect(struct aw210xx_group_info *group)
{
	const struct aw210xx_effect_map *map = group->effect_map;
	int i;

	if (!map) {
		AW_ERR("group[%d] effect_map is NULL\n", group->id);
		return NULL;
	}

	for (i = 0; i < map->num_effects; i++) {
		if (map->effects[i]->effect_id == group->effect_id)
			return map->effects[i];
	}

	AW_ERR("incorrect effect_id=%d\n", group->effect_id);
	return NULL;
}

/*
 * Prepare chip power before applying effect.
 * Return false if caller should skip effect apply.
 */
static bool aw210xx_group_prepare_hw(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group,
	const struct aw210xx_effect_info *effect,
	bool hw_on)
{
	/*
	 * led_enabled: group light on/off
	 * hw_enabled: chip power on/off
	 * Duplicate OFF after power-down must skip I2C.
	 */
	if (effect->effect_id == AW210XX_GROUP_EFFECT_OFF && !hw_on) {
		AW_LOG("group[%d] hw already off, skip OFF apply\n", group->id);
		aw210xx_group_stop_effect_flow(aw210xx);
		aw210xx_music_stop(aw210xx);
		group->led_enabled = false;
		if (!aw210xx_group_check_led_enabled(aw210xx)) {
			aw210xx_abnormal_check_stop(aw210xx);
			aw210xx->esd_expect_rgb = 0;
		}
		return false;
	}

	if (effect->effect_id == AW210XX_GROUP_EFFECT_OFF || hw_on)
		return true;

	aw210xx_group_light_enable(aw210xx, group, true);
	if (!aw210xx->hw_enabled) {
		AW_ERR("group[%d] hw enable failed, skip effect\n", group->id);
		return false;
	}
	return true;
}

/*
 * OFF order (avoid ESD false fail while clearing color / powering down):
 * 1) mark group off + stop check
 * 2) clear esd_expect_rgb
 * 3) clear color regs
 * 4) power down
 */
static void aw210xx_group_light_off(struct aw210xx *aw210xx,
	struct aw210xx_group_info *group)
{
	group->led_enabled = false;
	if (!aw210xx_group_check_led_enabled(aw210xx)) {
		aw210xx_abnormal_check_stop(aw210xx);
		aw210xx->esd_expect_rgb = 0;
	}
	aw210xx_group_effect_off(aw210xx);
	aw210xx_group_light_enable(aw210xx, group, false);
}

static void aw210xx_group_apply_effect(struct aw210xx *aw210xx)
{
	struct aw210xx_group_info *group = &aw210xx->group_info_list[aw210xx->group_id];
	const struct aw210xx_effect_info *effect;
	bool hw_on = aw210xx->hw_enabled;
	int ret;

	if (aw210xx_abnormal_check_stopped_in_work(aw210xx)) {
		AW_LOG("skip apply effect from stopped abnormal check work\n");
		return;
	}

	AW_LOG("group[%d] effect=%d led_enabled=%d hw_enabled=%d\n",
		group->id, group->effect_id, group->led_enabled, hw_on);

	effect = aw210xx_group_find_effect(group);
	if (!aw210xx_group_effect_is_valid(group, effect))
		return;

	if (effect->effect_id != AW210XX_GROUP_EFFECT_MUSIC)
		aw210xx_music_stop(aw210xx);

	if (!aw210xx_group_prepare_hw(aw210xx, group, effect, hw_on))
		return;

	if (aw210xx_abnormal_check_stopped_in_work(aw210xx)) {
		AW_LOG("skip dispatch effect from stopped abnormal check work\n");
		return;
	}

	if (!aw210xx_group_is_flow_effect(effect->effect_id))
		aw210xx_group_stop_effect_flow(aw210xx);

	if (effect->effect_id == AW210XX_GROUP_EFFECT_OFF) {
		aw210xx_group_light_off(aw210xx, group);
		return;
	}

	ret = aw210xx_group_dispatch_effect(aw210xx, group, effect);
	if (ret > 0) {
		/*
		 * Freeze ESD expect at cfg apply time (color just written to HW).
		 * Do not use live group_rgb store — it may change before next cfg.
		 * 0 means invalid / no expect (skip ESD color check).
		 */
		aw210xx->esd_expect_rgb = group->rgb_value[0] & 0xFFFFFF;
		AW_LOG("ESD expect latch group[%d] rgb=0x%06x\n",
			group->id, aw210xx->esd_expect_rgb);
		aw210xx_abnormal_check_kick(aw210xx);
		if (effect->effect_id == AW210XX_GROUP_EFFECT_MUSIC) {
			/* led_enabled already true; first BR frame via work (no sysfs sleep). */
			schedule_work(&aw210xx->music_work);
		}
	}
}

static ssize_t group_rgb_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	unsigned int databuf[AW210XX_GROUP_LED_NUM_MAX + 1];
	int param_count = 0, i;
	char *buf_copy, *ptr, *token;
	struct aw210xx_group_info *group;

	buf_copy = kstrdup(buf, GFP_KERNEL);
	if (!buf_copy)
		return -ENOMEM;

	ptr = buf_copy;
	while ((token = strsep(&ptr, " ")) != NULL &&
	       param_count < AW210XX_GROUP_LED_NUM_MAX + 1) {
		if (strlen(token) == 0)
			continue;
		if (kstrtouint(token, 16, &databuf[param_count]) != 0) {
			AW_ERR("invalid parameter: %s\n", token);
			kfree(buf_copy);
			return -EINVAL;
		}
		param_count++;
	}
	kfree(buf_copy);

	if (param_count < 2) {
		AW_ERR("invalid param, usage: <group_id> <rgb> [rgb2] ...\n");
		return -EINVAL;
	}

	if (databuf[0] >= aw210xx->groups_num) {
		AW_ERR("invalid group_id=%d\n", databuf[0]);
		return -EINVAL;
	}

	group = &aw210xx->group_info_list[databuf[0]];

	if (param_count == 2) {
		for (i = 0; i < group->logical_led_num; i++)
			group->rgb_value[i] = databuf[1] & 0xFFFFFF;
		AW_LOG("group[%d] all leds rgb=0x%06x\n", databuf[0], databuf[1] & 0xFFFFFF);
	} else if (param_count == (int)group->logical_led_num + 1) {
		for (i = 0; i < group->logical_led_num; i++) {
			group->rgb_value[i] = databuf[i + 1] & 0xFFFFFF;
			AW_LOG("group[%d] led[%d] rgb=0x%06x\n", databuf[0], i, databuf[i + 1] & 0xFFFFFF);
		}
	} else {
		AW_ERR("invalid param count=%d, expect 2 or %d\n",
			param_count, group->logical_led_num + 1);
		return -EINVAL;
	}

	return count;
}

static ssize_t group_rgb_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i, j;

	for (i = 0; i < aw210xx->groups_num; i++) {
		struct aw210xx_group_info *g = &aw210xx->group_info_list[i];

		for (j = 0; j < g->logical_led_num; j++) {
			len += snprintf(buf + len, PAGE_SIZE - len,
				"group[%d] \"%s\" led[%d] rgb=0x%06x\n",
				g->id, g->name, j, g->rgb_value[j]);
		}
	}
	return len;
}

static ssize_t group_effect_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	unsigned int databuf[2] = { 0 };

	if (sscanf(buf, "%d %d", &databuf[0], &databuf[1]) != 2) {
		AW_ERR("invalid param, usage: <group_id> <effect_id>\n");
		return -EINVAL;
	}

	if (databuf[0] >= aw210xx->groups_num) {
		AW_ERR("invalid group_id=%d\n", databuf[0]);
		return -EINVAL;
	}

	if (databuf[1] >= AW210XX_GROUP_EFFECT_MAX) {
		AW_ERR("invalid effect_id=%d\n", databuf[1]);
		return -EINVAL;
	}

	if (aw210xx->group_info_list[databuf[0]].effect_id != databuf[1]) {
		/* Force next cfg to full apply; leave music tracking clean. */
		if (aw210xx->group_info_list[databuf[0]].effect_id ==
		    AW210XX_GROUP_EFFECT_MUSIC)
			aw210xx_music_stop(aw210xx);
		aw210xx->group_info_list[databuf[0]].led_enabled = false;
		aw210xx->group_info_list[databuf[0]].effect_id = databuf[1];
	}
	AW_LOG("group[%d] effect=%d\n", databuf[0], databuf[1]);

	return count;
}

static ssize_t group_effect_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i;

	for (i = 0; i < aw210xx->groups_num; i++) {
		len += snprintf(buf + len, PAGE_SIZE - len,
			"group[%d] effect=%d\n",
			aw210xx->group_info_list[i].id,
			aw210xx->group_info_list[i].effect_id);
	}
	return len;
}

static ssize_t group_brightness_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	unsigned int databuf[AW210XX_GROUP_LED_NUM_MAX + 1];
	int param_count = 0, i;
	char *buf_copy, *ptr, *token;
	struct aw210xx_group_info *group;

	buf_copy = kstrdup(buf, GFP_KERNEL);
	if (!buf_copy)
		return -ENOMEM;

	ptr = buf_copy;
	while ((token = strsep(&ptr, " ")) != NULL &&
	       param_count < AW210XX_GROUP_LED_NUM_MAX + 1) {
		if (strlen(token) == 0)
			continue;
		if (kstrtouint(token, 16, &databuf[param_count]) != 0) {
			AW_ERR("invalid parameter: %s\n", token);
			kfree(buf_copy);
			return -EINVAL;
		}
		param_count++;
	}
	kfree(buf_copy);

	if (param_count < 2) {
		AW_ERR("invalid param, usage: <group_id> <brightness> [br2] ...\n");
		return -EINVAL;
	}

	if (databuf[0] >= aw210xx->groups_num) {
		AW_ERR("invalid group_id=%d\n", databuf[0]);
		return -EINVAL;
	}

	group = &aw210xx->group_info_list[databuf[0]];

	if (param_count == 2) {
		for (i = 0; i < group->logical_led_num; i++)
			group->group_brightness[i] = databuf[1];
		AW_LOG("group[%d] all leds brightness=0x%06x\n", databuf[0], databuf[1]);
	} else if (param_count == (int)group->logical_led_num + 1) {
		for (i = 0; i < group->logical_led_num; i++) {
			group->group_brightness[i] = databuf[i + 1];
			AW_LOG("group[%d] led[%d] brightness=0x%06x\n", databuf[0], i, databuf[i + 1]);
		}
	} else {
		AW_ERR("invalid param count=%d, expect 2 or %d\n",
			param_count, group->logical_led_num + 1);
		return -EINVAL;
	}

	return count;
}

static ssize_t group_brightness_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i, j;

	for (i = 0; i < aw210xx->groups_num; i++) {
		struct aw210xx_group_info *g = &aw210xx->group_info_list[i];

		for (j = 0; j < g->logical_led_num; j++) {
			len += snprintf(buf + len, PAGE_SIZE - len,
				"group[%d] led[%d] brightness=0x%06x\n",
				g->id, j, g->group_brightness[j]);
		}
	}
	return len;
}

static ssize_t group_cfg_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	unsigned int databuf[2] = { 0 };

	if (sscanf(buf, "%d %d", &databuf[0], &databuf[1]) != 2) {
		AW_ERR("invalid param, usage: <group_id> <cfg_type>\n");
		return -EINVAL;
	}

	if (databuf[0] >= aw210xx->groups_num) {
		AW_ERR("invalid group_id=%d\n", databuf[0]);
		return -EINVAL;
	}

	if (databuf[1] != AW210XX_GROUP_CFG_DEFAULT &&
	    databuf[1] != AW210XX_GROUP_CFG_WITH_COLOR) {
		AW_ERR("invalid cfg_type=%d\n", databuf[1]);
		return -EINVAL;
	}

	aw210xx->group_id = databuf[0];
	AW_LOG("group[%d] cfg_type=%d\n", databuf[0], databuf[1]);

	/*
	 * Music high-rate path: first cfg does full apply (led_enabled set);
	 * later cfg only schedule music_work to refresh brightness.
	 */
	if (aw210xx->group_info_list[aw210xx->group_id].effect_id ==
	    AW210XX_GROUP_EFFECT_MUSIC &&
	    aw210xx->group_info_list[aw210xx->group_id].led_enabled &&
	    aw210xx->hw_enabled) {
		schedule_work(&aw210xx->music_work);
		return count;
	}

	aw210xx_group_apply_effect(aw210xx);

	return count;
}

static ssize_t group_cfg_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	ssize_t len = 0;
	int i;

	len += snprintf(buf + len, PAGE_SIZE - len,
		"current group_id: %d\n", aw210xx->group_id);
	for (i = 0; i < aw210xx->groups_num; i++) {
		struct aw210xx_group_info *g = &aw210xx->group_info_list[i];
		int j;

		len += snprintf(buf + len, PAGE_SIZE - len,
			"group[%d] \"%s\": enabled=%d effect=%d leds=%d\n",
			g->id, g->name, g->led_enabled, g->effect_id,
			g->logical_led_num);
		for (j = 0; j < g->logical_led_num; j++) {
			len += snprintf(buf + len, PAGE_SIZE - len,
				"  led[%d] rgb=0x%06x brightness=0x%06x channels=%d\n",
				j, g->rgb_value[j], g->group_brightness[j],
				g->led_channel_num[j]);
		}
	}
	return len;
}

/*
 * Tri-state GPIO detection for breath light hardware presence.
 * Uses pinctrl to switch internal pull-up / pull-down and reads GPIO value.
 *
 * High-Z (no LED): external floating, pull-up reads 1, pull-down reads 0
 * Low    (has LED): external pull-down, pull-up reads 0, pull-down reads 0
 *
 * Returns: 1 = LED installed, 0 = LED not installed, negative = error
 */
static int aw210xx_detect_gpio_sample(struct aw210xx *aw210xx, int gpio,
		int *val_pullup, int *val_pulldown)
{
	struct pinctrl *pinctrl;
	struct pinctrl_state *pin_pullup, *pin_pulldown;
	int ret;

	pinctrl = devm_pinctrl_get(aw210xx->dev);
	if (IS_ERR_OR_NULL(pinctrl)) {
		AW_ERR("failed to get pinctrl for detect gpio\n");
		return -ENODEV;
	}

	pin_pullup = pinctrl_lookup_state(pinctrl, "led_gpio_detect_pullup");
	if (IS_ERR_OR_NULL(pin_pullup)) {
		AW_ERR("failed to lookup led_gpio_detect_pullup state\n");
		devm_pinctrl_put(pinctrl);
		return -ENODEV;
	}

	pin_pulldown = pinctrl_lookup_state(pinctrl, "led_gpio_detect_pulldown");
	if (IS_ERR_OR_NULL(pin_pulldown)) {
		AW_ERR("failed to lookup led_gpio_detect_pulldown state\n");
		devm_pinctrl_put(pinctrl);
		return -ENODEV;
	}

	ret = pinctrl_select_state(pinctrl, pin_pullup);
	if (ret < 0) {
		AW_ERR("failed to select pullup state\n");
		devm_pinctrl_put(pinctrl);
		return ret;
	}
	usleep_range(1000, 1500);
	*val_pullup = gpio_get_value(gpio);

	ret = pinctrl_select_state(pinctrl, pin_pulldown);
	if (ret < 0) {
		AW_ERR("failed to select pulldown state\n");
		devm_pinctrl_put(pinctrl);
		return ret;
	}
	usleep_range(1000, 1500);
	*val_pulldown = gpio_get_value(gpio);

	devm_pinctrl_put(pinctrl);
	return 0;
}

static int aw210xx_detect_breath_light(struct aw210xx *aw210xx,
		struct device_node *np)
{
	int val_pullup, val_pulldown;
	int gpio;
	int ret;

	aw210xx->breath_light_exist = -1;
	aw210xx->detect_gpio = -1;
	aw210xx->led_gpio_detect_supported =
		of_property_read_bool(np, "led-gpio-detect-supported");
	if (!aw210xx->led_gpio_detect_supported)
		return -ENODEV;

	gpio = of_get_named_gpio(np, "detect-gpio", 0);
	if (!gpio_is_valid(gpio)) {
		AW_ERR("detect gpio is invalid\n");
		return -EINVAL;
	}
	aw210xx->detect_gpio = gpio;

	ret = gpio_request_one(gpio, GPIOF_IN, "aw210xx_detect");
	if (ret) {
		AW_ERR("detect gpio request failed\n");
		aw210xx->detect_gpio = -1;
		return ret;
	}

	ret = aw210xx_detect_gpio_sample(aw210xx, gpio, &val_pullup, &val_pulldown);
	if (ret < 0)
		goto free_gpio;

	gpio_free(gpio);
	aw210xx->detect_gpio = -1;

	AW_LOG("detect gpio%d: pull-up val=%d, pull-down val=%d\n",
		gpio, val_pullup, val_pulldown);

	if (val_pullup == 1 && val_pulldown == 0) {
		AW_LOG("High-Z detected: breath light NOT installed\n");
		return 0;
	} else if (val_pullup == 0 && val_pulldown == 0) {
		AW_LOG("Low level detected: breath light installed\n");
		return 1;
	}

	AW_LOG("Unexpected state: pull-up=%d pull-down=%d, treating as installed\n",
		val_pullup, val_pulldown);
	return 1;

free_gpio:
	gpio_free(gpio);
	aw210xx->detect_gpio = -1;
	return ret;
}

static ssize_t aw210xx_led_gpio_detect_show(struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

	return snprintf(buf, PAGE_SIZE, "%d\n", led->breath_light_exist);
}

static ssize_t aw210xx_led_gpio_detect_store(struct device *dev,
		struct device_attribute *attr, const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);
	int val;
	int ret;

	ret = kstrtoint(buf, 0, &val);
	if (ret) {
		AW_ERR("invalid input: %s\n", buf);
		return ret;
	}

	led->breath_light_exist = val;
	AW_LOG("breath_light_exist manually set to %d\n", val);

	return len;
}

static ssize_t aw210xx_led_support_attr_show (struct device *dev,
		struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *led = container_of(led_cdev, struct aw210xx, cdev);

//	return snprintf(buf, PAGE_SIZE, "%s-%d-white\n", LED_SUPPORT_TYPE, (int)led->cdev.max_brightness);
	if (led->color_cal) {
		return snprintf(buf, PAGE_SIZE, "%s-%d-cal\n", LED_SUPPORT_TYPE, led->cdev.max_brightness);
	} else {
		return snprintf(buf, PAGE_SIZE, "%s-%d\n", LED_SUPPORT_TYPE, led->cdev.max_brightness);
	}
}

static DEVICE_ATTR(support, 0664, aw210xx_led_support_attr_show, NULL);
static DEVICE_ATTR(reg, 0664, aw210xx_reg_show, aw210xx_reg_store);
static DEVICE_ATTR(hwen, 0664, aw210xx_hwen_show, aw210xx_hwen_store);
static DEVICE_ATTR(rgbcolor, 0664, NULL, aw210xx_rgbcolor_store);
static DEVICE_ATTR(singleled, 0664, NULL, aw210xx_singleled_store);
static DEVICE_ATTR(opdetect, 0664, aw210xx_opdetect_show, NULL);
static DEVICE_ATTR(stdetect, 0664, aw210xx_stdetect_show, NULL);
static DEVICE_ATTR(br, 0664, aw210xx_led_br_attr_show, aw210xx_led_br_attr_store);
static DEVICE_ATTR(color, 0664, aw210xx_led_color_attr_show, aw210xx_led_color_attr_store);
static DEVICE_ATTR(effectdata, 0664, NULL, aw210xx_effectdata_attr_store);
static DEVICE_ATTR(l_type, 0664, aw210xx_l_type_attr_show, aw210xx_l_type_attr_store);
static DEVICE_ATTR(light_sensor, 0664, aw210xx_light_sensor_attr_show, aw210xx_light_sensor_attr_store);
static DEVICE_ATTR(global_current, 0664, aw210xx_global_current_attr_show, aw210xx_global_current_attr_store);
static DEVICE_ATTR(led_num, 0664, aw210xx_led_num_attr_show, NULL);
static DEVICE_ATTR(color_ratio, 0664, aw210xx_led_color_ratio_attr_show, NULL);
static DEVICE_ATTR(ton, 0664, aw210xx_led_ton_attr_show, aw210xx_led_ton_attr_store);
static DEVICE_ATTR(toff, 0664, aw210xx_led_toff_attr_show, aw210xx_led_toff_attr_store);
static DEVICE_ATTR(tr1, 0664, aw210xx_led_tr1_attr_show, aw210xx_led_tr1_attr_store);
static DEVICE_ATTR(tf1, 0664, aw210xx_led_tf1_attr_show, aw210xx_led_tf1_attr_store);
static DEVICE_ATTR(brightness_ratio, 0664, aw210xx_led_brightness_ratio_attr_show, aw210xx_led_brightness_ratio_attr_store);
static DEVICE_ATTR(music_rate, 0664, aw210xx_led_music_rate_attr_show, aw210xx_led_music_rate_attr_store);
static DEVICE_ATTR_RW(group_cfg);
static DEVICE_ATTR_RW(group_effect);
static DEVICE_ATTR_RW(group_rgb);
static DEVICE_ATTR_RW(group_brightness);
static DEVICE_ATTR(led_gpio_detect, 0664, aw210xx_led_gpio_detect_show, aw210xx_led_gpio_detect_store);

static struct attribute *aw210xx_attributes[] = {
	&dev_attr_support.attr,
	&dev_attr_reg.attr,
	&dev_attr_hwen.attr,
	&dev_attr_rgbcolor.attr,
	&dev_attr_singleled.attr,
	&dev_attr_opdetect.attr,
	&dev_attr_stdetect.attr,
	&dev_attr_br.attr,
	&dev_attr_color.attr,
	&dev_attr_effectdata.attr,
	&dev_attr_l_type.attr,
	&dev_attr_light_sensor.attr,
	&dev_attr_global_current.attr,
	&dev_attr_led_num.attr,
	&dev_attr_color_ratio.attr,
	&dev_attr_ton.attr,
	&dev_attr_toff.attr,
	&dev_attr_tr1.attr,
	&dev_attr_tf1.attr,
	&dev_attr_brightness_ratio.attr,
	&dev_attr_music_rate.attr,
	NULL,
};
static struct attribute *aw210xx_group_attrs[] = {
	&dev_attr_support.attr,
	&dev_attr_reg.attr,
	&dev_attr_hwen.attr,
	&dev_attr_rgbcolor.attr,
	&dev_attr_singleled.attr,
	&dev_attr_opdetect.attr,
	&dev_attr_stdetect.attr,
	&dev_attr_br.attr,
	&dev_attr_color.attr,
	&dev_attr_effectdata.attr,
	&dev_attr_l_type.attr,
	&dev_attr_light_sensor.attr,
	&dev_attr_global_current.attr,
	&dev_attr_led_num.attr,
	&dev_attr_color_ratio.attr,
	&dev_attr_ton.attr,
	&dev_attr_toff.attr,
	&dev_attr_tr1.attr,
	&dev_attr_tf1.attr,
	&dev_attr_brightness_ratio.attr,
	&dev_attr_music_rate.attr,
	&dev_attr_group_cfg.attr,
	&dev_attr_group_effect.attr,
	&dev_attr_group_rgb.attr,
	&dev_attr_group_brightness.attr,
	&dev_attr_led_gpio_detect.attr,
	&dev_attr_abnormal_reset_count.attr,
	&dev_attr_led_fault_test.attr,
	NULL,
};
static struct attribute_group aw210xx_attribute_group = {
	.attrs = aw210xx_attributes
};
static const struct attribute_group aw210xx_group_attribute_group = {
	.attrs = aw210xx_group_attrs,
};
static struct attribute *aw210xx_detect_only_attrs[] = {
	&dev_attr_led_gpio_detect.attr,
	NULL,
};
static const struct attribute_group aw210xx_detect_only_attribute_group = {
	.attrs = aw210xx_detect_only_attrs,
};

static int aw210xx_led_err_handle(struct aw210xx *led_array,
		int parsed_leds)
{
	int i=0;
	/*
	* If probe fails, cannot free resource of all LEDs, only free
	* resources of LEDs which have allocated these resource really.
	*/
	for (i = 0; i < parsed_leds; i++) {
		sysfs_remove_group(&led_array[i].cdev.dev->kobj,
				&aw210xx_attribute_group);
		led_classdev_unregister(&led_array[i].cdev);
		cancel_work_sync(&led_array[i].brightness_work);
		devm_kfree(&led_array->i2c->dev, led_array[i].pdata);
		led_array[i].pdata = NULL;
	}
	return i;
}

/******************************************************
 *
 * led class dev
 ******************************************************/
static int aw210xx_parse_led_cdev(struct aw210xx *aw210xx,
		struct device_node *node)
{
	struct aw210xx *led;
	struct aw210xx_platform_data *pdata;
	int rc = -1, parsed_leds = 0;
	int color_ratio[2] = {0};
	int driver_ic_id = 0;
	struct device_node *temp;

	AW_LOG("enter\n");
	driver_ic_id = aw210xx->aw210xx_led_id;
	if (driver_ic_id == 0) {
		aw210xx_glo = aw210xx;
	}
	for_each_child_of_node(node, temp) {
		if (of_node_name_prefix(temp, "oplus,group-")) {
			continue;
		}

		led = &aw210xx[parsed_leds];
		aw210xx_g_chip[driver_ic_id][parsed_leds] = led;
		led->i2c = aw210xx->i2c;

		pdata = devm_kzalloc(&led->i2c->dev,
				sizeof(struct aw210xx_platform_data),
				GFP_KERNEL);
		if (!pdata) {
			dev_err(&led->i2c->dev,
				"Failed to allocate memory\n");
			goto free_err;
		}
		pdata->led = aw210xx;
		led->pdata = pdata;

		rc = of_property_read_string(temp, "aw210xx,name",
			&led->cdev.name);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading led name, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,id",
			&led->id);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading id, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32_array(temp, "aw210xx,color_ratio", color_ratio, 2);
		if (rc) {
			dev_err(&led->i2c->dev,
				"Failure reading color_ratio, rc = %d\n", rc);
			if (led->id < 2) {
				led->color_ratio[0] = 2;
				led->color_ratio[1] = 3;
			} else {
				led->color_ratio[0] = 1;
				led->color_ratio[1] = 3;
			}
		} else {
			led->color_ratio[0] = color_ratio[0];
			led->color_ratio[1] = color_ratio[1];
		}

		rc = of_property_read_u32(temp, "aw210xx,imax",
			&led->pdata->imax);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading imax, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_string(temp, "aw210xx,led_default_trigger",
									&led->pdata->led_default_trigger);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure led_default_trigger, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,brightness",
			&led->cdev.brightness);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading brightness, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,max-brightness",
			&led->cdev.max_brightness);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading max-brightness, rc = %d\n",
				rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,rise-time-ms",
			&led->pdata->rise_time_ms);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading rise-time-ms, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,hold-time-ms",
			&led->pdata->hold_time_ms);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading hold-time-ms, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,fall-time-ms",
			&led->pdata->fall_time_ms);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading fall-time-ms, rc = %d\n", rc);
			goto free_pdata;
		}

		rc = of_property_read_u32(temp, "aw210xx,off-time-ms",
			&led->pdata->off_time_ms);
		if (rc < 0) {
			dev_err(&led->i2c->dev,
				"Failure reading off-time-ms, rc = %d\n", rc);
			goto free_pdata;
		}

		if (aw210xx->aw210xx_led_id == 0) {
			INIT_WORK(&led->brightness_work, aw210xx_brightness_work);
			INIT_DELAYED_WORK(&led->breath_work, aw210xx_breath_func);

			led->cdev.brightness_set = aw210xx_set_brightness;
	//		led->cdev.default_trigger = pdata->led_default_trigger;


			rc = led_classdev_register(&led->i2c->dev, &led->cdev);
			if (rc) {
				dev_err(&led->i2c->dev,
					"unable to register led %d,rc=%d\n",
					led->id, rc);
				goto free_pdata;
			}
			rc = sysfs_create_group(&led->cdev.dev->kobj,
					&aw210xx_attribute_group);
			if (rc) {
				dev_err(&led->i2c->dev, "led sysfs rc: %d, %d, %d\n", rc, aw210xx->aw210xx_led_id, parsed_leds);
				goto free_class;
			}
		}

		parsed_leds++;
	}
	max_led = parsed_leds;
	return 0;

free_class:
	aw210xx_led_err_handle(aw210xx, parsed_leds);
	led_classdev_unregister(&aw210xx[parsed_leds].cdev);
	cancel_work_sync(&aw210xx[parsed_leds].brightness_work);
	devm_kfree(&led->i2c->dev, aw210xx[parsed_leds].pdata);
	aw210xx[parsed_leds].pdata = NULL;
	return rc;

free_pdata:
	aw210xx_led_err_handle(aw210xx, parsed_leds);
	devm_kfree(&led->i2c->dev, aw210xx[parsed_leds].pdata);
	return rc;

free_err:
	aw210xx_led_err_handle(aw210xx, parsed_leds);
	return rc;
}

/******************************************************
 *
 * group led_classdev init: DT parse + alloc + register
 *
 ******************************************************/
static int aw210xx_group_count_dt(struct device_node *np)
{
	struct device_node *child;
	int group_count = 0;

	for_each_child_of_node(np, child) {
		if (of_node_name_prefix(child, "oplus,group-"))
			group_count++;
	}
	return group_count;
}

static void aw210xx_group_setup_ctx(struct aw210xx *aw210xx,
	struct aw210xx *group_aw210xx, struct device_node *np)
{
	group_aw210xx->i2c = aw210xx->i2c;
	group_aw210xx->dev = aw210xx->dev;
	group_aw210xx->enable_gpio = aw210xx->enable_gpio;
	group_aw210xx->vbled_enable_gpio = aw210xx->vbled_enable_gpio;
	group_aw210xx->vbled = aw210xx->vbled;
	group_aw210xx->vbled_volt = aw210xx->vbled_volt;
	group_aw210xx->hw_enabled = false;
	group_aw210xx->osc_clk = aw210xx->osc_clk;
	group_aw210xx->br_res = aw210xx->br_res;
	group_aw210xx->glo_current_max = aw210xx->glo_current_max;
	group_aw210xx->glo_current_min = aw210xx->glo_current_min;
	group_aw210xx->chipid = aw210xx->chipid;
	group_aw210xx->light_sensor_state = aw210xx->light_sensor_state;
	group_aw210xx->led_groups_num = aw210xx->led_groups_num;
	group_aw210xx->num_leds = aw210xx->num_leds;
	group_aw210xx->aw210xx_led_id = aw210xx->aw210xx_led_id;
	mutex_init(&group_aw210xx->lock);
	INIT_DELAYED_WORK(&group_aw210xx->group_effect_flow_work,
		aw210xx_group_effect_flow_work_func);
	INIT_WORK(&group_aw210xx->music_work, aw210xx_music_work_routine);
	aw210xx_effect_wakeup_source_init(group_aw210xx);
	aw210xx_music_reset_brightness_tracking(group_aw210xx);

	group_aw210xx->detect_only_mode = false;
	group_aw210xx->breath_light_exist =
		aw210xx_detect_breath_light(group_aw210xx, np);
	AW_LOG("breath light detect result: %d\n",
		group_aw210xx->breath_light_exist);
}

static void aw210xx_group_parse_channels(struct aw210xx_group_info *group,
	struct device_node *child)
{
	int led_idx;
	char prop_name[32];
	int led_count;

	for (led_idx = 0; led_idx < group->logical_led_num; led_idx++) {
		snprintf(prop_name, sizeof(prop_name), "led-channel-%d", led_idx);
		led_count = of_property_count_elems_of_size(child,
			prop_name, sizeof(u32));
		if (led_count > 0 && led_count <= AW210XX_GROUP_CH_PER_LED_MAX) {
			group->led_channel_num[led_idx] = led_count;
			of_property_read_u32_array(child, prop_name,
				group->led_channel_index[led_idx], led_count);
		} else {
			group->led_channel_num[led_idx] = 0;
		}
		AW_LOG("group[%d] led[%d] channel_num=%d\n",
			group->id, led_idx, group->led_channel_num[led_idx]);
	}
}

static int aw210xx_group_parse_node(struct aw210xx *group_aw210xx,
	struct device_node *child, int group_count)
{
	struct aw210xx_group_info *group;
	const char *name_ptr;
	unsigned int value;
	int ret, led_count;

	ret = of_property_read_u32(child, "id", &value);
	if (ret < 0 || value >= group_count) {
		AW_ERR("invalid group id\n");
		return -EINVAL;
	}

	group = &group_aw210xx->group_info_list[value];
	group->id = value;
	group->led_enabled = false;
	group->effect_id = AW210XX_GROUP_EFFECT_OFF;

	ret = of_property_read_string(child, "group-name", &name_ptr);
	if (ret < 0)
		snprintf(group->name, sizeof(group->name), "group-%d", group->id);
	else
		snprintf(group->name, sizeof(group->name), "%s", name_ptr);
	AW_LOG("group[%d] name=%s\n", group->id, group->name);

	led_count = of_property_count_elems_of_size(child, "led-range", sizeof(u32));
	if (led_count <= 0 || led_count > AW210XX_GROUP_LED_NUM_MAX) {
		AW_ERR("invalid led-range count=%d\n", led_count);
		return -EINVAL;
	}
	group->logical_led_num = led_count;
	of_property_read_u32_array(child, "led-range",
		group->logical_led_index, led_count);
	AW_LOG("group[%d] logical_led_num=%d\n", group->id, led_count);

	aw210xx_group_parse_channels(group, child);

	if (of_property_read_u32(child, "effect-map-index",
			&group->effect_map_index) < 0)
		group->effect_map_index = 0;
	if (group->effect_map_index < ARRAY_SIZE(aw210xx_effect_maps)) {
		group->effect_map = &aw210xx_effect_maps[group->effect_map_index];
	} else {
		group->effect_map = NULL;
		AW_ERR("group[%d] invalid effect_map_index=%d\n",
			group->id, group->effect_map_index);
	}
	AW_LOG("group[%d] effect_map_index=%d\n",
		group->id, group->effect_map_index);
	return 0;
}

static int aw210xx_group_parse_all(struct aw210xx *group_aw210xx,
	struct device_node *np, int group_count)
{
	struct device_node *child;
	int ret;

	for_each_child_of_node(np, child) {
		if (!of_node_name_prefix(child, "oplus,group-"))
			continue;
		ret = aw210xx_group_parse_node(group_aw210xx, child, group_count);
		if (ret) {
			of_node_put(child);
			return ret;
		}
	}
	return 0;
}

static int aw210xx_group_register_cdev(struct device *dev,
	struct aw210xx *group_aw210xx)
{
	int ret;

	group_aw210xx->cdev.name = "aw210xx_led";
	group_aw210xx->cdev.max_brightness = 255;
	group_aw210xx->cdev.brightness = 0;

	ret = led_classdev_register(dev, &group_aw210xx->cdev);
	if (ret) {
		AW_ERR("failed to register group led_classdev, ret=%d\n", ret);
		return ret;
	}

	ret = sysfs_create_group(&group_aw210xx->cdev.dev->kobj,
		&aw210xx_group_attribute_group);
	if (ret) {
		AW_ERR("failed to create group sysfs, ret=%d\n", ret);
		led_classdev_unregister(&group_aw210xx->cdev);
		return ret;
	}
	return 0;
}

static void aw210xx_group_init_cleanup(struct aw210xx *aw210xx,
	struct aw210xx *group_aw210xx, struct device *dev)
{
	aw210xx_effect_wakeup_source_deinit(group_aw210xx);
	mutex_destroy(&group_aw210xx->lock);
	if (group_aw210xx->group_info_list) {
		devm_kfree(dev, group_aw210xx->group_info_list);
		group_aw210xx->group_info_list = NULL;
	}
	group_aw210xx->groups_num = 0;
	aw210xx->groups_num = 0;
	aw210xx->group_info_list = NULL;
}

static int aw210xx_group_init(struct aw210xx *aw210xx,
		struct aw210xx *group_aw210xx, struct device_node *np)
{
	struct device *dev = &aw210xx->i2c->dev;
	int group_count;
	int ret;

	group_count = aw210xx_group_count_dt(np);
	if (!group_count) {
		AW_LOG("no group nodes found, skip group init\n");
		aw210xx->groups_num = 0;
		aw210xx->group_info_list = NULL;
		return 0;
	}

	aw210xx_group_setup_ctx(aw210xx, group_aw210xx, np);

	group_aw210xx->group_info_list = devm_kzalloc(dev,
		sizeof(struct aw210xx_group_info) * group_count, GFP_KERNEL);
	if (!group_aw210xx->group_info_list) {
		AW_ERR("failed to allocate group_info_list\n");
		aw210xx_group_init_cleanup(aw210xx, group_aw210xx, dev);
		return -ENOMEM;
	}
	group_aw210xx->groups_num = group_count;
	AW_LOG("groups_num=%d\n", group_aw210xx->groups_num);

	ret = aw210xx_group_parse_all(group_aw210xx, np, group_count);
	if (ret)
		goto err_cleanup;

	ret = aw210xx_group_register_cdev(dev, group_aw210xx);
	if (ret)
		goto err_cleanup;

	aw210xx->groups_num = group_aw210xx->groups_num;
	aw210xx->group_info_list = group_aw210xx->group_info_list;
	AW_LOG("group led_classdev registered: /sys/class/leds/aw210xx_led/\n");
	return 0;

err_cleanup:
	aw210xx_group_init_cleanup(aw210xx, group_aw210xx, dev);
	return ret;
}

static void aw210xx_group_deinit(struct aw210xx *aw210xx,
		struct aw210xx *group_aw210xx)
{
	if (!group_aw210xx || group_aw210xx->groups_num <= 0)
		return;

	aw210xx_group_stop_effect_flow(group_aw210xx);
	aw210xx_music_stop(group_aw210xx);
	sysfs_remove_group(&group_aw210xx->cdev.dev->kobj,
		&aw210xx_group_attribute_group);
	led_classdev_unregister(&group_aw210xx->cdev);
	mutex_destroy(&group_aw210xx->lock);
	aw210xx_effect_wakeup_source_deinit(group_aw210xx);
	devm_kfree(&group_aw210xx->i2c->dev, group_aw210xx->group_info_list);
	group_aw210xx->group_info_list = NULL;
	group_aw210xx->groups_num = 0;
	aw210xx->group_info_list = NULL;
	aw210xx->groups_num = 0;
}

static int aw210xx_led_change_mode(struct aw210xx *led,
		enum AW2023_LED_MODE mode)
{
	int ret=0;
	switch(mode) {
		case AW210XX_LED_CCMODE:
			led->pdata->led_mode = AW210XX_LED_CCMODE;
			break;
		case AW210XX_LED_NEW_ALWAYSON:
			led->pdata->led_mode = AW210XX_LED_NEW_ALWAYSON;
			break;
		case AW210XX_LED_FLOW_CTL_MODE:
			led->pdata->led_mode = AW210XX_LED_FLOW_CTL_MODE;
			break;
		case AW210XX_LED_RAINBOW_CTL_MODE:
			led->pdata->led_mode = AW210XX_LED_RAINBOW_CTL_MODE;
			break;
		case AW210XX_LED_BLINKMODE:
			led->pdata->hold_time_ms = 4;
			led->pdata->off_time_ms =  4;
			led->pdata->rise_time_ms = 0;
			led->pdata->fall_time_ms = 0;
			led->pdata->led_mode = AW210XX_LED_BLINKMODE;
			break;
		case AW210XX_LED_BREATHMODE:
			led->pdata->hold_time_ms = 0;
			led->pdata->off_time_ms =  0;
			led->pdata->rise_time_ms = 6;
			led->pdata->fall_time_ms = 6;
			led->pdata->led_mode = AW210XX_LED_BREATHMODE;
			break;
		case AW210XX_LED_INDIVIDUAL_CTL_BREATH:
			led->pdata->hold_time_ms = 0;
			led->pdata->off_time_ms =  0;
			led->pdata->rise_time_ms = 6;
			led->pdata->fall_time_ms = 6;
			led->pdata->led_mode = AW210XX_LED_INDIVIDUAL_CTL_BREATH;
			break;
		case AW210XX_LED_MUSICMODE:
			led->pdata->led_mode = AW210XX_LED_MUSICMODE;
			break;
		case AW210XX_LED_INCALL_MODE:
			led->pdata->led_mode = AW210XX_LED_INCALL_MODE;
			break;
		case AW210XX_LED_NOTIFY_MODE:
			led->pdata->led_mode = AW210XX_LED_NOTIFY_MODE;
			break;
		case AW210XX_LED_CHARGE_MODE:
			led->pdata->led_mode = AW210XX_LED_CHARGE_MODE;
			break;
		case AW210XX_LED_POWERON_MODE:
			led->pdata->led_mode = AW210XX_LED_POWERON_MODE;
			break;
		case AW210XX_LED_GAMEMODE:
			led->pdata->led_mode = AW210XX_LED_GAMEMODE;
			break;
		case AW210XX_LED_HORSE_RACE_LAMP:
			led->pdata->led_mode = AW210XX_LED_HORSE_RACE_LAMP;
			break;
		default:
			led->pdata->led_mode = AW210XX_LED_NONE;
			break;
	}
	return ret;
}

/*
static struct attribute *aw210xx_led_cc_mode_attrs[] = {
};

static struct attribute *aw210xx_led_blink_mode_attrs[] = {
};

static struct attribute *aw210xx_led_breath_mode_attrs[] = {
};

ATTRIBUTE_GROUPS(aw210xx_led_cc_mode);
ATTRIBUTE_GROUPS(aw210xx_led_blink_mode);
ATTRIBUTE_GROUPS(aw210xx_led_breath_mode);
*/
static int	aw210xx_led_cc_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_CCMODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}

	return ret;
}

static void  aw210xx_led_cc_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: deactivate",led->id);
}

static int aw210xx_led_new_always_on_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_NEW_ALWAYSON);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}

	return ret;
}

static void  aw210xx_led_new_always_on_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: new_always_on deactivate",led->id);
}

static int	aw210xx_led_blink_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_BLINKMODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}

	return ret;
}

static void aw210xx_led_blink_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: deactivate",led->id);
}

static int aw210xx_led_breath_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_BREATHMODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_breath_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: deactivate",led->id);
}

static int aw210xx_led_individual_ctl_breath_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_INDIVIDUAL_CTL_BREATH);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_individual_ctl_breath_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: individual_ctl_breath deactivate",led->id);
}

static int aw210xx_led_flow_ctl_mode_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);
	ret = aw210xx_led_change_mode(led, AW210XX_LED_FLOW_CTL_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_flow_ctl_mode_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: multicolor_ctl_breath deactivate",led->id);
}

static int aw210xx_led_rainbow_ctl_mode_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_RAINBOW_CTL_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_rainbow_ctl_mode_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: multicolor_ctl_breath deactivate",led->id);
}

static int aw210xx_led_music_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_MUSICMODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_music_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: music deactivate",led->id);
}

static int aw210xx_led_incall_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_INCALL_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_incall_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static int aw210xx_led_notify_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_NOTIFY_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_notify_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static int aw210xx_led_charge_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_CHARGE_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_charge_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static int aw210xx_led_poweron_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_POWERON_MODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_poweron_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static int aw210xx_led_game_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_GAMEMODE);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_game_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static int aw210xx_led_horse_race_lamp_activate(struct led_classdev *cdev)
{
	int ret = 0;
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);

	AW_LOG("[%d]: individual_ctl_breath activate",led->id);

	ret = aw210xx_led_change_mode(led, AW210XX_LED_HORSE_RACE_LAMP);
	if (ret < 0) {
		dev_err(led->cdev.dev, "%s: aw210xx_led_change_mode fail\n", __func__);
		return ret;
	}
	return ret;
}

static void aw210xx_led_horse_race_lamp_deactivate(struct led_classdev *cdev)
{
	struct aw210xx *led = container_of(cdev, struct aw210xx, cdev);
	aw210xx_led_change_mode(led, AW210XX_LED_NONE);
	AW_LOG("[%d]: %s\n", led->id, __func__);
}

static struct led_trigger aw210xx_led_trigger[LEDMODE_MAX_NUM] = {
	{
		.name = "cc_mode",
		.activate = aw210xx_led_cc_activate,
		.deactivate = aw210xx_led_cc_deactivate,
//		.groups = aw210xx_led_cc_mode_groups,
	},
	{
		.name = "new_always_on_mode",
		.activate = aw210xx_led_new_always_on_activate,
		.deactivate = aw210xx_led_new_always_on_deactivate,
//		.groups = aw210xx_led_new_always_on_mode_groups,
	},
	{
		.name = "flow_ctl_mode",
		.activate = aw210xx_led_flow_ctl_mode_activate,
		.deactivate = aw210xx_led_flow_ctl_mode_deactivate,
//		.groups = aw210xx_led_flow_ctl_mode_groups,
	},
	{
		.name = "rainbow_ctl_mode",
		.activate = aw210xx_led_rainbow_ctl_mode_activate,
		.deactivate = aw210xx_led_rainbow_ctl_mode_deactivate,
//		.groups = aw210xx_led_rainbow_ctl_mode_mode_groups,
	},
	{
		.name = "blink_mode",
		.activate = aw210xx_led_blink_activate,
		.deactivate = aw210xx_led_blink_deactivate,
//		.groups = aw210xx_led_blink_mode_groups,
	},
	{
		.name = "breath_mode",
		.activate = aw210xx_led_breath_activate,
		.deactivate = aw210xx_led_breath_deactivate,
//		.groups = aw210xx_led_breath_mode_groups,
	},
	{
		.name = "individual_ctl_breath",
		.activate = aw210xx_led_individual_ctl_breath_activate,
		.deactivate = aw210xx_led_individual_ctl_breath_deactivate,
//		.groups = aw210xx_led_individual_ctl_breath_mode_groups,
	},
	{
		.name = "music_mode",
		.activate = aw210xx_led_music_activate,
		.deactivate = aw210xx_led_music_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "incall_mode",
		.activate = aw210xx_led_incall_activate,
		.deactivate = aw210xx_led_incall_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "notify_mode",
		.activate = aw210xx_led_notify_activate,
		.deactivate = aw210xx_led_notify_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "charge_mode",
		.activate = aw210xx_led_charge_activate,
		.deactivate = aw210xx_led_charge_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "poweron_mode",
		.activate = aw210xx_led_poweron_activate,
		.deactivate = aw210xx_led_poweron_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "game_mode",
		.activate = aw210xx_led_game_activate,
		.deactivate = aw210xx_led_game_deactivate,
//		.groups = aw210xx_led_music_mode_groups,
	},
	{
		.name = "horse_race_lamp",
		.activate = aw210xx_led_horse_race_lamp_activate,
		.deactivate = aw210xx_led_horse_race_lamp_deactivate,
	},
};

/*****************************************************
 *
 * check chip id and version
 *
 *****************************************************/
static int aw210xx_read_chipid(struct aw210xx *aw210xx)
{
	int ret = -1;
	unsigned char cnt = 0;
	unsigned char chipid = 0;

	while (cnt < AW_READ_CHIPID_RETRIES) {
		ret = aw210xx_i2c_read(aw210xx, AW210XX_REG_RESET, &chipid);
		if (ret < 0) {
			AW_ERR("failed to read chipid: %d\n", ret);
		} else {
			aw210xx->chipid = chipid;
			switch (aw210xx->chipid) {
			case AW21018_CHIPID:
				AW_LOG("AW21018, read chipid = 0x%02x!!\n",
						chipid);
				return 0;
			case AW21012_CHIPID:
				AW_LOG("AW21012, read chipid = 0x%02x!!\n",
						chipid);
				return 0;
			case AW21009_CHIPID:
				AW_LOG("AW21009, read chipid = 0x%02x!!\n",
						chipid);
				return 0;
			default:
				AW_LOG("chip is unsupported device id = %x\n",
						chipid);
				break;
			}
		}
		cnt++;
		usleep_range(AW_READ_CHIPID_RETRY_DELAY * 1000,
				AW_READ_CHIPID_RETRY_DELAY * 1000 + 500);
	}

	return -EINVAL;
}


/*****************************************************
 *
 * device tree
 *
 *****************************************************/
static int aw210xx_parse_dt(struct device *dev, struct aw210xx *aw210xx,
		struct device_node *np)
{
	int ret = -EINVAL;
	int led_order[LED_MAX_NUM], i = 0;

	aw210xx->enable_gpio = of_get_named_gpio(np, "enable-gpio", 0);
	if (aw210xx->enable_gpio < 0) {
		aw210xx->enable_gpio = -1;
		AW_ERR("no enable gpio provided, HW enable unsupported\n");
//		return ret;
	}

	aw210xx->vbled_enable_gpio = of_get_named_gpio(np, "vbled-enable-gpio", 0);
	if (aw210xx->vbled_enable_gpio < 0) {
		aw210xx->vbled_enable_gpio = -1;
		AW_ERR("no vbled enable gpio provided, HW enable unsupported\n");
//		return ret;
	}

	ret = of_property_read_u32(np, "aw210xx_led_id",
			&aw210xx->aw210xx_led_id);
	if (ret < 0) {
		AW_ERR("led_groups_num is not set, set led_groups_num = 2\n");
		aw210xx->aw210xx_led_id = 0;
	}

	ret = of_property_read_u32(np, "led_groups_num",
			&aw210xx->led_groups_num);
	if (ret < 0) {
		AW_ERR("led_groups_num is not set, set led_groups_num = 2\n");
		aw210xx->led_groups_num = 2;
	}

	ret = of_property_read_u32_array(np, "led_allocation_order", led_order, aw210xx->led_groups_num);
	for (i = 0; i < LED_MAX_NUM; i++) {
		aw210xx->led_allocation_order[i] = i;
	}
	if (ret) {
		for (i = 0; i < aw210xx->led_groups_num; i++) {
			aw210xx->led_allocation_order[i] = i;
		}
		AW_ERR("led_allocation_order is not set, set led_allocation_order = 1,2,3,4\n");
	} else {
		for (i = 0; i < aw210xx->led_groups_num; i++) {
			aw210xx->led_allocation_order[i] = led_order[i];
		}
		AW_ERR("led_allocation_order is %d,%d,%d,%d,%d,%d,%d,%d\n", aw210xx->led_allocation_order[0] + 1, aw210xx->led_allocation_order[1] + 1,
			aw210xx->led_allocation_order[2] + 1, aw210xx->led_allocation_order[3] + 1,aw210xx->led_allocation_order[4] + 1,aw210xx->led_allocation_order[5] + 1,
			aw210xx->led_allocation_order[6] + 1,aw210xx->led_allocation_order[7] + 1);
	}

	ret = of_property_read_u32(np, "vbled_volt",
			&aw210xx->vbled_volt);
	if (ret < 0) {
		AW_ERR("vbled_volt is not set\n");
		aw210xx->vbled_volt = 0;
	}

	ret = of_property_read_u32(np, "osc_clk",
			&aw210xx->osc_clk);
	if (ret < 0) {
		AW_ERR("no osc_clk provided, osc clk unsupported\n");
		return ret;
	}

	ret = of_property_read_u32(np, "br_res",
			&aw210xx->br_res);
	if (ret < 0) {
		AW_ERR("brightness resolution unsupported\n");
		return ret;
	}

	ret = of_property_read_u32(np, "global_current_max",
			&aw210xx->glo_current_max);
	if (ret < 0) {
		AW_ERR("global current max resolution unsupported\n");
		return ret;
	}

	ret = of_property_read_u32(np, "global_current_min",
			&aw210xx->glo_current_min);
	if (ret < 0) {
		AW_ERR("global current min resolution unsupported\n");
		return ret;
	}

	ret = of_property_read_u32(np, "chipid",
			&aw210xx->chipid);
	if (ret < 0) {
		AW_ERR("chipid is not set, chip = 0 \n");
		aw210xx->chipid = 0;
	} else {
		aw210xx->chipid = ((aw210xx->chipid) & 0xFF);
		AW_ERR("chipid set in dts: %02x \n", aw210xx->chipid);
	}

	ret = of_property_read_u32(np, "color_cal",
			&aw210xx->color_cal);
	if (ret < 0) {
		AW_ERR("calibration unsupported\n");
		aw210xx->color_cal = 0;
	}

	aw210xx->trace_fault_support =
		of_property_read_bool(np, "oplus,trace-fault-support");
	OPLUS_LED_DCS_LOG("trace-fault-support set to %d\n",
		aw210xx->trace_fault_support);

	return 0;
}




/******************************************************
 *
 * i2c driver
 *
 ******************************************************/
/* Special probe return: enter detect-only registration path. */
#define AW210XX_PROBE_DETECT_ONLY	1

static int aw210xx_probe_request_gpios(struct aw210xx *aw210xx)
{
	int ret;

	if (gpio_is_valid(aw210xx->enable_gpio)) {
		ret = devm_gpio_request_one(aw210xx->dev, aw210xx->enable_gpio,
				GPIOF_OUT_INIT_LOW, "aw210xx_en");
		if (ret) {
			AW_ERR("enable gpio request failed\n");
			return ret;
		}
	}

	if (aw210xx->aw210xx_led_id != 0)
		return 0;

	if (gpio_is_valid(aw210xx->vbled_enable_gpio)) {
		ret = devm_gpio_request_one(aw210xx->dev, aw210xx->vbled_enable_gpio,
				GPIOF_OUT_INIT_LOW, "aw210xx_vbled_en");
		if (ret) {
			AW_ERR("vbled enable gpio request failed\n");
			return ret;
		}
	}
	return 0;
}

static void aw210xx_probe_setup_vbled(struct aw210xx *aw210xx)
{
	int ret;

	if (aw210xx->aw210xx_led_id != 0)
		return;

	/* vdd 3.3v */
	aw210xx->vbled = regulator_get(aw210xx->dev, "vbled");

	if (!aw210xx->vbled_volt || IS_ERR_OR_NULL(aw210xx->vbled)) {
		AW_ERR("Regulator vdd3v3 get failed\n");
		return;
	}

	AW_ERR("Regulator vbled volt set %u \n", aw210xx->vbled_volt);
	if (aw210xx->vbled_volt)
		ret = regulator_set_voltage(aw210xx->vbled, aw210xx->vbled_volt,
						aw210xx->vbled_volt);
	else
		ret = regulator_set_voltage(aw210xx->vbled, 3300000, 3300000);

	if (ret)
		AW_ERR("Regulator set_vtg failed vdd rc = %d\n", ret);
}

/*
 * Read chipid when unset. On failure may request detect-only
 * (return AW210XX_PROBE_DETECT_ONLY) if GPIO detect is supported.
 */
static int aw210xx_probe_identify(struct aw210xx *aw210xx,
				  struct device_node *np,
				  int num_leds, int has_group)
{
	struct aw210xx *group_aw210xx;
	int ret;

	if (aw210xx->chipid != 0)
		return 0;

	ret = aw210xx_read_chipid(aw210xx);
	if (ret >= 0)
		return 0;

	AW_ERR("aw210xx_read_chipid failed ret=%d\n", ret);
	if (has_group) {
		group_aw210xx = &aw210xx[num_leds];
		AW_LOG("IC not found, entering detect-only mode\n");
		group_aw210xx->dev = aw210xx->dev;
		group_aw210xx->breath_light_exist =
			aw210xx_detect_breath_light(group_aw210xx, np);
		if (group_aw210xx->led_gpio_detect_supported) {
			AW_LOG("led-gpio-detect-supported, entering detect-only mode\n");
			group_aw210xx->detect_only_mode = true;
			return AW210XX_PROBE_DETECT_ONLY;
		}
	}
	return ret;
}

static int aw210xx_probe_register_detect_only(struct aw210xx *aw210xx,
					      struct i2c_client *i2c,
					      int num_leds)
{
	struct aw210xx *group_aw210xx = &aw210xx[num_leds];
	int ret;

	if (aw210xx->aw210xx_led_id == 0)
		aw210xx_hw_enable(aw210xx, false);

	AW_LOG("detect-only mode: breath_light_exist=%d\n",
		group_aw210xx->breath_light_exist);

	group_aw210xx->cdev.name = "aw210xx_led";
	group_aw210xx->cdev.max_brightness = 0;
	group_aw210xx->cdev.brightness = 0;

	ret = led_classdev_register(&i2c->dev, &group_aw210xx->cdev);
	if (ret) {
		AW_ERR("detect-only: failed to register led_classdev, ret=%d\n",
			ret);
		return ret;
	}

	ret = sysfs_create_group(&group_aw210xx->cdev.dev->kobj,
		&aw210xx_detect_only_attribute_group);
	if (ret) {
		AW_ERR("detect-only: failed to create sysfs, ret=%d\n", ret);
		led_classdev_unregister(&group_aw210xx->cdev);
		return ret;
	}

	dev_set_drvdata(&i2c->dev, aw210xx);
	AW_LOG("detect-only mode: registered /sys/class/leds/aw210xx_led/led_gpio_detect\n");
	return 0;
}

/* Create LED/flow WQs and init abnormal-check + DCS fault report (chip0 only). */
static int aw210xx_probe_init_workqueues(struct aw210xx *aw210xx)
{
	struct aw210xx *ab;

	if (aw210xx->aw210xx_led_id != 0)
		return 0;

	aw210xx_hw_enable(aw210xx, false);

	aw210xx->aw210_led_wq = create_singlethread_workqueue("aw210_led_workqueue");
	if (!aw210xx->aw210_led_wq) {
		dev_err(aw210xx->dev, "aw210_led_workqueue error\n");
		return -ENOMEM;
	}
	aw210xx->aw210_led_flow = create_singlethread_workqueue("flow_led_workqueue");
	if (!aw210xx->aw210_led_flow) {
		dev_err(aw210xx->dev, "flow_led_workqueue error\n");
		destroy_workqueue(aw210xx->aw210_led_wq);
		aw210xx->aw210_led_wq = NULL;
		return -ENOMEM;
	}
	INIT_DELAYED_WORK(&aw210xx->aw210_led_work, aw210_work_func);
	INIT_DELAYED_WORK(&aw210xx->flow_led_work, flow_work_func);

	ab = aw210xx;
	if (aw210xx->groups_num > 0)
		ab = &aw210xx[aw210xx->num_leds];
	ab->check_period = AW210XX_CHECK_PERIOD_MS;
	WRITE_ONCE(ab->abnormal_reset_check_enabled, false);
	WRITE_ONCE(ab->system_suspended, false);
	ab->trace_fault_support = aw210xx->trace_fault_support;
	INIT_DELAYED_WORK(&ab->abnormal_reset_check_work,
			abnormal_reset_check_work_func);
	oplus_led_fault_init(ab);

	return 0;
}

/*
 * Chip0: vbled + optional pre-i2c GPIO detect-only, then hw enable.
 * Returns AW210XX_PROBE_DETECT_ONLY if detect-only already registered.
 */
static int aw210xx_probe_hw_prepare(struct aw210xx *aw210xx,
				    struct i2c_client *i2c,
				    struct device_node *np,
				    int num_leds, int has_group)
{
	int ret;

	if (aw210xx->aw210xx_led_id != 0)
		return 0;

	aw210xx_probe_setup_vbled(aw210xx);

	if (has_group) {
		struct aw210xx *group_aw210xx = &aw210xx[num_leds];

		group_aw210xx->dev = aw210xx->dev;
		group_aw210xx->breath_light_exist =
			aw210xx_detect_breath_light(group_aw210xx, np);
		AW_LOG("pre-i2c breath_light_exist=%d\n",
			group_aw210xx->breath_light_exist);
		if (group_aw210xx->breath_light_exist == 0) {
			group_aw210xx->detect_only_mode = true;
			ret = aw210xx_probe_register_detect_only(aw210xx,
					i2c, num_leds);
			if (ret)
				return ret;
			return AW210XX_PROBE_DETECT_ONLY;
		}
	}

	aw210xx_hw_enable(aw210xx, true);
	return 0;
}

static void aw210xx_unregister_led_triggers(int count)
{
	int i;

	for (i = 0; i < count; i++)
		led_trigger_unregister(&aw210xx_led_trigger[i]);
}

/*
 * led_default is set only after all triggers are registered. Use it as the
 * "fully registered" flag so cleanup/remove never unregister a trigger that
 * was not added to the kernel list.
 */
static void aw210xx_probe_unregister_triggers(struct aw210xx *aw210xx)
{
	if (!aw210xx || aw210xx->aw210xx_led_id != 0)
		return;
	if (led_default != aw210xx)
		return;

	aw210xx_unregister_led_triggers(LEDMODE_MAX_NUM);
	led_default = NULL;
}

static int aw210xx_probe_register_triggers(struct aw210xx *aw210xx)
{
	int i, ret;

	if (aw210xx->aw210xx_led_id != 0)
		return 0;

	for (i = 0; i < LEDMODE_MAX_NUM; i++) {
		ret = led_trigger_register(&aw210xx_led_trigger[i]);
		if (ret < 0) {
			dev_err(aw210xx->dev, "register %d trigger fail\n", i);
			aw210xx_unregister_led_triggers(i);
			return ret;
		}
	}
	led_default = aw210xx;
	return 0;
}

static void aw210xx_probe_cleanup(struct aw210xx *aw210xx,
				  struct i2c_client *i2c)
{
	aw210xx_probe_unregister_triggers(aw210xx);
	if (aw210xx->groups_num > 0)
		aw210xx_group_deinit(aw210xx, &aw210xx[aw210xx->num_leds]);
	devm_kfree(&i2c->dev, aw210xx);
}

static int aw210xx_i2c_probe(struct i2c_client *i2c)
{
	struct aw210xx *aw210xx;
	struct device_node *np = i2c->dev.of_node;
	int ret, num_leds = 0, has_group = 0, i = 0;
	struct device_node *child;

	if (oplus_boot_mode_is_power_off_charging()) {
		AW_LOG("boot_mode is power_off_charging skip probe");
		return 0;
	}

	AW_LOG("enter\n");

	for_each_child_of_node(np, child) {
		if (of_node_name_prefix(child, "oplus,group-"))
			has_group = 1;
		else
			num_leds++;
	}
	if (!num_leds) {
		return -EINVAL;
	}

	if (!i2c_check_functionality(i2c->adapter, I2C_FUNC_I2C)) {
		AW_ERR("check_functionality failed\n");
		return -EIO;
	}

	aw210xx = devm_kzalloc(&i2c->dev,
			sizeof(struct aw210xx) * (num_leds + has_group),
			GFP_KERNEL);
	if (aw210xx == NULL)
		return -ENOMEM;

	load_num ++;
	aw210xx->dev = &i2c->dev;
	aw210xx->i2c = i2c;
	aw210xx->num_leds = num_leds;
	i2c_set_clientdata(i2c, aw210xx);
	aw210xx->rgb_isnk_on = 0;
	aw210xx->power_change_state = 0;
	mutex_init(&aw210xx->lock);
	// aw210xx->boot_mode = get_boot_mode();

	/* aw210xx parse device tree */
	if (np) {
		ret = aw210xx_parse_dt(&i2c->dev, aw210xx, np);
		if (ret) {
			AW_ERR("failed to parse device tree node\n");
			goto err_parse_dt;
		}
	}

	ret = aw210xx_probe_request_gpios(aw210xx);
	if (ret)
		goto err_gpio_request;

	ret = aw210xx_probe_hw_prepare(aw210xx, i2c, np, num_leds, has_group);
	if (ret == AW210XX_PROBE_DETECT_ONLY)
		return 0;
	if (ret)
		goto err_parse_dt;

	ret = aw210xx_probe_identify(aw210xx, np, num_leds, has_group);
	if (ret == AW210XX_PROBE_DETECT_ONLY) {
		ret = aw210xx_probe_register_detect_only(aw210xx, i2c, num_leds);
		if (ret)
			goto err_parse_dt;
		return 0;
	}
	if (ret < 0)
		goto err_id;

	dev_set_drvdata(&i2c->dev, aw210xx);

	ret = aw210xx_parse_led_cdev(aw210xx, np);
	if (ret < 0) {
		AW_ERR("error creating led class dev\n");
		goto err_sysfs;
	}

	ret = aw210xx_probe_register_triggers(aw210xx);
	if (ret < 0) {
		aw210xx_led_err_handle(aw210xx, num_leds);
		goto err_sysfs;
	}

	/* group led_classdev: DT parse + register */
	if (aw210xx->aw210xx_led_id == 0 && has_group) {
		ret = aw210xx_group_init(aw210xx, &aw210xx[num_leds], np);
		if (ret < 0) {
			AW_ERR("aw210xx_group_init failed ret=%d\n", ret);
			goto err_sysfs;
		}
	}

//	aw210xx_led_init(aw210xx);
	aw210xx->light_sensor_state = 1;
	ret = aw210xx_probe_init_workqueues(aw210xx);
	if (ret)
		goto err_parse_dt;

	effect_state.cur_effect = -1;
	effect_state.prev_effect = -1;
	for (i = 0; i < AW210XX_LED_MAXMODE; i++) {
		effect_state.state[i] = 0;
		effect_state.data[i] = 0;
	}
	AW_LOG("led[%d]:probe completed!\n", aw210xx->aw210xx_led_id);
	return 0;

err_sysfs:
err_id:
	if (aw210xx->aw210xx_led_id == 0)
		aw210xx_hw_enable(aw210xx, false);
err_gpio_request:
err_parse_dt:
	aw210xx_probe_cleanup(aw210xx, i2c);
	return ret;
}

static void aw210xx_i2c_remove(struct i2c_client *i2c)
{
	struct aw210xx *aw210xx = i2c_get_clientdata(i2c);
	struct aw210xx *ab;

	AW_LOG("enter\n");
	if (aw210xx->aw210xx_led_id == 0) {
		ab = aw210xx_abnormal_check_owner(aw210xx);
		WRITE_ONCE(ab->system_suspended, true);
		WRITE_ONCE(ab->abnormal_reset_check_enabled, false);
		cancel_delayed_work_sync(&aw210xx->aw210_led_work);
		cancel_delayed_work_sync(&aw210xx->flow_led_work);
		cancel_delayed_work_sync(&ab->abnormal_reset_check_work);
		oplus_led_fault_deinit(ab);
		aw210xx_probe_unregister_triggers(aw210xx);
	}
	if (aw210xx->groups_num > 0)
		aw210xx_group_deinit(aw210xx, &aw210xx[aw210xx->num_leds]);
	sysfs_remove_group(&aw210xx->cdev.dev->kobj, &aw210xx_attribute_group);
	led_classdev_unregister(&aw210xx->cdev);
	if (gpio_is_valid(aw210xx->enable_gpio))
		gpio_free(aw210xx->enable_gpio);
	if (gpio_is_valid(aw210xx->vbled_enable_gpio))
		gpio_free(aw210xx->vbled_enable_gpio);
	mutex_destroy(&aw210xx->pdata->led->lock);
	devm_kfree(&i2c->dev, aw210xx);
	aw210xx = NULL;
	return;
}

static const struct i2c_device_id aw210xx_i2c_id[] = {
	{AW210XX_I2C_NAME, 0},
	{}
};

MODULE_DEVICE_TABLE(i2c, aw210xx_i2c_id);

static const struct of_device_id aw210xx_dt_match[] = {
	{.compatible = "awinic,aw210xx_led"},
	{}
};

/* Scheme R2: unified quiesce/restore for system suspend (S1+S4). */
static void aw210xx_runtime_quiesce(struct aw210xx *aw)
{
	struct aw210xx *base;
	struct aw210xx *g;
	struct aw210xx *grp;
	int i;

	if (!aw || aw->aw210xx_led_id != 0)
		return;

	base = i2c_get_clientdata(aw->i2c);
	if (!base)
		return;

	g = aw210xx_abnormal_check_owner(base);
	WRITE_ONCE(g->system_suspended, true);
	WRITE_ONCE(g->abnormal_reset_check_enabled, false);

	/*
	 * Flag first so in-flight workers hit sys_bus_blocked and do not rearm;
	 * then sync-cancel so no I2C remains after return.
	 */
	cancel_delayed_work_sync(&g->abnormal_reset_check_work);

	/* Legacy ESD/flow WQs are INIT'd only on chip0 base. */
	cancel_delayed_work_sync(&base->aw210_led_work);
	cancel_delayed_work_sync(&base->flow_led_work);

	for (i = 0; i < base->num_leds; i++) {
		cancel_delayed_work_sync(&base[i].breath_work);
		cancel_work_sync(&base[i].brightness_work);
	}

	if (base->groups_num > 0) {
		grp = &base[base->num_leds];
		aw210xx_group_stop_effect_flow(grp);
		aw210xx_music_stop(grp);
	}

	AW_LOG("runtime_quiesce: I2C works stopped, system_suspended=1\n");
}

static void aw210xx_runtime_restore(struct aw210xx *aw)
{
	struct aw210xx *base;
	struct aw210xx *g;
	bool need_legacy_esd;

	if (!aw || aw->aw210xx_led_id != 0)
		return;

	base = i2c_get_clientdata(aw->i2c);
	if (!base)
		return;

	g = aw210xx_abnormal_check_owner(base);
	WRITE_ONCE(g->system_suspended, false);
	/*
	 * Only restart diagnostic check when chip is still powered.
	 * SW frame effects stay stopped until userspace re-applies; HW breath
	 * continues on-chip without needing work restart.
	 */
	if (g->hw_enabled && g->check_period > 0)
		aw210xx_abnormal_check_kick(aw);

	/*
	 * Legacy ESD (aw210_led_work): quiesce sync-cancelled the self-rearm
	 * chain. Requeue only when chip is on and any RGB channel is still lit
	 * (same ledbri[] intent as brightness start/stop). Must run after
	 * system_suspended=0 so the first fire does not bail without rearm.
	 */
	need_legacy_esd = g->hw_enabled &&
			  (ledbri[0] || ledbri[1] || ledbri[2]) &&
			  base->aw210_led_wq;
	if (need_legacy_esd) {
		queue_delayed_work(base->aw210_led_wq, &base->aw210_led_work,
				   LED_ESD_WORK_TIME * HZ);
		workqueue_flag = 1;
		AW_LOG("runtime_restore: requeue aw210_led_work\n");
	} else if (workqueue_flag) {
		workqueue_flag = 0;
		AW_LOG("runtime_restore: clear stale workqueue_flag\n");
	}

	AW_LOG("runtime_restore: system_suspended=0 hw_enabled=%d\n",
		g->hw_enabled);
}

/* R2: stop all driver I2C activity across system suspend/s2idle. */
static int aw210xx_suspend(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct aw210xx *aw = i2c_get_clientdata(client);

	aw210xx_runtime_quiesce(aw);
	return 0;
}

static int aw210xx_resume(struct device *dev)
{
	struct i2c_client *client = to_i2c_client(dev);
	struct aw210xx *aw = i2c_get_clientdata(client);

	aw210xx_runtime_restore(aw);
	return 0;
}

static const struct dev_pm_ops aw210xx_pm_ops = {
	.suspend = aw210xx_suspend,
	.resume = aw210xx_resume,
};

static struct i2c_driver aw210xx_i2c_driver = {
	.driver = {
		.name = AW210XX_I2C_NAME,
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(aw210xx_dt_match),
		.pm = &aw210xx_pm_ops,
		},
	.probe = aw210xx_i2c_probe,
	.remove = aw210xx_i2c_remove,
	.id_table = aw210xx_i2c_id,
};

static int __init aw210xx_i2c_init(void)
{
	int ret = 0;
	AW_LOG("enter, aw210xx driver version %s\n", AW210XX_DRIVER_VERSION);

	ret = i2c_add_driver(&aw210xx_i2c_driver);
	if (ret) {
		AW_ERR("failed to register aw210xx driver!\n");
		return ret;
	}

	return 0;
}
module_init(aw210xx_i2c_init);

static void __exit aw210xx_i2c_exit(void)
{
	i2c_del_driver(&aw210xx_i2c_driver);
}
module_exit(aw210xx_i2c_exit);

MODULE_DESCRIPTION("AW210XX LED Driver");
MODULE_LICENSE("GPL v2");
