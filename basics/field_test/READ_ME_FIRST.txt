KM FIELD TEST                                                     (русский текст ниже)

Thank you for helping. We write a small library that talks to Ferrum, KMBox and Arduino-type boards,
but we do not own these devices. This test shows us how yours really behaves.
It takes about 5 minutes, never more than 10.

FITS: Ferrum, KMBox B / B+ (they have a COM port); Arduino Leonardo / Micro / Pro Micro, Raspberry Pi Pico, ESP32-S2 / S3.
DOES NOT FIT: KMBox Net (no COM port); Arduino Uno / Nano (they cannot be a mouse).

HOW TO RUN
 1. Close games and all programs that use the device. Ferrum: leave Ferrum App open if it creates the COM port.
 2. Plug BOTH USB cables of the device into the same PC, and your mouse into the device.
    Arduino / Pico / ESP32: one cable, your mouse stays in the PC.
 3. Start km_field_test.exe, choose the COM port, type the model of the device.
 4. A window opens. Click it and do what the big text says: move the mouse, do not touch it, click.
 5. The last step asks you to unplug the COM cable for three seconds. You can skip it: just wait 25 seconds.
 6. Send us the file km_report_....txt. It appears next to the program.

ARDUINO / PICO / ESP32: if the board has no km.* sketch yet, open arduino\km_board\km_board.ino in Arduino IDE and upload it.
It replaces the sketch that is on the board now. Pico needs the "arduino-pico" core.
ESP32-S2 / S3: Tools -> USB Mode: USB-OTG (TinyUSB), USB CDC On Boot: Enabled.
If you have your own km.* sketch, test that one, we are interested in it too.

GOOD TO KNOW
 - The program saves no settings in the device and sends nothing to the internet.
 - The report is plain text, read it before you send it. It holds: Windows version, type of the COM port and its driver,
   answers of the device, timings, USB model numbers (VID/PID) of the mice that moved, and what you typed yourself.
   No serial numbers, no user name, no list of programs.
 - While the test runs the device moves the cursor and clicks, only inside the test window. Esc stops it at any moment.
 - If a mouse button feels stuck afterwards, unplug the device completely and plug it back in.
 - Windows may say "unknown publisher": the program is not signed. The source code is in the "source" folder.

----------------------------------------------------------------------------------------------------------------------

ТЕСТ УСТРОЙСТВ С КОМАНДАМИ KM.*

Спасибо, что помогаете. Мы пишем небольшую библиотеку для Ferrum, KMBox и плат вроде Arduino, но самих устройств у нас нет.
Тест показывает, как на самом деле ведёт себя ваше. Он идёт около 5 минут и никогда не дольше 10.

ПОДХОДИТ: Ferrum, KMBox B / B+ (у них есть COM-порт); Arduino Leonardo / Micro / Pro Micro, Raspberry Pi Pico, ESP32-S2 / S3.
НЕ ПОДХОДИТ: KMBox Net (нет COM-порта); Arduino Uno / Nano (не умеют быть мышью).

КАК ЗАПУСТИТЬ
 1. Закройте игры и все программы, которые работают с устройством. Ferrum: Ferrum App оставьте, если COM-порт создаёт она.
 2. Воткните ОБА USB-кабеля устройства в один и тот же ПК, а свою мышь - в устройство.
    Arduino / Pico / ESP32: кабель один, мышь остаётся в ПК.
 3. Запустите km_field_test.exe, выберите COM-порт, напишите модель устройства.
 4. Откроется окно. Кликните в него и делайте то, что написано крупно: водить мышью, не трогать её, нажимать кнопку.
 5. Последний шаг просит выдернуть кабель COM-порта на три секунды. Его можно пропустить: просто подождите 25 секунд.
 6. Пришлите нам файл km_report_....txt. Он появится рядом с программой.

ARDUINO / PICO / ESP32: если на плате ещё нет скетча с km.*, откройте arduino\km_board\km_board.ino в Arduino IDE и загрузите.
Он заменит скетч, который сейчас на плате. Для Pico нужно ядро "arduino-pico".
ESP32-S2 / S3: Tools -> USB Mode: USB-OTG (TinyUSB), USB CDC On Boot: Enabled.
Если у вас свой скетч с km.*, проверьте его: он нам тоже интересен.

ПОЛЕЗНО ЗНАТЬ
 - Программа не сохраняет настройки в устройстве и ничего не отправляет в интернет.
 - Отчёт - обычный текст, прочитайте его до отправки. В нём: версия Windows, тип COM-порта и его драйвер, ответы устройства,
   задержки, номера моделей (VID/PID) мышей, которые двигались, и то, что вы написали сами.
   Серийных номеров, имени пользователя и списка программ там нет.
 - Во время теста устройство само двигает курсор и нажимает кнопки, только внутри окна теста. Esc прерывает его в любой момент.
 - Если после теста кнопка мыши как будто залипла, отключите устройство целиком и подключите снова.
 - Windows может написать «неизвестный издатель»: программа не подписана. Исходный код - в папке source.
