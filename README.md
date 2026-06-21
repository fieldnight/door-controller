# ESP32 Automatic Door Controller

ESP32 NodeMCU, DS3231 RTC, RFID-RC522, SG90 servo motor를 사용하는 자동문/벌통 출입 제어기 예제입니다.

## Pin map

| Module | Module pin | ESP32 pin |
| --- | --- | --- |
| DS3231 | VCC | 3V3 |
| DS3231 | GND | GND |
| DS3231 | SDA | GPIO21 / P21 |
| DS3231 | SCL | GPIO22 / P22 |
| RFID-RC522 | 3.3V | 3V3 only |
| RFID-RC522 | GND | GND |
| RFID-RC522 | RST | GPIO27 / P27 |
| RFID-RC522 | MISO | GPIO19 / P19 |
| RFID-RC522 | MOSI | GPIO23 / P23 |
| RFID-RC522 | SCK | GPIO18 / P18 |
| RFID-RC522 | SDA / SS / CS | GPIO5 / P5 |
| SG90 | Brown / GND | GND |
| SG90 | Red / VCC | 5V |
| SG90 | Orange / Signal | GPIO13 / P13 |

RFID-RC522는 반드시 3.3V에 연결하세요. SG90은 실제 부하가 걸리면 외부 5V 전원을 권장하며, 이때 외부 전원 GND와 ESP32 GND는 반드시 공통으로 연결해야 합니다.

## ESP-IDF commands

VSCode ESP-IDF Extension에서 다음 순서로 실행하면 됩니다.

1. `Set Espressif Device Target`: `esp32`
2. `Select Port to Use`
3. `Build Project`
4. `Flash Device`
5. `Monitor Device`

터미널에서 직접 실행한다면:

```powershell
idf.py set-target esp32
idf.py build
idf.py flash monitor
```

## Serial monitor commands

Monitor가 열리면 아래 명령을 입력할 수 있습니다.

```text
help
time
setrtc 2026-06-20 18:30:00
at 07:30 open
at 19:00 close
schedule
off
open
close
angle 90
```

현재 버전은 하루에 하나의 반복 스케줄만 저장합니다. 예를 들어 `at 07:30 open`을 입력하면 매일 07:30에 서보가 열림 각도로 이동합니다. 다음 단계에서는 NFC 카드의 NDEF 데이터에서 여러 개의 열림/닫힘 스케줄을 읽어오는 구조로 확장하면 됩니다.
