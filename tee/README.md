# Шифрование трафика в TEE (OP-TEE + Zephyr на A53)

Принцип работы и защита ключей на уровне SoC: [docs/tee-security.md](../docs/tee-security.md).

```
 normal world (NS-EL1)                     secure world (S-EL1)
 ┌────────────────────────────┐   SMC     ┌──────────────────────────────┐
 │ Zephyr: apps/secure_udp    │ ───────▶ │ OP-TEE (imx-optee-os)          │
 │  UDP :4242 ⇄ tee_cipher.c   │   shm     │  TA tee_cipher (early TA)    │
 │  (не видит ключ)           │ ◀─────── │   cipher_impl = AES-256-GCM │
 └────────────────────────────┘           └──────────────────────────────┘
        ▲ Ethernet (ENET1)                    TF-A BL31 (SPD=opteed), EL3
        ▼
 ПК: tools/tc_peer.py
```

Ключ загружается в TA один раз и дальше существует только в secure world.
Zephyr передаёт в TA открытый текст и получает готовую запись; nonce
вырабатывает TA (случайная salt + счётчик), поэтому normal world не может
повторно использовать nonce.

## Формат записи

```
| hdr (8) | nonce (nonce_len) | шифртекст | tag (tag_len) |
hdr = 'T' 'C' version alg nonce_len tag_len 0 0      AAD = hdr || AAD клиента
```

Заголовок входит в AAD, поэтому подменить алгоритм или параметры в пути
нельзя. TA отклоняет запись, если поле `alg` не совпадает с её шифром.

## Смена алгоритма

Алгоритм выбирается при сборке TA, остальной код не меняется:

```bash
CFG_TA_CIPHER=aes_ccm boot/build.sh
```

Сейчас доступны `aes_gcm` (по умолчанию) и `aes_ccm`.

Чтобы добавить новый шифр (например, ГОСТ «Кузнечик», SM4, ChaCha20-Poly1305):

1. завести `TC_ALG_*` в [include/tee_cipher_ta.h](include/tee_cipher_ta.h);
2. написать `ta/ciphers/cipher_<name>.c` с объектом `cipher_impl` по
   интерфейсу [ta/cipher.h](ta/cipher.h): `init`, `seal`, `open`, `fini`
   и длины ключа, nonce и тега. Шифр может использовать GP API
   (`cipher_gp_aead.c`) или собственную программную реализацию;
3. добавить строку в `ALGS` в [tools/tc_peer.py](../tools/tc_peer.py) и,
   для красивого вывода, в `alg_name()` в `apps/secure_udp/src/main.c`;
4. `CFG_TA_CIPHER=<name> boot/build.sh`.

Клиент в Zephyr сам узнаёт размеры ключа, nonce и тега через
`TC_CMD_GET_INFO`, поэтому пересобирать его не нужно.

## Запуск

1. Ethernet-порт ENET1 подключить к ПК. На EVK два RJ45 (ENET1 и EQOS), нужный
   определите по маркировке или схеме платы и задать
   ПК адрес `192.168.7.1/24`. Адрес платы `192.168.7.2`, он задан в
   `apps/secure_udp/prj.conf`.
2. Плата в Serial Download, затем:

   ```bash
   ./imx.sh usb a53 apps/secure_udp
   ```

   `imx.sh` сам возьмёт `boot/flash_tee.bin`, потому что приложение
   собрано с `CONFIG_OPTEE`.
3. В консоли Zephyr (UART4, `/dev/ttyUSB3`) должно появиться
   `TA tee_cipher: AES-256-GCM ...` и `self-test: OK`. Логи OP-TEE
   выводятся в UART2 (`/dev/ttyUSB2`).
4. С ПК:

   ```bash
   .venv/bin/python tools/tc_peer.py send "hello"
   ```

   Ответ — зашифрованная запись `ACK: hello`.

## Ограничения текущей версии (тестовый стенд)

- **Ключ тестовый** и передаётся из normal world (`TC_CMD_SET_KEY`). Для
  продукта ключ нужно вырабатывать в TA (ECDH) или хранить зашифрованным
  ключом устройства (CAAM/HUK, `PTA_SYSTEM_DERIVE_TA_UNIQUE_KEY`), а
  `TC_CMD_SET_KEY` убрать.
- Обе стороны используют один ключ. Нужны отдельные ключи на каждое
  направление или хотя бы разные salt; сейчас salt случайная, 4 байта.
- Нет защиты от повтора (replay): получатель должен отслеживать счётчик
  из nonce.
- Аппаратное ускорение симметричных шифров **отключено намеренно**
  (`OPTEE_NO_AES_HW` в `boot/build.sh`). Оба ускорителя i.MX8MP заточены
  под конкретные алгоритмы: CAAM умеет только AES и DES/3DES, ARMv8 Crypto
  Extensions — AES, GHASH (для GCM) и SHA. Произвольный шифр на них не
  поставить, поэтому все шифры TA считаются программно (libtomcrypt в
  OP-TEE или своя реализация), с одинаковыми свойствами для любого
  алгоритма. Аппаратный TRNG CAAM оставлен: он не зависит от алгоритма и
  нужен для ключей и nonce.
- Генератор случайных чисел в Zephyr тестовый (`TEST_RANDOM_GENERATOR`).
  Он нужен только сетевому стеку; ключи и nonce вырабатывает TEE.
