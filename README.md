# ESP32 Bumblebee Hive Door Controller

수정벌(뒤영벌) 일회용 벌통 앞에 꽂는 자동 개폐기 펌웨어입니다.

현재 본 펌웨어의 역할은 두 갈래입니다.

1. NFC/RTC 명령에 따라 SG90 서보로 문을 열고 닫습니다.
2. 입구 동굴과 출구 동굴에 꽂은 TCRT5000/HW-006 IR 센서 4개로 벌의 통과 방향을 감지하고 카운트합니다.

통과 감지 기능은 “감지/카운트만” 합니다. 테스트용 `shutter` 코드에 있던 서보 좌/우 움직임은 실험 표시용이었으므로 본 펌웨어에는 넣지 않았습니다. SG90은 NFC/RTC 문 개폐 전용입니다.

## 핀맵

| 장치 | 모듈 핀 | ESP32 |
| --- | --- | --- |
| 입구 TCRT 센서 1 | OUT | P16 / GPIO16 |
| 입구 TCRT 센서 2 | OUT | P4 / GPIO4 |
| 출구 TCRT 센서 1 | OUT | P17 / GPIO17 |
| 출구 TCRT 센서 2 | OUT | P18 / GPIO18 |
| SG90 | 주황색 신호 | P19 / GPIO19 |
| RTC HW-084 | SDA | P21 / GPIO21 |
| RTC HW-084 | SCL | P22 / GPIO22 |
| RC522 | SDA/SS | P27 / GPIO27 |
| RC522 | SCK | P25 / GPIO25 |
| RC522 | MOSI | P26 / GPIO26 |
| RC522 | MISO | P32 / GPIO32 |
| RC522 | RST | P33 / GPIO33 |
| RC522 | IRQ | 연결 안 함 |

전원 주의:

- RC522는 반드시 3.3V에 연결합니다.
- TCRT5000/HW-006 센서는 3.3V 구동을 권장합니다.
- SG90은 별도 5V 전원을 권장합니다. 단, SG90 전원 GND와 ESP32 GND는 반드시 공통으로 묶어야 합니다.

## 통과 감지 방향

입구와 출구 각각에 IR 센서가 2개씩 있습니다. 한 통로 안에서 어느 센서가 먼저 감지됐는지로 방향을 판단합니다.

| 통로 | 감지 순서 | 판정 |
| --- | --- | --- |
| 입구 | 센서 1 → 센서 2 | 입구로 입장 |
| 입구 | 센서 2 → 센서 1 | 입구로 퇴장 |
| 출구 | 센서 1 → 센서 2 | 출구로 퇴장 |
| 출구 | 센서 2 → 센서 1 | 출구로 입장 |

현재 설정:

- 센서 감지 레벨: LOW (`APP_TCRT_ACTIVE_LEVEL = 0`)
- 센서 확인 주기: 20ms
- 첫 번째 센서 감지 후 두 번째 센서까지 허용 시간: 2.5초
- 두 센서가 모두 해제되어야 다음 통과를 다시 판정합니다.

## NFC Payload Protocol

모바일 앱은 Android HCE로 아래 UTF-8 문자열을 응답합니다.

```text
WBEE|title|mode|start|end|repeat|phone_time
```

예시:

```text
WBEE|ON|open_now|||0|
WBEE|OFF|close_now|||0|
WBEE|OPEN|open_at|09:00||0|08:42
WBEE|WINDOW|window|09:00|14:00|1|08:42
WBEE|ALT|alternate_24h|close_first||1|
WBEE|LOCK|lock_days|3||0|
```

`open_at`, `close_at`, `window`만 폰의 현재 시각(`HH:MM`)을 함께 보냅니다. 다른 모드는 현재 시각이 필요 없습니다.

## 지원 모드

| Mode | 동작 |
| --- | --- |
| `open_now` | 즉시 열기 |
| `close_now` | 즉시 닫기 |
| `open_at` | 특정 시각에 한 번 또는 매일 열기 |
| `close_at` | 특정 시각에 한 번 또는 매일 닫기 |
| `window` | 지정 시간대에는 열고, 그 외에는 닫기 |
| `alternate_24h` | 활성화 시각부터 24시간 닫힘/24시간 열림 교대 |
| `lock_days` | N일 동안 닫고, 이후 열기 |

## Serial Commands

USB 시리얼 모니터에서 `door>` 프롬프트가 보이면 아래 명령을 입력할 수 있습니다.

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
passage
health
payload WBEE|WINDOW|window|09:00|14:00|1|08:40
```

주요 테스트:

- `open`, `close`, `angle DEG`: SG90 문 개폐 테스트
- `rfid`: RC522 상태와 NFC/HCE payload 읽기 테스트
- `passage`: IR 센서 4개 현재값, 마지막 통과 방향, 누적 카운트 확인
- `payload ...`: NFC 없이 payload 적용 테스트

`passage` 명령은 서보를 움직이지 않습니다.

## Build And Flash

PowerShell에서:

```powershell
cd D:\open
. C:\esp\v6.0.1\esp-idf\export.ps1
idf.py -p COM8 -b 115200 flash monitor
```

업로드 중 `Connecting...`에서 멈추면 ESP32의 BOOT 버튼을 누른 상태로 기다리고, `Writing...`이 보이면 버튼을 놓습니다.

## Notes

- 배터리 수명 측정용 ADC 기능은 이번 핀맵/실험 단계에서 비활성화했습니다.
- RC522로 Android HCE/APDU를 읽는 코드는 실험적입니다. RC522는 ISO-DEP/APDU 친화 리더가 아니므로 폰 기종/거리/각도에 따라 실패할 수 있습니다.
- 안정적인 폰 HCE 통신이 필요하면 PN532 같은 ISO-DEP/APDU 친화 NFC 리더로 바꾸는 선택지가 있습니다.
