# OV5640 + ST7735 Mini Camera Firmware

This is a separate OV5640 upgrade for the confirmed ST7735 TFT Mini Camera setup. It does not replace the existing `main` branch firmware.

## Camera operation
- Sensor: OV5640 (sensor PID checked at startup)
- Still photo target: QSXGA 2592 x 1944 (5 MP), JPEG quality 6
- Live preview and web stream: VGA 640 x 480, JPEG quality 14
- Two camera framebuffers in PSRAM to help frame delivery during streaming
- The firmware switches JPEG quality and frame size between still-photo and live-preview modes.
- If PSRAM is absent or the OV5640 PID is not detected, high-resolution capture is disabled.
- QSXGA with two buffers is memory-intensive. If camera initialization fails or the stream becomes unstable, change `config.fb_count = 2` to `config.fb_count = 1` in `initCamera()`, or reduce still-photo resolution to UXGA.

## Confirmed ST7735 wiring

| ST7735 | AI Thinker ESP32-CAM |
|---|---:|
| A0 / DC | GPIO 2 |
| SDA / MOSI | GPIO 13 |
| SCK / SCLK | GPIO 14 |
| CS | GPIO 15 |
| RST | GPIO 12 |
| VCC | 3.3 V |
| GND | GND |

Capture button: GPIO 4 to GND (active LOW; GPIO4 also controls the onboard flash LED).

## Before uploading
1. Open `ESP32CAM_Firmware_OV5640_TFT.ino` in Arduino IDE.
2. Fill in Wi-Fi and Gmail placeholders in the sketch. Never commit real credentials to a public repository.
3. Select AI Thinker ESP32-CAM and confirm PSRAM is enabled.
4. Install Adafruit GFX, Adafruit ST7735 and ST7789, TJpg_Decoder, and ESP Mail Client. The ESP32 Arduino core provides `esp_camera`.
5. Upload and open Serial Monitor at 115200 baud. Confirm `CAMERA SENSOR PID: 0x5640`, PSRAM detected, VGA preview, and QSXGA still capture.
6. Test TFT preview, web stream, web capture/Gmail, `/photo` download, and physical button.

## Endpoints
- Dashboard: `http://<ESP32-IP>/`
- Stream: `http://<ESP32-IP>:81/stream`
- Capture/email: `POST http://<ESP32-IP>/capture`
- Still JPEG download: `GET http://<ESP32-IP>/photo`
- Email status: `GET http://<ESP32-IP>/status`

## Focus
More pixels do not fix optical defocus. Remove protective film, clean the lens, test at a suitable distance, and adjust a focusable lens carefully if needed.
