# TEE на i.MX 8M Plus: взаимодействие с normal world и защита ключей

Документ описывает, как приложение в Zephyr обращается к TA `tee_cipher` в
OP-TEE и какие механизмы SoC защищают ключ и код шифра. Каждое утверждение о
нашей конфигурации проверено по исходникам, из которых она собрана
(`boot/src/*`, `zephyr/`, `tee/`). Утверждения, взятые только из документации
NXP, помечены отдельно.

> **Главное о текущем стенде.** Цепочка Zephyr → OP-TEE → TA работает так,
> как описано ниже, но плата не закрыта (secure boot выключен), JTAG открыт,
> а ключ тестовый и загружается из normal world. Аппаратная изоляция
> (TrustZone, TZASC, CSU) уже включена и защищает память OP-TEE от normal
> world и DMA. **Ключ на стенде не защищён**: он есть в исходниках Zephyr,
> а на незакрытом чипе нет аппаратного корня доверия. Что нужно для
> продукта — в разделе [7](#7-что-нужно-для-продукта).

## Общая схема

### Что где работает

Фиолетовое — secure world, бирюзовое — normal world, серое — аппаратные
блоки. Стрелки показывают путь вызова и происхождение ключа устройства.

```mermaid
flowchart TB
  subgraph SOC["i.MX 8M Plus"]
    subgraph A53["Cortex-A53"]
      subgraph SW["secure world"]
        TA["TA tee_cipher<br/>S-EL0: ключ и шифр"]
        OPTEE["OP-TEE<br/>S-EL1: ядро TEE"]
      end
      subgraph NW["normal world"]
        APP["Zephyr: приложение<br/>NS-EL1: мост, UDP"]
        DRV["Zephyr: драйверы<br/>OP-TEE, ENET1, EQOS"]
      end
      TFA["TF-A BL31<br/>EL3: переключает миры по SMC"]
    end
    subgraph HW["аппаратные блоки"]
      M7["Cortex-M7<br/>в этой схеме свободен"]
      FUSE["eFuse (OCOTP)<br/>OTPMK, SRK, JTAG"]
      CAAM["CAAM<br/>TRNG, ключ из OTPMK"]
      TZ["TZASC + CSU<br/>фильтр доступа к DDR"]
    end
    ENET1["ENET1<br/>открытая сторона"]
    EQOS["ENET_QOS<br/>шифрованная сторона"]
    DDR["DDR<br/>карта ниже"]
  end

  APP --> DRV
  DRV -->|SMC| TFA
  TFA --> OPTEE
  OPTEE --> TA
  DRV --- ENET1
  DRV --- EQOS
  FUSE -->|OTPMK| CAAM
  CAAM -->|MKVB = HUK| OPTEE
  TZ --> DDR

  classDef sec fill:#EEEDFE,stroke:#534AB7,color:#3C3489
  classDef ns fill:#E1F5EE,stroke:#0F6E56,color:#085041
  classDef hw fill:#F1EFE8,stroke:#5F5E5A,color:#444441
  class TA,OPTEE,TFA sec
  class APP,DRV,ENET1,EQOS ns
  class M7,FUSE,CAAM,TZ,DDR hw
```

- Ядро A53 делит одно железо между двумя мирами. Ключ и шифр живут только в
  TA (S-EL0). Zephyr, сеть и оба порта моста — в normal world, к TA они
  обращаются через TF-A (SMC).
- CAAM и eFuse — корень доверия: TRNG и ключ устройства из OTPMK, который
  программа прочитать не может.
- TZASC и CSU не пускают normal world и DMA-устройства в память OP-TEE.
- Cortex-M7 в текущей схеме не используется: мост и TEE работают на A53.

### Загрузка: с flash в DDR

Целевая схема при encrypted boot на закрытом чипе. **Сейчас на стенде FIT не
зашифрован и чип не закрыт** (раздел [5](#5-защита-кода-шифра-алгоритма)).

```mermaid
flowchart LR
  subgraph EMMC["eMMC"]
    SPL["SPL<br/>подписан, не секретен"]
    BLOB["DEK-blob<br/>ключ образа под OTPMK"]
    FIT["FIT, зашифрован<br/>TF-A, OP-TEE, TA"]
  end
  subgraph BOOT["загрузка"]
    ROM["Boot ROM + HAB<br/>проверяет подпись SPL"]
    SPLR["SPL в OCRAM<br/>CAAM: blob в DEK"]
    DEC["Расшифровка FIT<br/>DEK, проверка подписи"]
  end
  subgraph MEM["DDR"]
    TEE["0x56000000–0x57dfffff<br/>OP-TEE + TA, под TZASC"]
    SHM["0x57e00000<br/>общая память, 2 МБ"]
    ZEP["0xc0000000<br/>Zephyr, 16 МБ"]
  end

  SPL --> ROM --> SPLR --> DEC
  BLOB --> SPLR
  FIT --> DEC
  DEC --> TEE

  classDef sec fill:#EEEDFE,stroke:#534AB7,color:#3C3489
  classDef ns fill:#E1F5EE,stroke:#0F6E56,color:#085041
  classDef hw fill:#F1EFE8,stroke:#5F5E5A,color:#444441
  class FIT,TEE sec
  class ZEP ns
  class SPL,BLOB,ROM,SPLR,DEC,SHM hw
```

На flash лежат только шифртекст FIT и DEK-blob, привязанный к чипу. Открытым
код TA становится только в DDR, внутри области под TZASC. Адреса OP-TEE и
общей памяти взяты из `boot/src/imx-optee-os/out/conf.mk`, 16 МБ для Zephyr —
из overlay моста.

## 1. Термины

В ARM TrustZone процессор и шина работают в одном из двух миров: **secure**
или **normal (non-secure, NS)**. Признак мира — бит NS, который идёт с каждой
транзакцией по шине. В Linux принято говорить «user space» и «kernel»; здесь
вместо них уровни исключений (EL):

| Уровень | Мир | Что работает | Исходники |
|---|---|---|---|
| EL3 | secure | TF-A BL31, монитор: переключает миры по SMC | `boot/src/imx-atf` |
| S-EL1 | secure | ядро OP-TEE (TEE OS), драйвер CAAM | `boot/src/imx-optee-os` |
| S-EL0 | secure | TA `tee_cipher`: ключ и шифр | `tee/ta` |
| NS-EL1 | normal | Zephyr: приложение, драйвер OP-TEE, сеть | `apps/*`, `tee/client` |

Zephyr собран без `CONFIG_USERSPACE`, поэтому приложение и драйвер OP-TEE
работают в одном режиме, NS-EL1. Аналог Linux-пары «user space + драйвер
`/dev/tee`» здесь — `tee/client/tee_cipher.c` поверх `drivers/tee/optee` в
Zephyr. Аналога `tee-supplicant` в Zephyr нет, поэтому TA встроена в образ
OP-TEE (early TA) и ниоткуда не загружается во время работы.

## 2. Путь вызова normal world → TA

```mermaid
sequenceDiagram
    participant App as Zephyr app<br/>(NS-EL1)
    participant Drv as drivers/tee/optee<br/>(NS-EL1)
    participant Mon as TF-A BL31<br/>opteed (EL3)
    participant Core as OP-TEE core<br/>(S-EL1)
    participant TA as TA tee_cipher<br/>(S-EL0)

    App->>Drv: tee_shm_alloc(TEE_SHM_REGISTER)
    Drv->>Mon: SMC OPTEE_SMC_CALL_WITH_ARG (REGISTER_SHM, список страниц)
    Mon->>Core: переключение в secure world
    Core-->>App: shm зарегистрирована (только NS DDR)
    App->>Drv: tee_open_session(UUID tee_cipher)
    Drv->>Mon: SMC (OPEN_SESSION)
    Mon->>Core: переключение в secure world
    Core->>TA: TA_OpenSessionEntryPoint
    App->>Drv: tee_invoke_func(TC_CMD_ENCRYPT, memref в shm)
    Drv->>Mon: SMC (INVOKE_COMMAND)
    Mon->>Core: переключение в secure world
    Core->>TA: TA_InvokeCommandEntryPoint
    TA->>TA: nonce, AEAD с ключом сессии
    TA-->>Core: запись в выходной memref
    Core-->>Mon: SMC return
    Mon-->>Drv: возврат в normal world
    Drv-->>App: ret, длина записи
```

По шагам:

1. **Общая память.** `tc_open()` выделяет в куче Zephyr буфер и регистрирует
   его в OP-TEE (`tee_shm_alloc(..., TEE_SHM_REGISTER, ...)`): драйвер
   передаёт физические адреса страниц командой `OPTEE_MSG_CMD_REGISTER_SHM`
   (OP-TEE собран с `CFG_CORE_DYN_SHM=y`). OP-TEE принимает только страницы
   из non-secure DDR (`core_pbuf_is(CORE_MEM_NON_SEC, …)` в
   `core/mm/mobj_dyn_shm.c`), так что normal world не может подсунуть
   адрес secure-памяти. Через этот буфер ходят все данные, указатели Zephyr в
   secure world не передаются.
2. **Переход в secure world.** Вызов — инструкция `SMC` по конвенции ARM SMCCC
   (`arm_smccc_smc` в `drivers/tee/optee/optee.c`). Её перехватывает TF-A на
   EL3 (`SPD=opteed`), сохраняет контекст normal world и передаёт управление
   OP-TEE.
3. **Сессия.** `tee_open_session` с UUID `7d5e0505-…`: OP-TEE находит early TA,
   распаковывает её в secure-память и запускает в отдельном адресном
   пространстве S-EL0. Адрес загрузки рандомизирован (`CFG_TA_ASLR=y`).
4. **Команда.** `tee_invoke_func` передаёт до четырёх параметров: значения
   или memref вида «смещение + размер в зарегистрированной shm». OP-TEE
   отображает эти страницы в адресное пространство TA, проверяет типы
   параметров, а TA проверяет их ещё раз (`TEE_PARAM_TYPES` в
   `tee_cipher_ta.c`).
5. **Возврат.** TA пишет запись в выходной memref и возвращает код. Ошибки
   доходят до приложения как `ret`/`ret_origin`, неверный тег — как
   `TEE_ERROR_MAC_INVALID` → `-EBADMSG`.
6. **RPC.** Если OP-TEE нужен сервис normal world (выделить память,
   обработать прерывание normal world), он возвращает управление с RPC, и
   драйвер Zephyr повторяет SMC после обработки. Файлового RPC (supplicant)
   у нас нет.

Интерфейс TA (`tee/include/tee_cipher_ta.h`) от алгоритма не зависит:
`GET_INFO`, `SET_KEY`, `ENCRYPT`, `DECRYPT`. Normal world никогда не получает
ключ или внутреннее состояние шифра, только записи
`hdr | nonce | шифртекст | tag`.

### Что TEE защищает, а что нет

TEE защищает **ключ** и **код шифра**, но не **трафик** от взломанного normal
world. Взломанный Zephyr по-прежнему может просить TA шифровать и
расшифровывать (TA работает для него как оракул) и видит открытый трафик на
открытой стороне моста. Извлечь ключ, получить его на другом устройстве или
подменить nonce он не может. Это ограничение любой TEE-схемы, а не нашей
реализации.

## 3. Аппаратная изоляция в SoC

Работу secure world обеспечивают четыре блока, каждый со своей задачей.

### 3.1 TrustZone в ядре A53

Secure-состояние процессора задаёт EL3. Регистры, таблицы трансляции и
векторы S-EL1 недоступны из NS-EL1. Строки кэша помечаются битом NS, поэтому
normal world не прочитает данные secure world и через кэш.

### 3.2 TZASC (TZC-380): защита DDR

Контроллер TZASC стоит перед DDR и пропускает или отклоняет каждую транзакцию
по биту NS и адресу:

| Кто | Что делает | Где в коде |
|---|---|---|
| U-Boot SPL | включает TZASC и фиксирует включение до сброса (`GPR_TZASC_EN`, `GPR_TZASC_EN_LOCK` в IOMUXC GPR10) | `uboot-imx/arch/arm/mach-imx/imx8m/soc.c: enable_tzc380()`, вызов в `board/nxp/imx8mp_evk/spl.c` |
| TF-A BL31 | регион 0 на 4 ГБ, S и NS | `imx-atf/plat/imx/imx8m/imx8mp/gpc.c: imx8mm_tz380_init()` |
| OP-TEE (`CFG_TZC380=y`) | регион 0 — **только secure**, затем non-secure DDR открывается NS-RW. Если TZASC не включён, OP-TEE останавливается (`panic`) | `imx-optee-os/core/arch/arm/plat-imx/tzc380.c: imx_configure_tzasc()` |

В итоге `0x56000000`–`0x57dfffff` (`CFG_TZDRAM_*`, код, данные и куча OP-TEE,
память TA и ключ) доступна только secure-транзакциям. Отдельно идёт
`0x57e00000`–`0x57ffffff` (`CFG_SHMEM_*`): статическая общая память, она
доступна обоим мирам. Zephyr работает с `0xc0000000` и этой области не
касается.

### 3.3 CSU: какие мастера шины считаются non-secure

DMA-контроллеры сетевых карт, USB и SD могут сами писать и читать память. TF-A
настраивает CSU так, что их транзакции идут с NS=1, и фиксирует это до сброса
(`CSU_SA(..., NON_SEC_ACCESS, LOCKED)` в `imx8mp_bl31_setup.c`): M7, SDMA1,
ENET1, USB1/2, uSDHC1–3, PCIe и другие. Значит, TZASC отклонит их доступ к
памяти OP-TEE даже при взломанном драйвере в Zephyr. Сам CSU и TZASC тоже
заблокированы (`CSU_CSL_TZASC`, `CSU_CSL_CSU` — `LOCKED`).

> **Открытый вопрос.** ENET_QOS в списке `CSU_SA` TF-A отсутствует. Нужно по
> Reference Manual проверить, каким он выходит на шину после сброса, и при
> необходимости добавить его в таблицу. Это важно для моста, где EQOS
> получает трафик извне.

### 3.4 RDC: домены ядер

Resource Domain Controller разделяет периферию и память между доменами:
A53 — домен 0, M7 — домен 1 (`RDC_MDAn(RDC_MDA_M7, DID1)`). Он нужен при
работе Zephyr на M7 рядом с OP-TEE на A53. В текущей сборке TF-A ограничивает
доменами только UART2, WDOG1 и сам RDC; память по доменам не делится.

### 3.5 CAAM: криптоблок и аппаратный ключ

Симметричное шифрование в CAAM у нас выключено намеренно (см.
`tee/README.md`): CAAM умеет только AES/DES, а шифр TA должен быть сменным.
В TEE CAAM остаётся для двух задач:

- **TRNG** (`CFG_NXP_CAAM_RNG_DRV=y`, `CFG_WITH_SOFTWARE_PRNG=n`) — источник
  `TEE_GenerateRandom`, из него берутся salt nonce и, в продукте, ключи;
- **мастер-ключ** — корень, из которого OP-TEE выводит ключ устройства (HUK),
  см. раздел 4.

## 4. Ключи: аппаратный корень доверия

```
 OCOTP (eFuse)                        CAAM                         OP-TEE
 ┌──────────────┐  читает только   ┌────────────────┐  MKVB   ┌──────────────────────┐
 │ OTPMK 256 бит│ ───────────────▶ │ мастер-ключ    │ ──────▶ │ HUK (tee_otp_get_    │
 │ (зашит NXP)  │  CAAM, не ядро   │ blob-шифрования│ 32 байта│ hw_unique_key)       │
 └──────────────┘                  └────────────────┘         └──────────┬───────────┘
                                                                         │ huk_subkey_derive
                                                                         ▼
                                                     ключ, уникальный для пары
                                                     (этот чип, UUID этой TA):
                                                     PTA_SYSTEM_DERIVE_TA_UNIQUE_KEY
```

- **OTPMK** — уникальный 256-битный ключ в eFuse, его прожигает NXP. Ядро
  процессора его не читает, он доступен только CAAM (по документации NXP).
- **MKVB.** При старте OP-TEE просит CAAM выдать Master Key Verification
  Blob — 32 байта, детерминированно выведенные из мастер-ключа. Они и
  становятся HUK (`core/drivers/crypto/caam/blob/caam_blob.c`). HUK хранится
  только в памяти OP-TEE.
- **Ключ для TA.** TA получает собственный ключ через системный PTA
  (`PTA_SYSTEM_DERIVE_TA_UNIQUE_KEY`): HUK → `huk_subkey_derive` с UUID TA.
  Такой ключ одинаков при каждой загрузке, уникален для пары «чип + TA» и не
  выходит за пределы secure world.
- **Состояние безопасности CAAM (по документации NXP, на плате не
  проверено).** Настоящий OTPMK используется только в secure- и
  trusted-состоянии, то есть на закрытом чипе с прошедшим HAB. На открытом
  чипе CAAM подставляет общий тестовый ключ. **Поэтому на нашем стенде HUK
  не секретен и одинаков на всех незакрытых чипах.**

### 4.1 Как ключ трафика хранится сейчас

Сейчас ключ `test_key` вкомпилирован в Zephyr (`apps/secure_udp`,
`apps/eth_bridge`) и передаётся в TA командой `TC_CMD_SET_KEY` через общую
память. Это схема только для отладки: ключ лежит в образе normal world и
проходит через NS DDR.

### 4.2 Схема для продукта

1. **Обёртка ключа ключом устройства.** При производстве ключ трафика
   передаётся в TA один раз. TA шифрует его ключом от
   `PTA_SYSTEM_DERIVE_TA_UNIQUE_KEY` (AEAD) и отдаёт normal world только
   обёртку. Zephyr хранит её во flash и при каждой загрузке возвращает в TA.
   Развернуть обёртку может только эта TA на этом чипе.
   `TC_CMD_SET_KEY` в продуктовой сборке удаляется.
2. **Ключ без открытой передачи.** Вместо предустановленного общего ключа
   устройства договариваются о сессионном ключе (ECDH внутри TA, проверка
   подлинности долговременными ключами из п.1). Сессионные ключи и nonce
   рождаются в TA из TRNG CAAM и наружу не выходят.
3. **По ключу на направление** и защита от повтора по счётчику в nonce.

Оба варианта работают одинаково для любого шифра: обёртка и вывод ключей
сделаны в TA, а не в `cipher_impl`.

## 5. Защита кода шифра (алгоритма)

| Угроза | Механизм | Статус |
|---|---|---|
| Прочитать код TA во время работы из normal world или DMA | TZASC + CSU: TA в secure DDR | **работает** |
| Подменить TA или OP-TEE своим кодом | HAB: ROM проверяет подпись SPL, а через FIT — TF-A, OP-TEE и U-Boot. Early TA входит в `tee.bin`, поэтому её целостность обеспечивается подписью образа | **нет**: образы не подписаны, чип не закрыт |
| Прочитать код TA с flash или из `flash_tee.bin` | Encrypted boot HAB: образ шифруется DEK, DEK хранится в CAAM-blob (адрес под blob уже предусмотрен в mkimage: `DEK_BLOB_LOAD_ADDR`) | **нет**: TA в образе открытым текстом (сжата zlib) |
| Подменить TA при загрузке через REE FS | у нас TA не грузится из файлов. Для обычных TA OP-TEE проверяет подпись (`ree_fs_ta.c: shdr_verify_signature`) | не применимо |

Для стандартных шифров (AES и др.) секретность кода не нужна: стойкость
держится на ключе. Шифрование образа имеет смысл, только если алгоритм
собственный и его нужно скрыть.

### 5.1 Демонстрация: TA извлекается из образа без платы

Early TA хранится в `tee.bin` сжатой zlib, без шифрования. Достаточно найти
в `boot/flash_tee.bin` zlib-поток, который распаковывается в ELF:

```python
import sys, zlib
data = open("boot/flash_tee.bin", "rb").read()
for i in range(len(data) - 2):
    if data[i] == 0x78 and data[i + 1] in (0x01, 0x5e, 0x9c, 0xda):
        try:
            out = zlib.decompressobj().decompress(data[i:i + 400000])
        except zlib.error:
            continue
        if out[:4] == b"\x7fELF" and b"tee_cipher" in out:
            open("ta.elf", "wb").write(out)
            break
```

Результат на нашем образе — `ELF 64-bit ARM aarch64`, 117 560 байт (ровно
`uncompressed_size` early TA из сборки OP-TEE), со строками `AES-256-GCM` и
`tee_cipher: session opened`. Символы удалены, но машинный код
дизассемблируется. Тот же образ лежит на eMMC и передаётся по USB, поэтому
пока нет encrypted boot, алгоритм доступен любому, у кого есть файл
прошивки или плата.

### 5.2 Как защитить алгоритм аппаратно

На i.MX 8M Plus нет блока, который исполнял бы *произвольный* алгоритм в
защищённом железе: CAAM умеет только фиксированный набор (AES, DES, хэши,
RSA/ECC). Поэтому собственный шифр всегда остаётся программой на A53, и
аппаратно защищается не он сам, а каждый этап, где его можно прочитать:
хранение, загрузка, исполнение, отладка. Защита работает только в
комплексе: дыра на любом этапе раскрывает алгоритм.

| Этап | Чем защищается | Что для этого нужно на i.MX8MP |
|---|---|---|
| **Хранение** (eMMC, файл прошивки, обновление) | **Encrypted boot HAB.** FIT-образ с TF-A, OP-TEE и TA шифруется ключом DEK. DEK хранится рядом с образом только в виде CAAM-blob, завёрнутого ключом из OTPMK *конкретного* чипа | NXP CST шифрует образ; blob делается на самом устройстве: U-Boot `dek_blob` → OP-TEE PTA DEK (`CFG_NXP_CAAM_DEK_DRV=y`, уже включён). Место под blob в mkimage предусмотрено (`DEK_BLOB_LOAD_ADDR`). SPL алгоритма не содержит, шифровать нужно FIT |
| **Загрузка** | **HAB (подпись) + закрытый чип.** ROM и SPL запускают только подписанный код и расшифровывают его на месте | Прожечь хэш SRK и `SEC_CONFIG`. Без закрытия CAAM использует тестовый ключ вместо OTPMK, и blob с DEK расшифрует кто угодно — encrypted boot на открытом чипе бесполезен |
| **Исполнение** | **TZASC + CSU**: расшифрованный код TA лежит в secure DDR, normal world и DMA его не читают | Уже работает (раздел 3). Остаётся открытым ENET_QOS в CSU |
| **Отладка** | **JTAG** в secure-режиме (challenge-response) или отключён | Фьюзы режима JTAG (точные имена и адреса — по Fusemap и Security Reference Manual i.MX8MP) |
| **Сервисная загрузка** | Запрет Serial Download, если он не нужен в поле | Фьюз загрузки по Fusemap. На закрытом чипе по USB пойдёт только подписанный код, но и он может быть «читалкой», если подписан нашим ключом, — ключи подписи хранить в HSM |

**Что остаётся на flash.** При encrypted boot на закрытом чипе на eMMC лежат
только шифртекст FIT и DEK-blob. Blob разворачивается только CAAM того чипа,
на котором он сделан, поэтому дамп flash не даёт ничего, а копия flash на
другой плате не загрузится. Открытый код появляется лишь после загрузки, в
DDR, и с момента старта OP-TEE закрыт TZASC. До этого работают только
проверенные HAB SPL и TF-A, и чужого кода, который мог бы его прочитать, ещё
нет. Утечка через flash остаётся возможной в трёх случаях:

- **Чип не закрыт.** CAAM разворачивает blob тестовым ключом, шифрование
  снимается (раздел 4).
- **Открытые копии образа вне платы.** Сборочные каталоги, CI, заводские
  образы, пакеты обновлений. Обновления в поле должны идти уже
  зашифрованными тем же DEK. Сам DEK — общий секрет продукта: его хранят в
  HSM и вводят на устройство один раз, при производстве, для создания blob.
- **Утечка DEK или ключа подписи.** Тогда любой образ расшифровывается вне
  платы, а подписанная «читалка» загрузится на закрытом чипе.

**Чего эта цепочка не закрывает.** Расшифрованный код TA живёт в DDR, а
шифрования DDR у i.MX8MP нет. Остаются физические атаки: зонд на шину DDR,
«холодная» перезагрузка, а также атаки на кристалл (сбои питания и тактов,
побочные каналы, вскрытие). i.MX8MP не сертифицирован как защищённый
элемент и от таких атак не рассчитан. Частичная мера — держать секретную
часть алгоритма не в DDR, а во внутренней OCRAM (576 КБ на кристалле,
`0x900000`–`0x98ffff`, часть занята SPL и TF-A). Для i.MX8M OP-TEE этого из
коробки не умеет (TZSRAM для платформы не задана, `CFG_WITH_PAGER=n`), это
отдельная доработка: размещение кода шифра в OCRAM под защитой CSU.

### 5.3 Если нужна защита от лабораторного нарушителя

Тогда алгоритм выносится из SoC в отдельное защищённое железо, а i.MX8MP
остаётся управляющим процессором:

| Вариант | Защита алгоритма | Скорость | Замена алгоритма |
|---|---|---|---|
| **FPGA с шифрованным битстримом** (ключ AES в eFUSE/BBRAM FPGA) в тракте между PHY | алгоритм — логика внутри FPGA, битстрим на flash зашифрован; у ряда семейств есть защита от вскрытия и побочных каналов | линейная скорость 1 Гбит/с и выше | новый шифрованный битстрим |
| **Программируемый защищённый элемент** (JavaCard-апплет, сертификация CC EAL5+/6+) | лучшая стойкость к физическим атакам | килобайты в секунду: только операции с ключами, не трафик | новый апплет |
| **Защищённый МК** с запретом чтения flash и её шифрованием | средняя | десятки Мбит/с | обновление прошивки МК |

Для моста 100–1000 Мбит/с из этих вариантов по скорости подходит только
FPGA. Она же снимает вопрос программной пропускной способности: шифрование
идёт в аппаратном тракте, а Zephyr на A53 только управляет ключами и
конфигурацией.

## 6. Модель угроз для текущего стенда

| Нарушитель может | Защищено? | Почему |
|---|---|---|
| Выполнить код в Zephyr (взлом через сеть) | ключ — **нет** (он в образе Zephyr); память OP-TEE — да | тестовый `SET_KEY`; TZASC |
| Через DMA периферии прочитать память | да, кроме неясного ENET_QOS | CSU NS + TZASC |
| Подключить JTAG | **нет** | JTAG открыт (мы им пользуемся); secure JTAG / отключение — фьюзами |
| Загрузить свой образ по USB (Serial Download) | **нет** | чип не закрыт, ROM грузит неподписанный код |
| Снять дамп DDR на работающей плате (зонды, «холодная» перезагрузка) | **нет** | у i.MX8MP нет шифрования DDR; secure-данные лежат в DDR открытым текстом |
| Перенести ключ на другую плату | **нет** | HUK тестовый на всех открытых чипах |

## 7. Что нужно для продукта

По порядку, каждый шаг опирается на предыдущий:

1. **Secure boot (HAB).** Сгенерировать ключи SRK (NXP CST), подписать SPL и
   FIT (TF-A + OP-TEE + U-Boot) в `boot/build.sh`, прожечь хэш SRK,
   проверить `hab_status` без событий. Только после этого закрыть чип
   (`SEC_CONFIG`). Шаг необратим, сначала проверить на одной плате.
2. **JTAG** перевести в secure-режим или отключить фьюзами. Запретить
   Serial Download, если он не нужен в поле.
3. **Ключи** по схеме 4.2, удалить `TC_CMD_SET_KEY`.
4. **OP-TEE для продукта:** `CFG_TEE_CORE_DEBUG=n`, уровни логов 0–1 (сейчас
   `CFG_TEE_CORE_DEBUG=y`, `CFG_TEE_TA_LOG_LEVEL=3`), `CFG_CAAM_INC_PRIBLOB=y`
   (сейчас выключен), `CFG_TZASC_REGION0_SECURE=y` (проверка, что регион 0
   действительно secure).
5. **CSU для ENET_QOS** — проверить по RM и добавить в `csu_cfg` TF-A.
6. **Encrypted boot** — только если алгоритм собственный и его нужно скрыть
   (раздел [5.2](#52-как-защитить-алгоритм-аппаратно)).
7. **Физические атаки на DDR** аппаратно не закрываются. Если они в модели
   угроз, ключи нужно держать в OCRAM или заново выводить из HUK при каждом
   использовании, а корпус защищать конструктивно.

## Ссылки на код

| Что | Где |
|---|---|
| Интерфейс TA и формат записи | [tee/include/tee_cipher_ta.h](../tee/include/tee_cipher_ta.h) |
| TA: сессии, nonce, проверка параметров | [tee/ta/tee_cipher_ta.c](../tee/ta/tee_cipher_ta.c) |
| Сменный шифр | [tee/ta/cipher.h](../tee/ta/cipher.h), [tee/ta/ciphers/](../tee/ta/ciphers/) |
| Клиент в Zephyr | [tee/client/tee_cipher.c](../tee/client/tee_cipher.c) |
| Драйвер OP-TEE в Zephyr | `zephyr/drivers/tee/optee/optee.c` |
| Сборка OP-TEE, TF-A и загрузчиков | [boot/build.sh](../boot/build.sh) |
| TZASC в OP-TEE | `boot/src/imx-optee-os/core/arch/arm/plat-imx/tzc380.c` |
| HUK из CAAM MKVB | `boot/src/imx-optee-os/core/drivers/crypto/caam/blob/caam_blob.c` |
| CSU/RDC в TF-A | `boot/src/imx-atf/plat/imx/imx8m/imx8mp/imx8mp_bl31_setup.c` |
| Включение TZASC в SPL | `boot/src/uboot-imx/arch/arm/mach-imx/imx8m/soc.c` |
