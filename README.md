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

주의:

- RFID-RC522는 반드시 3.3V에 연결합니다. 5V에 연결하면 고장날 수 있습니다.
- SG90 서보는 전류를 많이 먹습니다. 불안정하면 외부 5V 전원을 쓰고, 외부 전원 GND와 ESP32 GND를 반드시 공통으로 묶습니다.

## NFC Payload Protocol

모바일 앱은 Android HCE로 아래 형식의 UTF-8 문자열을 응답합니다.

```text
WBEE|title|mode|start|end
```

예:

```text
WBEE|open-card|open_now||
WBEE|close-card|close_now||
WBEE|alternate|alternate_days|close_first|
WBEE|morning-window|window|09:00|14:00
WBEE|pesticide-lock|lock_days|3|
```

ESP32는 UID를 기준으로 동작을 결정하지 않습니다. UID는 로그용이며, 실제 동작은 payload의 `mode`, `start`, `end` 값으로 결정합니다.

payload를 적용한 뒤 ESP32는 폰으로 결과도 다시 보냅니다. 모바일 앱은 이 응답을 이용해 "적용 완료" 또는 "오류"를 화면에 보여줄 수 있습니다.

```text
OK|window|applied
ERR|parse
ERR|ESP_ERR_INVALID_STATE
```

자세한 HCE/APDU 왕복 규칙은 [HCE_RESULT_PROTOCOL.md](HCE_RESULT_PROTOCOL.md)를 참고합니다.

## Default 5 Phone Cards

현재 기본 카드 5개는 모두 payload 기반입니다. 즉, 폰이 달라도 같은 payload를 보내면 같은 동작을 합니다.

| Card | Payload | Behavior |
| --- | --- | --- |
| 바로 열기 | `WBEE|open-card|open_now||` | 카드 인식 즉시 서보를 열림 각도로 이동하고 기존 스케줄을 끕니다. |
| 바로 닫기 | `WBEE|close-card|close_now||` | 카드 인식 즉시 서보를 닫힘 각도로 이동하고 기존 스케줄을 끕니다. |
| 격일 반복 | `WBEE|alternate|alternate_days|close_first|` | 인식한 날은 완전 닫힘, 다음 날은 완전 열림을 반복합니다. |
| 오전 개방 | `WBEE|morning-window|window|09:00|14:00` | 매일 09:00에 열고 14:00에 닫습니다. 인식 즉시 현재 시간이 창 안이면 열고, 아니면 닫습니다. |
| 농약 잠금 | `WBEE|pesticide-lock|lock_days|3|` | 인식 즉시 닫고, 3일 뒤 같은 시각에 자동으로 엽니다. |

추가 사용자 카드도 같은 규칙으로 만들 수 있습니다.

## Supported Modes

| Mode | Meaning |
| --- | --- |
| `open_now` | 지금 바로 열기 |
| `close_now` | 지금 바로 닫기 |
| `alternate_days` | 하루 닫힘 / 하루 열림 반복 |
| `window` | 하루 중 특정 시간대만 열기 |
| `lock_days` | N일 동안 닫았다가 자동 열기 |
| `open` | 매일 특정 시각에 열기 |
| `close` | 매일 특정 시각에 닫기 |
| `cycle` | 매일 시작 시각 열기 + 끝 시각 닫기 |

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
health
payload WBEE|morning-window|window|09:00|14:00
```

`payload ...` 명령은 모바일 HCE 없이도 payload 동작을 터미널에서 직접 테스트하기 위한 명령입니다.
`health` 명령은 free heap, 부팅 이후 최소 heap, task stack 여유량을 보여주는 장기 운용 진단 명령입니다.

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
- 현재 스케줄 상태는 RAM에만 저장됩니다. 전원이 완전히 꺼지면 저장된 모드는 사라지고, 다시 payload를 찍어 모드를 적용해야 합니다.
- 장기 운용 안정성을 위해 task 생성 실패 체크, task watchdog, mutex timeout, heap/stack 진단 명령을 넣었습니다.
