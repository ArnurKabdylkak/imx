# Сборка: make TA_DEV_KIT_DIR=<optee>/out/export-ta_arm64 [CFG_TA_CIPHER=aes_gcm|aes_ccm]
BINARY = 7d5e0505-606d-4412-ac95-21a9b8e93689
CROSS_COMPILE ?= aarch64-linux-gnu-

-include $(TA_DEV_KIT_DIR)/mk/ta_dev_kit.mk

ifeq ($(wildcard $(TA_DEV_KIT_DIR)/mk/ta_dev_kit.mk), )
clean:
	@echo 'Note: $$(TA_DEV_KIT_DIR)/mk/ta_dev_kit.mk not found, cannot clean TA'
endif
