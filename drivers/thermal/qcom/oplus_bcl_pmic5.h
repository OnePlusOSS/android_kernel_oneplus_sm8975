/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2018-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#ifndef _OPLUS_BCL_PMIC5_H_
#define _OPLUS_BCL_PMIC5_H_

#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include <linux/notifier.h>
#include <linux/proc_fs.h>
#include <linux/types.h>

struct bcl_device;
struct file;
struct timeval;

/*
 * Mirror definitions from qti_bcl_pmic5.c for OPLUS code that dereferences
 * bcl_perph->desc. Layout must stay identical to the QTI struct bcl_desc.
 */
enum {
	BCLBIG_COMP_VCMP_L0_THR,
	BCLBIG_COMP_VCMP_L1_THR,
	BCLBIG_COMP_VCMP_L2_THR,
	REG_MAX,
};

struct bcl_desc {
	bool vadc_type;
	u32 vbat_regs[REG_MAX];
	bool vbat_zone_enabled;
	u32 vcmp_thresh_base;
	u32 vcmp_thresh_max;
	u32 ibat_scaling_factor;
	u32 ibat_thresh_scaling_factor;
};

/* OPLUS specific enums and structures */

enum {
	PMIC_SUBTYPE_PMH0101,
	PMIC_SUBTYPE_PMIH010X,
	PMIC_SUBTYPE_PM8550,
	PMIC_SUBTYPE_MAX,
};

#define BCL_VBAT_CYCLE_THRESH_LOW	200
#define BCL_VBAT_CYCLE_THRESH_MID	500
#define BCL_VBAT_CYCLE_THRESH_HIGH	1000

/* Cycle compensation range indices */
#define BCL_CYCLE_COMPENSATION_RANGE_LOW        0   /* cycle < 200 */
#define BCL_CYCLE_COMPENSATION_RANGE_MID_LOW    1   /* 200 <= cycle < 500 */
#define BCL_CYCLE_COMPENSATION_RANGE_MID_HIGH   2   /* 500 <= cycle < 1000 */
#define BCL_CYCLE_COMPENSATION_RANGE_HIGH       3   /* cycle >= 1000 */

struct dynamic_vbat_data {
	int temp;
	int vbat_mv_lv0;
	int vbat_mv_lv1;
	int vbat_mv_lv2;
};

struct dynamic_vbat_data_compensation {
    int temp;
    int vbat_mv_200_500_compensation;
    int vbat_mv_500_1000_compensation;
    int vbat_mv_over_1000_compensation;
};


/* Global variables */
extern struct proc_dir_entry *oplus_bcl_stat;

#define BCL_SIMULATE_INPUT_MAX		16
#define BCL_SIMULATE_PMIC_LEVEL_ARG_CNT	2  /* sscanf "id:level" field count */

#define BCL_IRQ_L0	0x1
#define BCL_IRQ_L1	0x2
#define BCL_IRQ_L2	0x4

/* OPLUS track: max PMIC instances (independent of qcom MAX_PERPH_COUNT) */
#define BCL_MAX_PMIC_DEVICES	3

/* OPLUS APIs called from bcl_pmic5.c */
int get_pmic_subtype(struct bcl_device *bcl);
void oplus_bcl_parse_dt(struct platform_device *pdev, struct bcl_device *bcl);
void oplus_bcl_irq_track(struct bcl_device *bcl, unsigned int irq_status);
void oplus_bcl_probe_post(struct platform_device *pdev, struct bcl_device *bcl);
void do_gettimeofday(struct timeval *tv);
int battery_supply_callback(struct notifier_block *nb, unsigned long event, void *data);
void bcl_vbat_check(struct work_struct *work);
void pmh0101_bcl_vbat_check(struct work_struct *work);
void bcl_restore_vbat_config_from_backup(struct work_struct *work);
void bcl_auto_restore_vbat_config_from_backup(struct work_struct *work);
void bcl_get_dynamic_vbat_data(struct platform_device *pdev, struct bcl_device *bcl_perph);
void bcl_get_dynamic_vbat_cycle_compensation(struct platform_device *pdev, struct bcl_device *bcl_perph);

/* proc_ops structures */
extern const struct proc_ops proc_bcl_count;
extern const struct proc_ops dynamic_vbat_proc_ops;

/* OPLUS-specific probe initialization */
void oplus_bcl_probe_init(struct platform_device *pdev, struct bcl_device *bcl_perph);


#endif /* _OPLUS_BCL_PMIC5_H_ */

