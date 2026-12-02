# Прошивка MAKCU на V3 (старая линейка terrafirma) через AIO

**Итог (2026-11-28): заход на V3 закрыт, плата возвращена на 4126 через Toolkit.** Владелец шёл на V3, потому что ему сказали,
что «на V3 работают геймпады». **Это неправда:** ни в одной V3 (3.0-3.8, включая BETA и TESTING) поддержки геймпада нет - разбор
ниже, §4а. Такие слова о V3 на веру больше не принимать: проверять по самим бинарникам и коммитам. Геймпад через плату есть
только в линии V4.

Состояние на **2026-11-27 ~23:55** (история): плата на **V3.2 LEFT + V3.7 RIGHT TESTING**, работала (проверено ниже).
V3 - это другая прошивка, не V4 (4076...4134) и не medius. Факты о V3 не смешивать с фактами о V4 и medius.
Эталоны транспорта V4 (`0x69`, `0x6C`, бинарный протокол V4) на V3 не работают: у V3 текстовый протокол `km.*`.

## 1. Что куда шить (главное, на этом уже ошиблись один раз)

| Порт платы | Чип ESP32-S3 этой платы (USB serial = MAC) | Файл |
| --- | --- | --- |
| **USB1** (левый, к ПК, на нём клон мыши) | `58:8C:81:DF:30:74` | **`V3.2_LEFT.bin`** (`*_LEFT*`) |
| **USB3** (правый, сюда ресивер мыши) | `58:8C:81:DF:30:70` | **`V3.7_RIGHT_TESTING.bin`** (`*_RIGHT*`) |

- Правило из исходников AIO (`MAKCU_AIO_PUBLIC\modules\gui.py`, `offline_flash_dialog`): ключ `left` = «USB1», `right` = «USB3».
- **Какую кнопку нажать в AIO - не важно.** Кнопка только открывает окно выбора файла (или берёт файл из config.json). Куда уйдёт
  прошивка, решают выбранный файл и порт платы, к которому подключён кабель от ПК. AIO не проверяет, что LEFT идёт в USB1.
- Кнопки «Flash Top Right / Flash Bottom Right» появляются в режиме **Devkit** (кнопка справа «MAKCU»/«Devkit»). Это подписи для
  отладочной платы MAKCM с двумя разъёмами справа; к MAKCU не относятся. В режиме MAKCU те же кнопки называются «USB1 Flash / USB3 Flash».
  Соответствие: Top Right = левая кнопка = `left` = USB1; Bottom Right = правая = `right` = USB3.
- Как узнать, какой чип сейчас в режиме прошивки: в Windows появляется `USB\VID_303A&PID_0009\<MAC>` (в AIO - «Connected in Flash
  mode on COMx»). По MAC из таблицы видно порт:
  ```powershell
  Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match 'VID_303A&PID_0009\\' } | Select-Object Status, InstanceId
  ```
  `…30:74` = USB1, `…30:70` = USB3 (проверено 2026-11-27: владелец подтвердил, что при `…30:74` кабель был в USB1).

## 2. Что было 2026-11-27 (по журналу AIO `Downloads\MAKCU_V3_flash\log.txt` и истории устройств Windows)

1. **23:42-23:44, первая попытка - перепутано.** Оба раза один кабель, переставлялся между портами платы (оба чипа появлялись в
   порту 1 хаба Realtek `0BDA:5411`, где обычно USB1 платы). 23:42:40 `V3.7_RIGHT_TESTING.bin` -> `…30:74` (это USB1),
   23:43:18 `V3.2_LEFT.bin` -> `…30:70` (это USB3). Признаки: COM5 молчит на `km.version()` и на 115200, и на 4 Мбод; от USB1 платы
   в Windows ничего; мышь в USB3 платы не определяется.
2. **23:51-23:54, перепрошивка - верно.** AIO в онлайн-режиме (config.json с Gitee) взял `downloads\V3.2_LEFT.bin` -> `…30:74`
   (USB1, 23:51:27-23:53:29), затем `downloads\V3.7_RIGHT.bin` -> `…30:70` (USB3, 23:53:39-23:54:13). Скачанные файлы побайтно равны
   эталонным (SHA-256 ниже), «V3.7_RIGHT.bin» - тот же файл, что `V3.7_RIGHT_TESTING.bin`.

AIO перед записью делает `erase_flash` всей флеши и пишет .bin с `0x0` на 921600 бод. Прежняя V4 (4126) с её настройками стёрта.

## 3. Проверка после прошивки (2026-11-27 ~23:55, ресивер Lightspeed в USB3, USB1 и USB2 к ПК, AIO закрыт)

| Что | Результат | Как |
| --- | --- | --- |
| Клон мыши на USB1 платы | есть: `USB\VID_046D&PID_C547\9&22096A32&0&2`, родитель - хаб Realtek `8&6c00884&0&8` | `Get-PnpDevice -PresentOnly` + `DEVPKEY_Device_Parent` |
| COM5 | `usbser`, есть | там же |
| `km.version()` на 115200 | `km.MAKCU\r\n>>> ` (с DTR/RTS и без, с `\r` и `\r\n`) | `System.IO.Ports.SerialPort`, см. ниже |
| `km.version()` на 4 Мбод | молчит - норма: V3 стартует на 115200, 4 Мбод включает бинарная команда смены скорости | там же |
| Мышь рукой | владелец: «вроде правильно» (подробно не проверялось) | - |

Признак рабочей платы: клон `046D:C547` под хабом Realtek (не прямо под `ROOT_HUB30`) и ответ `km.MAKCU` на 115200.
Если ресивер воткнут прямо в ПК, клон не появится: левому чипу V3 нечего клонировать.

Скрипт проверки (только запрос, ввод не шлёт; AIO и Toolkit должны быть закрыты - порт эксклюзивный):
```powershell
$sp = New-Object System.IO.Ports.SerialPort COM5, 115200, 'None', 8, 'One'
$sp.Open(); $null = $sp.ReadExisting(); $sp.Write("km.version()`r"); Start-Sleep -Milliseconds 300; $sp.ReadExisting(); $sp.Close()
```

## 4. Файлы

Папка `C:\Users\gosyp\Downloads\MAKCU_V3_flash\` (README.txt там же). Источник - `Downloads\terrafirma_archive` (зеркало Gitee
`terrafirma`, собрано 2026-11-15; на GitHub репозитории terrafirma2021 удалены, 404).

| Файл | Сборка (esp_app_desc) | git | SHA-256 (начало) |
| --- | --- | --- | --- |
| `MAKCU_AIO_2.9.exe` | AIO 2.9, 2026-07-31 | - | `6492E7C21006` |
| `A_official_last_V3.2L_V3.7R\V3.2_LEFT.bin` | May 4 2025 15:00:57, IDF v5.4.1 | - | `CA7A71B40A74` |
| `A_official_last_V3.2L_V3.7R\V3.7_RIGHT_TESTING.bin` | Sep 1 2025 06:15:45, IDF v5.4.1-dirty | 7d19c5c-dirty | `95940086ECED` |
| `B_V3.8_BETA_newest\V3.8_LEFT_BETA.bin` | Oct 11 2025 21:44:28 | 1f28db9-dirty | `FCEE57A2E90F` |
| `B_V3.8_BETA_newest\V3.8_RIGHT_BETA.bin` | Oct 7 2025 08:18:43 | 1f28db9-dirty | `401AD2AD0741` |

- Пара A - последняя, на которую указывал официальный config.json (с 2025-11-25; в нём правая подписана «3.4», changelog
  «roll back to v3.2 Left v3.4 Right, fixes crash, random slow downs»). **Сейчас на плате она.**
- Пара B - самые свежие V3 по метаданным, обе из одного коммита; выложены 2025-10-11 как beta, в config.json не попадали. Не ставилась.
- AIO в онлайн-режиме сам качает пару A с Gitee в `downloads\` (config.json Gitee жив). В журнале AIO пишет «Current version 2.10»:
  версию он берёт из скачанного config.json, exe - 2.9 (хэш тот же). Обновление exe падает с 404 - это нормально.
- `CH343SER.EXE` из архива не ставить (драйвер WCH, синий экран `0xD1`, `HANDOFF_CH343_BSOD.md`); COM5 держим на `usbser`.
- Возврат на V4: Toolkit MAKCU (или страница Flash дашборда medius - MAKCU stock).

## 4а. Геймпадов на V3 нет (проверено по бинарникам 2026-11-28)

В `V3.2_LEFT`, `V3.7_RIGHT_TESTING`, `V3.8_LEFT_BETA`, `V3.8_RIGHT_BETA` нет ни одной строки про gamepad / controller / joystick /
XInput / stick. Разбор HID-дескриптора в LEFT знает только две коллекции: «Mouse Collection» и «Keyboard Collection» («Neither Mouse
nor Keyboard Report Descriptor found for this endpoint»). Команды V3.2 LEFT: `move left right middle buttons wheel lock_mx lock_my
lock_ml lock_mm lock_mr catch_ml catch_mm catch_mr silent serial front`; V3.8 BETA добавляет `moveto getpos screen click press down
isdown multi* remap axis mask mouse echo string` - тоже только мышь (и, видимо, клавиатура). Геймпад есть только в V4 (наш
транспорт `SET 0x40` / `GET 0x54`, эталон `perfect-transport-gamepad-com`); у medius команд геймпада тоже нет. Нужен геймпад -
возврат на V4 через Toolkit.

**Подробный поиск 2026-11-28** (скрипт по всем уникальным файлам `Downloads\terrafirma_archive` и по всем объектам всех git-зеркал
за всю историю: MAKCM_v2_files 1556 объектов, MAKCU_AIO_PUBLIC 1315, wangqingyuuu 1348, MakcuDp_MADXD_FW 245, ts-piaopiao_MAKCM,
MillenniumEye_MAKCM, Shocka-Zulu_ESP32s3_KMBOX; слова gamepad / joystick / controller / xinput / xbox / ps4 / ps5 / stick / trigger):
- **V3.0 ... V3.8 (все LEFT и RIGHT, включая BETA и TESTING) - ничего.**
- **Ранние RIGHT V1.x / V2.0** (`MAKCM_HOST` 2024-12-25, `MAKCU_RIGHT` 2025-01-03 / 01-28 V1.2 / 01-31 / 02-01, `V2.0_RIGHT` 2025-02-09):
  в USB-хосте CherryUSB есть класс-драйвер Xbox (`Found Xbox class driver for interface %d`, `XBOX_CONNECT`, `/dev/xbox%d`, `/dev/ps5%d`).
  Но парные LEFT того времени знают только `mouse_report_data`: геймпад правый чип, видимо, мог опознать, а левый в ПК его не
  отдавал. Не проверялось на плате; к V3 не относится (в V3.0 RIGHT драйвера уже нет).
- **`MakcuDp_MADXD_FW\MAKCU\MAKCU_V6 ... V35.bin` (сентябрь 2026) - геймпад есть** (`controller_state`, `controller_mask`,
  `left_stick_x`, `right_trigger`, в V30+ `controller_physical`). **Это не V3**, а ранняя нумерация линейки V4: тот же каталог
  `firmware.json`, контейнер `MKU1` с подписью, `BOOT_LEFT/RIGHT.bin`, следом `MAKCU_V4.024` и `V4.026`. Прошиваются Toolkit, не AIO.
  Вероятный источник слуха «на V3 геймпады работают»: V30-V35 читаются как «V3.x».
  История коммитов этой копии (сторонняя, MakcuDp): 2026-09-17 «Prune dummy releases V30-V35», «Replace fake V31 with authentic
  V30 release», «Remove faulty MAKCU V28»; 09-26 «MAKCU V30: package signature (ECDSA P-256)»; 09-27 V4.024, V4.026. То есть
  настоящий из них только V30, V31-V35 - пустышки. Ставит их апдейтер MAKCU (Toolkit -> Firmware; им владелец откатывал на 4076),
  свой прошивальщик для `MKU1` не пишем (правило 5). Для геймпада смысла нет: это та же линия V4, только старше 4076.
- Сторонний `Shocka-Zulu_ESP32s3_KMBOX` (предшественник MAKCM, 2024) - только отладочный вывод «(Gamepad)» при разборе дескриптора.
- Веб-поиск: в документации MAKCU про V3 геймпада нет. Есть схема с XIM Matrix (геймпад -> XIM, MAKCU даёт мышь), но там геймпад
  делает XIM, а не прошивка MAKCU (из выдачи поиска, страницу не открывали).

## 5. Открыто

- Зачем V3 владельцу (проверка идеи) - цель и план замеров на V3 ещё не записаны.
- Мышь рукой, клики, `km.move` на V3 не проверялись.
- Пара B (3.8 beta) не пробовалась.
