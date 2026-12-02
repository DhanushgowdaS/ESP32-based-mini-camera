# OV5640 + ST7735 Mini Camera Firmware

This is a separate OV5640 upgrade for the confirmed ST7735 TFT Mini Camera setup. It does not replace the existing `main` branch firmware.

## Camera operation
- Sensor: OV5640 (sensor PID checked at startup)
- Still photo: UXGA 1600 x 1200 (2 MP), JPEG quality 8
- Live preview and web stream: VGA 640 x 480
- One camera framebuffer in PSRAM for large JPEG captures
- If PSRAM is absent or the OV5640 PID is not detected, high-resolution capture is disabled.
- 5 MP QSXGA is intentionally not enabled until the board's PSRAM and complete capture/email workflow have been tested.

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
5. Upload and open Serial Monitor at 115200 baud. Confirm `CAMERA SENSOR PID: 0x5640`, PSRAM detected, VGA preview, and UXGA still capture.
6. Test TFT preview, web stream, web capture/Gmail, `/photo` download, and physical button.

## Endpoints
- Dashboard: `http://<ESP32-IP>/`
- Stream: `http://<ESP32-IP>:81/stream`
- Capture/email: `POST http://<ESP32-IP>/capture`
- Still JPEG download: `GET http://<ESP32-IP>/photo`
- Email status: `GET http://<ESP32-IP>/status`

## Focus
More pixels do not fix optical defocus. Remove protective film, clean the lens, test at a suitable distance, and adjust a focusable lens carefully if needed.
