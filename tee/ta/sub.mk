# Шифр, который войдёт в TA: ciphers/cipher_$(CFG_TA_CIPHER).c
CFG_TA_CIPHER ?= aes_gcm

global-incdirs-y += . ../include
srcs-y += tee_cipher_ta.c
srcs-y += cipher_gp_aead.c
srcs-y += ciphers/cipher_$(CFG_TA_CIPHER).c
