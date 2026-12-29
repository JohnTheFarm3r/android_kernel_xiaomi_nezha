// SPDX-License-Identifier: GPL-2.0-only
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/firmware.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_wakeup.h>
#include <linux/reboot.h>
#include <linux/regmap.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#define sc_dbg(fmt, ...) __mca_log_debug("[sc96281]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define sc_info(fmt, ...) __mca_log_info("[sc96281]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define sc_err(fmt, ...) __mca_log_err("[sc96281]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

#define SC96281_FW_NAME		"sc96281_fw.bin"
#define SC96281_PGM_NAME	"sc96281_pgm.bin"
#define SC96281_FW_IMAGE_SIZE	0x8000
#define SC96281_PGM_SIZE	0x3ec
#define SC96281_FOD_MAX		35

enum enable_wireless_type {
	ENABLE_WIRELESS_BY_USER,
	ENABLE_WIRELESS_BY_DRIVER,
};

enum wls_debug_set_fod_type {
	WLS_DEBUG_SET_FOD_NONE,
	WLS_DEBUG_SET_ONE_EPP_FOD,
	WLS_DEBUG_SET_ALL_EPP_FOD,
	WLS_DEBUG_SET_ALL_FOD,
};

struct sc96281_fod {
	u8 type;
	u8 id;
	u8 count;
	u8 rsvd3;
	int uuid;
	u8 params[96];
};

struct sc96281_chip {
	struct i2c_client *client;
	struct device *dev;
	u8 rsvd_16[8];
	struct regmap *regmap;
	u8 rsvd_32[8];
	int irq_gpio;
	int irq;
	int power_good_gpio;
	int power_good_irq;
	int enable_gpio;
	int hall_n_gpio;
	int hall_n_irq;
	int hall_s_gpio;
	int hall_s_irq;
	u8 rsvd_76[4];
	struct pinctrl *pinctrl;
	u8 rsvd_88[16];
	u8 fw_updating;
	u8 rsvd_105[7];
	u32 project_vendor;
	u32 support_hall;
	u32 should_send_case_status_forward;
	u32 should_send_case_status_reverse;
	u32 rx_role;
	u32 fw_version_index;
	/* cleared when the receiver is removed from the pad */
	struct_group(rx_status,
		u8 rsvd_136;
		u8 rx_fastchg_status;
		u8 rsvd_138[2];
		int tx_fan_speed;
		u16 adapter_type;
		u8 tx_uuid[4];
		u8 rsvd_150[2];
		int rx_int_flag;
		int trx_mode;
		u8 is_car_adapter;
		u8 power_good;
		u8 rtx_mode;
		u8 rsvd_163;
		u8 parallel_charge;
		u8 rsvd_165[3];
		int vout_setted;
		int ss_voltage;
		u8 tx_type;
		u8 rsvd_177[3];
		int cp_mode;
	);
	u8 last_ask_data[32];
	u32 fw_data_size;
	int fod_params_count;
	int fod_params_2_1_count;
	u8 rsvd_228[4];
	const u8 *fw_data;
	u8 *fw_version;
	u32 fw_bin_size;
	u8 fw_bin[SC96281_FW_IMAGE_SIZE];
	struct sc96281_fod fod_params[SC96281_FOD_MAX];
	struct sc96281_fod fod_params_default;
	struct sc96281_fod fod_params_2_1[SC96281_FOD_MAX];
	u8 debug_fod_index;
	u8 rsvd_40405[3];
	enum wls_debug_set_fod_type debug_fod_type;
	u8 debug_fod_value[2];
	u8 rsvd_40414[2];
	struct sc96281_fod *debug_fod;
	struct mutex i2c_rw_lock;
	struct mutex data_transfer_lock;
	struct mutex wireless_chg_int_lock;
	struct mutex wireless_enable_lock;
	struct notifier_block reboot_nb;
	struct delayed_work init_detect_work;
	struct delayed_work pg_det_work;
	struct delayed_work interrupt_work;
	struct delayed_work hall_interrupt_work;
	u8 magnetic_case_flag;
	u8 hall_n_status;
	u8 hall_s_status;
	u8 rsvd_41059;
	int rx_offset;
	int phone_case_category;
	u8 rsvd_41068[4];
	const char *fw_upgrade_fail_info;
	u8 shutdown_flag;
	const struct firmware *fw_image;
	const struct firmware *pgm_image;
};

static_assert(offsetof(struct sc96281_chip, client) == 0);
static_assert(offsetof(struct sc96281_chip, dev) == 8);
static_assert(offsetof(struct sc96281_chip, regmap) == 24);
static_assert(offsetof(struct sc96281_chip, irq_gpio) == 40);
static_assert(offsetof(struct sc96281_chip, hall_s_irq) == 72);
static_assert(offsetof(struct sc96281_chip, pinctrl) == 80);
static_assert(offsetof(struct sc96281_chip, fw_updating) == 104);
static_assert(offsetof(struct sc96281_chip, project_vendor) == 112);
static_assert(offsetof(struct sc96281_chip, fw_version_index) == 132);
static_assert(offsetof(struct sc96281_chip, rx_status) == 136);
static_assert(offsetof(struct sc96281_chip, rx_fastchg_status) == 137);
static_assert(offsetof(struct sc96281_chip, tx_fan_speed) == 140);
static_assert(offsetof(struct sc96281_chip, adapter_type) == 144);
static_assert(offsetof(struct sc96281_chip, tx_uuid) == 146);
static_assert(offsetof(struct sc96281_chip, rx_int_flag) == 152);
static_assert(offsetof(struct sc96281_chip, trx_mode) == 156);
static_assert(offsetof(struct sc96281_chip, is_car_adapter) == 160);
static_assert(offsetof(struct sc96281_chip, power_good) == 161);
static_assert(offsetof(struct sc96281_chip, rtx_mode) == 162);
static_assert(offsetof(struct sc96281_chip, parallel_charge) == 164);
static_assert(offsetof(struct sc96281_chip, vout_setted) == 168);
static_assert(offsetof(struct sc96281_chip, ss_voltage) == 172);
static_assert(offsetof(struct sc96281_chip, tx_type) == 176);
static_assert(offsetof(struct sc96281_chip, cp_mode) == 180);
static_assert(offsetof(struct sc96281_chip, last_ask_data) == 184);
static_assert(offsetof(struct sc96281_chip, fw_data_size) == 216);
static_assert(offsetof(struct sc96281_chip, fod_params_count) == 220);
static_assert(offsetof(struct sc96281_chip, fod_params_2_1_count) == 224);
static_assert(offsetof(struct sc96281_chip, fw_data) == 232);
static_assert(offsetof(struct sc96281_chip, fw_version) == 240);
static_assert(offsetof(struct sc96281_chip, fw_bin_size) == 248);
static_assert(offsetof(struct sc96281_chip, fw_bin) == 252);
static_assert(offsetof(struct sc96281_chip, fod_params) == 33020);
static_assert(offsetof(struct sc96281_chip, fod_params_default) == 36660);
static_assert(offsetof(struct sc96281_chip, fod_params_2_1) == 36764);
static_assert(offsetof(struct sc96281_chip, debug_fod_index) == 40404);
static_assert(offsetof(struct sc96281_chip, debug_fod_type) == 40408);
static_assert(offsetof(struct sc96281_chip, debug_fod_value) == 40412);
static_assert(offsetof(struct sc96281_chip, debug_fod) == 40416);
static_assert(offsetof(struct sc96281_chip, i2c_rw_lock) == 40424);
static_assert(offsetof(struct sc96281_chip, data_transfer_lock) == 40472);
static_assert(offsetof(struct sc96281_chip, wireless_chg_int_lock) == 40520);
static_assert(offsetof(struct sc96281_chip, wireless_enable_lock) == 40568);
static_assert(offsetof(struct sc96281_chip, reboot_nb) == 40616);
static_assert(offsetof(struct sc96281_chip, init_detect_work) == 40640);
static_assert(offsetof(struct sc96281_chip, pg_det_work) == 40744);
static_assert(offsetof(struct sc96281_chip, interrupt_work) == 40848);
static_assert(offsetof(struct sc96281_chip, hall_interrupt_work) == 40952);
static_assert(offsetof(struct sc96281_chip, magnetic_case_flag) == 41056);
static_assert(offsetof(struct sc96281_chip, hall_n_status) == 41057);
static_assert(offsetof(struct sc96281_chip, hall_s_status) == 41058);
static_assert(offsetof(struct sc96281_chip, rx_offset) == 41060);
static_assert(offsetof(struct sc96281_chip, phone_case_category) == 41064);
static_assert(offsetof(struct sc96281_chip, fw_upgrade_fail_info) == 41072);
static_assert(offsetof(struct sc96281_chip, shutdown_flag) == 41080);
static_assert(offsetof(struct sc96281_chip, fw_image) == 41088);

static int sc96281_read_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len);
static int sc96281_write_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len);
static int __sc96281_write_read_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len);
static int sc96281_get_rx_rtx_mode(int *val, void *data);
static int sc96281_set_enable_mode(enum enable_wireless_type type, bool en, void *data);
static int sc96281_set_debug_fod_params(void *data);
static int mtp_program(struct sc96281_chip *chip, bool from_bin);
static int crc_check(struct sc96281_chip *chip, u8 margin, const u8 *data);

struct platform_class_wireless_ops {
	int (*enable_reverse_chg)(bool en, void *data);
	int (*is_present)(int *present, void *data);
	int (*set_vout)(int vol, void *data);
	int (*get_vout)(int *vout, void *data);
	int (*get_iout)(int *iout, void *data);
	int (*get_vrect)(int *vrect, void *data);
	int (*get_temp)(int *temp, void *data);
	int (*get_tx_adapter)(int *adapter, void *data);
	int (*get_tx_type)(int *type, void *data);
	int (*get_tx_adapter_by_i2c)(int *adapter, void *data);
	int (*set_enable_mode)(enum enable_wireless_type type, bool en, void *data);
	int (*is_car_adapter)(u8 *car, void *data);
	int (*set_fw_bin)(const u8 *buf, int len, void *data);
	int (*get_rx_rtx_mode)(int *val, void *data);
	int (*get_rx_int_flag)(int *flag, void *data);
	int (*get_rx_power_mode)(u8 *mode, void *data);
	int (*get_tx_max_power)(u8 *power, void *data);
	int (*get_detected_freq)(int *freq_khz, void *data);
	int (*get_auth_value)(int *auth, void *data);
	int (*set_adapter_voltage)(int vol, void *data);
	int (*get_tx_uuid)(u8 *uuid, void *data);
	int (*set_fod_params)(int val, void *data);
	int (*get_rx_fastcharge_status)(u8 *status, void *data);
	int (*receive_transparent_data)(u8 *buf, int len, int *rcv_len, void *data);
	int (*send_transparent_data)(u8 *buf, u8 len, void *data);
	int (*get_ss_voltage)(int *val, void *data);
	int (*do_renego)(u8 max_power, void *data);
	int (*set_parallel_charge)(bool en, void *data);
	int (*get_vout_setted)(int *val, void *data);
	int (*get_poweroff_err_code)(u8 *val, void *data);
	int (*get_rx_err_code)(u8 *err_code, u8 *err_type, void *data);
	int (*get_tx_err_code)(u8 *err_code, u8 *err_type, void *data);
	int (*get_project_vendor)(int *val, void *data);
	int (*get_saved_fw_version)(char *buf, void *data);
	int (*check_i2c_is_ok)(void *data);
	int (*enable_rev_fod)(bool en, void *data);
	int (*send_tx_q_value)(u8 q_value, void *data);
	int (*download_fw_from_bin)(void *data);
	int (*erase_fw)(void *data);
	int (*check_ic_fw_version)(u8 *res, void *data);
	int (*download_fw_from_image)(void *data);
	int (*set_confirm_data)(void *data);
	int (*receive_test_cmd)(u8 *buf, int *len, void *data);
	int (*process_factory_cmd)(u8 cmd, void *data);
	int (*get_hall_n_gpio_status)(u8 *val, void *data);
	int (*get_hall_s_gpio_status)(u8 *val, void *data);
	int (*get_magnetic_case_flag)(u8 *val, void *data);
	int (*check_fw_update)(bool *need_update, void *data);
	int (*set_debug_fod)(int *params, int count, void *data);
	int (*get_debug_fod_type)(enum wls_debug_set_fod_type *type, void *data);
	int (*set_debug_fod_params)(void *data);
	int (*set_tx_cust_operation)(void *data);
	int (*set_tx_fan_speed)(int val, void *data);
	int (*get_tx_fan_speed)(int *val, void *data);
	int (*get_rx_offset)(int *val, void *data);
	int (*set_rx_offset)(int val, void *data);
	int (*set_rx_sleep_mode)(int val, void *data);
	int (*set_rx_standby_mode)(void *data);
	int (*enable_vsys_ctrl)(bool en, void *data);
	int (*get_trx_isense)(int *val, void *data);
	int (*get_trx_vrect)(int *val, void *data);
	int (*get_phone_case_category)(int *val, void *data);
	int (*set_phone_case_category)(int val, void *data);
	int (*get_fw_upgrade_fail_info)(const char **info, void *data);
	int (*get_rsv_eppmode_fail)(int *val, void *data);
	int (*switch_bridge)(bool en, void *data);
	int (*get_rx_brg_status)(u8 *val, void *data);
	int (*update_tx_magnetic_case_status)(void *data);
	int (*set_cp_mode)(int val, void *data);
	int (*set_external_boost_enable)(void *data);
	int (*get_tx_vout)(void *data);
	int (*get_tx_iout)(void *data);
	int (*get_pen_mac)(void *data);
	int (*get_pen_soc)(void *data);
	int (*get_pen_full_flag)(void *data);
	int (*get_pen_up_hall_n)(void *data);
	int (*get_pen_down_hall_n)(void *data);
	int (*get_pen_up_hall_s)(void *data);
	int (*get_pen_down_hall_s)(void *data);
	int (*get_pen_hall_ppe_n)(void *data);
	int (*get_pen_hall_ppe_s)(void *data);
	int (*get_pen_place_err)(void *data);
	int (*set_pen_place_err)(void *data);
	int (*set_hboost_enable)(void *data);
	int (*set_charge_type)(void *data);
	int (*get_reverse_chg_en)(void *data);
	int (*rsvd_86)(void *data);
};

extern __printf(1, 2) void __mca_log_debug(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_info(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_err(const char *fmt, ...) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val, u32 def) __weak;
extern int mca_parse_dts_u8_count(struct device_node *np, const char *name, int max_rows,
				  int row_len) __weak;
extern int mca_parse_dts_u8_array(struct device_node *np, const char *name, u8 *arr,
				  int len) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int row_len) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **out) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int platform_class_wireless_register_ops(int role, void *data,
						struct platform_class_wireless_ops *ops) __weak;

static int sc96281_get_fw_image(struct sc96281_chip *chip)
{
	size_t off = (size_t)chip->fw_version_index * SC96281_FW_IMAGE_SIZE;

	if (chip->fw_data)
		return 0;
	if (!chip->fw_image &&
	    request_firmware_direct(&chip->fw_image, SC96281_FW_NAME, chip->dev))
		return -ENOENT;
	if (chip->fw_image->size < off + SC96281_FW_IMAGE_SIZE)
		return -EINVAL;

	chip->fw_data = chip->fw_image->data + off;
	chip->fw_data_size = SC96281_FW_IMAGE_SIZE;

	return 0;
}

static int sc96281_get_pgm_image(struct sc96281_chip *chip, const u8 **pgm, size_t *len)
{
	if (!chip->pgm_image &&
	    request_firmware_direct(&chip->pgm_image, SC96281_PGM_NAME, chip->dev))
		return -ENOENT;
	if (chip->pgm_image->size != SC96281_PGM_SIZE)
		return -EINVAL;

	*pgm = chip->pgm_image->data;
	*len = chip->pgm_image->size;

	return 0;
}

static int __sc96281_read_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len)
{
	int ret;

	ret = regmap_raw_read(chip->regmap, reg, data, len);
	if (ret < 0)
		sc_err("i2c read fail: can't read from reg 0x%04X\n", reg);

	return ret;
}

/* The register file is accessed in aligned 32-bit words. */
static int sc96281_read_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len)
{
	u8 offset, pad;
	u16 reg_aligned;
	int size;
	u8 *buf;
	int ret;

	if (chip->fw_updating == 1) {
		sc_err("firmware programming\n");
		return -1;
	}

	mutex_lock(&chip->i2c_rw_lock);

	if (chip->shutdown_flag == 1) {
		sc_err("failed block read, device is shutdown\n");
		ret = 0;
		goto out_unlock;
	}

	offset = reg & 0x3;
	reg_aligned = reg & 0xfffc;
	pad = ((reg + len) & 0x3) ? 4 - ((reg + len) & 0x3) : 0;
	size = offset + len + pad;

	buf = kmalloc(size, GFP_KERNEL);
	ret = __sc96281_read_block(chip, reg_aligned, buf, size);
	if (ret) {
		sc_err("read fail\n");
		goto out_free;
	}

	memcpy(data, buf + offset, len);

out_free:
	kfree(buf);
out_unlock:
	mutex_unlock(&chip->i2c_rw_lock);
	return ret;
}

static int sc96281_get_tdie(struct sc96281_chip *chip, u16 *tdie)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0178, (u8 *)tdie, 2);
	if (ret)
		sc_err("sc96281 get tdie fail\n");
	else
		sc_info("sc96281 get tdie: %d\n", *tdie);

	return ret;
}

static int sc96281_check_i2c(struct sc96281_chip *chip)
{
	u8 val = 0x55;
	int ret;

	ret = sc96281_write_block(chip, 0x01cf, &val, 1);
	if (ret) {
		sc_err("sc96281 check i2c write fail\n");
		return ret;
	}

	msleep(20);

	ret = sc96281_read_block(chip, 0x01cf, &val, 1);
	if (ret < 0) {
		sc_err("sc96281 check i2c read fail\n");
		return ret;
	}

	if (val != 0x55) {
		sc_err("i2c check failed!\n");
		return -1;
	}

	sc_info("i2c check ok!\n");
	return ret;
}

static int __sc96281_write_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len)
{
	int ret;

	ret = regmap_raw_write(chip->regmap, reg, data, len);
	if (ret < 0)
		sc_err("i2c write fail: can't write 0x%04X: %d\n", reg, ret);

	return ret;
}

/*
 * The register file is written in aligned 32-bit words: the bytes around an
 * unaligned range are read back first so the whole words can be written.
 */
static int sc96281_write_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len)
{
	u8 offset, tail, total;
	u16 reg_aligned;
	u8 *buf = NULL;
	int ret;

	if (chip->fw_updating == 1) {
		sc_err("firmware programming\n");
		return -1;
	}

	mutex_lock(&chip->i2c_rw_lock);

	if (chip->shutdown_flag == 1) {
		sc_err("failed block write, device is shutdown\n");
		ret = 0;
		goto out;
	}

	offset = reg & 0x3;
	buf = kmalloc(len + 8, GFP_KERNEL);
	reg_aligned = reg & 0xfffc;

	if (offset) {
		ret = __sc96281_write_read_block(chip, reg_aligned, buf, len + 8);
		if (ret) {
			sc_err("sc96281 block read failed: reg=0x%04X len=%d ret=%d\n",
			       reg_aligned, offset, ret);
			goto out;
		}
	}
	memcpy(buf + offset, data, len);
	total = offset + len;

	if ((reg + len) & 0x3) {
		tail = 4 - ((reg + len) & 0x3);
		ret = __sc96281_write_read_block(chip, reg_aligned + total, buf + total, tail);
		if (ret) {
			sc_err("sc96281 block read failed: reg=0x%04X len=%d ret=%d\n",
			       reg_aligned + total, tail, ret);
			goto out;
		}
		total += tail;
	}

	ret = __sc96281_write_block(chip, reg_aligned, buf, total);

out:
	kfree(buf);
	mutex_unlock(&chip->i2c_rw_lock);
	return ret;
}

static int sc96281_rx_get_ce_value(struct sc96281_chip *chip, u8 *ce)
{
	int ret;

	ret = sc96281_read_block(chip, 0x01b4, ce, 1);
	if (ret)
		sc_err("sc96281 get rx value fail\n");

	return ret;
}

static int sc96281_rx_get_vrect(struct sc96281_chip *chip, u16 *vrect)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0168, (u8 *)vrect, 2);
	if (ret)
		sc_err("sc96281 get vrect fail\n");
	else
		sc_info("sc96281 get vrect: %d\n", *vrect);

	return ret;
}

static int sc96281_rx_get_vout(struct sc96281_chip *chip, u16 *vout)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0160, (u8 *)vout, 2);
	if (ret)
		sc_err("sc96281 get vout fail\n");
	else
		sc_info("sc96281 get vout: %d\n", *vout);

	return ret;
}

static int sc96281_rx_get_iout(struct sc96281_chip *chip, u16 *iout)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0164, (u8 *)iout, 2);
	if (ret)
		sc_err("sc96281 get iout fail\n");
	else
		sc_info("sc96281 get iout: %d\n", *iout);

	return ret;
}

static int sc96281_rx_set_cmd(struct sc96281_chip *chip, u32 cmd)
{
	int ret;

	ret = sc96281_write_block(chip, 0x0100, (u8 *)&cmd, 4);
	if (ret)
		sc_err("sc96281 set cmd 0x%x fail\n", cmd);
	else
		sc_info("sc96281 set cmd 0x%x success\n", cmd);

	return ret;
}

static int sc96281_rx_set_Vout(struct sc96281_chip *chip, u16 vout)
{
	int ret;

	if (sc96281_write_block(chip, 0x0034, (u8 *)&vout, 2))
		sc_err("sc96281 set vout fail\n");

	ret = sc96281_rx_set_cmd(chip, 0x4000);
	if (ret)
		sc_err("sc96281 set cmd fail\n");

	return ret;
}

static int sc96281_rx_recv_fsk_pkt(struct sc96281_chip *chip, u8 *pkt)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0140, pkt, 32);
	if (ret)
		sc_err("sc96281 read recv fsk pkt fail\n");

	return ret;
}

static int sc96281_rx_set_cust_cmd(struct sc96281_chip *chip, u32 cmd)
{
	int ret;

	ret = sc96281_write_block(chip, 0x01d0, (u8 *)&cmd, 4);
	if (ret)
		sc_err("sc96281 set cust cmd 0x%x fail\n", cmd);
	else
		sc_info("sc96281 set cust cmd 0x%x success\n", cmd);

	return ret;
}

static int sc96281_rx_send_ask_pkt(struct sc96281_chip *chip, u8 *pkt, bool cust)
{
	int ret;

	if (sc96281_write_block(chip, 0x0120, pkt, 32))
		sc_err("sc96281 write send ask pkt 0x%x fail\n", pkt[0]);

	if (cust)
		ret = sc96281_rx_set_cust_cmd(chip, 0x10000000);
	else
		ret = sc96281_rx_set_cmd(chip, 0x0004);
	if (ret) {
		sc_err("sc96281 set cmd fail\n");
		return ret;
	}

	sc_info("sc96281 set cmd ask 0x%X %X %X %X %X %X %X %X",
		pkt[0], pkt[1], pkt[2], pkt[3], pkt[4], pkt[5], pkt[6], pkt[7]);

	return ret;
}

/* Each 32-byte parameter set holds the 16 BPP FOD bytes followed by the 16 EPP FOD bytes. */
static int sc96281_write_fod_to_ic(struct sc96281_chip *chip, struct sc96281_fod *fod,
				   unsigned int idx)
{
	u8 *params = &fod->params[idx * 32];
	int ret;

	ret = sc96281_write_block(chip, 0x0060, params, 16);
	ret |= sc96281_write_block(chip, 0x0070, params + 16, 16);
	ret |= sc96281_rx_set_cust_cmd(chip, 0x00000001);
	if (ret)
		sc_err("sc96281 set 16-segment fod fail\n");
	else
		sc_info("sc96281 set 16-segment fod success\n");

	return ret;
}

static int sc96281_vsys_ctrl(struct sc96281_chip *chip, bool en)
{
	u8 val = en ? 3 : 0;
	int ret;

	ret = sc96281_write_block(chip, 0x0090, &val, 1);
	if (ret)
		sc_err("write vsys ctrl fail\n");
	else
		sc_info("write vsys ctrl to %d success\n", en);

	return ret;
}

static int sc96281_rx_clr_int(struct sc96281_chip *chip, u32 int_clr)
{
	int ret;

	ret = sc96281_write_block(chip, 0x010c, (u8 *)&int_clr, 4);
	if (ret)
		sc_err("sc96281 clear rx int fail\n");

	return ret;
}

static int sc96281_rx_get_int(struct sc96281_chip *chip, u32 *int_flag)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0108, (u8 *)int_flag, 4);
	if (ret)
		sc_err("sc96281 clear rx int fail\n");

	return ret;
}

static int sc96281_tx_set_cmd(struct sc96281_chip *chip, u32 cmd)
{
	int ret;

	ret = sc96281_write_block(chip, 0x0100, (u8 *)&cmd, 4);
	if (ret)
		sc_err("sc96281 tx set cmd fail\n");

	return ret;
}

static int sc96281_tx_clr_int(struct sc96281_chip *chip, u32 int_clr)
{
	int ret;

	ret = sc96281_write_block(chip, 0x010c, (u8 *)&int_clr, 4);
	if (ret)
		sc_err("sc96281 clear tx int fail\n");

	return ret;
}

static int sc96281_tx_get_int(struct sc96281_chip *chip, u32 *int_flag)
{
	int ret;

	ret = sc96281_read_block(chip, 0x0108, (u8 *)int_flag, 4);
	if (ret)
		sc_err("sc96281 clear tx int fail\n");

	return ret;
}

/* Reads back the bytes around an unaligned write, called with i2c_rw_lock held. */
static int __sc96281_write_read_block(struct sc96281_chip *chip, u16 reg, u8 *data, u8 len)
{
	u8 offset = reg & 0x3;
	u16 reg_aligned = reg & 0xfffc;
	u8 pad = ((reg + len) & 0x3) ? 4 - ((reg + len) & 0x3) : 0;
	u16 size = offset + len + pad;
	u8 *buf;
	int ret;

	buf = kmalloc(size, GFP_KERNEL);
	ret = __sc96281_read_block(chip, reg_aligned, buf, size);
	if (ret) {
		sc_err("read fail\n");
		goto out;
	}

	memcpy(data, buf + offset, len);

out:
	kfree(buf);
	return ret;
}

static int sc96281_parse_params(struct device_node *np, const char *name, u8 *params);

static void sc96281_interrupt_work(struct work_struct *work)
{
	struct sc96281_chip *chip = container_of(to_delayed_work(work), struct sc96281_chip,
						 interrupt_work);
	u32 int_val = 0;
	int flag = 0;
	int ret;

	mutex_lock(&chip->wireless_chg_int_lock);

	ret = sc96281_get_rx_rtx_mode(&chip->trx_mode, chip);
	if (ret < 0) {
		sc_err("get rtx mode fail\n");
		goto out;
	}
	sc_info("trx_mode = %d\n", chip->trx_mode);

	if (chip->trx_mode == 1) {
		ret = sc96281_tx_get_int(chip, &int_val);
		if (ret < 0) {
			sc_err("get tx int flag fail\n");
			goto out;
		}
		sc96281_tx_clr_int(chip, int_val);

		if (int_val & BIT(21))
			mca_strategy_func_process(4, 8, 1);
		if (int_val & BIT(14))
			mca_strategy_func_process(4, 8, 2);
		if (int_val & BIT(19))
			mca_strategy_func_process(4, 8, 3);
		if (int_val & BIT(15))
			mca_strategy_func_process(4, 8, 4);
		if (int_val & BIT(18))
			mca_strategy_func_process(4, 8, 6);
		if (int_val & BIT(17))
			mca_strategy_func_process(4, 8, 9);
		if (int_val & BIT(9))
			mca_strategy_func_process(4, 8, 10);
		if (int_val & BIT(25))
			mca_strategy_func_process(4, 8, 11);
		if (int_val & BIT(16))
			mca_strategy_func_process(4, 8, 12);
		if (int_val & BIT(29))
			mca_strategy_func_process(4, 8, 14);
		if (int_val & BIT(30))
			mca_strategy_func_process(4, 8, 13);
		sc_info("get tx int 0x%x\n", int_val);
	} else {
		ret = sc96281_rx_get_int(chip, &int_val);
		if (ret < 0) {
			sc_err("get rx int flag fail\n");
			goto out;
		}
		sc96281_rx_clr_int(chip, int_val);

		if (int_val & BIT(19))
			flag |= BIT(0);
		if (int_val & BIT(28))
			flag |= BIT(1);
		if (int_val & BIT(27))
			flag |= BIT(2);
		if (int_val & BIT(23))
			flag |= BIT(3);
		if (int_val & BIT(9))
			flag |= BIT(8);
		if (int_val & BIT(10))
			flag |= BIT(9);
		if (int_val & BIT(26))
			flag |= BIT(10);
		if (int_val & (BIT(5) | BIT(6)))
			flag |= BIT(11);
		if (int_val & BIT(14))
			flag |= BIT(14);
		if (int_val & BIT(24))
			flag |= BIT(15);
		if (int_val & BIT(25))
			flag |= BIT(16);
		chip->rx_int_flag = flag;
		sc_info("get rx int 0x%x, flag %d \n", int_val, chip->rx_int_flag);
		mca_strategy_func_process(2, 8, chip->rx_int_flag);
	}

out:
	chip->rx_int_flag = 0;
	mutex_unlock(&chip->wireless_chg_int_lock);
	sc_info("already clear int and unlock mutex\n");
}

static void sc96281_pg_det_work(struct work_struct *work)
{
	struct sc96281_chip *chip = container_of(to_delayed_work(work), struct sc96281_chip,
						 pg_det_work);

	if (chip->power_good_gpio < 0)
		return;

	if (gpio_get_value(chip->power_good_gpio)) {
		if (chip->power_good == 1) {
			sc_info("wireless is already attached\n");
			return;
		}
		sc_info("power_good high, wireless attached\n");
		chip->power_good = 1;
		mca_event_block_notify(0, 3, NULL);
	} else {
		sc_info("power_good low, wireless detached\n");
		chip->power_good = 0;
		mca_event_block_notify(0, 2, NULL);
		memset(&chip->rx_status, 0, sizeof(chip->rx_status));
	}
}

static void sc96281_init_detect_work(struct work_struct *work)
{
	struct sc96281_chip *chip = container_of(to_delayed_work(work), struct sc96281_chip,
						 init_detect_work);
	int pg;

	if (chip->power_good_gpio < 0)
		return;

	pg = gpio_get_value(chip->power_good_gpio);
	sc_info("init power good: %d\n", pg);
	if (pg) {
		sc96281_set_enable_mode(ENABLE_WIRELESS_BY_DRIVER, false, chip);
		usleep_range(125000, 150000);
		sc96281_set_enable_mode(ENABLE_WIRELESS_BY_DRIVER, true, chip);
	}
}

static void sc96281_hall_interrupt_work(struct work_struct *work)
{
	struct sc96281_chip *chip = container_of(to_delayed_work(work), struct sc96281_chip,
						 hall_interrupt_work);
	bool attached;

	if (chip->hall_n_gpio >= 0)
		chip->hall_n_status = !!gpio_get_value(chip->hall_n_gpio);
	if (chip->hall_s_gpio >= 0)
		chip->hall_s_status = !!gpio_get_value(chip->hall_s_gpio);

	sc_info("hall interrupt, n: %d, s: %d\n", chip->hall_n_status, chip->hall_s_status);

	attached = !(chip->hall_n_status && chip->hall_s_status);
	if (chip->magnetic_case_flag == attached) {
		sc_info("magnetic case already %s\n", attached ? "attached" : "detached");
		return;
	}

	chip->magnetic_case_flag = attached;
	sc_info("magnetic case %s\n", attached ? "attached" : "detached");
	mca_strategy_func_process(2, 72, chip->magnetic_case_flag);
}

static int sc96281_shutdown_cb(struct notifier_block *nb, unsigned long code, void *unused)
{
	struct sc96281_chip *chip = container_of(nb, struct sc96281_chip, reboot_nb);

	if (code == SYS_DOWN || code == SYS_POWER_OFF) {
		sc_info("start adsp shutdown\n");
		if (chip->power_good == 1) {
			sc96281_set_enable_mode(ENABLE_WIRELESS_BY_DRIVER, false, chip);
			msleep(150);
			sc96281_set_enable_mode(ENABLE_WIRELESS_BY_DRIVER, true, chip);
		}
	}

	return NOTIFY_DONE;
}

static int sc96281_parse_params(struct device_node *np, const char *name, u8 *params)
{
	u8 *buf;
	int count, i;

	if (!strcmp(name, "null")) {
		sc_info("no need parse params\n");
		return -1;
	}

	count = mca_parse_dts_u8_count(np, name, 16, 2);
	if (count < 0) {
		sc_err("parse %s failed\n", name);
		return -1;
	}

	buf = kzalloc(count, GFP_KERNEL);
	mca_parse_dts_u8_array(np, name, buf, count);
	for (i = 0; i < count / 2; i++) {
		params[2 * i] = buf[2 * i];
		params[2 * i + 1] = buf[2 * i + 1];
		sc_dbg("[%d]params: gain:%d, offset:%d\n", i, buf[2 * i], (s8)buf[2 * i + 1]);
	}
	kfree(buf);

	return 0;
}

static int sc96281_get_rx_rtx_mode(int *val, void *data)
{
	struct sc96281_chip *chip = data;
	u32 mode = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x114, (u8 *)&mode, 4);
	if (ret) {
		sc_err("wls_get_rtx_mode fail\n");
		*val = 0;
	} else {
		*val = !!(mode & BIT(2));
		sc_info("%d\n", *val);
	}

	return ret;
}

static int sc96281_set_enable_mode(enum enable_wireless_type type, bool en, void *data)
{
	struct sc96281_chip *chip = data;
	static int disable_votes;
	static bool enable_status = true;
	u8 val = 0x55;
	int ret = 0;

	mutex_lock(&chip->wireless_enable_lock);
	if (en)
		disable_votes &= ~type;
	else
		disable_votes |= type;
	sc_info("en_type: %d, vote: %d, disable_votes: %d, enable_status: %d\n",
		type, en, disable_votes, enable_status);

	if (!disable_votes == enable_status)
		goto out;

	enable_status = !disable_votes;
	sc_info("set enable mode:%d\n", en);
	if (!enable_status)
		sc96281_write_block(chip, 0x1cf, &val, 1);

	ret = gpio_direction_output(chip->enable_gpio, !enable_status);
	if (ret)
		sc_err("set direction for enable gpio [%d] fail\n", chip->enable_gpio);
	sc_info("enable gpio val is :%d\n", gpio_get_value(chip->enable_gpio));

out:
	mutex_unlock(&chip->wireless_enable_lock);
	return ret;
}

static irqreturn_t sc96281_interrupt_handler(int irq, void *data)
{
	struct sc96281_chip *chip = data;

	sc_info("sc96281_interrupt_handler\n");
	queue_delayed_work(system_wq, &chip->interrupt_work, 0);

	return IRQ_HANDLED;
}

static irqreturn_t sc96281_power_good_handler(int irq, void *data)
{
	struct sc96281_chip *chip = data;

	sc_info("power_good detected\n");
	queue_delayed_work(system_wq, &chip->pg_det_work, 0);

	return IRQ_HANDLED;
}

static irqreturn_t sc96281_hall_interrupt_handler(int irq, void *data)
{
	struct sc96281_chip *chip = data;

	sc_info("hall_int detected\n");
	queue_delayed_work(system_wq, &chip->hall_interrupt_work, 0);

	return IRQ_HANDLED;
}

static int sc96281_tx_enable(struct sc96281_chip *chip, bool en)
{
	int ret;

	if (en) {
		ret = sc96281_tx_set_cmd(chip, 0x80000);
		if (ret) {
			sc_err("enter TX mode fail\n");
			return ret;
		}
		sc_err("enter TX mode success\n");
	} else {
		ret = sc96281_tx_set_cmd(chip, 0x40000);
		if (ret) {
			sc_err("exit TX mode fail\n");
			return ret;
		}
		sc_err("exit TX mode success\n");
	}

	return 0;
}

static int sc96281_enable_reverse_chg(bool en, void *data)
{
	struct sc96281_chip *chip = data;

	chip->rtx_mode = en;

	return sc96281_tx_enable(chip, en);
}

static int sc96281_is_present(int *present, void *data)
{
	struct sc96281_chip *chip = data;

	*present = chip->power_good;

	return 0;
}

static int sc96281_set_vout(int vol, void *data)
{
	struct sc96281_chip *chip = data;
	s8 cep = 0;
	int ret;

	if (chip->power_good != 1)
		return -1;

	mutex_lock(&chip->data_transfer_lock);
	msleep(20);

	if (chip->parallel_charge == 1) {
		ret = sc96281_rx_get_ce_value(chip, (u8 *)&cep);
		if (abs(cep) >= 2 && chip->vout_setted <= vol) {
			sc_info("vol:%d ,cep %d, not set\n", vol, cep);
			goto out;
		}
	}

	if (vol < 4000)
		vol = 6000;
	else if (vol > 19500)
		vol = 19500;

	ret = sc96281_rx_set_Vout(chip, vol);
	if (ret) {
		sc_err("sc96281 set vout fail\n");
	} else {
		chip->vout_setted = vol;
		sc_info("wls_set_vout: %d, cep: %d\n", vol, cep);
	}

out:
	mutex_unlock(&chip->data_transfer_lock);

	return ret;
}

static int sc96281_get_vout(int *vout, void *data)
{
	struct sc96281_chip *chip = data;
	u16 val = 0;
	int ret;

	if (!chip->power_good && !chip->rtx_mode) {
		*vout = 0;
		return -1;
	}

	ret = sc96281_rx_get_vout(chip, &val);
	if (ret)
		return ret;

	*vout = val;

	return 0;
}

static int sc96281_get_iout(int *iout, void *data)
{
	struct sc96281_chip *chip = data;
	u16 val = 0;
	int ret;

	if (!chip->power_good && !chip->rtx_mode) {
		*iout = 0;
		return -1;
	}

	ret = sc96281_rx_get_iout(chip, &val);
	if (ret)
		return ret;

	*iout = val;

	return 0;
}

static int sc96281_get_vrect(int *vrect, void *data)
{
	struct sc96281_chip *chip = data;
	u16 val = 0;
	int ret;

	if (!chip->power_good && !chip->rtx_mode) {
		*vrect = 0;
		return -1;
	}

	ret = sc96281_rx_get_vrect(chip, &val);
	if (ret)
		return ret;

	*vrect = val;

	return 0;
}

static int sc96281_get_temp(int *temp, void *data)
{
	struct sc96281_chip *chip = data;
	u16 tdie = 0;
	int ret;

	if (!chip->power_good && !chip->rtx_mode) {
		*temp = 0;
		return -1;
	}

	ret = sc96281_get_tdie(chip, &tdie);
	if (!ret)
		*temp = tdie / 10;
	sc_info("wls_get_rx_temp: %d\n", *temp);

	return ret;
}

static int sc96281_get_tx_adapter(int *adapter, void *data)
{
	struct sc96281_chip *chip = data;

	*adapter = chip->power_good == 1 ? chip->adapter_type : 0;
	sc_info("wls_get_adapter: %d\n", chip->adapter_type);

	return 0;
}

static int sc96281_get_tx_type(int *type, void *data)
{
	struct sc96281_chip *chip = data;

	*type = chip->power_good == 1 ? chip->tx_type : 0;
	sc_info("wls_get_tx_type: %d\n", chip->tx_type);

	return 0;
}

static int sc96281_get_tx_adapter_by_i2c(int *adapter, void *data)
{
	struct sc96281_chip *chip = data;
	u8 val = 0;

	if (!chip->power_good) {
		*adapter = 0;
		return 0;
	}

	if (!sc96281_read_block(chip, 0x1d8, &val, 1))
		chip->adapter_type = val;

	*adapter = chip->power_good == 1 ? chip->adapter_type : 0;
	sc_info("wls_get_adapter: %d\n", chip->adapter_type);

	return 0;
}

static int sc96281_is_car_adapter(u8 *car, void *data)
{
	struct sc96281_chip *chip = data;

	*car = chip->is_car_adapter;

	return 0;
}

static int sc96281_set_fw_bin(const u8 *buf, int len, void *data)
{
	struct sc96281_chip *chip = data;
	static u16 total_length;
	static u8 serial_number;
	static u8 fw_area;

	sc_info("buf:%s, count:%d\n", (const char *)buf, len);

	if (!strncmp((const char *)buf, "length:", 7)) {
		if (kstrtou16((const char *)buf + 7, 10, &total_length))
			return -EINVAL;
		serial_number = 0;
		chip->fw_bin_size = total_length;
		sc_info("total_length:%d, serial_number:%d\n", total_length, serial_number);
	} else if (!strncmp((const char *)buf, "area:", 5)) {
		if (kstrtou8((const char *)buf + 5, 10, &fw_area))
			return -EINVAL;
		sc_info("area:%d\n", fw_area);
	} else {
		memcpy(&chip->fw_bin[(u32)(serial_number * len)], buf, len);
		serial_number++;
		sc_info("serial_number:%d, count:%d\n", serial_number, len);
	}

	return len;
}

static int sc96281_get_rx_int_flag(int *flag, void *data)
{
	struct sc96281_chip *chip = data;

	*flag = chip->rx_int_flag;

	return 0;
}

static int sc96281_get_rx_power_mode(u8 *mode, void *data)
{
	struct sc96281_chip *chip = data;
	u8 val[4] = { 0 };
	int ret;

	ret = sc96281_read_block(chip, 0x114, val, 4);
	if (ret) {
		sc_err("wls_get_rx_pwrmode fail\n");
		*mode = 0;
	} else {
		*mode = !!(val[0] & 0x10);
		sc_info("%d\n", *mode);
	}

	return ret;
}

static int sc96281_get_tx_max_power(u8 *power, void *data)
{
	struct sc96281_chip *chip = data;
	u8 val[4] = { 0 };
	int ret;

	ret = sc96281_read_block(chip, 0x1b0, val, 4);
	if (ret) {
		sc_err("wls_get_rx_pwrmode fail\n");
		*power = 0;
	} else {
		*power = val[2] >> 1;
		sc_info("%d\n", *power);
	}

	return ret;
}

static int sc96281_get_detected_freq_khz(int *freq_khz, void *data)
{
	struct sc96281_chip *chip = data;
	u16 freq = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x174, (u8 *)&freq, 2);
	*freq_khz = freq / 10;
	sc_info("freq_khz: %d\n", *freq_khz);

	return ret;
}

static int sc96281_get_auth_value(int *auth, void *data)
{
	struct sc96281_chip *chip = data;
	u32 auth_data = 0;
	u32 uuid = 0;
	u8 adapter = 0;
	u8 tx_type = 0;
	int ret;

	if (!chip->power_good) {
		*auth = 0;
		return 0;
	}

	ret = sc96281_read_block(chip, 0x1d4, (u8 *)&auth_data, 4);
	if (ret) {
		sc_err("fail, ret = %d\n", ret);
		return ret;
	}
	sc_info("auth_data = 0x%x\n", auth_data);

	if (!(auth_data & BIT(2)))
		chip->tx_type = 0;
	else if (!sc96281_read_block(chip, 0x1da, &tx_type, 1))
		chip->tx_type = tx_type;

	if (!sc96281_read_block(chip, 0x1d8, &adapter, 1))
		chip->adapter_type = adapter ? adapter : 8;

	if ((auth_data & BIT(4)) && !sc96281_read_block(chip, 0x1dc, (u8 *)&uuid, 4)) {
		uuid = swab32(uuid);
		memcpy(chip->tx_uuid, &uuid, 4);
	}

	*auth = auth_data;
	sc_info("adapter type: %d\n", chip->adapter_type);
	sc_info("uuid: 0x%x, 0x%x, 0x%x, 0x%x\n",
		chip->tx_uuid[0], chip->tx_uuid[1], chip->tx_uuid[2], chip->tx_uuid[3]);
	sc_info("tx type: 0x%x\n", chip->tx_type);

	return 0;
}

static int sc96281_set_adapter_voltage(int vol, void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	if (vol < 4000 || vol > 30000)
		vol = 6000;

	ret = sc96281_write_block(chip, 0x1e0, (u8 *)&vol, 2);
	if (ret) {
		sc_err("wls_set_adapter_voltage to %dmV fail\n", vol);
		return ret;
	}

	ret = sc96281_rx_set_cust_cmd(chip, 0x80000);
	sc_info("wls_set_adapter_voltage to %dmV success\n", vol);

	return ret;
}

static int sc96281_get_tx_uuid(u8 *uuid, void *data)
{
	struct sc96281_chip *chip = data;

	if (chip->power_good != 1)
		return -1;

	memcpy(uuid, chip->tx_uuid, 4);

	return 0;
}

static int sc96281_set_fod_params(int val, void *data)
{
	struct sc96281_chip *chip = data;
	struct sc96281_fod *fod;
	u32 idx, uuid;
	int i, j;

	if (chip->hall_n_status == 1) {
		if (chip->hall_s_status)
			idx = 0;
		else
			idx = chip->support_hall ? 1 : 0;
	} else {
		idx = chip->support_hall ? 2 : 0;
	}

	uuid = (chip->tx_uuid[0] << 24) | (chip->tx_uuid[1] << 16) | (chip->tx_uuid[2] << 8) |
	       chip->tx_uuid[3];
	sc_info("uuid: 0x%x,0x%x,0x%x,0x%x\n",
		chip->tx_uuid[0], chip->tx_uuid[1], chip->tx_uuid[2], chip->tx_uuid[3]);

	if (chip->cp_mode == 2) {
		for (i = 0; i < chip->fod_params_2_1_count; i++) {
			fod = &chip->fod_params_2_1[i];
			if (uuid != fod->uuid)
				continue;
			sc_info("found 2_1 fod params\n");
			for (j = 0; j < fod->count; j++)
				sc_info("fod gain:%d offset:%d\n", fod->params[idx * 32 + j * 2],
					(s8)fod->params[idx * 32 + j * 2 + 1]);
			goto write;
		}
	}

	for (i = 0; i < chip->fod_params_count; i++) {
		fod = &chip->fod_params[i];
		if (uuid != fod->uuid)
			continue;
		sc_info("found fod params\n");
		for (j = 0; j < fod->count; j++)
			sc_info("fod gain:%d offset:%d\n", fod->params[idx * 32 + j * 2],
				(s8)fod->params[idx * 32 + j * 2 + 1]);
		goto write;
	}

	sc_info("can not found fod params, use default fod\n");
	fod = &chip->fod_params_default;

write:
	sc96281_write_fod_to_ic(chip, fod, idx);

	return 0;
}

static int sc96281_rx_get_cust_flag(struct sc96281_chip *chip, u32 *flag)
{
	int ret;

	ret = sc96281_read_block(chip, 0x1d4, (u8 *)flag, 4);
	if (ret)
		sc_err("sc96281 rx get cust flag fail\n");
	else
		sc_info("sc96281 rx get cust flag 0x%x\n", *flag);

	return ret;
}

static int sc96281_get_rx_fastcharge_status(u8 *status, void *data)
{
	struct sc96281_chip *chip = data;
	u32 flag = 0;
	int ret;

	ret = sc96281_rx_get_cust_flag(chip, &flag);
	if (!ret) {
		*status = flag & 0x20;
		chip->rx_fastchg_status = *status;
		sc_info("fastch result: %d\n", *status);
	}

	return ret;
}

/* Qi packet size from the header byte, without the header itself */
static u8 sc96281_qi_pkt_size(u8 header)
{
	if (header < 0x20)
		return 1;
	if (header < 0x80)
		return ((header - 0x20) >> 4) + 2;
	if (header < 0xe0)
		return ((header - 0x80) >> 3) + 8;

	return ((header - 0xe0) >> 2) + 20;
}

static int sc96281_receive_transparent_data(u8 *buf, int len, int *rcv_len, void *data)
{
	struct sc96281_chip *chip = data;
	u8 fsk[32] = { 0 };
	u8 header, sent, data_len, sent_len;
	bool header_only;
	int ret, i;

	if (chip->power_good != 1)
		return 0;

	ret = sc96281_rx_recv_fsk_pkt(chip, fsk);
	if (ret)
		return ret;

	sc_info("receive_transparent_data fsk=%X %X %X %X %X %X %X %X\n",
		fsk[0], fsk[1], fsk[2], fsk[3], fsk[4], fsk[5], fsk[6], fsk[7]);

	header = fsk[0];
	sent = chip->last_ask_data[0];
	if ((u8)(header + 0x10) < 6 && sent == 5) {
		header_only = true;
		data_len = 1;
	} else if (header == 0x00 || header == 0x33 || header == 0x55 || header == 0xff) {
		header_only = true;
		data_len = 1;
	} else if (header == 0x2f && fsk[1] == 0x62) {
		header_only = false;
		data_len = 4;
	} else {
		header_only = false;
		data_len = sc96281_qi_pkt_size(header);
	}
	sent_len = sc96281_qi_pkt_size(sent);

	sc_info("receive_transparent_data data_length=%d\n", data_len);
	if (data_len > len) {
		sc_info("receive_transparent_data buffer overflow\n");
		return -1;
	}

	*rcv_len = data_len | ((u8)(sent_len + 1) << 4);
	memcpy(buf, chip->last_ask_data, sent_len + 1);
	buf += sent_len + 1;

	if (header_only) {
		buf[0] = fsk[0];
		sc_info("receive_transparent_data fsk.header=0x%x\n", fsk[0]);
	} else if (fsk[0] == 0x2f && fsk[1] == 0x62) {
		for (i = 0; i < data_len; i++) {
			buf[i] = fsk[i];
			sc_info("receive_transparent_data i=%d, data[i]=0x%x\n", i, fsk[i]);
		}
	} else {
		for (i = 0; i < data_len; i++) {
			buf[i] = fsk[i + 1];
			sc_info("receive_transparent_data i=%d, data[i]=0x%x\n", i, fsk[i + 1]);
		}
	}

	sc_info("receive_transparent_data rcv_len=0x%x\n", *rcv_len);

	return 0;
}

static int sc96281_send_transparent_data(u8 *buf, u8 len, void *data)
{
	struct sc96281_chip *chip = data;
	u8 ask[32] = { 0 };
	bool cust;
	int ret;

	sc_info("data[0] = 0x%x data[1] = 0x%x data[2] = 0x%x, length=%d\n",
		buf[0], buf[1], buf[2], len);

	cust = buf[0] < 2;
	memcpy(ask, buf + 1, len - 1);

	mutex_lock(&chip->data_transfer_lock);
	ret = sc96281_rx_send_ask_pkt(chip, ask, cust);
	if (ret) {
		sc_err("send transparent data %d failed\n", len);
	} else {
		sc_info("send transparent data %d success\n", len);
		memcpy(chip->last_ask_data, buf + 1, len - 1);
	}
	mutex_unlock(&chip->data_transfer_lock);

	return ret;
}

static int sc96281_get_ss_voltage(int *val, void *data)
{
	struct sc96281_chip *chip = data;
	u8 ss = 0;
	int ret;

	if (!chip->power_good) {
		*val = 0;
		return 0;
	}

	ret = sc96281_read_block(chip, 0x1a0, &ss, 1);
	if (ret) {
		sc_err("get ss failed\n");
		return ret;
	}

	*val = (u32)ss * 8500 / 255;
	chip->ss_voltage = *val;
	sc_info("ss=%d, ss_voltage=%d\n", ss, *val);

	return 0;
}

static int sc96281_do_renego(u8 max_power, void *data)
{
	struct sc96281_chip *chip = data;
	u8 val;
	int ret;

	sc_info("max_power = %d\n", max_power);

	if (chip->power_good != 1)
		return -1;

	val = max_power * 2;
	ret = sc96281_write_block(chip, 0x1e4, &val, 1);
	if (ret) {
		sc_err("renegotiate write parameter failed\n");
		return ret;
	}

	ret = sc96281_rx_set_cust_cmd(chip, 0x40000000);
	if (ret) {
		sc_err("renegotiate cmd failed\n");
		return ret;
	}

	return 0;
}

static int sc96281_set_parallel_charge(bool en, void *data)
{
	struct sc96281_chip *chip = data;

	chip->parallel_charge = en;
	sc_info("set_parallel_charge: %d\n", en);

	return 0;
}

static int sc96281_get_vout_setted(int *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->vout_setted;
	sc_info("vout_setted is %d\n", *val);

	return 0;
}

static int sc96281_get_poweroff_err_code(u8 *val, void *data)
{
	return 0;
}

static int sc96281_get_rx_err_code(u8 *err_code, u8 *err_type, void *data)
{
	struct sc96281_chip *chip = data;
	u8 code = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x191, &code, 1);
	if (ret) {
		sc_err("sc96281 rx get error code fail\n");
		return ret;
	}

	switch (code) {
	case 1:
		sc_info("sc96281 rx error AP_CMD\n");
		break;
	case 2:
		sc_info("sc96281 rx error AC_LOSS\n");
		break;
	case 3:
		sc_info("sc96281 rx error SS_OVP\n");
		break;
	case 4:
		sc_info("sc96281 rx error VOUT_OVP\n");
		*err_type = 40;
		break;
	case 5:
		sc_info("sc96281 rx error OVP_SUSTAIN\n");
		break;
	case 6:
		sc_info("sc96281 rx error OCP_ADC\n");
		break;
	case 7:
		sc_info("sc96281 rx error OCP_HARD\n");
		*err_type = 41;
		break;
	case 8:
		sc_info("sc96281 rx error SCP\n");
		break;
	case 9:
		sc_info("sc96281 rx error OTP_HARD\n");
		*err_type = 39;
		break;
	case 10:
		sc_info("sc96281 rx error OTP_110\n");
		break;
	case 11:
		sc_info("sc96281 rx error NGATE_OVP\n");
		break;
	case 12:
		sc_info("sc96281 rx error LDO_OPP\n");
		break;
	case 13:
		sc_info("sc96281 rx error SLEEP\n");
		break;
	case 14:
		sc_info("sc96281 rx error HOP1\n");
		break;
	case 15:
		sc_info("sc96281 rx error HOP2\n");
		break;
	case 16:
		sc_info("sc96281 rx error HOP3\n");
		break;
	case 17:
		sc_info("sc96281 rx error Vrect OVP\n");
		break;
	default:
		sc_info("sc96281 rx error code unknow\n");
		break;
	}
	*err_code = code;

	return ret;
}

static int sc96281_get_tx_err_code(u8 *err_code, u8 *err_type, void *data)
{
	struct sc96281_chip *chip = data;
	u8 code = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x191, &code, 1);
	if (ret) {
		sc_err("sc96281 tx get error code fail\n");
		return ret;
	}

	switch (code) {
	case 1:
		sc_info("sc96281 tx error PING_OVP\n");
		break;
	case 2:
		sc_info("sc96281 tx error PING_OCP\n");
		break;
	case 3:
		sc_info("sc96281 tx error OVP\n");
		break;
	case 4:
		sc_info("sc96281 tx error OCP\n");
		*err_type = 43;
		break;
	case 5:
		sc_info("sc96281 tx error BRIDGE_OCP\n");
		break;
	case 6:
		sc_info("sc96281 tx error CLAMP_OVP\n");
		break;
	case 7:
		sc_info("sc96281 tx error LVP\n");
		break;
	case 8:
		sc_info("sc96281 tx error OTP\n");
		break;
	case 9:
		sc_info("sc96281 tx error OTP_HARD\n");
		break;
	case 10:
		sc_info("sc96281 tx error PRE_FOD\n");
		break;
	case 11:
		sc_info("sc96281 tx error FOD\n");
		break;
	case 12:
		sc_info("sc96281 tx error CE_TIMEOUT\n");
		break;
	case 13:
		sc_info("sc96281 tx error RP_TIMEOUT\n");
		break;
	case 14:
		sc_info("sc96281 tx error NOT_SS\n");
		break;
	case 15:
		sc_info("sc96281 tx error NOT_ID\n");
		break;
	case 16:
		sc_info("sc96281 tx error NOT_XID\n");
		break;
	case 17:
		sc_info("sc96281 tx error NOT_CFG\n");
		break;
	case 18:
		sc_info("sc96281 tx error SS_TIMEOUT\n");
		break;
	case 19:
		sc_info("sc96281 tx error ID_TIMEOUT\n");
		break;
	case 20:
		sc_info("sc96281 tx error XID_TIMEOUT\n");
		break;
	case 21:
		sc_info("sc96281 tx error CFG_TIMEOUT\n");
		break;
	case 22:
		sc_info("sc96281 tx error NEG_TIMEOUT\n");
		break;
	case 23:
		sc_info("sc96281 tx error CAL_TIMEOUT\n");
		break;
	case 24:
		sc_info("sc96281 tx error CFG_COUNT\n");
		break;
	case 25:
		sc_info("sc96281 tx error PCH_VALUE\n");
		break;
	case 26:
		sc_info("sc96281 tx error EPT_PKT\n");
		break;
	case 27:
		sc_info("sc96281 tx error ILLEGAL_PKT\n");
		break;
	case 28:
		sc_info("sc96281 tx error AC_DET\n");
		break;
	case 29:
		sc_info("sc96281 tx error CHG_FULL\n");
		break;
	case 30:
		sc_info("sc96281 tx error SS_ID\n");
		break;
	case 31:
		sc_info("sc96281 tx error AP_CMD\n");
		break;
	default:
		sc_info("sc96281 tx error code unknow\n");
		break;
	}
	*err_code = code;

	return ret;
}

static int sc96281_get_project_vendor(int *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->project_vendor;
	sc_info("project_vendor is %d\n", *val);

	return 0;
}

static int sc96281_get_firmware_version(char *buf, void *data)
{
	struct sc96281_chip *chip = data;

	scnprintf(buf, 10, "%02x.%02x.%02x", chip->fw_version[2], chip->fw_version[0],
		  chip->fw_version[1]);
	sc_info("rx firmware version: boot = 0x%x, rx = 0x%x, tx = 0x%x\n",
		chip->fw_version[2], chip->fw_version[0], chip->fw_version[1]);

	return 0;
}

static int sc96281_ops_check_i2c(void *data)
{
	struct sc96281_chip *chip = data;

	return sc96281_check_i2c(chip);
}

static int sc96281_tx_fod_enable(struct sc96281_chip *chip, bool en)
{
	int ret;

	if (en) {
		ret = sc96281_tx_set_cmd(chip, 0x1000000);
		if (ret) {
			sc_err("enable tx fod fail\n");
			return ret;
		}
		sc_err("enable tx fod success\n");
	} else {
		ret = sc96281_tx_set_cmd(chip, 0x2000000);
		if (ret) {
			sc_err("disable tx fod fail\n");
			return ret;
		}
		sc_err("disable tx fod success\n");
	}

	return 0;
}

static int sc96281_enable_reverse_fod(bool en, void *data)
{
	struct sc96281_chip *chip = data;

	return sc96281_tx_fod_enable(chip, en);
}

static int sc96281_send_tx_q_value(u8 q_value, void *data)
{
	struct sc96281_chip *chip = data;
	u8 buf[4] = { 0x01, 0x28, 0x62, 0x00 };
	int ret;

	if (chip->power_good != 1)
		return -1;

	buf[3] = q_value;
	ret = sc96281_send_transparent_data(buf, 4, chip);
	sc_info("{0x%02x, 0x%02x, 0x%02x, 0x%02x}\n", buf[0], buf[1], buf[2], buf[3]);

	return ret;
}

static int sc96281_download_fw_from_bin(void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	ret = sc96281_check_i2c(chip);
	if (ret)
		return ret;

	sc96281_rx_set_cmd(chip, 0x80000000);
	ret = mtp_program(chip, true);
	if (ret)
		sc_err("download firmware from bin fail\n");
	else
		sc_info("download firmware from bin success\n");
	chip->fw_bin_size = 0;

	return ret;
}

static int sc96281_get_fwver(struct sc96281_chip *chip, u32 *ver)
{
	int ret;

	ret = sc96281_read_block(chip, 0x4, (u8 *)ver, 4);
	if (ret)
		sc_err("sc96281 get fw ver fail\n");

	return ret;
}

static int sc96281_get_image_fwver(struct sc96281_chip *chip, u32 *ver)
{
	if (sc96281_get_fw_image(chip)) {
		*ver = 0;
		return 0;
	}

	if (chip->fw_data_size < 0x200) {
		sc_err("Firmware image length is too short\n");
		return -1;
	}

	*ver = *(const u32 *)(chip->fw_data + 260);

	return 0;
}

static int sc96281_check_ic_fw_version(u8 *res, void *data)
{
	struct sc96281_chip *chip = data;
	u32 ver = 0, check = 0, img_ver = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x1c, (u8 *)&check, 4);
	ret |= sc96281_get_fwver(chip, &ver);
	if (ret) {
		sc_err("sc96281 get fw check failed\n");
		return ret;
	}

	chip->fw_version[2] = ver >> 16;
	chip->fw_version[0] = ver >> 8;
	chip->fw_version[1] = ver;

	ret = sc96281_get_image_fwver(chip, &img_ver);

	if (check == ver && ver >= img_ver)
		*res = 7;

	sc_info("sc96281 get fw check success, ver:0x%x, check:0x%x, res:0x%x\n", ver, check, *res);

	return ret;
}

static int sc96281_download_fw_from_image(void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	if (sc96281_get_fw_image(chip))
		return -ENOENT;

	sc96281_rx_set_cmd(chip, 0x80000000);
	ret = mtp_program(chip, false);
	if (ret) {
		sc_err("download firmware fail\n");
		chip->fw_upgrade_fail_info = "MtpProgramFail";
	} else {
		sc_err("download firmware success\n");
	}

	return ret;
}

static int sc96281_rcv_product_test_cmd(u8 *buf, int *len, void *data)
{
	struct sc96281_chip *chip = data;
	u8 fsk[32] = { 0 };
	u8 header;
	int ret, i;

	if (chip->power_good != 1)
		return 0;

	ret = sc96281_rx_recv_fsk_pkt(chip, fsk);
	if (ret)
		return ret;

	sc_info("receive_transparent_data fsk=%X %X %X %X %X %X %X %X\n",
		fsk[0], fsk[1], fsk[2], fsk[3], fsk[4], fsk[5], fsk[6], fsk[7]);

	/* Payload length from the Qi packet header byte */
	header = fsk[0];
	if (header == 0x00 || header == 0x33 || header == 0x55 || header == 0xff)
		*len = 1;
	else if (header < 0x20)
		*len = 3;
	else if (header < 0x80)
		*len = ((header - 0x20) >> 4) + 4;
	else if (header < 0xe0)
		*len = ((header - 0x80) >> 3) + 10;
	else
		*len = ((header - 0xe0) >> 2) + 22;

	sc_info("data_length=%d\n", *len);

	for (i = 0; i < *len; i++) {
		buf[i] = fsk[i];
		sc_info("receive_product_test_cmd i=%d, data[i]=0x%x\n", i, fsk[i]);
	}

	return 0;
}

static int sc96281_process_factory_cmd(u8 cmd, void *data)
{
	struct sc96281_chip *chip = data;
	u8 buf[8] = { 0 };
	int val = 0;
	u8 len;

	switch (cmd) {
	case 0x0b:
		buf[0] = 0x02;
		buf[1] = 0x28;
		buf[2] = 0x0b;
		buf[3] = chip->adapter_type;
		sc_err("sc96281_factory_test --usb_type--%d\n", chip->adapter_type);
		len = 4;
		break;
	case 0x12:
		sc96281_get_iout(&val, chip);
		buf[0] = 0x02;
		buf[1] = 0x38;
		buf[2] = 0x12;
		buf[3] = val;
		buf[4] = val >> 8;
		sc_err("sc96281_factory_test --rx_iout--0x%x,0x%x iout=%d\n",
		       val & 0xff, val >> 8, val);
		len = 5;
		break;
	case 0x13:
		sc96281_get_vout(&val, chip);
		buf[0] = 0x02;
		buf[1] = 0x38;
		buf[2] = 0x13;
		buf[3] = val;
		buf[4] = val >> 8;
		sc_err("sc96281_factory_test --rx_vout--0x%x,0x%x vout=%d\n",
		       val & 0xff, val >> 8, val);
		len = 5;
		break;
	case 0x23:
		buf[0] = 0x02;
		buf[1] = 0x38;
		buf[2] = 0x23;
		buf[3] = 0x10;
		buf[4] = 0x33;
		sc_err("sc96281_factory_test --rx_chip_id--0x%x0x%x\n",
		       chip->fw_version[3], chip->fw_version[4]);
		len = 5;
		break;
	case 0x24:
		buf[0] = 0x02;
		buf[1] = 0x58;
		buf[2] = 0x24;
		buf[5] = chip->fw_version[0];
		buf[6] = chip->fw_version[1];
		sc_err("sc96281_factory_test --fw_version--0x%x 0x%x\n", buf[5], buf[6]);
		len = 7;
		break;
	case 0x30:
		buf[0] = 0x02;
		buf[1] = 0x18;
		buf[2] = 0x30;
		sc_err("[ factory reverse test] receive request\n");
		len = 3;
		break;
	default:
		return -1;
	}

	return sc96281_send_transparent_data(buf, len, chip);
}

static int sc96281_get_hall_n_gpio_status(u8 *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->hall_n_status;

	return 0;
}

static int sc96281_get_hall_s_gpio_status(u8 *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->hall_s_status;

	return 0;
}

static int sc96281_get_magnetic_case_flag(u8 *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->magnetic_case_flag;

	return 0;
}

static int sc96281_check_fw_update(bool *need_update, void *data)
{
	struct sc96281_chip *chip = data;
	u32 ver = 0, img_ver;
	int ret;

	if (chip->power_good != 1)
		return -1;

	ret = sc96281_check_i2c(chip);
	if (ret)
		goto err;

	ret = sc96281_get_fwver(chip, &ver);
	if (ret)
		goto err;

	ret = sc96281_get_image_fwver(chip, &img_ver);
	if (ret)
		goto err;

	chip->fw_version[2] = ver >> 16;
	chip->fw_version[0] = ver >> 8;
	chip->fw_version[1] = ver;
	sc_info("ic fw version: %02x.%02x.%02x, img version: 0x%x\n",
		chip->fw_version[2], chip->fw_version[0], chip->fw_version[1], img_ver);

	if (ver && ver >= img_ver) {
		sc_info("no need update\n");
		*need_update = false;
	} else {
		sc_info("need update\n");
		*need_update = true;
	}

	return 0;

err:
	sc_err("i2c error!\n");
	chip->fw_upgrade_fail_info = "I2cNotGood";
	*need_update = false;

	return ret;
}

static int sc96281_set_debug_fod(int *params, int count, void *data)
{
	struct sc96281_chip *chip = data;
	struct sc96281_fod *fod;
	int idx, i;

	if (chip->hall_n_status == 1 && chip->hall_s_status)
		idx = 0;
	else if (!chip->support_hall)
		idx = 0;
	else if (chip->hall_n_status == 1)
		idx = 1;
	else
		idx = 2;

	switch (params[0]) {
	case 3:
		sc_info("set one epp fod\n");
		chip->debug_fod_type = WLS_DEBUG_SET_ONE_EPP_FOD;
		chip->debug_fod_index = params[1];
		chip->debug_fod_value[0] = params[2];
		chip->debug_fod_value[1] = params[3];
		break;
	case 4:
		sc_info("set all epp fod\n");
		if (!chip->debug_fod)
			chip->debug_fod = kmalloc(sizeof(*chip->debug_fod), GFP_KERNEL);
		if (!chip->debug_fod)
			return -ENOMEM;
		fod = chip->debug_fod;
		fod->count = count / 2;
		chip->debug_fod_type = WLS_DEBUG_SET_ALL_EPP_FOD;
		for (i = 0; i < fod->count; i++) {
			fod->params[idx * 32 + i * 2] = params[1 + i * 2];
			fod->params[idx * 32 + i * 2 + 1] = params[2 + i * 2];
		}
		break;
	case 5:
		sc_info("wls debug set all fod\n");
		if (!chip->debug_fod)
			chip->debug_fod = kmalloc(sizeof(*chip->debug_fod), GFP_KERNEL);
		if (!chip->debug_fod)
			return -ENOMEM;
		fod = chip->debug_fod;
		fod->id = params[1];
		fod->count = count / 2 - 1;
		chip->debug_fod_type = WLS_DEBUG_SET_ALL_FOD;
		for (i = 0; i < fod->count; i++) {
			fod->params[idx * 32 + i * 2] = params[2 + i * 2];
			fod->params[idx * 32 + i * 2 + 1] = params[3 + i * 2];
		}
		break;
	default:
		sc_err("not support debug_fod_type, return\n");
		return 0;
	}

	sc96281_set_debug_fod_params(chip);

	return 0;
}

static int sc96281_get_debug_fod_type(enum wls_debug_set_fod_type *type, void *data)
{
	struct sc96281_chip *chip = data;

	*type = chip->debug_fod_type;
	return 0;
}

static u8 sc96281_get_fod_mode(struct sc96281_chip *chip)
{
	u8 mode;

	if (chip->hall_n_status == 1) {
		if (chip->hall_s_status)
			return 0;
		mode = 1;
	} else {
		mode = 2;
	}

	return chip->support_hall ? mode : 0;
}

static void sc96281_update_debug_fod(struct sc96281_chip *chip, struct sc96281_fod *dst,
				     u32 mode, u8 idx)
{
	struct sc96281_fod *tbl;
	int i;

	if (chip->debug_fod_type == WLS_DEBUG_SET_ONE_EPP_FOD) {
		if (idx < dst->count) {
			dst->params[mode * 32 + idx * 2] = chip->debug_fod_value[0];
			dst->params[mode * 32 + idx * 2 + 1] = chip->debug_fod_value[1];
		}
	} else if (chip->debug_fod_type == WLS_DEBUG_SET_ALL_EPP_FOD) {
		tbl = chip->debug_fod;
		if (dst->count == tbl->count && dst->count) {
			for (i = 0; i < dst->count; i++) {
				dst->params[mode * 32 + i * 2] = tbl->params[mode * 32 + i * 2];
				dst->params[mode * 32 + i * 2 + 1] =
					tbl->params[mode * 32 + i * 2 + 1];
			}
		}
	}
}

static int sc96281_set_debug_fod_params(void *data)
{
	struct sc96281_chip *chip = data;
	struct sc96281_fod fod;
	struct sc96281_fod *tbl;
	u32 mode = sc96281_get_fod_mode(chip);
	u8 idx = chip->debug_fod_index;
	u32 uuid;
	int i, count;

	memset(&fod, 0, sizeof(fod));

	if (!chip->power_good) {
		sc_err("power good flag is false\n");
		return -1;
	}

	if (chip->debug_fod_type == WLS_DEBUG_SET_ALL_FOD) {
		tbl = chip->debug_fod;
		fod.id = tbl->id;
		fod.count = tbl->count;
		count = tbl->count;
		for (i = 0; i < count; i++) {
			fod.params[mode * 32 + i * 2] = tbl->params[mode * 32 + i * 2];
			fod.params[mode * 32 + i * 2 + 1] = tbl->params[mode * 32 + i * 2 + 1];
		}
		sc96281_write_fod_to_ic(chip, &fod, mode);
		return 0;
	}

	uuid = ((u32)chip->tx_uuid[0] << 24) | (chip->tx_uuid[1] << 16) | (chip->tx_uuid[2] << 8) |
	       chip->tx_uuid[3];
	for (i = 0; i < chip->fod_params_count; i++) {
		if (uuid != (u32)chip->fod_params[i].uuid)
			continue;

		sc_info("set fod by uuid: 0x%x,0x%x,0x%x,0x%x\n",
			chip->tx_uuid[0], chip->tx_uuid[1], chip->tx_uuid[2], chip->tx_uuid[3]);
		sc96281_update_debug_fod(chip, &chip->fod_params[i], mode, idx);
		sc96281_write_fod_to_ic(chip, &chip->fod_params[i], mode);
		return 0;
	}

	if (chip->adapter_type >= 9) {
		sc_info("fod epp+ default\n");
		sc96281_update_debug_fod(chip, &chip->fod_params_default, mode, idx);
		sc96281_write_fod_to_ic(chip, &chip->fod_params_default, mode);
	}

	sc_info("can not found fod params, uuid: 0x%x,0x%x,0x%x,0x%x\n",
		chip->tx_uuid[0], chip->tx_uuid[1], chip->tx_uuid[2], chip->tx_uuid[3]);
	return 0;
}

static int sc96281_set_tx_cust_operation(void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	ret = sc96281_rx_set_cust_cmd(chip, 4);
	sc_info("set tx authen ret: %d\n", ret);
	return 0;
}

static int sc96281_send_tx_fan_speed(int val, void *data)
{
	struct sc96281_chip *chip = data;
	u8 buf[32];
	int ret;

	if ((u32)val > 10 || !chip->power_good)
		return -1;

	if (chip->tx_fan_speed == val)
		return 0;

	chip->tx_fan_speed = val;
	memset(buf, 0, sizeof(buf));
	buf[0] = 0x38;
	buf[1] = 0x63;
	buf[2] = val;

	mutex_lock(&chip->data_transfer_lock);
	ret = sc96281_rx_send_ask_pkt(chip, buf, 0);
	if (ret)
		sc_err("sc96281 set fan speed %d failed\n", val);
	else
		sc_info("sc96281 set fan speed %d success\n", val);
	mutex_unlock(&chip->data_transfer_lock);

	return ret;
}

static int sc96281_get_tx_fan_speed(int *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->tx_fan_speed;
	sc_info("tx_fan_speed is %d\n", chip->tx_fan_speed);
	return 0;
}

static int sc96281_get_rx_offset(int *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = 0;
	if (chip->power_good != 1)
		return -1;

	if (chip->rx_offset)
		*val = 1;

	if ((u32)(chip->ss_voltage - 1) <= 4998)
		*val = 1;

	sc_info("rx_offset = %d, ss_voltage = %d", *val, chip->ss_voltage);
	return 0;
}

static int sc96281_set_rx_offset(int val, void *data)
{
	struct sc96281_chip *chip = data;

	chip->rx_offset = val;
	return 0;
}

static int sc96281_set_rx_sleep_mode(int val, void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	if (!val)
		return 0;

	ret = sc96281_rx_set_cust_cmd(chip, 2);
	return ret < 0 ? -1 : ret;
}

static int sc96281_enable_vsys_ctrl(bool en, void *data)
{
	struct sc96281_chip *chip = data;

	return sc96281_vsys_ctrl(chip, en);
}

static int sc96281_get_trx_isense(int *val, void *data)
{
	struct sc96281_chip *chip = data;
	u16 iout = 0;
	int ret;

	ret = sc96281_rx_get_iout(chip, &iout);
	if (!ret)
		*val = iout;

	sc_info("trx isense: %d\n", *val);
	return ret;
}

static int sc96281_get_trx_vrect(int *val, void *data)
{
	struct sc96281_chip *chip = data;
	u16 vrect = 0;
	int ret;

	ret = sc96281_rx_get_vrect(chip, &vrect);
	if (!ret)
		*val = vrect;

	sc_info("trx vrect: %d\n", *val);
	return ret;
}

static int sc96281_get_phone_case_category(int *val, void *data)
{
	struct sc96281_chip *chip = data;

	*val = chip->phone_case_category;
	sc_info("get phone_case_category: %d\n", chip->phone_case_category);
	return 0;
}

static int sc96281_set_phone_case_category(int val, void *data)
{
	struct sc96281_chip *chip = data;

	chip->phone_case_category = val;
	sc_info("set phone_case_category: %d\n", val);
	return 0;
}

static int sc96281_get_fw_upgrade_fail_info(const char **info, void *data)
{
	struct sc96281_chip *chip = data;

	*info = chip->fw_upgrade_fail_info;
	return 0;
}

static int sc96281_rx_get_rsv_eppmode_fail(int *val, void *data)
{
	return 0;
}

static int sc96281_switch_bridge(bool en, void *data)
{
	struct sc96281_chip *chip = data;
	int ret;

	if (en) {
		ret = sc96281_rx_set_cust_cmd(chip, 0x200000);
		sc_info("bridge_sw get_cmd_switch_to FULL_BRIDGE, ret %d\n", ret);
	} else {
		ret = sc96281_rx_set_cust_cmd(chip, 0x100000);
		sc_info("bridge_sw get_cmd_switch_to HALF_BRIDGE, ret %d\n", ret);
	}

	return ret;
}

static int sc96281_get_brg_rect_mode(u8 *val, void *data)
{
	struct sc96281_chip *chip = data;
	u8 mode = 0;
	int ret;

	ret = sc96281_read_block(chip, 0x18d, &mode, 1);
	if (ret) {
		sc_err("bridge_sw get brg_rect_mode fail\n");
	} else {
		sc_err("bridge_sw get brg_rect_mode %d\n", mode);
		*val = mode;
	}

	return ret;
}

static int sc96281_update_tx_magnetic_case_status(void *data)
{
	struct sc96281_chip *chip = data;
	u8 mode = sc96281_get_fod_mode(chip);

	if ((chip->power_good == 1 && chip->should_send_case_status_forward) ||
	    (chip->rtx_mode == 1 && chip->should_send_case_status_reverse)) {
		sc_info("send magnetic case status: %d\n", mode);
		return sc96281_write_block(chip, 0x1db, &mode, 1);
	}

	return 0;
}

static int sc96281_set_cp_mode(int val, void *data)
{
	struct sc96281_chip *chip = data;

	sc_err("set cp_mode %d\n", val);
	chip->cp_mode = val;
	return 0;
}

static int sc96281_suspend(struct device *dev)
{
	struct sc96281_chip *chip = dev_get_drvdata(dev);

	dev_info(chip->dev, "Suspend successfully!");
	if (device_may_wakeup(dev))
		enable_irq_wake(chip->irq);

	return 0;
}

static int sc96281_resume(struct device *dev)
{
	struct sc96281_chip *chip = dev_get_drvdata(dev);

	dev_info(chip->dev, "Resume successfully!");
	if (device_may_wakeup(dev))
		disable_irq_wake(chip->irq);

	return 0;
}

#define sc_pgm_info(fmt, ...) \
	__mca_log_info("[sc96281_mtp_pgm]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define sc_pgm_err(fmt, ...) \
	__mca_log_err("[sc96281_mtp_pgm]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

#define SC96281_PGM_STATE_OK		0xa5
#define SC96281_PGM_STATE_BUSY		0xbb
#define SC96281_PGM_STATE_TIMEOUT	0x7f
#define SC96281_PGM_CMD_INFO		0xa0
#define SC96281_PGM_CMD_WRITE		0xc2
#define SC96281_PGM_CMD_CHIP_ERASE	0xce

/* Command block exchanged with the MTP programmer through SRAM at address 0. */
struct sc96281_pgm_type {
	u8 state;
	u8 cmd;
	u16 addr;
	u16 len;
	u16 crc;
	u8 data[256];
};

static int sc96281_mtp_write_block(struct sc96281_chip *chip, u16 reg, const void *buf, u32 len)
{
	int ret;

	mutex_lock(&chip->i2c_rw_lock);
	ret = regmap_bulk_write(chip->regmap, reg, buf, len);
	if (ret < 0)
		__mca_log_err("[sc96281_mtp_pgm]%s:%d i2c write fail: can't write 0x%04X: %d\n",
			      "__sc96281_write_block", __LINE__, reg, ret);
	mutex_unlock(&chip->i2c_rw_lock);

	return ret;
}

static int sc96281_mtp_read_block(struct sc96281_chip *chip, u16 reg, void *buf, u32 len)
{
	int ret;

	mutex_lock(&chip->i2c_rw_lock);
	ret = regmap_bulk_read(chip->regmap, reg, buf, len);
	if (ret < 0)
		__mca_log_err("[sc96281_mtp_pgm]%s:%d i2c read fail: can't read from reg 0x%04X\n",
			      "__sc96281_read_block", __LINE__, reg);
	mutex_unlock(&chip->i2c_rw_lock);

	return ret;
}

static int sc96281_mtp_write_word(struct sc96281_chip *chip, u16 reg, u32 val)
{
	__le32 buf = cpu_to_le32(val);

	return sc96281_mtp_write_block(chip, reg, &buf, 4);
}

/* Reads 4 bytes into val, which keeps its old content when the read fails. */
static int sc96281_mtp_read_word(struct sc96281_chip *chip, u16 reg, void *val)
{
	u8 buf[4] = { 0 };
	int ret;

	ret = sc96281_mtp_read_block(chip, reg, buf, 4);
	if (!ret)
		memcpy(val, buf, 4);

	return ret;
}

static void sc96281_mtp_mcu_run(struct sc96281_chip *chip)
{
	sc96281_mtp_write_word(chip, 0xffe0, 0);
	sc96281_mtp_write_word(chip, 0xffe0, 0x20);
}

static u16 sc96281_pgm_xor(const u8 *buf, u32 len)
{
	u16 val = 0;
	u32 i;

	for (i = 0; i < len; i += 2)
		val ^= buf[i] | (buf[i + 1] << 8);

	return val;
}

/*
 * Writes cmd into byte 1 of SRAM word 0, keeping the other bytes from the last good read of
 * that word in reg0, and starts the programmer.
 */
static void sc96281_pgm_send_cmd(struct sc96281_chip *chip, u8 cmd, u8 *reg0)
{
	u8 buf[4];

	sc96281_mtp_read_word(chip, 0, reg0);
	sc96281_mtp_read_word(chip, 0, reg0);
	sc96281_mtp_write_word(chip, 0, 0);
	buf[0] = reg0[0];
	buf[1] = cmd;
	buf[2] = reg0[2];
	buf[3] = reg0[3];
	sc96281_mtp_write_block(chip, 0, buf, 4);
	sc96281_mtp_mcu_run(chip);
}

static u8 sc96281_pgm_wait_state(struct sc96281_chip *chip)
{
	u8 state[4] = { 0 };
	u32 cnt = 0;

	while (1) {
		msleep(1);
		sc96281_mtp_read_word(chip, 0, state);
		if (state[0] && state[0] != SC96281_PGM_STATE_BUSY)
			return state[0];
		if (cnt++ >= 999)
			return SC96281_PGM_STATE_TIMEOUT;
	}
}

static int SC96281_get_pgm_info(struct sc96281_chip *chip, char *info)
{
	struct sc96281_pgm_type pgm;
	u8 reg0[4] = { 0 };
	u8 state, i;
	u32 n = 0;

	memset(&pgm, 0, sizeof(pgm));
	sc96281_mtp_mcu_run(chip);

	pgm.crc = SC96281_PGM_CMD_INFO << 8;
	sc96281_mtp_write_word(chip, 0, 0);
	sc96281_mtp_write_word(chip, 0, 0);
	sc96281_mtp_write_word(chip, 4, 0);
	sc96281_mtp_write_block(chip, 4, &pgm.len, 4);
	sc96281_pgm_send_cmd(chip, SC96281_PGM_CMD_INFO, reg0);

	state = sc96281_pgm_wait_state(chip);
	if (state != SC96281_PGM_STATE_OK) {
		sc_pgm_err("Error: pgm info state %02x\n", state);
		return -1;
	}

	sc96281_mtp_read_word(chip, 0, &pgm);
	sc96281_mtp_read_word(chip, 4, &pgm.len);
	sc_pgm_err("pgm.type.len = %d\n", pgm.len);
	sc96281_mtp_read_block(chip, 8, pgm.data, pgm.len);

	if (pgm.len && !sc96281_pgm_xor((u8 *)&pgm, (u16)(pgm.len + 8))) {
		for (i = 0; i < pgm.len; i++) {
			if (pgm.data[i])
				info[n++] = pgm.data[i];
		}
	}

	return 0;
}

static int sram_write(struct sc96281_chip *chip, const u8 *pgm, size_t pgm_len)
{
	u8 idle[4] = { 0x5a, 0xa5, 0x40, 0x00 };
	u8 key[4] = { 0x5f, 0x58, 0x4e, 0x5f };
	u8 run[2] = { 0x60, 0x00 };
	u8 reset = 0x96;
	u8 buf[4] = { 0 };
	char info[64] = { 0 };
	u32 num = pgm_len / 64;
	u32 rem = pgm_len % 64;
	u32 i;
	int ret, ret2;

	sc_pgm_info("SC96281 pgm num = %d remaind = %d\n", num, rem);

	sc96281_mtp_write_block(chip, 0xffe7, &idle[0], 1);
	sc96281_mtp_write_block(chip, 0xffe8, &idle[1], 1);
	sc96281_mtp_write_block(chip, 0xffe0, &idle[2], 2);
	sc96281_mtp_write_block(chip, 0x7008, key, 4);
	sc96281_mtp_write_word(chip, 0x7004, 0);
	msleep(5);
	sc96281_mtp_write_block(chip, 0x7008, key, 4);
	ret = sc96281_mtp_write_word(chip, 0x7004, 0);
	if (ret < 0) {
		sc_pgm_err("mcu_idle_ctrl failed\n");
		return ret;
	}

	sc96281_mtp_mcu_run(chip);
	for (i = 0; i < num; i++) {
		ret = sc96281_mtp_write_block(chip, i * 64, pgm + i * 64, 64);
		if (ret < 0) {
			sc_pgm_err("sc96281_write_block failed\n");
			return ret;
		}
	}
	sc96281_mtp_write_block(chip, num * 64, pgm + num * 64, rem);

	sc96281_mtp_write_block(chip, 0xffe0, run, 2);
	ret = sc96281_mtp_read_block(chip, 0, buf, 4);
	if (ret >= 0) {
		buf[0] |= 0x03;
		ret = sc96281_mtp_write_block(chip, 0, buf, 4);
	}
	ret2 = sc96281_mtp_write_block(chip, 0xffe4, &reset, 1);
	if ((ret | ret2) < 0) {
		sc_pgm_err("sys_reset_ctrl failed\n");
		return -1;
	}

	ret = SC96281_get_pgm_info(chip, info);
	sc_pgm_err("info = %s\n", info);
	sc_pgm_err("pgm run sucessfully\n");

	return ret;
}

static int pgm_chip_erase(struct sc96281_chip *chip)
{
	struct sc96281_pgm_type pgm;
	u8 reg0[4] = { 0 };
	u8 state;

	memset(&pgm, 0, sizeof(pgm));
	sc96281_mtp_mcu_run(chip);

	pgm.crc = SC96281_PGM_CMD_CHIP_ERASE << 8;
	sc96281_mtp_write_block(chip, 0, &pgm, 8);
	sc96281_pgm_send_cmd(chip, SC96281_PGM_CMD_CHIP_ERASE, reg0);

	state = sc96281_pgm_wait_state(chip);
	if (state != SC96281_PGM_STATE_OK) {
		sc_pgm_err("Error: pgm chip erase state %02x\n", state);
		return -1;
	}

	return 0;
}

static int pgm_write(struct sc96281_chip *chip, const u8 *fw, u32 fw_len)
{
	struct sc96281_pgm_type pgm;
	u8 reg0[4] = { 0 };
	u16 size = fw_len;
	u16 addr, chunk;
	u8 state;

	sc96281_mtp_mcu_run(chip);

	for (addr = 0; addr < size; addr += 256) {
		memset(&pgm, 0, sizeof(pgm));
		chunk = addr + 256 > size ? fw_len - addr : 256;
		pgm.addr = addr >> 2;
		pgm.len = chunk >> 2;
		memcpy(pgm.data, fw + addr, chunk);
		pgm.crc = sc96281_pgm_xor((u8 *)&pgm + 2, chunk + 6) ^ (SC96281_PGM_CMD_WRITE << 8);
		sc96281_mtp_write_block(chip, 0, &pgm, chunk + 8);
		sc96281_pgm_send_cmd(chip, SC96281_PGM_CMD_WRITE, reg0);

		state = sc96281_pgm_wait_state(chip);
		if (state != SC96281_PGM_STATE_OK) {
			sc_pgm_err("Error: pgm write state %02x, cmd %02x\n", state,
				   SC96281_PGM_CMD_WRITE);
			return -1;
		}
	}

	sc_pgm_err("firmware write successful\n");
	return 0;
}

static int mtp_program(struct sc96281_chip *chip, bool from_bin)
{
	const u8 *pgm;
	size_t pgm_len;
	const u8 *fw;
	u32 fw_len;
	int ret;

	ret = sc96281_get_pgm_image(chip, &pgm, &pgm_len);
	if (ret)
		return ret;

	if (!from_bin && !chip->fw_data)
		return -ENOENT;

	sc_pgm_info("program start\n");
	chip->fw_updating = 1;

	if (from_bin) {
		fw = chip->fw_bin;
		fw_len = chip->fw_bin_size;
	} else {
		fw = chip->fw_data;
		fw_len = chip->fw_data_size;
	}
	sc_pgm_err("firmware len ---> %d", fw_len);

	if (sram_write(chip, pgm, pgm_len)) {
		sc_pgm_err("sram write fail\n");
		goto fail;
	}

	pgm_chip_erase(chip);

	if (pgm_write(chip, fw, fw_len)) {
		sc_pgm_err("fw program fail\n");
		goto fail;
	}

	if (crc_check(chip, 0, fw) < 0) {
		sc_pgm_err("margin 0 check crc fail\n");
		goto fail;
	}

	if (crc_check(chip, 3, fw) < 0) {
		sc_pgm_err("margin 7 check crc fail\n");
		goto fail;
	}

	sc_pgm_info("program successful\n");
	chip->fw_updating = 0;
	return 0;

fail:
	sc_pgm_err("program fail\n");
	chip->fw_updating = 0;
	return -1;
}

#define SC96281_PGM_CMD_MARGIN		0xB0
#define SC96281_PGM_CMD_READ_CRC	0xC0

static int pgm_set_margin(struct sc96281_chip *chip, u8 margin)
{
	struct sc96281_pgm_type pkt;
	u32 tmp, val = 0;
	u8 state = 0;
	int cnt;

	memset(&pkt, 0, sizeof(pkt));

	tmp = 0;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);
	tmp = 0x20;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);

	pkt.addr = 0;
	pkt.len = 1;
	pkt.data[0] = margin;
	pkt.crc = (SC96281_PGM_CMD_MARGIN << 8) ^ pkt.addr ^ pkt.len ^ margin;
	sc96281_mtp_write_block(chip, 0, (u8 *)&pkt, 12);

	tmp = 0;
	if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
		val = tmp;
	tmp = 0;
	if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
		val = tmp;
	tmp = 0;
	sc96281_mtp_write_block(chip, 0, (u8 *)&tmp, 4);
	tmp = (val & 0xFFFF00FF) | (SC96281_PGM_CMD_MARGIN << 8);
	sc96281_mtp_write_block(chip, 0, (u8 *)&tmp, 4);

	tmp = 0;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);
	tmp = 0x20;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);

	for (cnt = 0; ; cnt++) {
		msleep(1);
		tmp = 0;
		if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
			state = tmp;
		if (state && state != SC96281_PGM_STATE_BUSY)
			break;
		if (cnt >= 999) {
			state = SC96281_PGM_STATE_TIMEOUT;
			break;
		}
	}

	if (state != SC96281_PGM_STATE_OK) {
		sc_pgm_err("Error: pgm access state %02x\n", state);
		return -EINVAL;
	}

	return 0;
}

static int pgm_read_crc(struct sc96281_chip *chip, u32 *crc)
{
	struct sc96281_pgm_type pkt;
	u32 tmp, val = 0;
	u16 lo, hi, chks;
	u8 state = 0;
	int cnt;

	memset(&pkt, 0, sizeof(pkt));

	tmp = 0;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);
	tmp = 0x20;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);

	pkt.addr = 0;
	pkt.len = SC96281_FW_IMAGE_SIZE / 4;
	pkt.crc ^= (SC96281_PGM_CMD_READ_CRC << 8) ^ pkt.addr ^ pkt.len;
	sc96281_mtp_write_block(chip, 0, (u8 *)&pkt, 8);

	tmp = 0;
	if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
		val = tmp;
	tmp = 0;
	if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
		val = tmp;
	tmp = 0;
	sc96281_mtp_write_block(chip, 0, (u8 *)&tmp, 4);
	tmp = (val & 0xFFFF00FF) | (SC96281_PGM_CMD_READ_CRC << 8);
	sc96281_mtp_write_block(chip, 0, (u8 *)&tmp, 4);
	msleep(1);

	tmp = 0;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);
	tmp = 0x20;
	sc96281_mtp_write_block(chip, 0xFFE0, (u8 *)&tmp, 4);

	for (cnt = 0; ; cnt++) {
		msleep(1);
		tmp = 0;
		if (!sc96281_mtp_read_block(chip, 0, (u8 *)&tmp, 4))
			state = tmp;
		if (state && state != SC96281_PGM_STATE_BUSY)
			break;
		if (cnt >= 999) {
			state = SC96281_PGM_STATE_TIMEOUT;
			break;
		}
	}

	if (state != SC96281_PGM_STATE_OK) {
		sc_pgm_err("Error: pgm read crc state %02x\n", state);
		return -EINVAL;
	}

	sc96281_mtp_read_block(chip, 0, (u8 *)&pkt, 8);
	tmp = 0;
	if (!sc96281_mtp_read_block(chip, 8, (u8 *)&tmp, 4))
		memcpy(pkt.data, &tmp, 4);

	/* buff[2..3] holds the checksum of the header words and buff[0..1] */
	lo = pkt.data[0] | (pkt.data[1] << 8);
	hi = pkt.data[2] | (pkt.data[3] << 8);
	chks = ((pkt.cmd << 8) | pkt.state) ^ pkt.addr ^ pkt.len ^ pkt.crc ^ lo;
	if (hi == chks)
		*crc = lo | (hi << 16);
	else
		*crc = 0;

	return 0;
}

static int crc_check(struct sc96281_chip *chip, u8 margin, const u8 *data)
{
	const u32 *words = (const u32 *)data;
	u32 crc = 0xFFFFFFFF;
	u32 read_crc;
	int i, j;

	if (pgm_set_margin(chip, margin)) {
		sc_pgm_err("set margin fail\n");
		return -EINVAL;
	}

	if (pgm_read_crc(chip, &read_crc)) {
		sc_pgm_err("pgm read crc failed");
		return -EINVAL;
	}

	for (i = 0; i < SC96281_FW_IMAGE_SIZE / 4; i++) {
		for (j = 0; j < 32; j++) {
			if (((words[i] >> j) & 1) == (crc >> 31))
				crc <<= 1;
			else
				crc = (crc << 1) ^ 0x04C11DB7;
		}
	}

	sc_pgm_info("margin data crc = 0x%08x read crc = 0x%08x\n", crc, read_crc);
	if (crc != read_crc) {
		sc_pgm_err("check crc fail\n");
		return -EINVAL;
	}

	return 0;
}

static const struct regmap_config sc96281_regmap_config = {
	.reg_bits = 16,
	.val_bits = 8,
	.max_register = 0xffff,
};

static struct platform_class_wireless_ops sc96281_wls_ops = {
	.enable_reverse_chg = sc96281_enable_reverse_chg,
	.is_present = sc96281_is_present,
	.set_vout = sc96281_set_vout,
	.get_vout = sc96281_get_vout,
	.get_iout = sc96281_get_iout,
	.get_vrect = sc96281_get_vrect,
	.get_temp = sc96281_get_temp,
	.get_tx_adapter = sc96281_get_tx_adapter,
	.get_tx_type = sc96281_get_tx_type,
	.get_tx_adapter_by_i2c = sc96281_get_tx_adapter_by_i2c,
	.set_enable_mode = sc96281_set_enable_mode,
	.is_car_adapter = sc96281_is_car_adapter,
	.set_fw_bin = sc96281_set_fw_bin,
	.get_rx_rtx_mode = sc96281_get_rx_rtx_mode,
	.get_rx_int_flag = sc96281_get_rx_int_flag,
	.get_rx_power_mode = sc96281_get_rx_power_mode,
	.get_tx_max_power = sc96281_get_tx_max_power,
	.get_detected_freq = sc96281_get_detected_freq_khz,
	.get_auth_value = sc96281_get_auth_value,
	.set_adapter_voltage = sc96281_set_adapter_voltage,
	.get_tx_uuid = sc96281_get_tx_uuid,
	.set_fod_params = sc96281_set_fod_params,
	.get_rx_fastcharge_status = sc96281_get_rx_fastcharge_status,
	.receive_transparent_data = sc96281_receive_transparent_data,
	.send_transparent_data = sc96281_send_transparent_data,
	.get_ss_voltage = sc96281_get_ss_voltage,
	.do_renego = sc96281_do_renego,
	.set_parallel_charge = sc96281_set_parallel_charge,
	.get_vout_setted = sc96281_get_vout_setted,
	.get_poweroff_err_code = sc96281_get_poweroff_err_code,
	.get_rx_err_code = sc96281_get_rx_err_code,
	.get_tx_err_code = sc96281_get_tx_err_code,
	.get_project_vendor = sc96281_get_project_vendor,
	.get_saved_fw_version = sc96281_get_firmware_version,
	.check_i2c_is_ok = sc96281_ops_check_i2c,
	.enable_rev_fod = sc96281_enable_reverse_fod,
	.send_tx_q_value = sc96281_send_tx_q_value,
	.download_fw_from_bin = sc96281_download_fw_from_bin,
	.check_ic_fw_version = sc96281_check_ic_fw_version,
	.download_fw_from_image = sc96281_download_fw_from_image,
	.receive_test_cmd = sc96281_rcv_product_test_cmd,
	.process_factory_cmd = sc96281_process_factory_cmd,
	.get_hall_n_gpio_status = sc96281_get_hall_n_gpio_status,
	.get_hall_s_gpio_status = sc96281_get_hall_s_gpio_status,
	.get_magnetic_case_flag = sc96281_get_magnetic_case_flag,
	.check_fw_update = sc96281_check_fw_update,
	.set_debug_fod = sc96281_set_debug_fod,
	.get_debug_fod_type = sc96281_get_debug_fod_type,
	.set_debug_fod_params = sc96281_set_debug_fod_params,
	.set_tx_cust_operation = sc96281_set_tx_cust_operation,
	.set_tx_fan_speed = sc96281_send_tx_fan_speed,
	.get_tx_fan_speed = sc96281_get_tx_fan_speed,
	.get_rx_offset = sc96281_get_rx_offset,
	.set_rx_offset = sc96281_set_rx_offset,
	.set_rx_sleep_mode = sc96281_set_rx_sleep_mode,
	.enable_vsys_ctrl = sc96281_enable_vsys_ctrl,
	.get_trx_isense = sc96281_get_trx_isense,
	.get_trx_vrect = sc96281_get_trx_vrect,
	.get_phone_case_category = sc96281_get_phone_case_category,
	.set_phone_case_category = sc96281_set_phone_case_category,
	.get_fw_upgrade_fail_info = sc96281_get_fw_upgrade_fail_info,
	.get_rsv_eppmode_fail = sc96281_rx_get_rsv_eppmode_fail,
	.switch_bridge = sc96281_switch_bridge,
	.get_rx_brg_status = sc96281_get_brg_rect_mode,
	.update_tx_magnetic_case_status = sc96281_update_tx_magnetic_case_status,
	.set_cp_mode = sc96281_set_cp_mode,
};

static int sc96281_parse_fod_params_2_1(struct sc96281_chip *chip, struct device_node *np)
{
	const char *str = NULL;
	int count, i, ret;

	count = mca_parse_dts_count_strings(np, "fod_params_2_1", SC96281_FOD_MAX, 6);
	if (count < 0) {
		sc_err("parse fod_params_2_1 failed\n");
		return count;
	}

	chip->fod_params_2_1_count = count / 6;
	for (i = 0; i < count; i++) {
		struct sc96281_fod *fod = &chip->fod_params_2_1[i / 6];
		int j = i % 6;

		ret = mca_parse_dts_string_index(np, "fod_params_2_1", i, &str);
		if (ret)
			break;

		if (j == 0)
			ret = kstrtou8(str, 10, &fod->id);
		else if (j == 1)
			ret = kstrtou8(str, 10, &fod->count);
		else if (j == 2)
			ret = kstrtoint(str, 16, &fod->uuid);
		else
			ret = sc96281_parse_params(np, str, fod->params + (j - 3) * 32);
		if (ret)
			break;
	}

	return 0;
}

static int sc96281_parse_fod_params(struct sc96281_chip *chip, struct device_node *np)
{
	const char *str = NULL;
	int count, i, ret;

	count = mca_parse_dts_count_strings(np, "fod_params", SC96281_FOD_MAX, 6);
	if (count < 0) {
		sc_err("parse fod_params failed\n");
		return count;
	}

	chip->fod_params_count = count / 6;
	for (i = 0; i < count; i++) {
		struct sc96281_fod *fod = &chip->fod_params[i / 6];
		int j = i % 6;

		ret = mca_parse_dts_string_index(np, "fod_params", i, &str);
		if (ret)
			break;

		if (j == 0)
			ret = kstrtou8(str, 10, &fod->id);
		else if (j == 1)
			ret = kstrtou8(str, 10, &fod->count);
		else if (j == 2)
			ret = kstrtoint(str, 16, &fod->uuid);
		else
			ret = sc96281_parse_params(np, str, fod->params + (j - 3) * 32);
		if (ret)
			break;
	}

	return 0;
}

static int sc96281_parse_fod_params_default(struct sc96281_chip *chip, struct device_node *np)
{
	struct sc96281_fod *fod = &chip->fod_params_default;
	const char *str = NULL;
	int count, i, j, ret;

	count = mca_parse_dts_count_strings(np, "fod_params_default", SC96281_FOD_MAX, 6);
	if (count < 0) {
		sc_err("parse fod_params_default failed\n");
		return count;
	}

	for (i = 0; i < count; i++) {
		ret = mca_parse_dts_string_index(np, "fod_params_default", i, &str);
		if (ret)
			break;

		j = i % 6;
		sc_dbg("[%d]fod params default %s\n", i, str);
		if (j == 0)
			ret = kstrtou8(str, 10, &fod->id);
		else if (j == 1)
			ret = kstrtou8(str, 10, &fod->count);
		else if (j == 2)
			ret = kstrtoint(str, 16, &fod->uuid);
		else
			ret = sc96281_parse_params(np, str, fod->params + (j - 3) * 32);
		if (ret)
			break;
	}

	return 0;
}

static int sc96281_parse_fw_fod_data(struct sc96281_chip *chip)
{
	struct device_node *np;

	np = of_find_node_by_name(NULL, "mca_sc96281_fod_data");

	sc96281_get_fw_image(chip);

	sc96281_parse_fod_params_2_1(chip, np);
	sc96281_parse_fod_params(chip, np);
	sc96281_parse_fod_params_default(chip, np);

	if (chip->fw_data)
		sc_info("cur fw_data is:[0]:%02x; [1]:%02x; [2]:%02x\n",
			chip->fw_data[0], chip->fw_data[1], chip->fw_data[2]);

	return 0;
}

static int sc96281_parse_dt(struct sc96281_chip *chip)
{
	struct device_node *np = chip->dev->of_node;
	int ret;

	if (!np) {
		sc_err("No DT data Failing Probe\n");
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "project_vendor", &chip->project_vendor, 0);
	mca_parse_dts_u32(np, "support-hall", &chip->support_hall, 0);
	mca_parse_dts_u32(np, "should-send-case-status-forward",
			  &chip->should_send_case_status_forward, 0);
	mca_parse_dts_u32(np, "should-send-case-status-reverse",
			  &chip->should_send_case_status_reverse, 0);
	mca_parse_dts_u32(np, "rx_role", &chip->rx_role, 0);
	mca_parse_dts_u32(np, "fw_version_index", &chip->fw_version_index, 0);
	sc_err("project_vendor=%d, support_hall=%d, rx_role=%d, fw_version_index=%d",
	       chip->project_vendor, chip->support_hall, chip->rx_role, chip->fw_version_index);

	sc96281_parse_fw_fod_data(chip);

	chip->pinctrl = devm_pinctrl_get(chip->dev);
	if (IS_ERR_OR_NULL(chip->pinctrl)) {
		sc_err("failed to get sc96281_pinctrl\n");
		return -EINVAL;
	}

	chip->enable_gpio = of_get_named_gpio(np, "sleep-rx-gpio", 0);
	if (chip->enable_gpio < 0) {
		sc_err("fail_enable_gpio %d\n", chip->enable_gpio);
		return -EINVAL;
	}

	ret = gpio_request(chip->enable_gpio, "rx-enable-gpio");
	if (ret) {
		sc_err("request enable gpio [%d] fail\n", chip->enable_gpio);
	} else {
		ret = gpio_direction_output(chip->enable_gpio, 0);
		if (ret)
			sc_err("set direction for enable gpio [%d] fail\n", chip->enable_gpio);
	}

	chip->irq_gpio = of_get_named_gpio(np, "rx-int", 0);
	if (chip->irq_gpio < 0) {
		sc_err("fail_irq_gpio %d\n", chip->irq_gpio);
		return -EINVAL;
	}

	if (chip->support_hall) {
		chip->hall_n_gpio = of_get_named_gpio(np, "hall-n-int", 0);
		if (chip->hall_n_gpio < 0) {
			sc_err("fail_hall_n_int_gpio %d\n", chip->hall_n_gpio);
			return -EINVAL;
		}

		chip->hall_s_gpio = of_get_named_gpio(np, "hall-s-int", 0);
		if (chip->hall_s_gpio < 0) {
			sc_err("fail_hall_s_int_gpio %d\n", chip->hall_s_gpio);
			return -EINVAL;
		}
	}

	chip->power_good_gpio = of_get_named_gpio(np, "pwr-det-int", 0);
	if (chip->power_good_gpio < 0) {
		sc_err("fail_power_good_gpio %d\n", chip->power_good_gpio);
		return -EINVAL;
	}

	return 0;
}

static int sc96281_irq_init(struct sc96281_chip *chip)
{
	int ret;

	if (chip->irq_gpio < 0) {
		sc_err("irq gpio not provided\n");
		goto err_irq_gpio;
	}

	chip->irq = gpio_to_irq(chip->irq_gpio);
	if (chip->irq < 0) {
		sc_err("gpio_to_irq Fail!\n");
		goto err_irq_gpio;
	}

	if (chip->irq) {
		ret = devm_request_threaded_irq(&chip->client->dev, chip->irq, NULL,
						sc96281_interrupt_handler,
						IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
						"sc96281_chg_stat_irq", chip);
		if (ret)
			sc_err("Failed irq = %d ret = %d\n", chip->irq, ret);
	}
	enable_irq_wake(chip->irq);

	if (chip->power_good_gpio < 0) {
		sc_err("power good gpio not provided\n");
		goto err_power_good_gpio;
	}

	chip->power_good_irq = gpio_to_irq(chip->power_good_gpio);
	if (chip->power_good_irq < 0) {
		sc_err("gpio_to_power_good Fail!\n");
		goto err_power_good_gpio;
	}

	if (chip->power_good_irq) {
		ret = devm_request_threaded_irq(&chip->client->dev, chip->power_good_irq, NULL,
						sc96281_power_good_handler,
						IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
						IRQF_ONESHOT,
						"sc96281_power_good_irq", chip);
		if (ret)
			sc_err("Failed irq = %d ret = %d\n", chip->power_good_irq, ret);
	}
	enable_irq_wake(chip->power_good_irq);

	if (!chip->support_hall)
		return 0;

	if (chip->hall_n_gpio < 0) {
		sc_err("hall n int gpio not provided\n");
		goto err_hall_n_gpio;
	}

	chip->hall_n_irq = gpio_to_irq(chip->hall_n_gpio);
	if (chip->hall_n_gpio < 0) {
		sc_err("gpio_to_hall_n_int Fail!\n");
		goto err_hall_n_gpio;
	}

	if (chip->hall_s_gpio < 0) {
		sc_err("hall s int gpio not provided\n");
		goto err_hall_s_gpio;
	}

	chip->hall_s_irq = gpio_to_irq(chip->hall_s_gpio);
	if (chip->hall_s_gpio < 0) {
		sc_err("gpio_to_hall_s_int Fail!\n");
		goto err_hall_s_gpio;
	}

	if (chip->hall_n_irq) {
		ret = devm_request_threaded_irq(&chip->client->dev, chip->hall_n_irq, NULL,
						sc96281_hall_interrupt_handler,
						IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
						IRQF_ONESHOT,
						"sc96281_hall_nint_irq", chip);
		if (ret)
			sc_err("Failed hall n irq = %d ret = %d\n", chip->hall_n_irq, ret);
		enable_irq_wake(chip->hall_n_irq);
	}

	if (chip->hall_s_irq) {
		ret = devm_request_threaded_irq(&chip->client->dev, chip->hall_s_irq, NULL,
						sc96281_hall_interrupt_handler,
						IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
						IRQF_ONESHOT,
						"sc96281_hall_s_int_irq", chip);
		if (ret)
			sc_err("Failed hall s irq = %d ret = %d\n", chip->hall_s_irq, ret);
		enable_irq_wake(chip->hall_s_irq);
	}

	return 0;

err_hall_s_gpio:
	gpio_free(chip->hall_s_gpio);
err_hall_n_gpio:
	gpio_free(chip->hall_n_gpio);
err_power_good_gpio:
	gpio_free(chip->power_good_gpio);
err_irq_gpio:
	gpio_free(chip->irq_gpio);
	return -EINVAL;
}

static int sc96281_charger_probe(struct i2c_client *client)
{
	struct sc96281_chip *chip;

	sc_err("sc96281 %s probe start!\n", "1.0.0_G");

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->fw_version = devm_kzalloc(&client->dev, 5, GFP_KERNEL);
	if (!chip->fw_version)
		return -ENOMEM;

	chip->regmap = devm_regmap_init_i2c(client, &sc96281_regmap_config);
	if (IS_ERR(chip->regmap)) {
		sc_err("failed to allocate register map\n");
		return PTR_ERR(chip->regmap);
	}

	chip->client = client;
	chip->dev = &client->dev;
	device_set_wakeup_capable(&client->dev, true);
	device_wakeup_enable(&client->dev);
	i2c_set_clientdata(client, chip);

	mutex_init(&chip->i2c_rw_lock);
	mutex_init(&chip->data_transfer_lock);
	mutex_init(&chip->wireless_chg_int_lock);
	mutex_init(&chip->wireless_enable_lock);

	sc96281_parse_dt(chip);

	INIT_DELAYED_WORK(&chip->interrupt_work, sc96281_interrupt_work);
	INIT_DELAYED_WORK(&chip->pg_det_work, sc96281_pg_det_work);
	INIT_DELAYED_WORK(&chip->init_detect_work, sc96281_init_detect_work);
	INIT_DELAYED_WORK(&chip->hall_interrupt_work, sc96281_hall_interrupt_work);

	sc96281_irq_init(chip);

	chip->reboot_nb.notifier_call = sc96281_shutdown_cb;
	chip->reboot_nb.priority = 255;
	register_reboot_notifier(&chip->reboot_nb);

	if (platform_class_wireless_register_ops(chip->rx_role, chip, &sc96281_wls_ops)) {
		sc_err("register ops fail\n");
		sc_err("sc96281 probe failed!\n");
		return 0;
	}

	chip->shutdown_flag = false;
	queue_delayed_work(system_wq, &chip->init_detect_work, 250);
	if (chip->support_hall)
		queue_delayed_work(system_wq, &chip->hall_interrupt_work, 300);

	sc_err("sc96281 probe success!\n");

	return 0;
}

static void sc96281_charger_remove(struct i2c_client *client)
{
	struct sc96281_chip *chip = i2c_get_clientdata(client);

	if (chip->irq_gpio > 0)
		gpio_free(chip->irq_gpio);
	if (chip->power_good_gpio > 0)
		gpio_free(chip->power_good_gpio);
	if (chip->support_hall) {
		if (chip->hall_n_gpio > 0)
			gpio_free(chip->hall_n_gpio);
		if (chip->hall_s_gpio > 0)
			gpio_free(chip->hall_s_gpio);
	}
	release_firmware(chip->fw_image);
	release_firmware(chip->pgm_image);
}

static void sc96281_charger_shutdown(struct i2c_client *client)
{
	struct sc96281_chip *chip = i2c_get_clientdata(client);

	mutex_lock(&chip->i2c_rw_lock);
	chip->shutdown_flag = true;
	mutex_unlock(&chip->i2c_rw_lock);
}

static const struct dev_pm_ops sc96281_pm_ops = {
	.suspend = sc96281_suspend,
	.resume = sc96281_resume,
};

static const struct i2c_device_id sc96281_id[] = {
	{ "sc96281" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, sc96281_id);

static const struct of_device_id sc96281_charger_match_table[] = {
	{ .compatible = "sc,sc96281-wireless-charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, sc96281_charger_match_table);

static struct i2c_driver sc96281_wireless_charger_driver = {
	.driver = {
		.name = "sc-wireless-charger",
		.of_match_table = sc96281_charger_match_table,
		.pm = &sc96281_pm_ops,
	},
	.probe = sc96281_charger_probe,
	.remove = sc96281_charger_remove,
	.shutdown = sc96281_charger_shutdown,
	.id_table = sc96281_id,
};
module_i2c_driver(sc96281_wireless_charger_driver);

MODULE_DESCRIPTION("SC SC96281 Wireless Charge Driver");
MODULE_AUTHOR("Aiden-yu@southchip.com");
MODULE_LICENSE("GPL v2");
