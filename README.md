# Muma v2 · Muse Gadget 펌웨어

Meta의 [muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk) ESP32 펌웨어(`esp32/`)에
**SpotPear Muma v2**(`sp-esp32-s3-1.54-muma`, 터치 버전) 보드 포팅을 하나 더한 저장소입니다.
GitHub Actions에서 **ESP-IDF v6.0.3**으로 빌드해 바로 플래시할 수 있는 `.bin`을 만들어 둡니다.

![Muma v2 firmware](https://github.com/kjhliebe/muse-muma-v2/actions/workflows/build.yml/badge.svg)

## 보드 사양

| 항목 | 내용 |
|---|---|
| MCU | ESP32-S3R8 (16 MB flash, 8 MB octal PSRAM) |
| 화면 | ST7789 240×240 IPS, 4선 SPI 40 MHz, 백라이트 GPIO42 (active-low) |
| 터치 | CST816 I2C0x15 (SDA 11 / SCL 7 / RST 6 / INT 12) |
| 오디오 | ES8311 코덱 + NS4150B 앰프(PA GPIO46), MCLK 16 / BCLK 9 / WS 45 / DIN 10 / DOUT 8 |
| 버튼 | BOOT GPIO0 (말하기·페어링 확인), PWR은 하드웨어 전원 |
| LED | RGB GPIO48 (이 펌웨어에서는 사용하지 않음) |
| USB | 칩 내장 USB Serial/JTAG (`303a:1001`) |

핀과 화면 초기화 값은 SpotPear가 xiaozhi-esp32에 올린 보드 지원
(`main/boards/sp-esp32-s3-1.54-muma`)과 제조사 핀 표를 따랐습니다. 보드 코드는
[`esp32/components/muse/boards/board_spotpear_muma_v2.c`](esp32/components/muse/boards/board_spotpear_muma_v2.c),
설정은 [`esp32/devices/sdkconfig.muse-spotpear-muma-v2`](esp32/devices/sdkconfig.muse-spotpear-muma-v2)에 있습니다.

## 펌웨어 받기

* **저장소 안의 빌드 결과물(로그인 불필요)**: [`firmware/muse-gadget-muma-v2.bin`](firmware/muse-gadget-muma-v2.bin)
  — 2026-12-12에 ESP-IDF v6.0.3으로 직접 빌드한 이미지입니다.
* **Release**: <https://github.com/kjhliebe/muse-muma-v2/releases/tag/muma-v2-latest>
  — CI가 한 번 돌면 빌드 이미지가 여기에도 붙습니다.
* **Actions artifact**: `Actions` → 최근 성공한 `Muma v2 firmware` 실행 → `muse-gadget-muma-v2-*` (GitHub 로그인 필요).

## 플래시하기 (Windows)

1. 보드를 USB-C로 PC에 연결합니다. 장치 관리자에 `USB JTAG/serial debug unit`이 보이면 정상입니다.
2. `muse-gadget-muma-v2.bin`을 **0x0** 주소에 씁니다.

   ESP-IDF가 설치되어 있다면:

   ```bat
   esptool.py --chip esp32s3 -p COM5 -b 460800 write_flash 0x0 muse-gadget-muma-v2.bin
   ```

   GUI를 쓰려면 Espressif **Flash Download Tool**에서 ChipType `ESP32-S3`, 주소 `0x0`, 파일 `muse-gadget-muma-v2.bin`으로 쓰면 됩니다.
   개별 이미지로 쓰려면 같은 폴더의 `flash_args` 내용대로
   (`0x0` bootloader.bin, `0x10000` partition-table.bin, `0x1D000` ota_data_initial.bin, `0x20000` muse-gadget.bin) 쓰면 됩니다.
3. 부팅 로그가 보이면 성공입니다. 화면에 `MuseGadget-XXXXXX`와 상태가 뜹니다.

## SDK 토큰 넣기 (페어링 전에 한 번)

Muse 앱과 페어링하려면 <https://gadgets.muse.ai> → Account → SDK tokens에서 받은
`mgst_...` 토큰이 보드에 있어야 합니다. **이 저장소에는 절대 넣지 않습니다**(공개 저장소).

USB 시리얼 콘솔(115200)에서 아래 한 줄을 보내면 NVS에 저장되고 보드가 재시작합니다.

```
>sdk_token=mgst_...
```

정상이면 `@sdk_token ok`가 돌아옵니다. PuTTY·시리얼 모니터 대신 `esptool`과 같은 파이썬으로
한 번에 보내려면:

```bat
python -c "import serial,time;s=serial.Serial('COM5',115200);time.sleep(1);s.write(b'>sdk_token=mgst_...\r\n');time.sleep(2);print(s.read(200))"
```

토큰을 넣은 뒤 Muse 앱에서 기기를 추가하면 화면에 페어링 확인이 뜨고, BOOT를 누르거나 화면의
Confirm을 터치하면 연결됩니다.

## 직접 빌드하기

```sh
git clone https://github.com/kjhliebe/muse-muma-v2.git
cd muse-muma-v2/esp32
. $IDF_PATH/export.sh          # ESP-IDF v6.0.3
tools/muse/board.sh build muma  # -> build-muse-spotpear-muma-v2/
```

같은 내용을 idf.py로 직접:

```sh
idf.py -B build-muse-spotpear-muma-v2 -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-muse-spotpear-muma-v2/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-spotpear-muma-v2" \
  build
idf.py -B build-muse-spotpear-muma-v2 merge-bin   # build-.../merged-binary.bin
```

CI 워크플로는 원래 `.github/workflows/build.yml`에 두는데, 이 저장소를 올린 GitHub 앱(Pickle)에
`Workflows` 쓰기 권한이 없어서 지금은 같은 파일을 [`ci/build.yml`](ci/build.yml)로 올려 두었습니다.
저장소 설정에서 앱 권한을 주거나 GitHub 웹에서 파일을 `.github/workflows/build.yml`로 한 번 옮기면
같은 설정으로 빌드가 돌고, `main`에 올라올 때마다 `muma-v2-latest` 릴리스에 이미지가 붙습니다. 권한이 생겼다면 `ci/enable-workflow.sh`가 그 이동과 푸시를 한 번에 합니다.

## 지금 확인된 것 / 확인하지 못한 것

* 확인됨: ESP-IDF v6.0.3 설정 생성과 빌드(GitHub Actions), 오버레이 설정이 생성된 `sdkconfig`에 그대로 반영되는지, 앱 파티션 크기.
* 확인하지 못함: **실물 보드에서의 동작**. 이 저장소를 만든 쪽에 보드가 없어 화면 색/방향, 터치 좌표,
  스피커·마이크 게인, 페어링은 하드웨어에서 확인하지 않았습니다. 핀맵은 제조사 자료를 따랐으므로
  화면이 뒤집혀 보이거나 어긋나면 `board_spotpear_muma_v2.c`에서 조정하면 됩니다:
  상하 반전은 `esp_lcd_panel_mirror()`, 축 교환은 `esp_lcd_panel_swap_xy()`,
  위아래로 밀려 보이면 `esp_lcd_panel_set_gap(s_panel, 0, 80)` 같은 오프셋,
  터치는 `tp_cfg.flags`의 `mirror_x`/`mirror_y`/`swap_xy`입니다.

## 출처와 라이선스

* 펌웨어: Meta Platforms의 [muse-gadget-sdk](https://github.com/facebookincubator/muse-gadget-sdk), Apache License 2.0 (`LICENSE`).
* 이 저장소는 그 저장소에서 앱(`android/`, `ios/`, `linux/`), Zephyr 포팅(`zephyr/`), 웹 플래셔, 관련 CI를 덜어내고
  Muma v2 보드 포팅만 더했습니다. 나머지 코드와 라이선스는 원본 그대로입니다.
* 보드 핀/초기화: SpotPear의 xiaozhi-esp32 보드 지원과 SpotPear 제품 위키.
