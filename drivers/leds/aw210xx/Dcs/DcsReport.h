/* SPDX-License-Identifier: GPL-2.0 */
/*
 * LED DCS fault report (IC-agnostic upload path)
 * Keep TRACE_EVENT(led_fault) schema identical to aw22xxx / DCS.
 */
#ifndef _LED_DCS_REPORT_H_
#define _LED_DCS_REPORT_H_

#include <linux/device.h>
#include <linux/printk.h>
#include <linux/workqueue.h>

#define OPLUS_LED_DCS_TAG	"OPLUS_LED_DCS"

#define OPLUS_LED_DCS_LOG(fmt, args...) \
	pr_info("[%s][%s] %s %d: " fmt, AW210XX_I2C_NAME, OPLUS_LED_DCS_TAG, \
		__func__, __LINE__, ##args)
#define OPLUS_LED_DCS_ERR(fmt, args...) \
	pr_err("[%s][%s] %s %d: " fmt, AW210XX_I2C_NAME, OPLUS_LED_DCS_TAG, \
		__func__, __LINE__, ##args)

struct aw210xx;
struct aw210xx_fault_regs;

void oplus_handle_led_fault(struct aw210xx *aw210xx, int event_id, bool force,
			    const struct aw210xx_fault_regs *regs);
void oplus_led_fault_report_work(struct work_struct *work);
void oplus_led_fault_init(struct aw210xx *aw210xx);
void oplus_led_fault_deinit(struct aw210xx *aw210xx);

/* Helpers owned by leds_aw210xx.c, used by DCS report module */
int aw210xx_i2c_read(struct aw210xx *aw210xx,
		unsigned char reg_addr, unsigned char *reg_data);
void aw210xx_fault_regs_read(struct aw210xx *aw210xx,
			     struct aw210xx_fault_regs *regs,
			     bool with_ot_uv);
struct aw210xx *aw210xx_abnormal_check_owner(struct aw210xx *aw);

extern struct device_attribute dev_attr_abnormal_reset_count;
extern struct device_attribute dev_attr_led_fault_test;

#endif /* _LED_DCS_REPORT_H_ */
