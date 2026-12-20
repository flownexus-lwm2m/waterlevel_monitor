/*
 * Copyright (c) 2026 Jonas Remmert
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * LwM2M Object 5 (Firmware Update) over HTTP(S) Pull using NCS fota_download
 * and MCUboot test-swap. State transitions on 5/0/3 and 5/0/5 are pushed with
 * LwM2M Send because flownexus does not Observe Object 5.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/net/lwm2m.h>
#include <zephyr/sys/atomic.h>

#include <dfu/dfu_target.h>
#include <net/fota_download.h>

#if defined(CONFIG_MODEM_KEY_MGMT)
#include <modem/modem_key_mgmt.h>
#include <modem/nrf_modem_lib.h>
#endif

#include "app.h"

LOG_MODULE_REGISTER(app_fota, LOG_LEVEL_INF);

#define FOTA_URI_MAX_LEN 256
/* Avoid a <32 B second TLS record with 1370 B server records (NCS downloader bug) */
#define FOTA_FRAGMENT_SIZE 1536
#define FOTA_START_DELAY K_MSEC(100)
#define FOTA_APPLY_DELAY K_MSEC(500)
#define FOTA_REBOOT_WAIT K_SECONDS(1)
#define FOTA_REPORT_RETRY_DELAY K_SECONDS(5)
#define FOTA_REPORT_MAX_RETRIES 5

#define DELIVERY_METHOD_PULL_ONLY 0

#if defined(CONFIG_MODEM_KEY_MGMT)
static const uint8_t isrg_root_x1[] = {
#include "isrg_root_x1.pem.inc"
};

static const uint8_t isrg_root_x2[] = {
#include "isrg_root_x2.pem.inc"
};

BUILD_ASSERT(sizeof(isrg_root_x1) < KB(4), "ISRG Root X1 exceeds modem limit");
BUILD_ASSERT(sizeof(isrg_root_x2) < KB(4), "ISRG Root X2 exceeds modem limit");

static const int fota_sec_tags[] = {
	CONFIG_WATERLEVEL_FOTA_SEC_TAG,
	CONFIG_WATERLEVEL_FOTA_SEC_TAG + 1,
};
#endif

enum dl_done_kind {
	DL_DONE_NONE,
	DL_DONE_FINISHED,
	DL_DONE_ERROR,
	DL_DONE_CANCELLED,
};

static K_MUTEX_DEFINE(fota_lock);
static K_THREAD_STACK_DEFINE(fota_wq_stack, 2048);
static struct k_work_q fota_wq;
static char pending_uri[FOTA_URI_MAX_LEN];
static char dl_host[FOTA_URI_MAX_LEN];
static char dl_file[FOTA_URI_MAX_LEN];
static bool downloading;
static int last_progress_step;
static enum dl_done_kind pending_done;
static enum fota_download_error_cause pending_cause;
static atomic_t img_confirmed;
static atomic_t report_retries;
static atomic_t report_with_result;

static void report_retry_work_fn(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(report_retry_work, report_retry_work_fn);

static void fota_send_cb(enum lwm2m_send_status status)
{
	if (status == LWM2M_SEND_STATUS_SUCCESS) {
		atomic_set(&report_retries, 0);
		return;
	}
	if (atomic_get(&report_retries) > 0) {
		LOG_WRN("FOTA state Send failed (%d), retrying", status);
		k_work_reschedule_for_queue(&fota_wq, &report_retry_work, FOTA_REPORT_RETRY_DELAY);
	}
}

static int report_object5(bool with_result, bool arm_retries)
{
	struct lwm2m_ctx *ctx = lwm2m_rd_client_ctx();
	const struct lwm2m_obj_path paths[] = {
		LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 3),
		LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 5),
	};
	int ret;

	(void)k_work_cancel_delayable(&report_retry_work);
	if (arm_retries) {
		atomic_set(&report_with_result, with_result ? 1 : 0);
		atomic_set(&report_retries, FOTA_REPORT_MAX_RETRIES);
	}
	if (ctx == NULL) {
		ret = -ENOTCONN;
	} else {
		ret = lwm2m_send_cb(ctx, paths, with_result ? 2 : 1, fota_send_cb);
	}
	if (ret < 0 && atomic_get(&report_retries) > 0) {
		k_work_reschedule_for_queue(&fota_wq, &report_retry_work, FOTA_REPORT_RETRY_DELAY);
	}
	return ret;
}

static void report_retry_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	if (atomic_dec(&report_retries) <= 0) {
		atomic_set(&report_retries, 0);
		return;
	}
	(void)report_object5(atomic_get(&report_with_result) != 0, false);
}

static void set_state_and_send(uint8_t state)
{
	int ret = lwm2m_set_u8(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 3), state);

	if (ret == 0) {
		ret = report_object5(false, true);
	}
	if (ret < 0) {
		LOG_WRN("Failed to report 5/0/3=%u (%d)", state, ret);
	}
}

static void set_state_result_and_send(uint8_t state, uint8_t result)
{
	int ret = lwm2m_set_u8(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 3), state);

	if (ret == 0) {
		ret = lwm2m_set_u8(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 5), result);
	}
	if (ret == 0) {
		ret = report_object5(true, true);
	}
	if (ret < 0) {
		LOG_WRN("Failed to report 5/0/3=%u 5/0/5=%u (%d)", state, result, ret);
	}
}

static uint8_t map_error_cause(enum fota_download_error_cause cause)
{
	switch (cause) {
	case FOTA_DOWNLOAD_ERROR_CAUSE_CONNECT_FAILED:
	case FOTA_DOWNLOAD_ERROR_CAUSE_DOWNLOAD_FAILED:
		return RESULT_CONNECTION_LOST;
	case FOTA_DOWNLOAD_ERROR_CAUSE_INVALID_UPDATE:
	case FOTA_DOWNLOAD_ERROR_CAUSE_TYPE_MISMATCH:
		return RESULT_UNSUP_FW;
	case FOTA_DOWNLOAD_ERROR_CAUSE_DFU:
		return RESULT_NO_STORAGE;
	case FOTA_DOWNLOAD_ERROR_CAUSE_PROTO_NOT_SUPPORTED:
		return RESULT_UNSUP_PROTO;
	case FOTA_DOWNLOAD_ERROR_CAUSE_INVALID_CONFIGURATION:
		return RESULT_INVALID_URI;
	default:
		return RESULT_UPDATE_FAILED;
	}
}

/* Split "https://host[:port]/path/to/file" into host and path without leading slash. */
static int parse_uri(const char *uri, char *host, size_t host_len, char *file, size_t file_len,
		     bool *use_tls)
{
	const char *after_scheme;
	const char *slash;
	size_t hlen;
	size_t flen;

	if (strncmp(uri, "https://", 8) == 0) {
		*use_tls = true;
		after_scheme = uri + 8;
	} else if (!IS_ENABLED(CONFIG_MODEM_KEY_MGMT) && strncmp(uri, "http://", 7) == 0) {
		*use_tls = false;
		after_scheme = uri + 7;
	} else {
		return -EPROTONOSUPPORT;
	}

	slash = strchr(after_scheme, '/');
	if (slash == NULL || slash == after_scheme || slash[1] == '\0') {
		return -EINVAL;
	}

	hlen = (size_t)(slash - uri);
	flen = strlen(slash + 1);
	if (hlen >= host_len || flen >= file_len) {
		return -ENAMETOOLONG;
	}

	memcpy(host, uri, hlen);
	host[hlen] = '\0';
	memcpy(file, slash + 1, flen + 1);
	return 0;
}

static void dl_done_work_fn(struct k_work *work)
{
	enum dl_done_kind kind;
	enum fota_download_error_cause cause;

	ARG_UNUSED(work);

	k_mutex_lock(&fota_lock, K_FOREVER);
	kind = pending_done;
	cause = pending_cause;
	pending_done = DL_DONE_NONE;
	downloading = false;
	k_mutex_unlock(&fota_lock);

	switch (kind) {
	case DL_DONE_FINISHED:
		LOG_INF("FOTA download finished");
		set_state_and_send(STATE_DOWNLOADED);
		break;
	case DL_DONE_ERROR:
		LOG_ERR("FOTA download failed (cause %d)", cause);
		set_state_result_and_send(STATE_IDLE, map_error_cause(cause));
		break;
	case DL_DONE_CANCELLED:
		LOG_INF("FOTA download cancelled");
		set_state_result_and_send(STATE_IDLE, RESULT_DEFAULT);
		break;
	default:
		break;
	}
}

static K_WORK_DEFINE(dl_done_work, dl_done_work_fn);

static void dl_cb(const struct fota_download_evt *evt)
{
	switch (evt->id) {
	case FOTA_DOWNLOAD_EVT_PROGRESS: {
		int step = evt->progress / 10;

		if (step != last_progress_step) {
			last_progress_step = step;
			LOG_INF("FOTA download %d%%", evt->progress);
		}
		break;
	}
	case FOTA_DOWNLOAD_EVT_FINISHED:
		k_mutex_lock(&fota_lock, K_FOREVER);
		pending_done = DL_DONE_FINISHED;
		k_mutex_unlock(&fota_lock);
		k_work_submit_to_queue(&fota_wq, &dl_done_work);
		break;
	case FOTA_DOWNLOAD_EVT_ERROR:
		k_mutex_lock(&fota_lock, K_FOREVER);
		pending_done = DL_DONE_ERROR;
		pending_cause = evt->cause;
		k_mutex_unlock(&fota_lock);
		k_work_submit_to_queue(&fota_wq, &dl_done_work);
		break;
	case FOTA_DOWNLOAD_EVT_CANCELLED:
		k_mutex_lock(&fota_lock, K_FOREVER);
		pending_done = DL_DONE_CANCELLED;
		k_mutex_unlock(&fota_lock);
		k_work_submit_to_queue(&fota_wq, &dl_done_work);
		break;
	default:
		break;
	}
}

static void start_work_fn(struct k_work *work)
{
	bool use_tls = false;
	const int *sec_tags = NULL;
	uint8_t sec_tag_count = 0;
	int ret;

	ARG_UNUSED(work);

	k_mutex_lock(&fota_lock, K_FOREVER);
	ret = parse_uri(pending_uri, dl_host, sizeof(dl_host), dl_file, sizeof(dl_file), &use_tls);
	if (ret == 0) {
		downloading = true;
		last_progress_step = -1;
	}
	k_mutex_unlock(&fota_lock);

	if (ret == -EPROTONOSUPPORT) {
		LOG_ERR("Unsupported FOTA URI scheme");
		set_state_result_and_send(STATE_IDLE, RESULT_UNSUP_PROTO);
		return;
	}
	if (ret < 0) {
		LOG_ERR("Invalid FOTA URI (%d)", ret);
		set_state_result_and_send(STATE_IDLE, RESULT_INVALID_URI);
		return;
	}

#if defined(CONFIG_MODEM_KEY_MGMT)
	if (use_tls) {
		sec_tags = fota_sec_tags;
		sec_tag_count = ARRAY_SIZE(fota_sec_tags);
	}
#else
	if (use_tls) {
		LOG_ERR("HTTPS FOTA requires modem key management");
		k_mutex_lock(&fota_lock, K_FOREVER);
		downloading = false;
		k_mutex_unlock(&fota_lock);
		set_state_result_and_send(STATE_IDLE, RESULT_UNSUP_PROTO);
		return;
	}
#endif

	set_state_result_and_send(STATE_DOWNLOADING, RESULT_DEFAULT);
	LOG_INF("FOTA downloading %s/%s", dl_host, dl_file);

	ret = fota_download(dl_host, dl_file, sec_tags, sec_tag_count, 0, FOTA_FRAGMENT_SIZE,
			    DFU_TARGET_IMAGE_TYPE_MCUBOOT);
	if (ret < 0) {
		LOG_ERR("fota_download start failed (%d)", ret);
		k_mutex_lock(&fota_lock, K_FOREVER);
		downloading = false;
		k_mutex_unlock(&fota_lock);
		set_state_result_and_send(STATE_IDLE, RESULT_CONNECTION_LOST);
	}
}

static K_WORK_DELAYABLE_DEFINE(start_work, start_work_fn);

static void cancel_work_fn(struct k_work *work)
{
	bool active;

	ARG_UNUSED(work);

	k_mutex_lock(&fota_lock, K_FOREVER);
	active = downloading;
	k_mutex_unlock(&fota_lock);

	if (active && fota_download_cancel() == 0) {
		return;
	}
	set_state_result_and_send(STATE_IDLE, RESULT_DEFAULT);
}

static K_WORK_DEFINE(cancel_work, cancel_work_fn);

static void apply_work_fn(struct k_work *work)
{
	int ret;

	ARG_UNUSED(work);

	atomic_set(&report_retries, 0);
	(void)report_object5(false, false);

	ret = dfu_target_schedule_update(0);
	if (ret < 0) {
		LOG_ERR("MCUboot schedule update failed (%d)", ret);
		set_state_result_and_send(STATE_IDLE, RESULT_INTEGRITY_FAILED);
		return;
	}

	LOG_INF("MCUboot test upgrade scheduled, rebooting");
	k_sleep(FOTA_REBOOT_WAIT);
	app_reboot();
}

static K_WORK_DELAYABLE_DEFINE(apply_work, apply_work_fn);

static void confirm_report_work_fn(struct k_work *work)
{
	ARG_UNUSED(work);

	set_state_result_and_send(STATE_IDLE, RESULT_SUCCESS);
}

static K_WORK_DEFINE(confirm_report_work, confirm_report_work_fn);

static int package_uri_cb(uint16_t obj_inst_id, uint16_t res_id, uint16_t res_inst_id,
			  uint8_t *data, uint16_t data_len, bool last_block, size_t total_size,
			  size_t offset)
{
	uint8_t state = STATE_IDLE;
	bool busy;
	bool valid_uri = false;

	ARG_UNUSED(obj_inst_id);
	ARG_UNUSED(res_id);
	ARG_UNUSED(res_inst_id);
	ARG_UNUSED(total_size);

	if (!last_block) {
		return 0;
	}
	if (lwm2m_get_u8(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 3), &state) == 0 &&
	    state == STATE_UPDATING) {
		LOG_WRN("FOTA update already applying");
		return -EBUSY;
	}

	if (data_len == 0 || (offset == 0 && strnlen((const char *)data, data_len) == 0)) {
		LOG_INF("FOTA URI cleared");
		(void)k_work_cancel_delayable(&start_work);
		k_work_submit_to_queue(&fota_wq, &cancel_work);
		return 0;
	}

	k_mutex_lock(&fota_lock, K_FOREVER);
	busy = downloading;
	if (!busy) {
		if (offset > 0) {
			if (lwm2m_get_string(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 1),
					     pending_uri, sizeof(pending_uri)) < 0) {
				pending_uri[0] = '\0';
			}
		} else if (data_len < sizeof(pending_uri)) {
			memcpy(pending_uri, data, data_len);
			pending_uri[data_len] = '\0';
		} else {
			pending_uri[0] = '\0';
		}
		valid_uri = pending_uri[0] != '\0';
		if (valid_uri) {
			LOG_INF("Write 5/0/1=%s", pending_uri);
		}
	}
	k_mutex_unlock(&fota_lock);

	if (busy) {
		LOG_WRN("FOTA already in progress");
		return -EBUSY;
	}
	if (!valid_uri) {
		LOG_ERR("FOTA URI too long (%u bytes)", data_len);
		set_state_result_and_send(STATE_IDLE, RESULT_INVALID_URI);
		return 0;
	}

	k_work_reschedule_for_queue(&fota_wq, &start_work, FOTA_START_DELAY);
	return 0;
}

static int update_cb(uint16_t obj_inst_id, uint8_t *args, uint16_t args_len)
{
	ARG_UNUSED(obj_inst_id);
	ARG_UNUSED(args);
	ARG_UNUSED(args_len);

	LOG_INF("Execute 5/0/2 (apply FOTA)");
	k_work_reschedule_for_queue(&fota_wq, &apply_work, FOTA_APPLY_DELAY);
	return 0;
}

#if defined(CONFIG_MODEM_KEY_MGMT)
static int provision_ca(int sec_tag, const uint8_t *pem, size_t len)
{
	bool exists = false;
	int ret;

	ret = modem_key_mgmt_exists(sec_tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN, &exists);
	if (ret < 0) {
		return ret;
	}
	if (exists) {
		if (modem_key_mgmt_cmp(sec_tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN, pem, len) == 0) {
			return 0;
		}
		ret = modem_key_mgmt_delete(sec_tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN);
		if (ret < 0) {
			return ret;
		}
	}

	LOG_INF("Provisioning FOTA root CA to sec_tag %d", sec_tag);
	return modem_key_mgmt_write(sec_tag, MODEM_KEY_MGMT_CRED_TYPE_CA_CHAIN, pem, len);
}

static void provision_certs(void)
{
	int ret;

	if (!nrf_modem_is_initialized()) {
		ret = nrf_modem_lib_init();
		if (ret < 0) {
			LOG_ERR("Modem init for CA provisioning failed (%d)", ret);
			return;
		}
	}

	ret = provision_ca(fota_sec_tags[0], isrg_root_x1, sizeof(isrg_root_x1));
	if (ret < 0) {
		LOG_ERR("ISRG Root X1 provisioning failed (%d)", ret);
	}
	ret = provision_ca(fota_sec_tags[1], isrg_root_x2, sizeof(isrg_root_x2));
	if (ret < 0) {
		LOG_ERR("ISRG Root X2 provisioning failed (%d)", ret);
	}
}
#endif

void fota_confirm_image(void)
{
	if (atomic_get(&img_confirmed)) {
		return;
	}
	if (boot_is_img_confirmed()) {
		atomic_set(&img_confirmed, 1);
		return;
	}

	int ret = boot_write_img_confirmed();

	if (ret == 0) {
		atomic_set(&img_confirmed, 1);
		LOG_INF("MCUboot image confirmed");
		k_work_submit_to_queue(&fota_wq, &confirm_report_work);
	} else {
		LOG_ERR("MCUboot image confirmation failed (%d)", ret);
	}
}

int fota_init(void)
{
	int ret;

	if (boot_is_img_confirmed()) {
		atomic_set(&img_confirmed, 1);
		LOG_INF("Firmware %s (confirmed)", CONFIG_LWM2M_APP_FIRMWARE_VERSION);
	} else {
		LOG_INF("Firmware %s (test image, awaiting first Send)",
			CONFIG_LWM2M_APP_FIRMWARE_VERSION);
	}

#if defined(CONFIG_MODEM_KEY_MGMT)
	provision_certs();
#endif

	k_work_queue_init(&fota_wq);
	k_work_queue_start(&fota_wq, fota_wq_stack, K_THREAD_STACK_SIZEOF(fota_wq_stack), 7, NULL);

	ret = fota_download_init(dl_cb);
	if (ret < 0) {
		LOG_ERR("fota_download_init failed (%d)", ret);
		return ret;
	}

	lwm2m_set_u8(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 9), DELIVERY_METHOD_PULL_ONLY);
	lwm2m_firmware_set_update_cb(update_cb);
	return lwm2m_register_post_write_callback(&LWM2M_OBJ(LWM2M_OBJECT_FIRMWARE_ID, 0, 1),
						  package_uri_cb);
}
