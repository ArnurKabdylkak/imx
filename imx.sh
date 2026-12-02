#!/usr/bin/env bash
# Zephyr на i.MX 8M Plus EVK: сборка, загрузка через J-Link или USB-C, отладка, консоль.
#
#   ./imx.sh build  <target> [app]   собрать (app по умолчанию apps/blinky)
#   ./imx.sh flash  <target> [app]   загрузить через J-Link и запустить
#   ./imx.sh usb    <target> [app]   загрузить через USB-C (uuu, Serial Download) и запустить
#   ./imx.sh debug  <target> [app]   J-Link GDB-сервер + gdb
#   ./imx.sh console <target>        открыть UART4 (115200)
#
# target: m7 (ITCM) | m7_ddr | a53
# После app можно передать аргументы CMake, например:
#   ./imx.sh usb a53 apps/eth_bridge -DEXTRA_CONF_FILE=crypto.conf
# (сборка уходит в build/<app>_<target>_<conf>, чтобы не смешивать варианты)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
cmd="${1:-}"; target="${2:-}"; app="${3:-apps/blinky}"
cmake_args=("${@:4}")

# U-Boot для загрузки по USB (собран из исходников NXP, см. boot/build.sh);
# boot/flash_tee.bin - то же с OP-TEE, выбирается сам для приложений с CONFIG_OPTEE
FLASH_BIN_SET="${FLASH_BIN:+1}"
FLASH_BIN="${FLASH_BIN:-$ROOT/boot/flash.bin}"
# CONFIG_FASTBOOT_BUF_ADDR в U-Boot: сюда fastboot кладёт принятый файл
FB_BUF=0x42800000

case "$target" in
	m7)
		board=imx8mp_evk/mimx8ml8/m7; tty="${TTY:-/dev/ttyUSB3}"
		usb_run=("FB: ucmd cp.b $FB_BUF 0x7e0000 0x20000" "FB: acmd bootaux 0x7e0000") ;;
	m7_ddr)
		board=imx8mp_evk/mimx8ml8/m7/ddr; tty="${TTY:-/dev/ttyUSB3}"
		usb_run=("FB: ucmd cp.b $FB_BUF 0x80000000 0x200000" "FB: acmd bootaux 0x80000000") ;;
	a53)
		board=imx8mp_evk/mimx8ml8/a53; tty="${TTY:-/dev/ttyUSB3}"
		usb_run=("FB: ucmd cp.b $FB_BUF 0xc0000000 0x400000" "FB: ucmd dcache flush"
			 "FB: ucmd icache flush" "FB: acmd dcache off; go 0xc0000000") ;;
	*)	sed -n 2,13p "$0"; exit 1 ;;
esac

# shellcheck disable=SC1091
. "$ROOT/.venv/bin/activate"
export ZEPHYR_BASE="$ROOT/zephyr"
cd "$ROOT"
builddir="build/$(basename "$app")_$target"
for a in "${cmake_args[@]}"; do
	case "$a" in -DEXTRA_CONF_FILE=*) builddir+="_$(basename "${a#*=}" .conf)" ;; esac
done
wbuild() { west build -b "$board" -d "$builddir" "$app" ${cmake_args[@]:+-- "${cmake_args[@]}"}; }

usb_load() {
	local lst="$builddir/uuu.lst"
	# приложению с клиентом OP-TEE нужен загрузчик с OP-TEE (BL32)
	if [ -z "${FLASH_BIN_SET:-}" ] && grep -q '^CONFIG_OPTEE=y' "$builddir/zephyr/.config"; then
		FLASH_BIN="$ROOT/boot/flash_tee.bin"
	fi
	[ -f "$FLASH_BIN" ] || { echo "нет $FLASH_BIN" >&2; exit 1; }
	# uuu ищет файлы относительно каталога .lst
	local fb; fb="$(realpath --relative-to="$builddir" "$FLASH_BIN")"
	{
		echo "uuu_version 1.2.39"
		echo "SDPS: boot -f $fb"
		echo "FB: ucmd setenv fastboot_buffer $FB_BUF"
		echo "FB: download -f zephyr/zephyr.bin"
		printf '%s\n' "${usb_run[@]}"
		echo "FB: done"
	} > "$lst"
	uuu ${UUU_DRY:+-dry} "$lst"
}

case "$cmd" in
	build)   wbuild ;;
	flash)   wbuild && west flash -d "$builddir" ;;
	usb)     wbuild && usb_load ;;
	debug)   wbuild && west debug -d "$builddir" ;;
	console) exec picocom -b 115200 "$tty" ;;
	*)       sed -n 2,13p "$0"; exit 1 ;;
esac
