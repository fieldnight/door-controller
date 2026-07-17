# ESP32 Automatic Door Controller

ESP32, DS3231 RTC, RFID-RC522, SG90 서보모터를 사용한 자동 문 개폐기 펌웨어입니다.

이 프로젝트의 핵심 방향은 **임베디드 코드는 고정**하고, 여러 사용자가 **Android NFC/HCE payload**를 폰으로 보내서 문 동작 방식을 바꾸는 것입니다.

## Hardware

| Module | Module pin | ESP32 pin |
| --- | --- | --- |
| DS3231 RTC | VCC | 3V3 |
| DS3231 RTC | GND | GND |
| DS3231 RTC | SDA | GPIO21 |
| DS3231 RTC | SCL | GPIO22 |
| RFID-RC522 | 3.3V | 3V3 only |
| RFID-RC522 | GND | GND |
| RFID-RC522 | RST | GPIO27 |
| RFID-RC522 | MISO | GPIO19 |
| RFID-RC522 | MOSI | GPIO23 |
| RFID-RC522 | SCK | GPIO18 |
| RFID-RC522 | SDA / SS / CS | GPIO5 |
| SG90 Servo | Brown / GND | GND |
| SG90 Servo | Red / VCC | 5V |
| SG90 Servo | Orange / Signal | GPIO13 |
| Battery monitor divider | ADC middle point | GPIO34 |

주의:

- RFID-RC522는 반드시 3.3V에 연결합니다. 5V에 연결하면 고장날 수 있습니다.
- SG90 서보는 전류를 많이 먹습니다. 불안정하면 외부 5V 전원을 쓰고, 외부 전원 GND와 ESP32 GND를 반드시 공통으로 묶습니다.
- 배터리 전압은 ESP32 ADC에 직접 넣으면 안 됩니다. `배터리+ -- 100k -- GPIO34 -- 47k -- GND`처럼 저항 2개로 전압을 낮춰서 넣습니다.
- 현재 RC522 초기화와 폴링은 활성화되어 있습니다.

## NFC Payload Protocol

모바일 앱은 Android HCE로 아래 형식의 UTF-8 문자열을 응답합니다.

```text
WBEE|title|mode|start|end|repeat|phone_time
```

예:

```text
WBEE|ON|open_now|||0|
WBEE|OFF|close_now|||0|
WBEE|열기|open_at|09:00||0|08:42
WBEE|오전|window|09:00|14:00|1|08:42
WBEE|격일|alternate_24h|close_first||1|
WBEE|방제|lock_days|3||0|
```

ESP32는 UID를 기준으로 동작을 결정하지 않습니다. UID는 로그용이며, 실제 동작은 payload의 `mode`, `start`, `end` 값으로 결정합니다.

payload를 적용한 뒤 ESP32는 폰으로 결과도 다시 보냅니다. 모바일 앱은 이 응답을 이용해 "적용 완료" 또는 "오류"를 화면에 보여줄 수 있습니다.

```text
OK|window|applied
ERR|parse
ERR|ESP_ERR_INVALID_STATE
```

자세한 HCE/APDU 왕복 규칙은 [HCE_RESULT_PROTOCOL.md](HCE_RESULT_PROTOCOL.md)를 참고합니다.

## Default Phone Cards

현재 기본 카드 5개는 모두 payload 기반입니다. 즉, 폰이 달라도 같은 payload를 보내면 같은 동작을 합니다.

| Card | Payload | Behavior |
| --- | --- | --- |
| 바로 열기 | `WBEE|ON|open_now|||0|` | 카드 인식 즉시 서보를 열림 각도로 이동합니다. |
| 바로 닫기 | `WBEE|OFF|close_now|||0|` | 카드 인식 즉시 서보를 닫힘 각도로 이동합니다. |
| 24시간 교대 | `WBEE|격일|alternate_24h|close_first||1|` | 활성화 시각부터 24시간 닫힘/24시간 열림을 반복합니다. |
| 오전 개방 | `WBEE|오전|window|09:00|14:00|1|08:42` | 매일 09:00에 열고 14:00에 닫습니다. |
| 농약 잠금 | `WBEE|방제|lock_days|3||0|` | 인식 즉시 닫고 3일 뒤 같은 시각에 엽니다. |

추가 사용자 카드도 같은 규칙으로 만들 수 있습니다.

## Supported Modes

| Mode | Meaning |
| --- | --- |
| `open_now` | 지금 바로 열기 |
| `close_now` | 지금 바로 닫기 |
| `open_at` | 특정 시각에 한 번 또는 매일 열기 |
| `close_at` | 특정 시각에 한 번 또는 매일 닫기 |
| `alternate_24h` | 24시간 닫힘 / 24시간 열림을 한 번 또는 반복 |
| `window` | 특정 시간대만 한 번 또는 매일 열기 |
| `lock_days` | N일 동안 닫았다가 자동 열기 |

## Serial Commands

모니터에서 `door>` 프롬프트가 보이면 아래 명령을 입력할 수 있습니다.

```text
help
time
setrtc 2026-06-22 18:30:00
schedule
off
open
close
angle 90
rfid
battery
health
payload WBEE|morning-window|window|09:00|14:00
```

`payload ...` 명령은 모바일 HCE 없이도 payload 동작을 터미널에서 직접 테스트하기 위한 명령입니다.
`health` 명령은 free heap, 부팅 이후 최소 heap, task stack 여유량을 보여주는 장기 운용 진단 명령입니다.
`battery` 명령은 GPIO34 ADC로 배터리 전압을 읽습니다. 멀티미터와 비교해서 차이가 크면 `APP_BATTERY_DIVIDER_TOP_OHM`, `APP_BATTERY_DIVIDER_BOTTOM_OHM` 값을 실제 저항값에 맞게 조정합니다.

## Build And Flash

PowerShell에서:

```powershell
cd D:\open
. C:\esp\v6.0.1\esp-idf\export.ps1
idf.py -p COM8 -b 115200 flash monitor
```

플래시할 때 `Connecting...`에서 멈추면 ESP32의 BOOT 버튼을 누른 상태로 기다리고, `Writing...`이 뜨면 버튼을 놓습니다.

## Current Notes

- RC522로 Android HCE/APDU payload를 읽는 코드는 들어가 있지만, RC522는 HCE/APDU 전문 리더가 아니므로 폰 모델에 따라 실패할 수 있습니다.
- ESP32가 폰으로 `OK|...` 또는 `ERR|...` 결과를 다시 보내는 APDU도 추가되어 있습니다. 다만 RC522에서는 이 왕복 결과 통신도 실험적입니다.
- 제품 안정성을 높이려면 PN532 리더로 바꾸는 선택지도 있습니다.
- 스케줄 설정은 ESP32 내부 플래시의 NVS에 저장됩니다. 전원이 꺼지거나 watchdog으로 재부팅되어도 마지막 스케줄을 복구합니다.
- 부팅 후에는 RTC 현재 시각을 확인해 저장된 시간표에 맞는 열림/닫힘 상태를 서보에 즉시 다시 적용합니다.
- `open_now`와 `close_now`는 문을 즉시 움직이지만 저장된 스케줄을 삭제하지 않습니다. 다음 예약 시간이 되면 기존 스케줄이 다시 동작합니다.
- NVS는 스케줄을 설정·해제할 때만 기록합니다. 매초 기록하지 않으므로 플래시 수명을 불필요하게 소모하지 않습니다.
- 장기 운용 안정성을 위해 task 생성 실패 체크, task watchdog, mutex timeout, heap/stack 진단 명령을 넣었습니다.
- 1차 배터리 실험용으로 `battery` 명령을 추가했습니다. 매일 같은 시각에 `battery` 출력값과 멀티미터 실측값을 같이 적으면 실제 사용 시간을 판단하기 쉽습니다.
- 현재 코드는 light sleep/deep sleep을 아직 쓰지 않습니다. 그래서 "최대 절전 제품"이 아니라 "계속 켜 둔 상태에서 실제 며칠 가는지 보는 1차 시제품"에 가깝습니다.
