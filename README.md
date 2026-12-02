# Zephyr на NXP i.MX 8M Plus EVK

Zephyr v4.5.0, Zephyr SDK 1.0.1 (`~/zephyr-sdk-1.0.1`, тулчейны `arm-zephyr-eabi`
и `aarch64-zephyr-elf`), J-Link V8.68.

## Структура

| Путь | Что это |
|------|---------|
| `zephyr/`, `modules/` | west workspace (hal_nxp, cmsis, cmsis_6, open-amp, libmetal) |
| `.venv/` | Python-окружение с west и зависимостями Zephyr |
| `apps/blinky/` | blinky с overlay для M7, M7-DDR и A53 |
| `apps/secure_udp/` | шифрованный UDP через OP-TEE (см. `tee/README.md`) |
| `apps/eth_bridge/` | L2-мост ENET1 ⇄ ENET_QOS, шифрование опционально (см. его README) |
| `zmod/` | модуль Zephyr: драйвер ENET_QOS для i.MX8MP, инициализация ENET1 |
| `tee/` | TA `tee_cipher` со сменными шифрами и клиент для Zephyr |
| `docs/tee-security.md` | как Zephyr работает с TEE и чем SoC защищает ключи и код шифра |
| `imx.sh` | сборка / загрузка через J-Link / отладка / консоль |
| `build/` | результаты сборки |

## Цели

| target | Плата Zephyr | Где выполняется код | Консоль |
|--------|--------------|---------------------|---------|
| `m7` | `imx8mp_evk/mimx8ml8/m7` | ITCM/DTCM M7 (128 + 128 КБ) | UART4, обычно `/dev/ttyUSB3` |
| `m7_ddr` | `imx8mp_evk/mimx8ml8/m7/ddr` | DDR `0x80000000`, 2 МБ | UART4, обычно `/dev/ttyUSB3` |
| `a53` | `imx8mp_evk/mimx8ml8/a53` | DDR, одно ядро A53 | UART4, обычно `/dev/ttyUSB3` |

В обеих сборках Zephyr консоль на UART4: это тот же порт, где Linux/U-Boot
печатают в консоль M-ядра, а не основная консоль U-Boot (UART2).

## Подключение

1. J-Link к JTAG-разъёму EVK.
2. USB debug-порт (micro-USB) к ПК: появятся `/dev/ttyUSB0..3`. Если порт
   другой, задайте его явно: `TTY=/dev/ttyUSBx ./imx.sh console m7`.
3. Загрузка с eMMC/SD со штатным U-Boot. Остановите его в консоли (любая
   клавиша): U-Boot инициализирует DDR и тактирование, без этого JTAG-загрузка
   в DDR и запуск A53 не сработают.

## Запуск

```bash
./imx.sh console m7        # в отдельном терминале
./imx.sh flash m7          # собрать apps/blinky и загрузить в ITCM M7
```

hello_world:

```bash
./imx.sh flash a53 zephyr/samples/hello_world
```

Отладка в gdb: `./imx.sh debug m7`.

Если сначала запускался A53-образ, плату нужно перезагрузить и снова
остановить U-Boot: Zephyr на A53 заменяет U-Boot.

## Blinky и светодиод

Пользовательского светодиода на EVK нет, поэтому `apps/blinky` дёргает вывод
**GPIO1_IO09**. Светодиод подключается к нему через резистор около 330 Ом.
Вывод задан в `apps/blinky/boards/imx8mp_evk_led.dtsi` (`LED_GPIO1_PIN`,
допустимы 0..15). Номер контакта на разъёме сверьте со схемой EVK.
Без светодиода работу видно по консоли: там выводится `LED state: ON/OFF`.

## Загрузка через USB-C (без J-Link)

Образ передаётся в память по USB через `uuu` (Serial Download Protocol) и
сразу запускается. На eMMC/SD ничего не записывается.

1. Один раз установить правила udev, чтобы `uuu` работал без sudo:

   ```bash
   uuu -udev | sudo tee /etc/udev/rules.d/70-uuu.rules && sudo udevadm control --reload
   ```

2. Переключатели режима загрузки SW4 перевести в **Serial Download**
   (`0001`, сверьте с таблицей на плате). USB-C порт загрузки подключить
   к ПК. Это не разъём питания.
3. Включить плату и выполнить `./imx.sh usb m7`. Вместо `m7` можно указать
   `m7_ddr` или `a53`, третьим аргументом — другое приложение.

`uuu` загружает `boot/flash.bin` (U-Boot, который сам переходит в fastboot),
передаёт `zephyr.bin` и запускает его: `bootaux` для M7, `go 0xc0000000`
для A53. Перед каждой следующей загрузкой плату нужно перезагрузить.

`boot/flash.bin` собран из исходников NXP `lf-6.18.37-2.1.0` (u-boot-imx,
imx-atf, imx-mkimage, DDR-прошивка firmware-imx 8.33). Пересобрать его можно
командой `boot/build.sh`. В U-Boot внесены два изменения: патч
`boot/uboot-lto-libgcc.patch` (иначе libgcc Fedora не линкуется при LTO) и
отключённая опция `EFI_CAPSULE_AUTHENTICATE`.

## Без J-Link и USB (с SD-карты)

Положить `build/<app>_m7/zephyr/zephyr.bin` на FAT-раздел SD и в U-Boot выполнить:

```
fatload mmc 1:1 0x48000000 zephyr.bin
cp.b 0x48000000 0x7e0000 0x20000
bootaux 0x7e0000
```
