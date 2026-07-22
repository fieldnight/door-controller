# WeBee NFC/HCE 통신 프로토콜

ESP32 자동문개폐기와 Android 앱 HCE 서비스가 주고받는 NFC/APDU 규격입니다.

## 구현 상태

현재 구현됨:

- 앱 카드 payload 전달
- ESP32 적용 결과 APDU 전달
- 결과 APDU에 부팅 후 누적 IR 카운트 `C=` 첨부
- ESP32 내부 시간별 통계 저장소 1단계: `passage_stats` ring buffer

다음 단계에서 구현할 것:

- ESP32가 폰 현재시각을 별도 APDU로 요청
- 폰이 `YYYY-MM-DD-HH:MM` 형식으로 응답
- ESP32가 RTC를 보정하고, 첫 동기화 시각 기준으로 시간 bucket 시작
- ESP32가 시간별 통계를 APDU chunk로 나누어 앱에 전달

## 1. 앱 → 개폐기: 카드 payload

ESP32가 Android HCE AID를 SELECT하면 앱은 현재 선택된 개폐기 카드 payload를 UTF-8 문자열로 응답합니다.

```text
WBEE|title|mode|start|end|repeat|phone_time
```

예:

```text
WBEE|ON|open_now|||0|
WBEE|OFF|close_now|||0|
WBEE|OPEN|open_at|09:00||0|08:42
WBEE|CLOS|close_at||18:00|1|08:42
WBEE|WIND|window|09:00|14:00|1|08:42
WBEE|ALT|alternate_24h|close_first||1|
WBEE|LOCK|lock_days|3||0|
WBEE|CNT|count_status|||0|
WBEE|ACT|activity_boost|exit_out|50|0|
WBEE|POLL|overpollination_guard|exit_out|80|0|
WBEE|HOME|return_limit|entrance_in|70|0|
```

`repeat`:

```text
0 = 단발성
1 = 반복/루틴
```

## 2. 개폐기 → 앱: 적용 결과 APDU

ESP32는 payload를 파싱하고 적용한 뒤 앱으로 결과 APDU를 보냅니다.

```text
80 52 00 00 Lc result_text
```

결과 문자열 예:

```text
OK|open_now|applied|C=1,0,0,0
OK|window|applied|C=8,6,3,7
ERR|parse|C=8,6,3,7
ERR|ESP_ERR_INVALID_STATE|C=8,6,3,7
```

`C=`는 부팅 후 누적 카운트입니다.

```text
C=entrance_in,entrance_out,exit_in,exit_out
```

## 3. 다음 단계: 폰 시간 요청 APDU

카드 payload 길이를 늘리지 않기 위해, 폰 현재시각은 별도 APDU로 요청합니다.

예정 APDU:

```text
80 54 00 00 00
```

의미:

| 바이트 | 의미 |
|---|---|
| `80` | WeBee 전용 CLA |
| `54` | time request INS |
| `00` | P1 |
| `00` | P2 |
| `00` | Le |

폰 응답 문자열:

```text
2026-07-19-15:09
```

ESP32 사용 방식:

1. 폰 시간을 받는다.
2. 현재 RTC와 비교한다.
3. 오차가 5분 이내인지 판단한다.
4. RTC를 폰 시간으로 보정한다.
5. 첫 시간 동기화라면 시간별 bucket을 시작한다.

첫 카드가 `12:39`에 찍히면 첫 bucket은 다음처럼 잡습니다.

```text
12:39~13:00
13:00~14:00
14:00~15:00
...
```

## 4. 다음 단계: 시간별 통계 APDU chunk

ESP32는 1시간 단위 벌 출입 통계를 앱에 전달합니다. RC522/HCE 응답 길이가 짧으므로 여러 chunk로 나눌 수 있습니다.

예정 APDU:

```text
80 53 00 chunk_index Lc stats_text
```

또는 상황에 따라 ESP32가 앱으로 결과 보고 APDU를 여러 번 보내는 구조를 유지합니다.

통계 문자열 초안:

```text
ST|1/2|B=2026-07-19-12:39,13:00,1,0,0,3
ST|2/2|B=2026-07-19-13:00,14:00,2,1,0,4
```

`B=` 필드:

```text
B=start,end,entrance_in,entrance_out,exit_in,exit_out
```

전송 규칙:

- 완료된 bucket은 한 번 전송하면 `sent_complete=true`로 표시합니다.
- 현재 진행 중인 bucket은 앱 카드가 찍힐 때마다 다시 전송할 수 있습니다.
- 24시간이 지난 bucket은 삭제합니다.
- 첫 카드 전에는 시간별 bucket이 없으므로 부팅 후 누적 카운트만 전달합니다.

## 5. ESP32 내부 시간별 통계 저장소

펌웨어 1단계로 `passage_stats` 모듈이 추가되었습니다.

저장 구조:

```text
boot_counts
hourly_active
buckets[25]
```

각 bucket:

```text
valid
closed
sent_complete
start
end
counts: entrance_in, entrance_out, exit_in, exit_out
```

`buckets[25]`인 이유:

- 최근 24시간 bucket 유지
- 현재 진행 중인 partial bucket 포함
- 경계 상황에서 하나 여유

## 6. 앱 UX 규칙

개폐기 화면에는 탭을 둡니다.

```text
[개폐기] [통계]
```

통계 탭 안내:

```text
부팅 후 앱카드를 개폐기에 대야 시간별 벌 출입 통계가 시작됩니다.
통계는 개폐기에 폰을 대면 업데이트됩니다.
```

앱은 통계 탭 데이터를 영구 저장하지 않고, NFC 통신 때 받은 최신 값만 화면에 반영합니다.
