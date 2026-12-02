// SPDX-License-Identifier: Apache-2.0

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/tee.h>
#include <zephyr/logging/log.h>
#include <tee_cipher_ta.h>
#include "tee_cipher.h"

LOG_MODULE_REGISTER(tee_cipher, LOG_LEVEL_INF);

/* GP: TEE_ERROR_MAC_INVALID */
#define TEE_ERROR_MAC_INVALID 0xFFFF3071

/* зарегистрированный в OP-TEE буфер: [0, SLOT) - вход/AAD/ключ, [SLOT, 2*SLOT) - выход */
#define SLOT     2048
#define AAD_MAX  256
#define IN_OFF   AAD_MAX

static const struct device *const tee = DEVICE_DT_GET_ONE(linaro_optee_tz);
static struct tee_shm *shm;
static uint32_t session;
static struct tc_info ti;
static K_MUTEX_DEFINE(lock);

static void memref(struct tee_param *p, uint64_t type, size_t off, size_t len)
{
	p->attr = type;
	p->a = off;
	p->b = len;
	p->c = (uint64_t)(uintptr_t)shm;
}

static int invoke(uint32_t func, struct tee_param *p)
{
	struct tee_invoke_func_arg arg = { .func = func, .session = session };
	int rc = tee_invoke_func(tee, &arg, 4, p);

	if (rc) {
		return rc;
	}
	if (arg.ret == TEE_ERROR_MAC_INVALID) {
		return -EBADMSG;
	}
	if (arg.ret != TEEC_SUCCESS) {
		LOG_ERR("TA func %u: ret 0x%08x origin %u", func, arg.ret, arg.ret_origin);
		return arg.ret == TEEC_ERROR_SHORT_BUFFER ? -ENOBUFS : -EIO;
	}
	return 0;
}

int tc_open(struct tc_info *info)
{
	struct tee_open_session_arg arg = {
		.uuid = TA_TEE_CIPHER_UUID_BYTES,
		.clnt_login = TEEC_LOGIN_PUBLIC,
	};
	struct tee_param p[4] = {};
	int rc;

	if (!device_is_ready(tee)) {
		LOG_ERR("OP-TEE not ready");
		return -ENODEV;
	}

	rc = tee_shm_alloc(tee, 2 * SLOT, TEE_SHM_REGISTER, &shm);
	if (rc) {
		LOG_ERR("shm alloc: %d", rc);
		return rc;
	}

	rc = tee_open_session(tee, &arg, 0, NULL, &session);
	if (rc || arg.ret != TEEC_SUCCESS) {
		LOG_ERR("open session: rc %d ret 0x%08x origin %u", rc, arg.ret, arg.ret_origin);
		tee_shm_free(tee, shm);
		return rc ? rc : -EIO;
	}

	p[0].attr = TEE_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	p[1].attr = TEE_PARAM_ATTR_TYPE_VALUE_OUTPUT;
	rc = invoke(TC_CMD_GET_INFO, p);
	if (rc) {
		tc_close();
		return rc;
	}

	ti.alg = p[0].a;
	ti.key_len = p[0].b;
	ti.nonce_len = p[1].a;
	ti.tag_len = p[1].b;
	*info = ti;
	return 0;
}

void tc_close(void)
{
	tee_close_session(tee, session);
	tee_shm_free(tee, shm);
}

size_t tc_overhead(void)
{
	return TC_HDR_LEN + ti.nonce_len + ti.tag_len;
}

int tc_set_key(const uint8_t *key, size_t len)
{
	struct tee_param p[4] = {};
	int rc;

	if (len != ti.key_len) {
		return -EINVAL;
	}

	k_mutex_lock(&lock, K_FOREVER);
	memcpy(shm->addr, key, len);
	memref(&p[0], TEE_PARAM_ATTR_TYPE_MEMREF_INPUT, 0, len);
	rc = invoke(TC_CMD_SET_KEY, p);
	memset(shm->addr, 0, len);
	k_mutex_unlock(&lock);
	return rc;
}

static int crypt(uint32_t func, const uint8_t *aad, size_t aad_len,
		 const uint8_t *in, size_t len, uint8_t *out, size_t *out_len)
{
	uint8_t *buf = shm->addr;
	struct tee_param p[4] = {};
	int rc;

	if (aad_len > AAD_MAX || len > SLOT - IN_OFF) {
		return -EMSGSIZE;
	}

	k_mutex_lock(&lock, K_FOREVER);
	if (aad_len) {
		memcpy(buf, aad, aad_len);
		memref(&p[0], TEE_PARAM_ATTR_TYPE_MEMREF_INPUT, 0, aad_len);
	}
	memcpy(buf + IN_OFF, in, len);
	memref(&p[1], TEE_PARAM_ATTR_TYPE_MEMREF_INPUT, IN_OFF, len);
	memref(&p[2], TEE_PARAM_ATTR_TYPE_MEMREF_OUTPUT, SLOT, SLOT);

	rc = invoke(func, p);
	if (rc == 0) {
		if (p[2].b > *out_len) {
			rc = -ENOBUFS;
		} else {
			memcpy(out, buf + SLOT, p[2].b);
			*out_len = p[2].b;
		}
	}
	k_mutex_unlock(&lock);
	return rc;
}

int tc_encrypt(const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
	       uint8_t *out, size_t *out_len)
{
	return crypt(TC_CMD_ENCRYPT, aad, aad_len, in, len, out, out_len);
}

int tc_decrypt(const uint8_t *aad, size_t aad_len, const uint8_t *in, size_t len,
	       uint8_t *out, size_t *out_len)
{
	return crypt(TC_CMD_DECRYPT, aad, aad_len, in, len, out, out_len);
}
