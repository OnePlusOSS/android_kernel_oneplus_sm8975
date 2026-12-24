// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2023, Linaro Limited
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */

#include <linux/debugfs.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/regulator/consumer.h>
#include <linux/regmap.h>
#include <linux/of.h>
#include <linux/phy/phy.h>

#ifdef OPLUS_FEATURE_CHG_BASIC
#include <linux/proc_fs.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#endif

/* eUSB2 status registers */
#define EUSB2_RPTR_STATUS		0x08
#define	RPTR_OK				BIT(7)

/* eUSB2 control registers */
#define EUSB2_EN_CTL1			0x46
#define EUSB2_RPTR_EN			BIT(7)

#define EUSB2_FORCE_EN_5		0xe8
#define F_CLK_19P2M_EN			BIT(6)

#define EUSB2_FORCE_VAL_5		0xeD
#define V_CLK_19P2M_EN			BIT(6)

#define EUSB2_TUNE_USB2_CROSSOVER	0x50
#define EUSB2_TUNE_IUSB2		0x51
#define EUSB2_TUNE_RES_FSDIF		0x52
#define EUSB2_TUNE_HSDISC		0x53
#define EUSB2_TUNE_SQUELCH_U		0x54
#define EUSB2_TUNE_USB2_SLEW		0x55
#define EUSB2_TUNE_USB2_EQU		0x56
#define EUSB2_TUNE_USB2_PREEM		0x57
#define EUSB2_TUNE_USB2_HS_COMP_CUR	0x58
#define EUSB2_TUNE_EUSB_SLEW		0x59
#define EUSB2_TUNE_EUSB_EQU		0x5A
#define EUSB2_TUNE_EUSB_HS_COMP_CUR	0x5B

struct eusb2_repeater_init_tbl_reg {
	unsigned int reg;
	unsigned int value;
};

struct eusb2_repeater_cfg {
	const struct eusb2_repeater_init_tbl_reg *init_tbl;
	int init_tbl_num;
	const char * const *vreg_list;
	int num_vregs;
};

struct eusb2_repeater {
	struct device *dev;
	struct regmap *regmap;
	struct phy *phy;
	struct regulator_bulk_data *vregs;
	const struct eusb2_repeater_cfg *cfg;
	u32 base;
	enum phy_mode mode;

	struct dentry		*root;
	u8			usb2_crossover;
	u8			iusb2;
	u8			res_fsdif;
	u8			hsdisc;
	u8			squelch_u;
	u8			usb2_slew;
	u8			usb2_equ;
	u8			usb2_preem;
	u8			usb2_hs_comp_current;
	u8			eusb_slew;
	u8			eusb_equ;
	u8			eusb_hs_comp_current;

#ifdef OPLUS_FEATURE_CHG_BASIC
	u32			*param_override_seq;
	u32			*host_param_override_seq;
	u8			param_override_seq_cnt;
	u8			host_param_override_seq_cnt;
#endif
};

#ifdef OPLUS_FEATURE_CHG_BASIC
#define REPEATER_PARA_COUNT_MAX 24
static u32 repeater_parameters_seq[REPEATER_PARA_COUNT_MAX];
static u8 repeater_parameters_cnt;

static int eusb2_repeater_read_overrides(struct device *dev, const char *prop,
					 u32 **seq, u8 *seq_cnt)
{
	int num_elem, ret;

	num_elem = of_property_count_elems_of_size(dev->of_node, prop,
						   sizeof(**seq));
	if (num_elem <= 0) {
		*seq_cnt = 0;
		*seq = NULL;
		return 0;
	}

	if (num_elem % 2) {
		dev_err(dev, "OPLUS eUSB2: invalid length (odd count) for %s\n",
			prop);
		return -EINVAL;
	}

	*seq_cnt = (u8)num_elem;
	*seq = devm_kcalloc(dev, num_elem, sizeof(**seq), GFP_KERNEL);
	if (!*seq)
		return -ENOMEM;

	ret = of_property_read_u32_array(dev->of_node, prop, *seq, num_elem);
	if (ret) {
		dev_err(dev, "OPLUS eUSB2: %s read failed (%d)\n", prop, ret);
		return ret;
	}

	dev_err(dev, "OPLUS eUSB2: loaded %s, %d u32 entries\n", prop,
		num_elem);
	return 0;
}

static void eusb2_rptr_apply_param_seq(struct eusb2_repeater *rptr, u32 *seq,
				       u8 cnt)
{
	int i;

	if (!seq || !cnt)
		return;

	dev_err(rptr->dev,
		"OPLUS eUSB2: apply param seq, %u u32 elems (%u val/reg pairs)\n",
		cnt, cnt / 2);
	for (i = 0; i + 1 < cnt; i += 2) {
		u8 v = (u8)(seq[i] & 0xff);
		u16 off = (u16)seq[i + 1];

		dev_err(rptr->dev,
			"OPLUS eUSB2: seq[%d] write val=0x%02x reg_off=0x%02x full_addr=0x%x\n",
			i, v, off, rptr->base + off);
		regmap_write(rptr->regmap, rptr->base + off, v);
	}
}
#endif

static const char * const pm8550b_vreg_l[] = {
	"vdd18", "vdd3",
};

static const struct eusb2_repeater_init_tbl_reg pm8550b_init_tbl[] = {
	{ EUSB2_TUNE_IUSB2, 0x8 },
	{ EUSB2_TUNE_SQUELCH_U, 0x3 },
	{ EUSB2_TUNE_USB2_PREEM, 0x5 },
};

static const struct eusb2_repeater_init_tbl_reg smb2360_init_tbl[] = {
	{ EUSB2_TUNE_IUSB2, 0x5 },
	{ EUSB2_TUNE_SQUELCH_U, 0x3 },
	{ EUSB2_TUNE_USB2_PREEM, 0x2 },
};

static const struct eusb2_repeater_init_tbl_reg pmih010x_init_tbl[] = {
	{ EUSB2_TUNE_IUSB2, 0xa },
	{ EUSB2_TUNE_SQUELCH_U, 0x3 },
	{ EUSB2_TUNE_USB2_PREEM, 0x3 },
};

static const struct eusb2_repeater_init_tbl_reg pmiv010x_init_tbl[] = {
	{ EUSB2_TUNE_IUSB2, 0xa },
	{ EUSB2_TUNE_SQUELCH_U, 0x3 },
	{ EUSB2_TUNE_USB2_PREEM, 0x3 },
};

static const struct eusb2_repeater_cfg pm8550b_eusb2_cfg = {
	.init_tbl	= pm8550b_init_tbl,
	.init_tbl_num	= ARRAY_SIZE(pm8550b_init_tbl),
	.vreg_list	= pm8550b_vreg_l,
	.num_vregs	= ARRAY_SIZE(pm8550b_vreg_l),
};

static const struct eusb2_repeater_cfg pmiv0104_eusb2_cfg = {
	/* No PMIC-specific init sequence, only board level tuning via DT */
	.init_tbl	= (struct eusb2_repeater_init_tbl_reg[]) {},
	.init_tbl_num	= 0,
	.vreg_list	= pm8550b_vreg_l,
	.num_vregs	= ARRAY_SIZE(pm8550b_vreg_l),
};

static const struct eusb2_repeater_cfg smb2360_eusb2_cfg = {
	.init_tbl	= smb2360_init_tbl,
	.init_tbl_num	= ARRAY_SIZE(smb2360_init_tbl),
	.vreg_list	= pm8550b_vreg_l,
	.num_vregs	= ARRAY_SIZE(pm8550b_vreg_l),
};

static const struct eusb2_repeater_cfg pmih010x_eusb2_cfg = {
	.init_tbl	= pmih010x_init_tbl,
	.init_tbl_num	= ARRAY_SIZE(pmih010x_init_tbl),
	.vreg_list	= pm8550b_vreg_l,
	.num_vregs	= ARRAY_SIZE(pm8550b_vreg_l),
};

static const struct eusb2_repeater_cfg pmiv010x_eusb2_cfg = {
	.init_tbl	= pmiv010x_init_tbl,
	.init_tbl_num	= ARRAY_SIZE(pmiv010x_init_tbl),
	.vreg_list	= pm8550b_vreg_l,
	.num_vregs	= ARRAY_SIZE(pm8550b_vreg_l),
};

static void eusb2_repeater_create_debugfs(struct eusb2_repeater *rptr)
{
	rptr->usb2_crossover = U8_MAX;
	rptr->iusb2 = U8_MAX;
	rptr->res_fsdif = U8_MAX;
	rptr->hsdisc = U8_MAX;
	rptr->squelch_u = U8_MAX;
	rptr->usb2_slew = U8_MAX;
	rptr->usb2_equ = U8_MAX;
	rptr->usb2_preem = U8_MAX;
	rptr->usb2_hs_comp_current = U8_MAX;
	rptr->eusb_slew = U8_MAX;
	rptr->eusb_equ = U8_MAX;
	rptr->eusb_hs_comp_current = U8_MAX;

	rptr->root = debugfs_create_dir(dev_name(rptr->dev), NULL);
	debugfs_create_x8("usb2_crossover", 0644, rptr->root,
					&rptr->usb2_crossover);
	debugfs_create_x8("iusb2", 0644, rptr->root, &rptr->iusb2);
	debugfs_create_x8("res_fsdif", 0644, rptr->root, &rptr->res_fsdif);
	debugfs_create_x8("hsdisc", 0644, rptr->root, &rptr->hsdisc);
	debugfs_create_x8("squelch_u", 0644, rptr->root, &rptr->squelch_u);
	debugfs_create_x8("usb2_slew", 0644, rptr->root, &rptr->usb2_slew);
	debugfs_create_x8("usb2_equ", 0644, rptr->root, &rptr->usb2_equ);
	debugfs_create_x8("usb2_preem", 0644, rptr->root, &rptr->usb2_preem);
	debugfs_create_x8("usb2_hs_comp_current", 0644, rptr->root,
					&rptr->usb2_hs_comp_current);
	debugfs_create_x8("eusb_slew", 0644, rptr->root, &rptr->eusb_slew);
	debugfs_create_x8("eusb_equ", 0644, rptr->root, &rptr->eusb_equ);
	debugfs_create_x8("eusb_hs_comp_current", 0644, rptr->root,
					&rptr->eusb_hs_comp_current);
}

static int eusb2_repeater_init_vregs(struct eusb2_repeater *rptr)
{
	int num = rptr->cfg->num_vregs;
	struct device *dev = rptr->dev;
	int i;

	rptr->vregs = devm_kcalloc(dev, num, sizeof(*rptr->vregs), GFP_KERNEL);
	if (!rptr->vregs)
		return -ENOMEM;

	for (i = 0; i < num; i++)
		rptr->vregs[i].supply = rptr->cfg->vreg_list[i];

	return devm_regulator_bulk_get(dev, num, rptr->vregs);
}

static int eusb2_repeater_init(struct phy *phy)
{
	struct eusb2_repeater *rptr = phy_get_drvdata(phy);
	struct device_node *np = rptr->dev->of_node;
	struct regmap *regmap = rptr->regmap;
#ifdef OPLUS_FEATURE_CHG_BASIC
	enum phy_mode phy_mode = phy_get_mode(phy);
#endif
	u32 base = rptr->base;
	u32 poll_val;
	int ret;
	u8 val;

	ret = regulator_bulk_enable(rptr->cfg->num_vregs, rptr->vregs);
	if (ret)
		return ret;

	regmap_write(regmap, base + EUSB2_EN_CTL1, EUSB2_RPTR_EN);

	/* Write registers from init table */
	for (int i = 0; i < rptr->cfg->init_tbl_num; i++)
		regmap_write(regmap, base + rptr->cfg->init_tbl[i].reg,
			     rptr->cfg->init_tbl[i].value);

	/* Override registers from devicetree values */
	if (!of_property_read_u8(np, "qcom,tune-usb2-preem", &val))
		regmap_write(regmap, base + EUSB2_TUNE_USB2_PREEM, val);

	if (!of_property_read_u8(np, "qcom,tune-usb2-disc-thres", &val))
		regmap_write(regmap, base + EUSB2_TUNE_HSDISC, val);

	if (!of_property_read_u8(np, "qcom,tune-usb2-amplitude", &val))
		regmap_write(regmap, base + EUSB2_TUNE_IUSB2, val);

	if (!of_property_read_u8(np, "qcom,tune-res-fsdif", &val))
		regmap_write(regmap, base + EUSB2_TUNE_RES_FSDIF, val);

	if (!of_property_read_u8(np, "qcom,tune-squelch", &val))
		regmap_write(regmap, base + EUSB2_TUNE_SQUELCH_U, val);

#ifdef OPLUS_FEATURE_CHG_BASIC
	if (phy_mode == PHY_MODE_USB_HOST) {
		dev_err(rptr->dev,
			"OPLUS eUSB2: host mode - apply qcom,host-param-override-seq (cnt=%u)\n",
			rptr->host_param_override_seq_cnt);
		eusb2_rptr_apply_param_seq(rptr, rptr->host_param_override_seq,
					   rptr->host_param_override_seq_cnt);
	} else if (repeater_parameters_cnt > 0) {
		dev_err(rptr->dev,
			"OPLUS eUSB2: apply /proc/usb/repeater_parameters (cnt=%u)\n",
			repeater_parameters_cnt);
		eusb2_rptr_apply_param_seq(rptr, repeater_parameters_seq,
					   repeater_parameters_cnt);
	} else {
		dev_err(rptr->dev,
			"OPLUS eUSB2: apply qcom,param-override-seq (cnt=%u)\n",
			rptr->param_override_seq_cnt);
		eusb2_rptr_apply_param_seq(rptr, rptr->param_override_seq,
					   rptr->param_override_seq_cnt);
	}
#endif

#ifdef OPLUS_FEATURE_CHG_BASIC
	/* Debugfs override: program full register when value in valid range */
	if (rptr->eusb_hs_comp_current <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_HS_COMP_CUR,
			     rptr->eusb_hs_comp_current);
	if (rptr->eusb_equ <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_EQU,
			     rptr->eusb_equ);
	if (rptr->eusb_slew <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_SLEW,
			     rptr->eusb_slew);
	if (rptr->usb2_hs_comp_current <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_HS_COMP_CUR,
			     rptr->usb2_hs_comp_current);
	if (rptr->usb2_equ <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_EQU,
			     rptr->usb2_equ);
	if (rptr->usb2_slew <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_SLEW,
			     rptr->usb2_slew);
	if (rptr->squelch_u <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_SQUELCH_U,
			     rptr->squelch_u);
	if (rptr->res_fsdif <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_RES_FSDIF,
			     rptr->res_fsdif);
	if (rptr->usb2_crossover <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_CROSSOVER,
			     rptr->usb2_crossover);
	if (rptr->usb2_preem <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_PREEM,
			     rptr->usb2_preem);
	if (rptr->hsdisc <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_HSDISC,
			     rptr->hsdisc);
	if (rptr->iusb2 <= 0xf)
		regmap_write(regmap, base + EUSB2_TUNE_IUSB2,
			     rptr->iusb2);
#else
	/* Override registers from debugfs values */
	if (rptr->eusb_hs_comp_current <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_HS_COMP_CUR,
			     rptr->eusb_hs_comp_current);

	if (rptr->eusb_equ <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_EQU, rptr->eusb_equ);

	if (rptr->eusb_slew <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_EUSB_SLEW, rptr->eusb_slew);

	if (rptr->usb2_hs_comp_current <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_HS_COMP_CUR,
			     rptr->usb2_hs_comp_current);

	if (rptr->usb2_equ <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_EQU, rptr->usb2_equ);

	if (rptr->usb2_slew <= 0x3)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_SLEW, rptr->usb2_slew);

	if (rptr->squelch_u <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_SQUELCH_U, rptr->squelch_u);

	if (rptr->res_fsdif <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_RES_FSDIF, rptr->res_fsdif);

	if (rptr->usb2_crossover <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_CROSSOVER,
			     rptr->usb2_crossover);

	if (rptr->usb2_preem <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_USB2_PREEM, rptr->usb2_preem);

	if (rptr->hsdisc <= 0x7)
		regmap_write(regmap, base + EUSB2_TUNE_HSDISC, rptr->hsdisc);

	if (rptr->iusb2 <= 0xf)
		regmap_write(regmap, base + EUSB2_TUNE_IUSB2, rptr->iusb2);
#endif

	/* Wait for status OK */
	ret = regmap_read_poll_timeout(regmap, base + EUSB2_RPTR_STATUS, poll_val,
				       poll_val & RPTR_OK, 5, 25);
	if (ret)
		dev_err(rptr->dev, "initialization timed-out\n");

	return ret;
}

static int eusb2_repeater_set_mode(struct phy *phy,
				   enum phy_mode mode, int submode)
{
	struct eusb2_repeater *rptr = phy_get_drvdata(phy);
	struct regmap *regmap = rptr->regmap;
	u32 base = rptr->base;

	switch (mode) {
	case PHY_MODE_USB_HOST:
		/*
		 * CM.Lx is prohibited when repeater is already into Lx state as
		 * per eUSB 1.2 Spec. Below implement software workaround until
		 * PHY and controller is fixing seen observation.
		 */
		regmap_write(regmap, base + EUSB2_FORCE_EN_5, F_CLK_19P2M_EN);
		regmap_write(regmap, base + EUSB2_FORCE_VAL_5, V_CLK_19P2M_EN);
#ifdef OPLUS_FEATURE_CHG_BASIC
		dev_err(rptr->dev,
			"OPLUS eUSB2: set_mode HOST - re-apply host-param-override-seq cnt=%u\n",
			rptr->host_param_override_seq_cnt);
		eusb2_rptr_apply_param_seq(rptr, rptr->host_param_override_seq,
					   rptr->host_param_override_seq_cnt);
#endif
		break;
	case PHY_MODE_USB_DEVICE:
		/*
		 * In device mode clear host mode related workaround as there
		 * is no repeater reset available, and enable/disable of
		 * repeater doesn't clear previous value due to shared
		 * regulators (say host <-> device mode switch).
		 */
		regmap_write(regmap, base + EUSB2_FORCE_EN_5, 0);
		regmap_write(regmap, base + EUSB2_FORCE_VAL_5, 0);
#ifdef OPLUS_FEATURE_CHG_BASIC
		if (repeater_parameters_cnt > 0) {
			dev_err(rptr->dev,
				"OPLUS eUSB2: set_mode DEVICE - re-apply /proc params cnt=%u\n",
				repeater_parameters_cnt);
			eusb2_rptr_apply_param_seq(rptr, repeater_parameters_seq,
						   repeater_parameters_cnt);
		} else {
			dev_err(rptr->dev,
				"OPLUS eUSB2: set_mode DEVICE - re-apply param-override-seq cnt=%u\n",
				rptr->param_override_seq_cnt);
			eusb2_rptr_apply_param_seq(rptr, rptr->param_override_seq,
						   rptr->param_override_seq_cnt);
		}
#endif
		break;
	default:
		return -EINVAL;
	}

	return 0;
}

static int eusb2_repeater_exit(struct phy *phy)
{
	struct eusb2_repeater *rptr = phy_get_drvdata(phy);

	return regulator_bulk_disable(rptr->cfg->num_vregs, rptr->vregs);
}

#ifdef OPLUS_FEATURE_CHG_BASIC
static ssize_t proc_repeater_parameters_read(struct file *filp, char __user *buf,
					     size_t count, loff_t *ppos)
{
	struct eusb2_repeater *rptr = pde_data(file_inode(filp));
	char page[128];
	int index = 0;
	int i;

	if (!rptr) {
		pr_err("eusb2_repeater: proc read, rptr is null\n");
		return -EFAULT;
	}

	if (repeater_parameters_cnt > 0) {
		for (i = 0; i < repeater_parameters_cnt; i += 2) {
			index += snprintf(page + index, sizeof(page) - index,
					  "0x%02x,0x%02x,",
					  (u8)repeater_parameters_seq[i],
					  (u8)repeater_parameters_seq[i + 1]);
			if (index >= sizeof(page))
				break;
		}
		if (index > 0 && page[index - 1] == ',')
			page[index - 1] = '\0';
	} else {
		snprintf(page, sizeof(page), "default");
	}

	return simple_read_from_buffer(buf, count, ppos, page, strlen(page));
}

static ssize_t proc_repeater_parameters_write(struct file *filp,
					      const char __user *buf,
					      size_t count, loff_t *lo)
{
	struct eusb2_repeater *rptr = pde_data(file_inode(filp));
	char buffer[128] = { 0 };
	u32 seq[REPEATER_PARA_COUNT_MAX] = { 0 };
	char *str = buffer;
	int val;
	int cnt = 0;
	int i, j;

	if (!rptr) {
		pr_err("eusb2_repeater: proc write, rptr is null\n");
		return -EFAULT;
	}

	if (count > sizeof(buffer) - 1) {
		dev_err(rptr->dev,
			"OPLUS eUSB2: proc write length out of range (%zu)\n",
			count);
		return -EFAULT;
	}

	if (copy_from_user(buffer, buf, count)) {
		dev_err(rptr->dev, "OPLUS eUSB2: proc copy_from_user failed\n");
		return -EFAULT;
	}

	dev_err(rptr->dev, "OPLUS eUSB2: proc write payload: %s\n", buffer);

	if (strncmp(buffer, "reset", strlen("reset")) == 0) {
		dev_err(rptr->dev, "OPLUS eUSB2: repeater parameters reset\n");
		memset(repeater_parameters_seq, 0, sizeof(repeater_parameters_seq));
		repeater_parameters_cnt = 0;
		return count;
	}

	while (*str != '\0' && *str != '\n') {
		if (sscanf(str, "%x", &val) == 1) {
			seq[cnt++] = val;
			str = strstr(str, ",");
			if (!str)
				break;
			str++;
			if (cnt == REPEATER_PARA_COUNT_MAX)
				break;
		} else {
			dev_err(rptr->dev,
				"OPLUS eUSB2: invalid proc data, buffer=%s\n",
				buffer);
			return -EFAULT;
		}
	}

	if (cnt % 2) {
		dev_err(rptr->dev,
			"OPLUS eUSB2: odd proc entry count, reset, buffer=%s\n",
			buffer);
		memset(repeater_parameters_seq, 0, sizeof(repeater_parameters_seq));
		repeater_parameters_cnt = 0;
		return -EFAULT;
	}

	for (i = 1; i < cnt; i += 2) {
		for (j = 1; j < rptr->param_override_seq_cnt; j += 2) {
			if (seq[i] == rptr->param_override_seq[j])
				break;
		}
		if (j > rptr->param_override_seq_cnt) {
			dev_err(rptr->dev,
				"OPLUS eUSB2: addr 0x%x not in devicetree %s, buffer=%s\n",
				seq[i], "qcom,param-override-seq", buffer);
			return -EFAULT;
		}
	}

	for (i = 0; i < cnt; i += 2) {
		if ((seq[i] >> 8) != 0) {
			dev_err(rptr->dev,
				"OPLUS eUSB2: value 0x%x invalid (>8 bit), buffer=%s\n",
				seq[i], buffer);
			return -EFAULT;
		}
	}

	dev_err(rptr->dev, "OPLUS eUSB2: parameters accepted, count=%d\n", cnt);
	for (i = 0; i < cnt; i += 2)
		dev_err(rptr->dev, "OPLUS eUSB2: seq[%d] val=0x%02x off=0x%02x\n",
			i, (u8)seq[i], (u8)seq[i + 1]);

	memmove(repeater_parameters_seq, seq, cnt * sizeof(seq[0]));
	repeater_parameters_cnt = cnt;

	return count;
}

static const struct proc_ops proc_repeater_parameters_ops = {
	.proc_write = proc_repeater_parameters_write,
	.proc_read = proc_repeater_parameters_read,
};

static int init_repeater_parameters_proc(struct eusb2_repeater *rptr)
{
	struct proc_dir_entry *usb_dir;
	struct proc_dir_entry *ent;
	int ret = 0;

	usb_dir = proc_mkdir("usb", NULL);
	if (!usb_dir) {
		dev_err(rptr->dev, "OPLUS eUSB2: proc_mkdir usb failed\n");
		return -ENOMEM;
	}

	ent = proc_create_data("repeater_parameters", 0664, usb_dir,
			       &proc_repeater_parameters_ops, rptr);
	if (!ent) {
		proc_remove(usb_dir);
		dev_err(rptr->dev,
			"OPLUS eUSB2: proc_create_data repeater_parameters failed\n");
		return -ENOMEM;
	}

	dev_err(rptr->dev,
		"OPLUS eUSB2: /proc/usb/repeater_parameters registered\n");
	return ret;
}
#endif

static const struct phy_ops eusb2_repeater_ops = {
	.init		= eusb2_repeater_init,
	.exit		= eusb2_repeater_exit,
	.set_mode	= eusb2_repeater_set_mode,
	.owner		= THIS_MODULE,
};

static int eusb2_repeater_probe(struct platform_device *pdev)
{
	struct eusb2_repeater *rptr;
	struct device *dev = &pdev->dev;
	struct phy_provider *phy_provider;
	struct device_node *np = dev->of_node;
	u32 res;
	int ret;

	rptr = devm_kzalloc(dev, sizeof(*rptr), GFP_KERNEL);
	if (!rptr)
		return -ENOMEM;

	rptr->dev = dev;
	dev_set_drvdata(dev, rptr);

	rptr->cfg = of_device_get_match_data(dev);
	if (!rptr->cfg)
		return -EINVAL;

	rptr->regmap = dev_get_regmap(dev->parent, NULL);
	if (!rptr->regmap)
		return -ENODEV;

	ret = of_property_read_u32(np, "reg", &res);
	if (ret < 0)
		return ret;

	rptr->base = res;

	ret = eusb2_repeater_init_vregs(rptr);
	if (ret < 0) {
		dev_err(dev, "unable to get supplies\n");
		return ret;
	}

#ifdef OPLUS_FEATURE_CHG_BASIC
	ret = eusb2_repeater_read_overrides(dev, "qcom,param-override-seq",
					    &rptr->param_override_seq,
					    &rptr->param_override_seq_cnt);
	if (ret < 0)
		return ret;
	ret = eusb2_repeater_read_overrides(dev, "qcom,host-param-override-seq",
					    &rptr->host_param_override_seq,
					    &rptr->host_param_override_seq_cnt);
	if (ret < 0)
		return ret;
#endif

	rptr->phy = devm_phy_create(dev, np, &eusb2_repeater_ops);
	if (IS_ERR(rptr->phy)) {
		dev_err(dev, "failed to create PHY: %d\n", ret);
		return PTR_ERR(rptr->phy);
	}

	phy_set_drvdata(rptr->phy, rptr);

	phy_provider = devm_of_phy_provider_register(dev, of_phy_simple_xlate);
	if (IS_ERR(phy_provider))
		return PTR_ERR(phy_provider);

#ifdef OPLUS_FEATURE_CHG_BASIC
	ret = init_repeater_parameters_proc(rptr);
	if (ret)
		dev_err(dev, "OPLUS eUSB2: proc init failed (%d), continue\n",
			ret);
#endif

	eusb2_repeater_create_debugfs(rptr);

	return 0;
}

static void eusb2_repeater_remove(struct platform_device *pdev)
{
	struct eusb2_repeater *rptr = platform_get_drvdata(pdev);

	if (!rptr)
		return;

#ifdef OPLUS_FEATURE_CHG_BASIC
	remove_proc_entry("usb", NULL);
	dev_err(rptr->dev, "OPLUS eUSB2: removed /proc/usb\n");
#endif

	debugfs_remove_recursive(rptr->root);
	eusb2_repeater_exit(rptr->phy);
}

static const struct of_device_id eusb2_repeater_of_match_table[] = {
	{
		.compatible = "qcom,pm8550b-eusb2-repeater",
		.data = &pm8550b_eusb2_cfg,
	},
	{
		.compatible = "qcom,pmiv0104-eusb2-repeater",
		.data = &pmiv0104_eusb2_cfg,
	},
	{
		.compatible = "qcom,smb2360-eusb2-repeater",
		.data = &smb2360_eusb2_cfg,
	},
	{
		.compatible = "qcom,pmih010x-eusb2-repeater",
		.data = &pmih010x_eusb2_cfg,
	},
	{
		.compatible = "qcom,pmiv010x-eusb2-repeater",
		.data = &pmiv010x_eusb2_cfg,
	},
	{ },
};
MODULE_DEVICE_TABLE(of, eusb2_repeater_of_match_table);

static struct platform_driver eusb2_repeater_driver = {
	.probe		= eusb2_repeater_probe,
	.remove		= eusb2_repeater_remove,
	.driver = {
		.name	= "qcom-eusb2-repeater",
		.of_match_table = eusb2_repeater_of_match_table,
	},
};

module_platform_driver(eusb2_repeater_driver);

MODULE_DESCRIPTION("Qualcomm PMIC eUSB2 Repeater driver");
MODULE_LICENSE("GPL");
