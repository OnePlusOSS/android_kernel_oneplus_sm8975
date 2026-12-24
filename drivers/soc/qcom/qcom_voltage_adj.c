// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/soc/qcom/qcom_aoss.h>
#include <linux/types.h>
#include <linux/printk.h>
#include <linux/uidgid.h>
#include <soc/qcom/qcom_voltage_adj.h>
#define PDE_DATA pde_data

#define QVADJ_PROC_GID	1000

static void qvadj_proc_set_system_group(struct proc_dir_entry *entry)
{
	if (!entry)
		return;
	proc_set_user(entry, make_kuid(&init_user_ns, 0),
		      make_kgid(&init_user_ns, QVADJ_PROC_GID));
}

int qvadj_get_cur_voltage_overrides(u8 *global_rails_index, u8 *cpu_rails_index, u32 sdam_reg)
{
	int ret;
	u32 current_index = 0;

	if (!global_rails_index || !cpu_rails_index)
		return -EINVAL;

	mutex_lock(&pd->lock);
	ret = regmap_read(pd->regmap, sdam_reg, &current_index);
	if (ret < 0)
		pr_err("get current voltage overrides failed: %d\n", ret);
	mutex_unlock(&pd->lock);

	if (ret == 0)
		pr_info("qcom_voltage_adj: read SDAM2_MEM17 raw=0x%x\n",
			current_index);

	if (!(current_index & GLOBAL_VALID_MASK)) {
		*global_rails_index = 0;
		pr_err("get global rails overrides failed\n");
	} else {
		*global_rails_index = (u8)(current_index & GLOBAL_MASK);
	}

	if (!(current_index & CPU_VALID_MASK)) {
		*cpu_rails_index = 0;
		pr_err("get cpu rails overrides failed\n");
	} else {
		*cpu_rails_index = (u8)((current_index & CPU_MASK) >> CPU_SHFT);
	}

	if (ret == 0)
		pr_info("qcom_voltage_adj: decoded global=%u cpu=%u\n",
			*global_rails_index, *cpu_rails_index);

	return ret;
}
EXPORT_SYMBOL_GPL(qvadj_get_cur_voltage_overrides);

int qvadj_set_next_voltage_overrides(u8 global_rails_index, u8 cpu_rails_index, u32 sdam_reg)
{
	int ret;
	u32 current_index = 0;

	if ((global_rails_index > MAX_IDX) || (cpu_rails_index > MAX_IDX)) {
		pr_err("set next voltage overrides failed. Invalid argument\n");
		return -EINVAL;
	}

	current_index = global_rails_index | (cpu_rails_index << CPU_SHFT);
	current_index |= VALID_MASK;

	pr_info("qcom_voltage_adj: write SDAM2_MEM17 global=%u cpu=%u encoded=0x%x\n",
		global_rails_index, cpu_rails_index, current_index);

	mutex_lock(&pd->lock);
	ret = regmap_write(pd->regmap, sdam_reg, current_index);
	if (ret < 0)
		pr_err("set next voltage overrides failed: %d\n", ret);
	else
		pr_info("qcom_voltage_adj: SDAM2_MEM17 write ok ret=%d\n", ret);
	mutex_unlock(&pd->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(qvadj_set_next_voltage_overrides);

int qvadj_set_rail_voltage_adj(char *rail, u8 corner, int adj)
{
	char qmp_buf[MAX_QMP_MSG_SIZE] = {};
	int ret = 0;

	if (!rail)
		return -EINVAL;

	if (!g_pd)
		return -ENOMEM;

	if (IS_ERR(g_pd->qmp))
		return -EINVAL;

	mutex_lock(&g_pd->lock);
	scnprintf(qmp_buf, sizeof(qmp_buf),
		"{class: vpadj, rail: %s, corner: %d, adj: %d}", rail, corner, adj);
	ret = qmp_send(g_pd->qmp, qmp_buf, sizeof(qmp_buf));
	if (ret)
		pr_err("Error sending qmp message: %d\n", ret);
	else
		pr_err("Request to adjust rail : %s, corner: %d, adjust : %d\n", rail, corner, adj);

	mutex_unlock(&g_pd->lock);

	return ret;
}
EXPORT_SYMBOL_GPL(qvadj_set_rail_voltage_adj);

int qvadj_get_rail_voltage_adj(struct qvadj_stats_info *info)
{
	if (!info)
		return -ENODEV;

	if (!g_pd)
		return -ENOMEM;

	if (IS_ERR_OR_NULL(g_pd->base)) {
		pr_err("Failed: Get rail voltage adjust status not supported\n");
		return -EINVAL;
	}

	mutex_lock(&g_pd->lock);
	memcpy_fromio(info, g_pd->base + stats_offset, sizeof(*info));
	mutex_unlock(&g_pd->lock);

	return 0;
}
EXPORT_SYMBOL_GPL(qvadj_get_rail_voltage_adj);

static int qvadj_get_overrides_show(struct seq_file *s, void *data)
{
	u8 global_rails_index = 0;
	u8 cpu_rails_index = 0;
	u8 val = 0;
	int ret;

	ret = qvadj_get_cur_voltage_overrides(&global_rails_index, &cpu_rails_index, sdam_reg);
	if (ret < 0)
		return ret;

	val = (global_rails_index & GLOBAL_MASK) |
	      ((cpu_rails_index << CPU_SHFT) & CPU_MASK);

	seq_printf(s, "#0x%02x\n", val);
	seq_printf(s, "CPUSS rails index: %u\n", cpu_rails_index);
	seq_printf(s, "Global rails index: %u\n", global_rails_index);

	pr_info("qcom_voltage_adj: get_overrides show val=0x%02x global=%u cpu=%u\n",
		val, global_rails_index, cpu_rails_index);

	return 0;
}

static int qvadj_get_overrides_open(struct inode *inode, struct file *file)
{
	return single_open(file, qvadj_get_overrides_show, PDE_DATA(inode));
}

static const struct proc_ops qvadj_get_overrides_ops = {
	.proc_open = qvadj_get_overrides_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};
static int qvadj_parse_user_override(unsigned int val, u8 *global, u8 *cpu)
{
	u8 hi, lo;

	if (val > 0xFF)
		return -EINVAL;

	hi = (val >> 4) & 0xF;
	lo = val & 0xF;
	if (hi < 1 || hi > MAX_IDX || lo < 1 || lo > MAX_IDX) {
		pr_err("qcom_voltage_adj: invalid override 0x%x, only #0x11-#0x77 allowed\n",
		       val);
		return -EINVAL;
	}

	*global = (u8)val & GLOBAL_MASK;
	*cpu = ((u8)val & CPU_MASK) >> CPU_SHFT;

	return 0;
}

static ssize_t qvadj_set_overrides_write(struct file *file,
						 const char __user *buf,
						 size_t count, loff_t *ppos)
{
	char kbuf[32] = {0};
	unsigned int val = 0;
	u8 global_rails_index = 0;
	u8 cpu_rails_index = 0;
	int ret;

	if (count == 0 || count >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, buf, count))
		return -EFAULT;
	kbuf[count] = 0;

	ret = kstrtouint(kbuf, 0, &val);
	if (ret)
		return ret;

	ret = qvadj_parse_user_override(val, &global_rails_index, &cpu_rails_index);
	if (ret)
		return ret;

	pr_info("qcom_voltage_adj: set_overrides user=0x%x global=%u cpu=%u\n",
		val, global_rails_index, cpu_rails_index);

	ret = qvadj_set_next_voltage_overrides(global_rails_index, cpu_rails_index, sdam_reg);
	if (ret < 0)
		return ret;

	return count;
}

static const struct proc_ops qvadj_set_overrides_ops = {
	.proc_write = qvadj_set_overrides_write,
};

static const struct qvadj_device_data qvadj_chora = {
	.sdam_reg = SDAM2_MEM17,
};

static const struct qvadj_device_data qvadj_canoe = {
	.sdam_reg = SDAM2_MEM17,
};

static const struct qvadj_device_data qvadj_art = {
	.sdam_reg = SDAM2_MEM17,
	.stats_addr = 0x0C30F000,
	.stats_map_size = 0x400,
	.stats_offset = 0x3A0,
	.support_get_rail_stats = true,
};

static const struct qvadj_device_data qvadj_pebble = {
	.sdam_reg = SDAM2_MEM17,
	.stats_addr = 0x0C30F000,
	.stats_map_size = 0x400,
	.stats_offset = 0x3A0,
	.support_get_rail_stats = true,
};

static const struct of_device_id qvadj_table[] = {
	{
		.compatible = "qcom,vadj-chora",
		.data = &qvadj_chora,
	},

	{
		.compatible = "qcom,vadj-canoe",
		.data = &qvadj_canoe,
	},

	{
		.compatible = "qcom,vadj-art",
		.data = &qvadj_art,
	},

	{
		.compatible = "qcom,vadj-pebble",
		.data = &qvadj_pebble,
	},

	{ .compatible = "qcom,vadj" },
	{ }
};
MODULE_DEVICE_TABLE(of, qvadj_table);

static int qvadj_probe(struct platform_device *pdev)
{
	const struct qvadj_device_data *device_data;
	const struct of_device_id *match;
	struct device *dev = &pdev->dev;
	void __iomem *reg = NULL;
	struct regmap *regmap;
	struct proc_dir_entry *get_ent;
	struct proc_dir_entry *set_ent;
	int ret;

	match = of_match_node(qvadj_table, dev->of_node);
	if (match && match->data) {
		device_data = match->data;
		sdam_reg = device_data->sdam_reg;
	} else
		return -ENODEV;

	g_pd = pd = devm_kzalloc(dev, sizeof(*pd), GFP_KERNEL);
	if (!pd)
		return -ENOMEM;

	regmap = dev_get_regmap(dev->parent, NULL);
	if (!regmap)
		return -ENODEV;

	pd->proc_dir = proc_mkdir("qcom_voltage_adj", NULL);
	if (!pd->proc_dir)
		return -ENOMEM;
	qvadj_proc_set_system_group(pd->proc_dir);

	get_ent = proc_create_data("get_overrides", 0440, pd->proc_dir,
				   &qvadj_get_overrides_ops, pd);
	if (!get_ent) {
		ret = -ENOMEM;
		goto err_proc;
	}
	qvadj_proc_set_system_group(get_ent);

	set_ent = proc_create_data("set_overrides", 0220, pd->proc_dir,
				   &qvadj_set_overrides_ops, pd);
	if (!set_ent) {
		ret = -ENOMEM;
		goto err_proc;
	}
	qvadj_proc_set_system_group(set_ent);

	pd->regmap = regmap;
	if (device_data->support_get_rail_stats) {
		reg = ioremap(device_data->stats_addr, device_data->stats_map_size);
		if (IS_ERR_OR_NULL(reg)) {
			ret = -ENODEV;
			goto fail;
		}

		pd->base = reg;
		stats_offset = device_data->stats_offset;
		pd->qmp = qmp_get(&pdev->dev);
		if (IS_ERR(pd->qmp)) {
			ret = PTR_ERR(pd->qmp);
			goto fail;
		}
	}


	mutex_init(&pd->lock);

	platform_set_drvdata(pdev, pd);

	pr_info("qcom_voltage_adj: probe ok proc=/proc/qcom_voltage_adj/{get_overrides,set_overrides}\n");

	return 0;

err_proc:
	remove_proc_subtree("qcom_voltage_adj", NULL);
	pd->proc_dir = NULL;
	return ret;


fail:
	if (reg)
		iounmap(reg);

	remove_proc_subtree("qcom_voltage_adj", NULL);
	pd->proc_dir = NULL;
	g_pd = NULL;
	return ret;

}

static void qvadj_remove(struct platform_device *pdev)
{
	struct qvadj_platform_data *pd = platform_get_drvdata(pdev);
	if (!pd)
		return;
	if (pd->proc_dir) {
		remove_proc_subtree("qcom_voltage_adj", NULL);
		pd->proc_dir = NULL;
	}
	if (pd->base)
		iounmap(pd->base);
	if (pd->qmp && !IS_ERR(pd->qmp))
		qmp_put(pd->qmp);
	g_pd = NULL;
}

static struct platform_driver qvadj_driver = {
	.probe = qvadj_probe,
	.remove = qvadj_remove,
	.driver = {
		.name = "qcom_voltage_adj",
		.of_match_table = qvadj_table,
	},
};
module_platform_driver(qvadj_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Qualcomm Technologies, Inc. (QTI) QVADJ driver");
