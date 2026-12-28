# Локальный архив (2026-12-28)

В git лежит только этот файл: содержимое папки в `.gitignore`, есть только на ПК владельца. Ничего не удалялось.

| Что | Откуда | Зачем |
| --- | --- | --- |
| `home-battery/` | `check.py`, `marstek_*` из корня | к проекту не относится; данные домашней сети, **не публиковать** |
| `mak-suite.zip` | корень | копия SDK, сам он - подмодуль `mak-suite/` |
| `unpacked-copies/makcu_4133_inject_logs_20261120*` | `basics/comport_way/` | распакованные копии одноимённых zip, которые в git есть |

Осталось на своих местах, но тоже не в git (правила в конце `.gitignore`):

- `*.exe` - собираются из исходников рядом, команда в шапке `.cpp` или в `build.bat`. Старые `.exe` эталонов, уже бывшие в git, там и остались; новый
  добавлять `git add -f`;
- `basics/field_test/km_field_test.zip`, `basics/ferrum_way/ferrum_test/ferrum_test.zip` - собираются `make_package.ps1` рядом;
- `basics/ferrum_way/ferrum_test/reports/` - отчёт друга владельца с настоящего Ferrum. Репозиторий публичный, разрешения на публикацию нет; разбор -
  `basics/ferrum_way/README.md` §5.2;
- `basics/comport_way/driver_backup_ch343/` - драйвер WCH, нужен `switch_ch343_driver.ps1 -To wch`;
- `basics/ferrum_way/ferrum_test/ferrum_test/` - распакованный старый `ferrum_test.zip` (папка была занята, не перенеслась; можно удалить);
- `pad_settings_image.bin` - снимок настроек платы, пробы пишут его сами;
- `*.txt.err` - пустые файлы ошибок прогонов; `.stfolder`, `.stignore` - Syncthing.
