// SPDX-License-Identifier: Apache-2.0
/*
 * TA tee_cipher: AEAD-шифрование записей для normal world.
 * Ключ живёт только в secure world; алгоритм - cipher_impl (см. cipher.h).
 */

#include <string.h>
#include <tee_internal_api.h>
#include <tee_internal_api_extensions.h>
#include <tee_cipher_ta.h>
#include "cipher.h"

#define CTR_LEN 8

struct session {
	void *cipher;           /* NULL, пока ключ не задан */
	uint8_t nonce[32];      /* salt (nonce_len - 8) || счётчик (8, big endian) */
	uint64_t ctr;
};

static void put_be64(uint8_t *p, uint64_t v)
{
	for (int i = 7; i >= 0; i--, v >>= 8)
		p[i] = v & 0xff;
}

static void fill_hdr(struct tc_hdr *h)
{
	memset(h, 0, sizeof(*h));
	h->magic[0] = TC_MAGIC0;
	h->magic[1] = TC_MAGIC1;
	h->version = TC_VERSION;
	h->alg = cipher_impl.id;
	h->nonce_len = cipher_impl.nonce_len;
	h->tag_len = cipher_impl.tag_len;
}

/* AAD = tc_hdr || AAD клиента; буфер выделяется, если AAD клиента есть */
static TEE_Result build_aad(const struct tc_hdr *h, const TEE_Param *p,
			    uint32_t type, uint8_t **aad, uint32_t *aad_len)
{
	uint32_t user_len = type == TEE_PARAM_TYPE_MEMREF_INPUT ? p->memref.size : 0;

	*aad_len = TC_HDR_LEN + user_len;
	*aad = TEE_Malloc(*aad_len, TEE_MALLOC_FILL_ZERO);
	if (!*aad)
		return TEE_ERROR_OUT_OF_MEMORY;
	memcpy(*aad, h, TC_HDR_LEN);
	if (user_len)
		memcpy(*aad + TC_HDR_LEN, p->memref.buffer, user_len);
	return TEE_SUCCESS;
}

static bool aad_type_ok(uint32_t t)
{
	return t == TEE_PARAM_TYPE_NONE || t == TEE_PARAM_TYPE_MEMREF_INPUT;
}

static TEE_Result cmd_get_info(uint32_t pt, TEE_Param p[4])
{
	if (pt != TEE_PARAM_TYPES(TEE_PARAM_TYPE_VALUE_OUTPUT,
				  TEE_PARAM_TYPE_VALUE_OUTPUT,
				  TEE_PARAM_TYPE_NONE, TEE_PARAM_TYPE_NONE))
		return TEE_ERROR_BAD_PARAMETERS;

	p[0].value.a = cipher_impl.id;
	p[0].value.b = cipher_impl.key_len;
	p[1].value.a = cipher_impl.nonce_len;
	p[1].value.b = cipher_impl.tag_len;
	return TEE_SUCCESS;
}

static TEE_Result cmd_set_key(struct session *s, uint32_t pt, TEE_Param p[4])
{
	TEE_Result res;
	void *ctx = NULL;

	if (pt != TEE_PARAM_TYPES(TEE_PARAM_TYPE_MEMREF_INPUT, TEE_PARAM_TYPE_NONE,
				  TEE_PARAM_TYPE_NONE, TEE_PARAM_TYPE_NONE))
		return TEE_ERROR_BAD_PARAMETERS;
	if (p[0].memref.size != cipher_impl.key_len)
		return TEE_ERROR_BAD_PARAMETERS;

	res = cipher_impl.init(&ctx, p[0].memref.buffer, p[0].memref.size);
	if (res != TEE_SUCCESS)
		return res;

	if (s->cipher)
		cipher_impl.fini(s->cipher);
	s->cipher = ctx;

	/* новый ключ: новая случайная salt, счётчик с нуля */
	TEE_GenerateRandom(s->nonce, cipher_impl.nonce_len - CTR_LEN);
	s->ctr = 0;
	return TEE_SUCCESS;
}

static TEE_Result cmd_encrypt(struct session *s, uint32_t pt, TEE_Param p[4])
{
	uint32_t n = cipher_impl.nonce_len, t = cipher_impl.tag_len;
	uint32_t len, need;
	uint8_t *rec, *aad = NULL;
	uint32_t aad_len;
	struct tc_hdr h;
	TEE_Result res;

	if (!aad_type_ok(TEE_PARAM_TYPE_GET(pt, 0)) ||
	    TEE_PARAM_TYPE_GET(pt, 1) != TEE_PARAM_TYPE_MEMREF_INPUT ||
	    TEE_PARAM_TYPE_GET(pt, 2) != TEE_PARAM_TYPE_MEMREF_OUTPUT ||
	    TEE_PARAM_TYPE_GET(pt, 3) != TEE_PARAM_TYPE_NONE)
		return TEE_ERROR_BAD_PARAMETERS;
	if (!s->cipher)
		return TEE_ERROR_BAD_STATE;
	if (s->ctr == UINT64_MAX)
		return TEE_ERROR_OVERFLOW; /* nonce исчерпан: нужен новый ключ */

	len = p[1].memref.size;
	need = TC_HDR_LEN + n + len + t;
	if (p[2].memref.size < need) {
		p[2].memref.size = need;
		return TEE_ERROR_SHORT_BUFFER;
	}
	rec = p[2].memref.buffer;

	fill_hdr(&h);
	res = build_aad(&h, &p[0], TEE_PARAM_TYPE_GET(pt, 0), &aad, &aad_len);
	if (res != TEE_SUCCESS)
		return res;

	put_be64(s->nonce + n - CTR_LEN, s->ctr++);
	memcpy(rec, &h, TC_HDR_LEN);
	memcpy(rec + TC_HDR_LEN, s->nonce, n);

	res = cipher_impl.seal(s->cipher, s->nonce, aad, aad_len,
			       p[1].memref.buffer, len,
			       rec + TC_HDR_LEN + n, rec + TC_HDR_LEN + n + len);
	TEE_Free(aad);
	if (res == TEE_SUCCESS)
		p[2].memref.size = need;
	return res;
}

static TEE_Result cmd_decrypt(struct session *s, uint32_t pt, TEE_Param p[4])
{
	uint32_t n = cipher_impl.nonce_len, t = cipher_impl.tag_len;
	const uint8_t *rec;
	uint8_t *aad = NULL;
	uint32_t rec_len, len, aad_len;
	struct tc_hdr h;
	TEE_Result res;

	if (!aad_type_ok(TEE_PARAM_TYPE_GET(pt, 0)) ||
	    TEE_PARAM_TYPE_GET(pt, 1) != TEE_PARAM_TYPE_MEMREF_INPUT ||
	    TEE_PARAM_TYPE_GET(pt, 2) != TEE_PARAM_TYPE_MEMREF_OUTPUT ||
	    TEE_PARAM_TYPE_GET(pt, 3) != TEE_PARAM_TYPE_NONE)
		return TEE_ERROR_BAD_PARAMETERS;
	if (!s->cipher)
		return TEE_ERROR_BAD_STATE;

	rec = p[1].memref.buffer;
	rec_len = p[1].memref.size;
	if (rec_len < TC_HDR_LEN + n + t)
		return TEE_ERROR_BAD_FORMAT;

	/* запись должна быть сделана тем же алгоритмом, что собран в TA */
	fill_hdr(&h);
	if (memcmp(rec, &h, TC_HDR_LEN))
		return TEE_ERROR_BAD_FORMAT;

	len = rec_len - TC_HDR_LEN - n - t;
	if (p[2].memref.size < len) {
		p[2].memref.size = len;
		return TEE_ERROR_SHORT_BUFFER;
	}

	res = build_aad(&h, &p[0], TEE_PARAM_TYPE_GET(pt, 0), &aad, &aad_len);
	if (res != TEE_SUCCESS)
		return res;

	res = cipher_impl.open(s->cipher, rec + TC_HDR_LEN, aad, aad_len,
			       rec + TC_HDR_LEN + n, len,
			       p[2].memref.buffer, rec + TC_HDR_LEN + n + len);
	TEE_Free(aad);
	if (res == TEE_SUCCESS)
		p[2].memref.size = len;
	else
		TEE_MemFill(p[2].memref.buffer, 0, len); /* не отдавать непроверенный текст */
	return res;
}

TEE_Result TA_CreateEntryPoint(void)
{
	DMSG("tee_cipher: %s", cipher_impl.name);
	return TEE_SUCCESS;
}

void TA_DestroyEntryPoint(void)
{
}

TEE_Result TA_OpenSessionEntryPoint(uint32_t pt __unused,
				    TEE_Param p[4] __unused, void **sess_ctx)
{
	struct session *s;

	if (cipher_impl.nonce_len < CTR_LEN ||
	    cipher_impl.nonce_len > sizeof(s->nonce))
		return TEE_ERROR_NOT_SUPPORTED;

	s = TEE_Malloc(sizeof(*s), TEE_MALLOC_FILL_ZERO);
	if (!s)
		return TEE_ERROR_OUT_OF_MEMORY;
	*sess_ctx = s;
	IMSG("tee_cipher: session opened, %s", cipher_impl.name);
	return TEE_SUCCESS;
}

void TA_CloseSessionEntryPoint(void *sess_ctx)
{
	struct session *s = sess_ctx;

	if (s->cipher)
		cipher_impl.fini(s->cipher);
	TEE_MemFill(s, 0, sizeof(*s));
	TEE_Free(s);
}

TEE_Result TA_InvokeCommandEntryPoint(void *sess_ctx, uint32_t cmd,
				      uint32_t pt, TEE_Param p[4])
{
	struct session *s = sess_ctx;

	switch (cmd) {
	case TC_CMD_GET_INFO:
		return cmd_get_info(pt, p);
	case TC_CMD_SET_KEY:
		return cmd_set_key(s, pt, p);
	case TC_CMD_ENCRYPT:
		return cmd_encrypt(s, pt, p);
	case TC_CMD_DECRYPT:
		return cmd_decrypt(s, pt, p);
	default:
		return TEE_ERROR_NOT_SUPPORTED;
	}
}
