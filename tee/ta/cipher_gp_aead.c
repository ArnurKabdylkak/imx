// SPDX-License-Identifier: Apache-2.0
/* AEAD через GP Internal Core API: подходит для TEE_ALG_AES_GCM и TEE_ALG_AES_CCM. */

#include <string.h>
#include "cipher.h"

struct gp_aead {
	TEE_OperationHandle enc;
	TEE_OperationHandle dec;
	uint32_t tag_bits;
};

static TEE_Result alloc_op(TEE_OperationHandle *op, uint32_t alg, uint32_t mode,
			   TEE_ObjectHandle key)
{
	TEE_Result res;
	TEE_ObjectInfo info;

	TEE_GetObjectInfo1(key, &info);
	res = TEE_AllocateOperation(op, alg, mode, info.objectSize);
	if (res != TEE_SUCCESS)
		return res;

	res = TEE_SetOperationKey(*op, key);
	if (res != TEE_SUCCESS) {
		TEE_FreeOperation(*op);
		*op = TEE_HANDLE_NULL;
	}
	return res;
}

TEE_Result gp_aead_init(void **ctx, uint32_t alg, uint32_t tag_len,
			const uint8_t *key, uint32_t key_len)
{
	struct gp_aead *a;
	TEE_ObjectHandle obj = TEE_HANDLE_NULL;
	TEE_Attribute attr;
	TEE_Result res;

	a = TEE_Malloc(sizeof(*a), TEE_MALLOC_FILL_ZERO);
	if (!a)
		return TEE_ERROR_OUT_OF_MEMORY;
	a->tag_bits = tag_len * 8;

	res = TEE_AllocateTransientObject(TEE_TYPE_AES, key_len * 8, &obj);
	if (res != TEE_SUCCESS)
		goto err;

	TEE_InitRefAttribute(&attr, TEE_ATTR_SECRET_VALUE, key, key_len);
	res = TEE_PopulateTransientObject(obj, &attr, 1);
	if (res != TEE_SUCCESS)
		goto err;

	res = alloc_op(&a->enc, alg, TEE_MODE_ENCRYPT, obj);
	if (res != TEE_SUCCESS)
		goto err;
	res = alloc_op(&a->dec, alg, TEE_MODE_DECRYPT, obj);
	if (res != TEE_SUCCESS)
		goto err;

	/* ключ скопирован в операции, объект больше не нужен */
	TEE_FreeTransientObject(obj);
	*ctx = a;
	return TEE_SUCCESS;

err:
	TEE_FreeTransientObject(obj);
	gp_aead_fini(a);
	return res;
}

TEE_Result gp_aead_seal(void *ctx, const uint8_t *nonce, uint32_t nonce_len,
			const uint8_t *aad, uint32_t aad_len,
			const uint8_t *in, uint32_t len,
			uint8_t *out, uint8_t *tag)
{
	struct gp_aead *a = ctx;
	size_t out_len = len;
	size_t tag_len = a->tag_bits / 8;
	TEE_Result res;

	res = TEE_AEInit(a->enc, nonce, nonce_len, a->tag_bits, aad_len, len);
	if (res != TEE_SUCCESS)
		return res;
	if (aad_len)
		TEE_AEUpdateAAD(a->enc, aad, aad_len);

	return TEE_AEEncryptFinal(a->enc, in, len, out, &out_len, tag, &tag_len);
}

TEE_Result gp_aead_open(void *ctx, const uint8_t *nonce, uint32_t nonce_len,
			const uint8_t *aad, uint32_t aad_len,
			const uint8_t *in, uint32_t len,
			uint8_t *out, const uint8_t *tag)
{
	struct gp_aead *a = ctx;
	size_t out_len = len;
	TEE_Result res;

	res = TEE_AEInit(a->dec, nonce, nonce_len, a->tag_bits, aad_len, len);
	if (res != TEE_SUCCESS)
		return res;
	if (aad_len)
		TEE_AEUpdateAAD(a->dec, aad, aad_len);

	return TEE_AEDecryptFinal(a->dec, in, len, out, &out_len,
				  (void *)tag, a->tag_bits / 8);
}

void gp_aead_fini(void *ctx)
{
	struct gp_aead *a = ctx;

	if (!a)
		return;
	if (a->enc != TEE_HANDLE_NULL)
		TEE_FreeOperation(a->enc);
	if (a->dec != TEE_HANDLE_NULL)
		TEE_FreeOperation(a->dec);
	TEE_Free(a);
}
