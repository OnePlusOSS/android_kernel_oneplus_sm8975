/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/debugfs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/sched/clock.h>
#include <linux/thermal.h>

#define BPM_CLR_OFFSET 0xA1
#define MAX_BCL_LVL_COUNT 3
#define BCL_HISTORY_COUNT     10
#define BCL_STATS_NAME_LENGTH 30
#ifndef OPLUS_FEATURE_CHG_BASIC
#define OPLUS_FEATURE_CHG_BASIC
#endif

enum bcl_dev_type {
	BCL_IBAT_LVL0,
	BCL_IBAT_LVL1,
	BCL_VBAT_LVL0,
	BCL_VBAT_LVL1,
	BCL_VBAT_LVL2,
	BCL_LVL0,
	BCL_LVL1,
	BCL_LVL2,
	BCL_2S_IBAT_LVL0,
	BCL_2S_IBAT_LVL1,
	BCL_TYPE_MAX,
};

struct bcl_device;

struct bcl_data_history {
	uint32_t vbat;
	uint32_t ibat;
	unsigned long long trigger_ts;
	unsigned long long clear_ts;
};

struct bcl_bpm_stats {
	int16_t max_ibat_adc;
	int16_t sync_vbat_adc;
	int16_t min_vbat_adc;
	int16_t sync_ibat_adc;
	uint8_t lvl0_cnt;
	uint8_t lvl1_cnt;
	uint8_t lvl2_cnt;
	int32_t max_ibat;
	int32_t sync_vbat;
	int32_t min_vbat;
	int32_t sync_ibat;
} __packed;

struct bcl_lvl_stats {
	uint32_t counter;
	uint32_t self_cleared_counter;
	bool trigger_state;
	unsigned long long max_mitig_ts;
	unsigned long long max_mitig_latency;
	unsigned long long max_duration;
	unsigned long long total_duration;
	struct bcl_device	*bcl_dev;
	struct bcl_data_history bcl_history[BCL_HISTORY_COUNT];
};

#ifdef OPLUS_FEATURE_CHG_BASIC
#define BCL_LEVEL_MIN		0
#define BCL_LEVEL_MAX		2
#define BCL_LEVEL_NUM		(BCL_LEVEL_MAX - BCL_LEVEL_MIN + 1)
#define BCL_PMIC_ID_ALL		(-1)

/* Forward declarations - full definitions are in oplus_bcl.h */
struct dynamic_vbat_data;
struct dynamic_vbat_data_compensation;
struct thermal_zone_device;
struct thermal_trip;
struct power_supply;
/* Global variable - defined in bcl_pmic5.c */
extern struct blocking_notifier_head bcl_pmic5_notifier;
/* struct timeval definition - used by both native and OPLUS code */
struct timeval {
	long tv_sec;
	long tv_usec;
};
#endif
struct bcl_peripheral_data {
	int                     irq_num;
	int                     status_bit_idx;
	long			trip_thresh;
	int                     last_val;
	struct mutex            state_trans_lock;
	bool			irq_enabled;
	bool			irq_freed;
	enum bcl_dev_type	type;
	struct thermal_zone_device_ops ops;
	struct thermal_zone_device *tz_dev;
	struct bcl_device	*dev;
};

struct bcl_device {
	struct device			*dev;
	struct regmap			*regmap;
	uint16_t			fg_bcl_addr;
	uint8_t				dig_major;
	uint8_t				dig_minor;
	uint8_t				bcl_param_1;
	uint8_t				bcl_type;
	uint8_t				enable_bpm;
	void				*ipc_log;
	int				bcl_monitor_type;
	bool				ibat_ccm_enabled;
	bool				ibat_ccm_lando_enabled;
	bool				ibat_use_qg_adc;
	bool				no_bit_shift;
	uint32_t			ibat_ext_range_factor;
	struct mutex			stats_lock;
	struct bcl_bpm_stats		bpm_stats;
	unsigned long long		last_bpm_read_ts;
	unsigned long long		last_bpm_reset_ts;
	struct bcl_peripheral_data	param[BCL_TYPE_MAX];
	struct bcl_lvl_stats		stats[MAX_BCL_LVL_COUNT];
	const struct bcl_desc		*desc;
	struct notifier_block		nb;
#ifdef OPLUS_FEATURE_CHG_BASIC
	bool				support_track;
	int				id;
	int				level_count[BCL_LEVEL_NUM];
	bool				support_dynamic_vbat;
	bool			support_dynamic_vbat_compensation;
	struct dynamic_vbat_data	*dynamic_vbat_config;
	int				dynamic_vbat_config_count;
	struct dynamic_vbat_data_compensation *dynamic_vbat_compensation_config;
	int				dynamic_vbat_config_compensation_count;
	struct dynamic_vbat_data	*dynamic_vbat_data_backup;
	int				dynamic_vbat_data_backup_count;
	struct notifier_block		psy_nb;
	struct work_struct		vbat_check_work;
	struct delayed_work		vbat_manual_restore_work;
	struct delayed_work		vbat_auto_restore_work;
	bool				vbat_manual_restore_triggered;
	bool				vbat_auto_restore_triggered;
	struct proc_dir_entry		*dynamic_vbat_proc_entry;
	struct mutex			dynamic_vbat_lock;
	int				prev_temp_compensation_range;
	int				prev_cycle_compensation_range;
	int				vbat_manual_restore_delay_ms;
	int				vbat_auto_restore_delay_ms;
	struct power_supply		*batt_psy;
	int				pmic_type;
	int				dynamic_vbat_pre_range;
#endif
};

void bcl_stats_init(char *bcl_name, struct bcl_device *bcl_perph,
		     uint32_t stats_len);

void bcl_update_clear_stats(struct bcl_lvl_stats *bcl_stat);

void bcl_update_trigger_stats(struct bcl_lvl_stats *bcl_stat,
			int ibat, int vbat, unsigned long long trigger_ts);
int get_bpm_stats(struct bcl_device *bcl_dev, struct bcl_bpm_stats *bpm_stats);

#ifdef OPLUS_FEATURE_CHG_BASIC
/* Function declarations - functions defined in bcl_pmic5.c */
int bcl_write_register(struct bcl_device *bcl_perph, int16_t reg_offset, uint8_t data);
void convert_vbat_to_vcmp_val(const struct bcl_desc *desc, int vbat, int *val);
int bcl_write_vbat_tz(struct thermal_zone_device *tzd, const struct thermal_trip *trip, int temp);
#endif
