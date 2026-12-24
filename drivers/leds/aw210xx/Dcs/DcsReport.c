// SPDX-License-Identifier: GPL-2.0
/*
 * DcsReport.c - LED DCS fault report
 *
 * IC-agnostic upload path. Keep schema identical to aw22xxx.
 * Fields N/A on a given IC are reported as 0.
 */

#include <linux/device.h>
#include <linux/leds.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>

/* Skip effect/algo data in leds_aw210xx.h / reg.h — avoid duplicate symbols */
#define AW210XX_DCS_REPORT_C
#include "../leds_aw210xx.h"
#include "DcsReport.h"

#define CREATE_TRACE_POINTS
#include "trace_led_fault.h"

static struct led_fb_conf g_led_fb_conf[] = {
	{LED_WDT_ERR_ID,       "led_wdt_err",       SENSOR_DEVICE_TYPE},
	{LED_RESET_ERR_ID,     "led_reset_err",     SENSOR_DEVICE_TYPE},
	{LED_FUNCPME_ERR_ID,   "led_funcpme_err",   SENSOR_DEVICE_TYPE},
	{LED_I2C_ERR_ID,       "led_i2c_err",       SENSOR_DEVICE_TYPE},
	{LED_FW_ERR_ID,        "led_fw_err",        SENSOR_DEVICE_TYPE},
	{LED_GCR_CHECK_ERR_ID, "led_gcr_check_err", SENSOR_DEVICE_TYPE},
	{LED_ESD_CHECK_ERR_ID, "led_esd_check_err", SENSOR_DEVICE_TYPE},
};

static bool oplus_led_fault_rate_limit(struct aw210xx *aw210xx, uint16_t event_id)
{
	unsigned long current_boot_time = (unsigned long)ktime_get_boottime_seconds();
	bool ret = false;

	if (event_id >= MAX_LED_FAULT_EVENT_ID) {
		OPLUS_LED_DCS_ERR("invalid event_id %d\n", event_id);
		return false;
	}

	mutex_lock(&aw210xx->fault_report_lock);

	if (aw210xx->fault_report_period_start[event_id] == 0 ||
	    (current_boot_time - aw210xx->fault_report_period_start[event_id]) >=
	     FAULT_REPORT_PERIOD_SECONDS) {
		aw210xx->fault_report_period_start[event_id] = current_boot_time;
		aw210xx->fault_report_count[event_id] = 0;
		OPLUS_LED_DCS_LOG("event_id %d status reset\n", event_id);
	}

	if (aw210xx->fault_report_count[event_id] >= FAULT_REPORT_COUNT_LIMIT) {
		OPLUS_LED_DCS_LOG("event_id %d reached limit (5 times per 24h), ignored\n",
			event_id);
		ret = false;
	} else {
		aw210xx->fault_report_count[event_id]++;
		OPLUS_LED_DCS_LOG("event_id %d count: %d\n", event_id,
			aw210xx->fault_report_count[event_id]);
		ret = true;
	}

	mutex_unlock(&aw210xx->fault_report_lock);
	return ret;
}

static void oplus_led_fault_get_group_effect(struct aw210xx *aw210xx,
	int *group_id, int *effect_id)
{
	*group_id = 0;
	*effect_id = 0;
	if (!aw210xx || !aw210xx->group_info_list || aw210xx->groups_num <= 0)
		return;
	if (aw210xx->group_id < 0 || aw210xx->group_id >= aw210xx->groups_num)
		return;

	*group_id = aw210xx->group_id;
	*effect_id = aw210xx->group_info_list[*group_id].effect_id;
}

/* Format snapshot into DCS reg_info string (no I2C) */
static void oplus_led_fault_format_reg_info(const struct aw210xx_fault_regs *r,
					   char *buf, size_t buf_size)
{
	if (!r || !buf || !buf_size)
		return;

	snprintf(buf, buf_size,
		"20:%02x 21:%02x 22:%02x 23:%02x 46:%02x 47:%02x 48:%02x "
		"58:%02x 5E:%02x 60:%02x 80:%02x 86:%02x 87:%02x "
		"88:%02x 89:%02x 8A:%02x 8B:%02x",
		r->r20, r->r21, r->r22, r->r23, r->r46, r->r47, r->r48,
		r->r58, r->r5e, r->r60, r->r80, r->r86, r->r87,
		r->r88, r->r89, r->r8a, r->r8b);
}

void oplus_led_fault_report_work(struct work_struct *work)
{
	struct aw210xx *aw210xx = container_of(work, struct aw210xx,
		fault_report_work);
	struct aw210xx_fault_item item;
	int i;
	int index;

	/* Drain queue: each enqueued fault is reported once, in order */
	while (true) {
		mutex_lock(&aw210xx->fault_report_lock);
		if (aw210xx->fault_queue_count == 0) {
			mutex_unlock(&aw210xx->fault_report_lock);
			break;
		}
		item = aw210xx->fault_queue[aw210xx->fault_queue_head];
		aw210xx->fault_queue_head =
			(aw210xx->fault_queue_head + 1) % AW210XX_FAULT_QUEUE_DEPTH;
		aw210xx->fault_queue_count--;
		mutex_unlock(&aw210xx->fault_report_lock);

		index = -1;
		for (i = 0; i < ARRAY_SIZE(g_led_fb_conf); i++) {
			if (g_led_fb_conf[i].event_id == item.event_id) {
				index = i;
				break;
			}
		}
		if (index == -1) {
			OPLUS_LED_DCS_ERR("unknown event_id %d\n", item.event_id);
			continue;
		}

		trace_led_fault((long)ktime_get_real_seconds(),
				LED_FAULT_APP_ID,
				LED_FAULT_LOG_TAG,
				g_led_fb_conf[index].fb_event_id,
				g_led_fb_conf[index].fb_field,
				item.reg_reset_cnt,
				0,	/* funcpme_irq_count: N/A when IC has no IRQ */
				0,	/* wtd_irq_count: N/A when IC has no IRQ */
				0,	/* fw_ver: N/A when IC has no MCU fw */
				item.effect_id,
				item.group_id,
				item.reg_info);

		OPLUS_LED_DCS_LOG("trace_led_fault log_type=%s reg_reset_cnt=%u effect_id=%d group_id=%d reg_info=%s\n",
			g_led_fb_conf[index].fb_field,
			item.reg_reset_cnt,
			item.effect_id, item.group_id, item.reg_info);
	}
}

void oplus_handle_led_fault(struct aw210xx *aw210xx, int event_id, bool force,
			    const struct aw210xx_fault_regs *regs)
{
	struct aw210xx_fault_regs snap;
	struct aw210xx_fault_item item;
	int group_id = 0, effect_id = 0;

	if (!aw210xx)
		return;

	if (!aw210xx->trace_fault_support) {
		OPLUS_LED_DCS_LOG("trace-fault-support is not supported, skip reporting\n");
		return;
	}
	if (!force) {
		if (!oplus_led_fault_rate_limit(aw210xx, event_id))
			return;
	}

	/* Reuse caller snapshot when present (avoids duplicate I2C on ESD fail) */
	if (!regs) {
		aw210xx_fault_regs_read(aw210xx, &snap, true);
		regs = &snap;
	}

	memset(&item, 0, sizeof(item));
	item.event_id = event_id;
	oplus_led_fault_get_group_effect(aw210xx, &group_id, &effect_id);
	item.group_id = group_id;
	item.effect_id = effect_id;
	item.reg_reset_cnt = aw210xx->abnormal_reset_check_count;
	oplus_led_fault_format_reg_info(regs, item.reg_info, sizeof(item.reg_info));

	mutex_lock(&aw210xx->fault_report_lock);
	if (aw210xx->fault_queue_count >= AW210XX_FAULT_QUEUE_DEPTH) {
		mutex_unlock(&aw210xx->fault_report_lock);
		OPLUS_LED_DCS_ERR("fault queue full, drop event_id %d\n", event_id);
		return;
	}
	aw210xx->fault_queue[aw210xx->fault_queue_tail] = item;
	aw210xx->fault_queue_tail =
		(aw210xx->fault_queue_tail + 1) % AW210XX_FAULT_QUEUE_DEPTH;
	aw210xx->fault_queue_count++;
	mutex_unlock(&aw210xx->fault_report_lock);

	schedule_work(&aw210xx->fault_report_work);
}

void oplus_led_fault_init(struct aw210xx *aw210xx)
{
	if (!aw210xx)
		return;

	mutex_init(&aw210xx->fault_report_lock);
	aw210xx->fault_queue_head = 0;
	aw210xx->fault_queue_tail = 0;
	aw210xx->fault_queue_count = 0;
	INIT_WORK(&aw210xx->fault_report_work, oplus_led_fault_report_work);
}

void oplus_led_fault_deinit(struct aw210xx *aw210xx)
{
	if (!aw210xx)
		return;

	cancel_work_sync(&aw210xx->fault_report_work);
	mutex_destroy(&aw210xx->fault_report_lock);
}

static ssize_t abnormal_reset_count_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	struct aw210xx *owner = aw210xx_abnormal_check_owner(aw210xx);

	return snprintf(buf, PAGE_SIZE, "%u\n",
		owner ? owner->abnormal_reset_check_count : 0);
}

static ssize_t abnormal_reset_count_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t len)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	struct aw210xx *owner = aw210xx_abnormal_check_owner(aw210xx);
	unsigned int databuf[1] = {0};
	int ret;

	if (!owner)
		return -ENODEV;

	ret = sscanf(buf, "%u", &databuf[0]);
	if (ret != 1)
		return -EINVAL;

	OPLUS_LED_DCS_LOG("update abnormal_reset_check_count from %u to %u\n",
		owner->abnormal_reset_check_count, databuf[0]);
	owner->abnormal_reset_check_count = databuf[0];
	return len;
}

static ssize_t oplus_led_fault_print_summary(struct aw210xx *owner, char *buf,
	size_t size, int group_id, int effect_id,
	u8 reg_gcr, u8 reg_gccr, u8 reg_abmcfg, u8 reg_gcfg, u8 reg_reset)
{
	return scnprintf(buf, size,
		"--- LED Fault Report Info ---\n"
		"Trace Fault Support: %d\n"
		"Abnormal Reset Count: %u\n"
		"GCR Abnormal Count: %u\n"
		"ESD Abnormal Count: %u\n"
		"Current Group ID: %d\n"
		"Current Effect ID: %d\n"
		"REG_GCR(0x20): 0x%02x\n"
		"REG_GCCR(0x58): 0x%02x\n"
		"REG_ABMCFG(0x80): 0x%02x\n"
		"REG_GCFG(0x8B): 0x%02x\n"
		"REG_RESET(0x70): 0x%02x\n",
		owner->trace_fault_support,
		owner->abnormal_reset_check_count,
		owner->gcr_abnormal_count,
		owner->esd_abnormal_count,
		group_id, effect_id,
		reg_gcr, reg_gccr, reg_abmcfg, reg_gcfg, reg_reset);
}

static ssize_t led_fault_test_show(struct device *dev,
	struct device_attribute *attr, char *buf)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	struct aw210xx *owner = aw210xx_abnormal_check_owner(aw210xx);
	unsigned int fault_counts[MAX_LED_FAULT_EVENT_ID];
	unsigned char regs[5] = {0};
	int group_id = 0, effect_id = 0, i, j;
	ssize_t len;

	if (!owner)
		return -ENODEV;

	(void)aw210xx_i2c_read(owner, AW210XX_REG_GCR, &regs[0]);
	(void)aw210xx_i2c_read(owner, AW210XX_REG_GCCR, &regs[1]);
	(void)aw210xx_i2c_read(owner, AW210XX_REG_ABMCFG, &regs[2]);
	(void)aw210xx_i2c_read(owner, AW210XX_REG_GCFG, &regs[3]);
	(void)aw210xx_i2c_read(owner, AW210XX_REG_RESET, &regs[4]);
	oplus_led_fault_get_group_effect(owner, &group_id, &effect_id);

	mutex_lock(&owner->fault_report_lock);
	for (i = 0; i < MAX_LED_FAULT_EVENT_ID; i++)
		fault_counts[i] = owner->fault_report_count[i];
	mutex_unlock(&owner->fault_report_lock);

	len = oplus_led_fault_print_summary(owner, buf, PAGE_SIZE,
		group_id, effect_id, regs[0], regs[1], regs[2], regs[3], regs[4]);
	len += scnprintf(buf + len, PAGE_SIZE - len,
		"--- Fault Report Counts (24h period) ---\n");
	for (i = 1; i < MAX_LED_FAULT_EVENT_ID; i++) {
		const char *err_name = "Unknown";

		for (j = 0; j < ARRAY_SIZE(g_led_fb_conf); j++) {
			if (g_led_fb_conf[j].event_id == i) {
				err_name = g_led_fb_conf[j].fb_field;
				break;
			}
		}
		len += scnprintf(buf + len, PAGE_SIZE - len,
			"Event ID %d (%s): %u\n", i, err_name, fault_counts[i]);
	}

	return len;
}

static ssize_t led_fault_test_store(struct device *dev,
	struct device_attribute *attr, const char *buf, size_t count)
{
	struct led_classdev *led_cdev = dev_get_drvdata(dev);
	struct aw210xx *aw210xx = container_of(led_cdev, struct aw210xx, cdev);
	struct aw210xx *owner = aw210xx_abnormal_check_owner(aw210xx);
	unsigned int val = 0;
	int ret;

	if (!owner)
		return -ENODEV;

	ret = kstrtouint(buf, 0, &val);
	if (ret < 0) {
		OPLUS_LED_DCS_ERR("input data invalid!\n");
		return ret;
	}
	if (val < LED_WDT_ERR_ID || val >= MAX_LED_FAULT_EVENT_ID) {
		OPLUS_LED_DCS_ERR("invalid event_id %u, must be between %d and %d\n",
			val, LED_WDT_ERR_ID, MAX_LED_FAULT_EVENT_ID - 1);
		return -EINVAL;
	}
	OPLUS_LED_DCS_LOG("triggering led fault report test for event_id = %u\n", val);

	oplus_handle_led_fault(owner, (uint16_t)val, true, NULL);

	return count;
}

DEVICE_ATTR_RW(abnormal_reset_count);
DEVICE_ATTR_RW(led_fault_test);
