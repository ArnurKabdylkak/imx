// SPDX-License-Identifier: Apache-2.0
/* AES-256-CCM, nonce 96 бит, tag 128 бит. Пример второго сменного шифра. */

#include <tee_cipher_ta.h>
#include "../cipher.h"

#define NONCE_LEN 12

static TEE_Result init(void **ctx, const uint8_t *key, uint32_t key_len)
{
	return gp_aead_init(ctx, TEE_ALG_AES_CCM, 16, key, key_len);
}

static TEE_Result seal(void *ctx, const uint8_t *nonce, const uint8_t *aad,
		       uint32_t aad_len, const uint8_t *in, uint32_t len,
		       uint8_t *out, uint8_t *tag)
{
	return gp_aead_seal(ctx, nonce, NONCE_LEN, aad, aad_len, in, len, out, tag);
}

static TEE_Result open(void *ctx, const uint8_t *nonce, const uint8_t *aad,
		       uint32_t aad_len, const uint8_t *in, uint32_t len,
		       uint8_t *out, const uint8_t *tag)
{
	return gp_aead_open(ctx, nonce, NONCE_LEN, aad, aad_len, in, len, out, tag);
}

const struct cipher_ops cipher_impl = {
	.id = TC_ALG_AES_256_CCM,
	.name = "AES-256-CCM",
	.key_len = 32,
	.nonce_len = NONCE_LEN,
	.tag_len = 16,
	.init = init,
	.seal = seal,
	.open = open,
	.fini = gp_aead_fini,
};
