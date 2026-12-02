#!/usr/bin/env bash
# Сборка flash.bin (SPL + DDR FW + TF-A + U-Boot) для i.MX 8M Plus EVK.
# Исходники в boot/src, DDR-прошивка в boot/fw (firmware-imx, NXP EULA).
set -euo pipefail

B="$(cd "$(dirname "$0")" && pwd)"
S="$B/src"
TAG=lf-6.18.37-2.1.0
FW="$B/fw/firmware-imx-8.33-7ce4783/firmware/ddr/synopsys"
export CROSS_COMPILE=aarch64-linux-gnu-
J=$(nproc)

for r in uboot-imx imx-atf imx-mkimage; do
	[ -d "$S/$r" ] || git clone --depth 1 --branch $TAG "https://github.com/nxp-imx/$r" "$S/$r"
done

# imx8m делает select LTO, а LTO-правило линковки кладёт libgcc внутрь
# --whole-archive: libgcc Fedora тогда тянет __getauxval/abort из glibc.
git -C "$S/uboot-imx" apply --check "$B/uboot-lto-libgcc.patch" 2>/dev/null &&
	git -C "$S/uboot-imx" apply "$B/uboot-lto-libgcc.patch"

make -C "$S/imx-atf" -j$J PLAT=imx8mp bl31

make -C "$S/uboot-imx" imx8mp_evk_defconfig
# подпись EFI-капсул требует efitools (cert-to-efi-sig-list) и здесь не нужна
"$S/uboot-imx/scripts/config" --file "$S/uboot-imx/.config" -d EFI_CAPSULE_AUTHENTICATE
make -C "$S/uboot-imx" olddefconfig
make -C "$S/uboot-imx" -j$J

M="$S/imx-mkimage/iMX8M"
cp "$S/uboot-imx/spl/u-boot-spl.bin" "$S/uboot-imx/u-boot-nodtb.bin" \
   "$S/uboot-imx/dts/upstream/src/arm64/freescale/imx8mp-evk.dtb" \
   "$S/imx-atf/build/imx8mp/release/bl31.bin" "$FW"/lpddr4_pmu_train_*_202006.bin "$M/"
cp "$S/uboot-imx/tools/mkimage" "$M/mkimage_uboot"
rm -f "$M/tee.bin"
make -C "$S/imx-mkimage" SOC=iMX8MP flash_evk
cp "$M/flash.bin" "$B/flash.bin"
echo "готово: $B/flash.bin"

# --- вариант с OP-TEE и TA tee_cipher: flash_tee.bin ---
# шифр TA: tee/ta/ciphers/cipher_$CFG_TA_CIPHER.c
CFG_TA_CIPHER="${CFG_TA_CIPHER:-aes_gcm}"
TA_UUID=7d5e0505-606d-4412-ac95-21a9b8e93689
# Симметричные шифры считаются только программно: CAAM ускоряет лишь AES/DES,
# ARMv8 Crypto Extensions - AES, GHASH (GCM) и SHA; алгоритм TA должен быть
# сменным. Аппаратный TRNG CAAM (RNG), хэши и асимметрия CAAM остаются.
OPTEE_NO_AES_HW=(CFG_NXP_CAAM_CIPHER_DRV=n CFG_NXP_CAAM_AE_CCM_DRV=n
		 CFG_NXP_CAAM_AE_GCM_DRV=n CFG_NXP_CAAM_CMAC_DRV=n
		 CFG_CRYPTO_WITH_CE=n)
OPTEE_FLAGS=(CROSS_COMPILE64=aarch64-linux-gnu- CROSS_COMPILE32=arm-none-eabi-
	     PLATFORM=imx-mx8mpevk CFG_ARM64_core=y "${OPTEE_NO_AES_HW[@]}"
	     CFG_TEE_CORE_LOG_LEVEL=2 CFG_TEE_TA_LOG_LEVEL=3 O=out)

[ -d "$S/imx-optee-os" ] ||
	git clone --depth 1 --branch $TAG https://github.com/nxp-imx/imx-optee-os "$S/imx-optee-os"

# 1) OP-TEE и TA dev kit, 2) TA, 3) OP-TEE с TA внутри (early TA: supplicant не нужен)
make -C "$S/imx-optee-os" -j$J "${OPTEE_FLAGS[@]}" ta_dev_kit
make -C "$B/../tee/ta" TA_DEV_KIT_DIR="$S/imx-optee-os/out/export-ta_arm64" \
	O="$B/../tee/out/ta" CFG_TA_CIPHER="$CFG_TA_CIPHER" clean all
make -C "$S/imx-optee-os" -j$J "${OPTEE_FLAGS[@]}" CFG_EARLY_TA=y \
	EARLY_TA_PATHS="$B/../tee/out/ta/$TA_UUID.stripped.elf"

make -C "$S/imx-atf" -j$J PLAT=imx8mp SPD=opteed BUILD_BASE=build-opteed bl31
cp "$S/imx-atf/build-opteed/imx8mp/release/bl31.bin" "$M/bl31.bin"
cp "$S/imx-optee-os/out/core/tee-raw.bin" "$M/tee.bin"
make -C "$S/imx-mkimage" SOC=iMX8MP flash_evk
cp "$M/flash.bin" "$B/flash_tee.bin"
rm -f "$M/tee.bin"
echo "готово: $B/flash_tee.bin (OP-TEE, TA tee_cipher: $CFG_TA_CIPHER)"
