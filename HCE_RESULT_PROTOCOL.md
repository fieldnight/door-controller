# WeBee HCE Result Protocol

이 문서는 모바일 앱 쪽 HCE 서비스가 ESP32 개폐기와 주고받아야 하는 NFC/APDU 규칙입니다.

## 전체 흐름

```text
1. ESP32 리더기 -> Android 폰
   SELECT AID 요청

2. Android 폰 -> ESP32 리더기
   현재 선택된 카드 payload 응답
   예: WBEE|morning-window|window|09:00|14:00 + 90 00

3. ESP32 리더기
   payload 파싱
   스케줄/서보 적용

4. ESP32 리더기 -> Android 폰
   결과 보고 APDU 전송
   예: OK|window|applied

5. Android 폰 -> ESP32 리더기
   90 00 응답
```

## AID

Android HCE 서비스는 아래 AID를 등록해야 합니다.

```text
F0 57 42 45 45
```

문자 느낌으로는 `F0 WBEE`에 가깝게 잡은 프로젝트 전용 AID입니다.

## 1단계: SELECT AID

ESP32가 폰으로 보내는 SELECT APDU입니다.

```text
00 A4 04 00 05 F0 57 42 45 45 00
```

Android HCE 서비스는 이 명령을 받으면 현재 앱에서 선택된 카드 payload를 UTF-8 바이트로 응답합니다.

응답 예:

```text
WBEE|ON|open_now|||0| 90 00
WBEE|OFF|close_now|||0| 90 00
WBEE|열기|open_at|09:00||0|08:42 90 00
WBEE|오전|window|09:00|14:00|1|08:42 90 00
WBEE|격일|alternate_24h|close_first||1| 90 00
WBEE|방제|lock_days|3||0| 90 00
```

주의: 실제 바이트에는 공백 없이 `UTF-8 payload bytes + 0x90 0x00`을 붙입니다.

## 2단계: ESP32 결과 보고 APDU

ESP32가 payload를 적용한 뒤, 폰으로 다시 결과를 보냅니다.

APDU 형식:

```text
80 52 00 00 Lc result_text
```

필드 의미:

```text
80        프로젝트 전용 CLA
52        결과 보고 INS
00 00     P1/P2, 현재는 사용하지 않음
Lc        result_text 길이
result    UTF-8 결과 문자열
```

결과 문자열 예:

```text
OK|open_now|applied
OK|close_now|applied
OK|window|applied
OK|alternate_24h|applied
OK|lock_days|applied
ERR|parse
ERR|ESP_ERR_INVALID_ARG
ERR|ESP_ERR_INVALID_STATE
```

Android HCE 서비스는 `INS == 0x52` 명령을 받으면 data 영역을 UTF-8 문자열로 읽고, 앱 UI나 로그에 전달하면 됩니다.

처리 후에는 아래 상태 바이트를 응답합니다.

```text
90 00
```

## 모바일 앱에서 해야 할 일

1. `processCommandApdu()`에서 SELECT AID를 받으면 현재 선택된 카드 payload를 반환합니다.
2. `processCommandApdu()`에서 `CLA=0x80`, `INS=0x52`를 받으면 data 영역을 결과 문자열로 파싱합니다.
3. 결과 문자열을 앱 상태로 저장하거나 이벤트로 브로드캐스트합니다.
4. UI에서는 "개폐기에 적용됨", "RTC 오류", "payload 형식 오류" 같은 메시지를 보여줍니다.

## 중요한 제한

현재 ESP32 쪽 리더기는 RC522입니다. RC522로 Android HCE/APDU를 처리하는 코드는 실험적입니다.
폰 기종이나 거리, 각도에 따라 결과 보고 APDU까지 안정적으로 왕복하지 못할 수 있습니다.

제품 안정성을 높이려면 PN532 같은 ISO-DEP/APDU 친화적인 NFC 리더로 바꾸는 편이 더 좋습니다.
