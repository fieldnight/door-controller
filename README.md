# ESP32 자동 개폐기 (BeeKeeprs)

ESP32 NodeMCU 기반의 벌통 출입 자동 개폐기입니다.

## 통신 방식

- **NFC (RFID-RC522)** — 등록된 카드로 개폐 제어. Wi-Fi 없이 동작합니다.

## 주요 기능

- **RTC (DS3231)** — 실시간 시계. 스케줄 기반 자동 개폐에 사용됩니다.
- **서보모터 (SG90)** — 개폐기 물리 구동.
- **스케줄** — 시리얼 명령으로 매일 특정 시각에 열림/닫힘 설정 가능.
- **시리얼 콘솔** — USB 연결 시 명령어로 직접 제어 및 설정.

## 로드맵

| 단계 | 기능 |
|------|------|
| 1차 (현재) | NFC 카드 인증, RTC 스케줄, 서보모터 개폐 |
| 2차 | Wi-Fi, IR 센서, 온습도 센서 |

## 핀맵

| 모듈 | 모듈 핀 | ESP32 핀 |
|------|---------|----------|
| DS3231 | VCC | 3V3 |
| DS3231 | GND | GND |
| DS3231 | SDA | GPIO21 |
| DS3231 | SCL | GPIO22 |
| RFID-RC522 | 3.3V | 3V3 only |
| RFID-RC522 | GND | GND |
| RFID-RC522 | RST | GPIO27 |
| RFID-RC522 | MISO | GPIO19 |
| RFID-RC522 | MOSI | GPIO23 |
| RFID-RC522 | SCK | GPIO18 |
| RFID-RC522 | SDA/SS/CS | GPIO5 |
| SG90 | GND (갈색) | GND |
| SG90 | VCC (빨강) | 5V |
| SG90 | Signal (주황) | GPIO13 |

> RFID-RC522는 반드시 3.3V에 연결하세요. SG90에 실제 부하가 걸리면 외부 5V 전원을 권장하며, 이때 외부 전원 GND와 ESP32 GND는 공통으로 연결해야 합니다.

## 빌드 및 플래시

VSCode ESP-IDF Extension 사용 시:

1. `Set Espressif Device Target` → `esp32`
2. `Select Port to Use`
3. `Build Project`
4. `Flash Device`
5. `Monitor Device`

터미널 사용 시:

```powershell
idf.py set-target esp32
idf.py build
idf.py flash monitor
```

## 시리얼 명령어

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

현재 버전은 하루에 하나의 반복 스케줄만 저장합니다. `at 07:30 open` 입력 시 매일 07:30에 서보가 열림 각도로 이동합니다.
