
#include <Arduino.h>
#include "esp_camera.h"
#include <WiFi.h>
#include "esp_http_server.h"

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>
#include <TJpg_Decoder.h>

#include <ESP_Mail_Client.h>

#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

// =====================================================
// 1. WIFI CONFIGURATION
// =====================================================

const char* WIFI_SSID = "YOUR_WIFI_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";

// =====================================================
// 2. GMAIL CONFIGURATION
// =====================================================

#define SENDER_EMAIL "YOUR_SENDER_GMAIL"
#define SENDER_PASSWORD "YOUR_GMAIL_APP_PASSWORD"
#define RECIPIENT_EMAIL "YOUR_RECIPIENT_GMAIL"

#define SMTP_HOST "smtp.gmail.com"
#define SMTP_PORT 465

// =====================================================
// 3. ST7735 TFT CONFIGURATION
// =====================================================

#define TFT_CS    15
#define TFT_DC     2
#define TFT_RST   12
#define TFT_SCLK  14
#define TFT_MOSI  13

// Physical camera button (AI Thinker ESP32-CAM)
#define CAPTURE_BUTTON_PIN 4
#define LONG_PRESS_MS 1500

// Preview orientation: 0=0°, 1=90° clockwise, 2=180°, 3=90° counter-clockwise.
#define TFT_IMAGE_ROTATION 1
#define TFT_IMAGE_FLIP_H 0
#define TFT_IMAGE_FLIP_V 0
// GPIO4 is active-LOW: released=HIGH (flash LED on), pressed=LOW (LED off).
#define BUTTON_ACTIVE_STATE LOW
#define BUTTON_DIAGNOSTICS 1

#define TFT_WIDTH  160
#define TFT_HEIGHT 128

Adafruit_ST7735 tft(TFT_CS, TFT_DC, TFT_RST);
bool tftReady = false;

// =====================================================
// 4. AI THINKER ESP32-CAM PIN CONFIGURATION
// =====================================================

#define PWDN_GPIO_NUM     32
#define RESET_GPIO_NUM    -1
#define XCLK_GPIO_NUM      0
#define SIOD_GPIO_NUM     26
#define SIOC_GPIO_NUM     27

#define Y9_GPIO_NUM       35
#define Y8_GPIO_NUM       34
#define Y7_GPIO_NUM       39
#define Y6_GPIO_NUM       36
#define Y5_GPIO_NUM       21
#define Y4_GPIO_NUM       19
#define Y3_GPIO_NUM       18
#define Y2_GPIO_NUM        5

#define VSYNC_GPIO_NUM    25
#define HREF_GPIO_NUM     23
#define PCLK_GPIO_NUM     22

// =====================================================
// 5. CAMERA SETTINGS
// =====================================================

// Separate settings for smooth live streaming and high-detail still photos.
// JPEG quality: lower number = higher image quality and larger file size.
#define CAMERA_STREAM_RESOLUTION FRAMESIZE_VGA
#define CAMERA_PHOTO_RESOLUTION  FRAMESIZE_QSXGA  // 2592 x 1944 (5 MP target)
#define CAMERA_STREAM_QUALITY 14
#define CAMERA_PHOTO_QUALITY  6

bool highResolutionCaptureEnabled = false;
int16_t jpegCropOffsetX = 0;
int16_t jpegCropOffsetY = 0;

// Camera orientation controls.
// Set both to 1 to correct an upside-down (180-degree) image.
// Set both to 0 for the original orientation.
// Note: ESP32-CAM sensor controls support flip/mirror, not a
// true 90-degree rotation. These settings correct 180 degrees.
#define CAMERA_VFLIP   0
#define CAMERA_HMIRROR 1

// TFT panel orientation (Adafruit_GFX rotation values: 0-3).
#define TFT_ROTATION 1
#define TFT_SPI_HZ 10000000

// Actual JPEG-to-TFT scaling, selected during camera setup.
uint8_t activeJpegScale = 2;

// =====================================================
// 6. HTTP SERVER
// =====================================================

httpd_handle_t camera_httpd = NULL;
httpd_handle_t stream_httpd = NULL;

const char* STREAM_CONTENT_TYPE =
  "multipart/x-mixed-replace;boundary=frame";

const char* STREAM_BOUNDARY =
  "\r\n--frame\r\n";

const char* STREAM_PART =
  "Content-Type: image/jpeg\r\n"
  "Content-Length: %u\r\n\r\n";

// =====================================================
// 7. SYSTEM VARIABLES
// =====================================================

SemaphoreHandle_t cameraMutex;

volatile bool emailSending = false;

// Physical-button capture state
uint8_t* frozenPhoto = NULL;
size_t frozenPhotoSize = 0;
bool photoFrozen = false;
bool emailFromButton = false;
volatile bool buttonEmailResultPending = false;
volatile bool buttonEmailSucceeded = false;

bool buttonRawLast = HIGH;
bool buttonStableState = HIGH;
bool buttonIgnoreUntilRelease = false;
void resumeLiveAfterButtonEmail();
bool startButtonPhotoEmail();
unsigned long buttonDebounceAt = 0;
unsigned long buttonPressedAt = 0;
unsigned long lastButtonDiagnosticAt = 0;

// Retry Wi-Fi connection periodically if the access point disconnects.
unsigned long lastWiFiReconnectAttempt = 0;
const unsigned long WIFI_RECONNECT_INTERVAL = 10000;

portMUX_TYPE statusMux = portMUX_INITIALIZER_UNLOCKED;

char emailStatus[32] = "READY";

struct EmailJob {
  uint8_t* data;
  size_t size;
};

// =====================================================
// 8. UPDATE EMAIL STATUS
// =====================================================

void setEmailStatus(const char* status) {

  portENTER_CRITICAL(&statusMux);

  strncpy(
    emailStatus,
    status,
    sizeof(emailStatus) - 1
  );

  emailStatus[sizeof(emailStatus) - 1] = '\0';

  portEXIT_CRITICAL(&statusMux);
}

// =====================================================
// 9. TFT STATUS DISPLAY
// =====================================================

void showTFT(
  const String& line1,
  const String& line2,
  const String& line3,
  const String& line4
) {
  if (!tftReady) return;

  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(true);
  tft.setTextSize(1);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(4, 4);
  tft.println("ARDUINOTECH ROBOT");
  tft.drawFastHLine(0, 18, TFT_WIDTH, ST77XX_BLUE);

  tft.setTextColor(ST77XX_WHITE);
  tft.setCursor(4, 28); tft.println(line1);
  tft.setCursor(4, 48); tft.println(line2);
  tft.setCursor(4, 68); tft.println(line3);
  tft.setCursor(4, 88); tft.println(line4);
}

// =====================================================
// 10. ST7735 FULL-FRAME JPEG BUFFER
// Decode all JPEG blocks into RAM first, then update the
// TFT once per complete frame. This prevents visible
// block-by-block tearing/flicker during live preview.
// =====================================================

// Keep the two 160x120 RGB565 frame buffers in external PSRAM.
// Static allocation in internal DRAM causes linker overflow on ESP32-CAM.
#define TFT_FRAME_PIXELS (160 * 120)
static uint16_t* tftFrameBuffer = NULL;
static uint16_t* tftDisplayBuffer = NULL;

bool allocateTFTBuffers() {
  if (!psramFound()) {
    Serial.println("ERROR: PSRAM is required for the TFT frame buffers.");
    return false;
  }

  const size_t bufferBytes = TFT_FRAME_PIXELS * sizeof(uint16_t);
  tftFrameBuffer = (uint16_t*)ps_malloc(bufferBytes);
  tftDisplayBuffer = (uint16_t*)ps_malloc(bufferBytes);

  if (tftFrameBuffer == NULL || tftDisplayBuffer == NULL) {
    Serial.println("ERROR: Could not allocate TFT frame buffers in PSRAM.");
    if (tftFrameBuffer != NULL) free(tftFrameBuffer);
    if (tftDisplayBuffer != NULL) free(tftDisplayBuffer);
    tftFrameBuffer = NULL;
    tftDisplayBuffer = NULL;
    return false;
  }

  memset(tftFrameBuffer, 0, bufferBytes);
  memset(tftDisplayBuffer, 0, bufferBytes);
  Serial.printf("TFT buffers allocated in PSRAM: %u bytes\\n",
                (unsigned int)(bufferBytes * 2));
  return true;
}

bool tftJpegCallback(
  int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t* bitmap
) {
  if (!tftReady || tftFrameBuffer == NULL) return false;
  for (uint16_t row = 0; row < h; row++) {
    int16_t dstY = y + row - jpegCropOffsetY;
    if (dstY < 0 || dstY >= 120) continue;
    for (uint16_t col = 0; col < w; col++) {
      int16_t dstX = x + col - jpegCropOffsetX;
      if (dstX >= 0 && dstX < 160) {
        tftFrameBuffer[dstY * 160 + dstX] = bitmap[row * w + col];
      }
    }
  }
  return true;
}

// QVGA (320x240) JPEG is decoded at scale 2 into 160x120.
// Rotate the decoded QVGA preview 90 degrees clockwise.
// Preserve the complete image: fit the rotated 120x160 image
// inside the 160x120 TFT, leaving black bars at left and right.
void transformTFTFrame() {
  if (tftFrameBuffer == NULL || tftDisplayBuffer == NULL) return;

  const int rotatedW = (TFT_IMAGE_ROTATION % 2 == 0) ? 160 : 120;
  const int rotatedH = (TFT_IMAGE_ROTATION % 2 == 0) ? 120 : 160;

  // CROP-TO-FILL: Fill the complete 160x120 display.
  const float scale = max(
    160.0f / rotatedW,
    120.0f / rotatedH
  );

  const float scaledW = rotatedW * scale;
  const float scaledH = rotatedH * scale;

  const float cropX = (scaledW - 160.0f) / 2.0f;
  const float cropY = (scaledH - 120.0f) / 2.0f;

  for (int y = 0; y < 120; y++) {
    for (int x = 0; x < 160; x++) {

      // Destination to rotated-image coordinates.
      int rx = (int)((x + cropX) / scale);
      int ry = (int)((y + cropY) / scale);

      // Independent horizontal and vertical flips.
      if (TFT_IMAGE_FLIP_H) rx = rotatedW - 1 - rx;
      if (TFT_IMAGE_FLIP_V) ry = rotatedH - 1 - ry;

      int sx = rx;
      int sy = ry;

      // Inverse rotation.
      switch (TFT_IMAGE_ROTATION) {
        case 1:
          sx = ry;
          sy = 119 - rx;
          break;

        case 2:
          sx = 159 - rx;
          sy = 119 - ry;
          break;

        case 3:
          sx = 159 - ry;
          sy = rx;
          break;

        default:
          break;
      }

      sx = constrain(sx, 0, 159);
      sy = constrain(sy, 0, 119);

      tftDisplayBuffer[y * 160 + x] =
        tftFrameBuffer[sy * 160 + sx];
    }
  }
}

void drawTFTJpeg(const uint8_t* data, size_t length) {
  if (tftFrameBuffer == NULL || tftDisplayBuffer == NULL) return;
  memset(tftFrameBuffer, 0, TFT_FRAME_PIXELS * sizeof(uint16_t));
  JRESULT result = TJpgDec.drawJpg(0, 0, data, length);
  if (result == JDR_OK) {
    transformTFTFrame();
    tft.drawRGBBitmap(0, 4, tftDisplayBuffer, 160, 120);
  } else {
    Serial.printf("TFT JPEG decode error: %d\\n", (int)result);
  }
}

// =====================================================
// 11. CAMERA INITIALIZATION
// =====================================================

bool initCamera() {

  camera_config_t config = {};
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM;
  config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;

  if (psramFound()) {
    config.frame_size = CAMERA_PHOTO_RESOLUTION;
    config.jpeg_quality = CAMERA_PHOTO_QUALITY;
    config.fb_count = 2;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.grab_mode = CAMERA_GRAB_LATEST;
    Serial.printf("PSRAM DETECTED: %u bytes\n", (unsigned int)ESP.getPsramSize());
  } else {
    config.frame_size = FRAMESIZE_QVGA;
    config.jpeg_quality = 12;
    config.fb_count = 1;
    config.fb_location = CAMERA_FB_IN_DRAM;
    config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
    Serial.println("PSRAM NOT FOUND - HIGH-RESOLUTION CAPTURE DISABLED");
  }

  esp_err_t error = esp_camera_init(&config);
  if (error != ESP_OK) {
    Serial.printf("Camera initialization failed: 0x%x\n", error);
    return false;
  }

  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor == NULL) {
    Serial.println("ERROR: Camera sensor handle is NULL");
    return false;
  }

  Serial.printf("CAMERA SENSOR PID: 0x%04X\n", sensor->id.PID);
  highResolutionCaptureEnabled = psramFound() && (sensor->id.PID == 0x5640);
  if (highResolutionCaptureEnabled) {
    Serial.println("OV5640 DETECTED - QSXGA STILL CAPTURE ENABLED");
  } else {
    Serial.println("OV5640/PSRAM NOT CONFIRMED - USING SAFE PREVIEW CAPTURE MODE");
  }

  sensor->set_vflip(sensor, CAMERA_VFLIP);
  sensor->set_hmirror(sensor, CAMERA_HMIRROR);
  sensor->set_brightness(sensor, 0);
  sensor->set_contrast(sensor, 0);
  sensor->set_saturation(sensor, 0);
  sensor->set_whitebal(sensor, 1);
  sensor->set_awb_gain(sensor, 1);
  sensor->set_exposure_ctrl(sensor, 1);
  sensor->set_gain_ctrl(sensor, 1);

  if (psramFound()) {
    if (sensor->set_framesize(sensor, CAMERA_STREAM_RESOLUTION) == 0) {
      sensor->set_quality(sensor, CAMERA_STREAM_QUALITY);
      delay(200);
      Serial.println("LIVE PREVIEW: VGA 640x480");
      if (highResolutionCaptureEnabled) Serial.println("STILL PHOTO: QSXGA 2592x1944");
    } else {
      Serial.println("WARNING: Could not set VGA preview size");
    }
  }

  Serial.println("CAMERA INITIALIZED");
  return true;
}

// Call these only while cameraMutex is held.
bool switchToPhotoResolution() {
  if (!highResolutionCaptureEnabled) return true;
  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor == NULL || sensor->set_framesize == NULL) return false;
  if (sensor->set_framesize(sensor, CAMERA_PHOTO_RESOLUTION) != 0) return false;
  sensor->set_quality(sensor, CAMERA_PHOTO_QUALITY);
  delay(300);
  return true;
}

void restorePreviewResolution() {
  if (!highResolutionCaptureEnabled) return;
  sensor_t* sensor = esp_camera_sensor_get();
  if (sensor != NULL && sensor->set_framesize != NULL) {
    sensor->set_framesize(sensor, CAMERA_STREAM_RESOLUTION);
    sensor->set_quality(sensor, CAMERA_STREAM_QUALITY);
    delay(150);
  }
}

// =====================================================
// 12. SEND PHOTO THROUGH GMAIL
// =====================================================

bool sendPhotoEmail(
  uint8_t* photoData,
  size_t photoSize
) {

  if (photoData == NULL || photoSize == 0) {
    Serial.println("Invalid photo data");
    return false;
  }

  SMTPSession smtp;

  smtp.debug(1);

  Session_Config session;

  session.server.host_name = SMTP_HOST;
  session.server.port = SMTP_PORT;

  session.login.email = SENDER_EMAIL;
  session.login.password = SENDER_PASSWORD;

  // Gmail port 465: implicit TLS
  session.secure.startTLS = false;

  // Prototype testing only.
  // Configure trusted certificate verification
  // before production deployment.
  session.certificate.verify = false;

  SMTP_Message message;

  message.sender.name = "ArduinoTech Robot";
  message.sender.email = SENDER_EMAIL;

  message.subject =
    "ArduinoTech Robot - Captured Photo";

  message.addRecipient(
    "Robot Owner",
    RECIPIENT_EMAIL
  );

  message.text.content =
    "A photograph was captured using ArduinoTech Robot.";

  message.text.charSet = "utf-8";

  SMTP_Attachment attachment;

  attachment.descr.filename =
    "ArduinoTech_Capture.jpg";

  attachment.descr.mime = "image/jpeg";

  attachment.descr.transfer_encoding =
    Content_Transfer_Encoding::enc_base64;

  attachment.blob.data = photoData;
  attachment.blob.size = photoSize;

  message.addAttachment(attachment);

  Serial.println("Connecting to Gmail...");

  if (!smtp.connect(&session)) {

    Serial.println("SMTP CONNECTION FAILED");
    Serial.println(smtp.errorReason());

    smtp.closeSession();

    return false;
  }

  Serial.println("SMTP CONNECTED");
  Serial.println("Sending photo...");

  bool success = MailClient.sendMail(
    &smtp,
    &message,
    true
  );

  if (success) {

    Serial.println("PHOTO SENT SUCCESSFULLY");

  } else {

    Serial.println("EMAIL FAILED");
    Serial.println(smtp.errorReason());
  }

  smtp.closeSession();

  return success;
}

// =====================================================
// 13. BACKGROUND EMAIL TASK
// =====================================================

void emailTask(void* parameter) {

  EmailJob* job = (EmailJob*)parameter;

  Serial.println("EMAIL TASK STARTED");

  bool success = sendPhotoEmail(
    job->data,
    job->size
  );

  free(job->data);
  delete job;

  if (success) {

    setEmailStatus("PHOTO SENT");

    Serial.println("GMAIL: PHOTO SENT");

  } else {

    setEmailStatus("EMAIL FAILED");

    Serial.println("GMAIL: FAILED");
  }

  emailSending = false;

  if (emailFromButton) {
    buttonEmailSucceeded = success;
    buttonEmailResultPending = true;
    emailFromButton = false;
  }

  vTaskDelete(NULL);
}

// =====================================================
// 14. PHOTO CAPTURE HANDLER
// =====================================================

static esp_err_t capture_handler(httpd_req_t* req) {

  if (emailSending) {

    httpd_resp_set_status(req, "409 Conflict");

    httpd_resp_set_type(req, "application/json");

    httpd_resp_sendstr(
      req,
      "{\"success\":false,\"message\":\"Email already processing\"}"
    );

    return ESP_OK;
  }

  emailSending = true;

  if (
    cameraMutex == NULL ||
    xSemaphoreTake(
      cameraMutex,
      pdMS_TO_TICKS(5000)
    ) != pdTRUE
  ) {

    emailSending = false;

    httpd_resp_set_status(req, "503 Service Unavailable");

    httpd_resp_set_type(req, "application/json");

    httpd_resp_sendstr(
      req,
      "{\"success\":false,\"message\":\"Camera busy\"}"
    );

    return ESP_OK;
  }

  if (!switchToPhotoResolution()) {
    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);
    emailSending = false;
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  camera_fb_t* fb = esp_camera_fb_get();

  if (fb == NULL) {

    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);

    emailSending = false;

    httpd_resp_send_500(req);

    return ESP_OK;
  }

  size_t photoSize = fb->len;

  uint8_t* photoCopy =
    (uint8_t*)ps_malloc(photoSize);

  if (photoCopy == NULL) {
    photoCopy = (uint8_t*)malloc(photoSize);
  }

  if (photoCopy != NULL) {

    memcpy(
      photoCopy,
      fb->buf,
      photoSize
    );
  }

  Serial.printf("STILL PHOTO: %ux%u, %u bytes\n",
                (unsigned int)fb->width, (unsigned int)fb->height,
                (unsigned int)photoSize);
  esp_camera_fb_return(fb);
  restorePreviewResolution();

  xSemaphoreGive(cameraMutex);

  if (photoCopy == NULL) {

    emailSending = false;

    httpd_resp_set_status(req, "500 Internal Server Error");

    httpd_resp_set_type(req, "application/json");

    httpd_resp_sendstr(
      req,
      "{\"success\":false,\"message\":\"Memory allocation failed\"}"
    );

    return ESP_OK;
  }

  Serial.printf(
    "PHOTO CAPTURED: %u bytes\n",
    (unsigned int)photoSize
  );

  EmailJob* job = new EmailJob;

  if (job == NULL) {

    free(photoCopy);

    emailSending = false;

    httpd_resp_send_500(req);

    return ESP_OK;
  }

  job->data = photoCopy;
  job->size = photoSize;

  setEmailStatus("SENDING");

  BaseType_t result = xTaskCreate(
    emailTask,
    "EmailTask",
    12288,
    job,
    1,
    NULL
  );

  if (result != pdPASS) {

    free(photoCopy);
    delete job;

    emailSending = false;

    setEmailStatus("TASK FAILED");

    httpd_resp_send_500(req);

    return ESP_OK;
  }

  httpd_resp_set_type(req, "application/json");

  httpd_resp_sendstr(
    req,
    "{\"success\":true,\"message\":\"Photo captured. Sending to Gmail...\"}"
  );

  return ESP_OK;
}

// =====================================================
// 14A. PHOTO DOWNLOAD HANDLER (ANDROID APP)
// =====================================================
static esp_err_t photo_handler(httpd_req_t* req) {
  if (cameraMutex == NULL ||
      xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(5000)) != pdTRUE) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "Camera busy");
  }

  if (!switchToPhotoResolution()) {
    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  camera_fb_t* fb = esp_camera_fb_get();
  if (fb == NULL) {
    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);
    httpd_resp_send_500(req);
    return ESP_OK;
  }

  Serial.printf("DOWNLOAD PHOTO: %ux%u, %u bytes\n",
                (unsigned int)fb->width, (unsigned int)fb->height,
                (unsigned int)fb->len);
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t result = httpd_resp_send(req, (const char*)fb->buf, fb->len);
  esp_camera_fb_return(fb);
  restorePreviewResolution();
  xSemaphoreGive(cameraMutex);
  return result;
}

// =====================================================
// 15. EMAIL STATUS HANDLER
// =====================================================

static esp_err_t status_handler(httpd_req_t* req) {

  char currentStatus[32];

  portENTER_CRITICAL(&statusMux);

  strncpy(
    currentStatus,
    emailStatus,
    sizeof(currentStatus)
  );

  portEXIT_CRITICAL(&statusMux);

  char json[100];

  snprintf(
    json,
    sizeof(json),
    "{\"status\":\"%s\",\"sending\":%s}",
    currentStatus,
    emailSending ? "true" : "false"
  );

  httpd_resp_set_type(req, "application/json");

  httpd_resp_sendstr(req, json);

  return ESP_OK;
}

// =====================================================
// 16. MAIN WEB DASHBOARD
// =====================================================

static esp_err_t index_handler(httpd_req_t* req) {

  const char* html = R"rawliteral(

<!DOCTYPE html>

<html lang="en">

<head>

<meta charset="UTF-8">

<meta name="viewport"
content="width=device-width, initial-scale=1">

<title>ArduinoTech Robot</title>

<style>

* {
  box-sizing: border-box;
}

body {

  margin: 0;

  padding: 20px;

  background: #111827;

  color: white;

  font-family: Arial, sans-serif;

  text-align: center;
}

h1 {

  color: #38bdf8;

  margin-top: 35px;

  font-size: 27px;
}

h3 {

  font-weight: normal;

  margin-top: 30px;
}

.camera {

  width: 100%;

  max-width: 700px;

  border: 4px solid #38bdf8;

  border-radius: 18px;

  background: black;

  margin-top: 10px;
}

.status {

  color: #22c55e;

  margin-top: 25px;

  font-size: 18px;
}

.capture {

  width: 90%;

  max-width: 400px;

  padding: 17px;

  margin-top: 30px;

  background: #0284c7;

  border: none;

  border-radius: 12px;

  color: white;

  font-size: 18px;

  font-weight: bold;

  cursor: pointer;
}

.capture:disabled {

  background: #64748b;

  cursor: wait;
}

.result {

  margin-top: 20px;

  font-size: 15px;

  color: #facc15;

  min-height: 25px;
}

.info {

  color: #94a3b8;

  font-size: 13px;

  margin-top: 30px;
}

</style>

</head>

<body>

<h1>ARDUINOTECH ROBOT</h1>

<h3>ESP32-CAM LIVE VIDEO</h3>

<img
  id="camera"
  class="camera"
  alt="Camera stream">

<div class="status" id="cameraStatus">

CAMERA STREAM ACTIVE

</div>

<button
  class="capture"
  id="captureButton"
  onclick="capturePhoto()">

  📸 CAPTURE PHOTO

</button>

<div class="result" id="result">

Ready to capture

</div>

<div class="info">

Gmail photo delivery enabled

</div>

<script>

const camera =
  document.getElementById("camera");

const button =
  document.getElementById("captureButton");

const result =
  document.getElementById("result");

const cameraStatus =
  document.getElementById("cameraStatus");

const host = window.location.hostname;
camera.src =
  "http://" + host + ":81/stream";
let polling = false;

camera.onerror = function() {

  cameraStatus.innerText =
    "CAMERA STREAM DISCONNECTED";

  cameraStatus.style.color = "#ef4444";
};

camera.onload = function() {

  cameraStatus.innerText =
    "CAMERA STREAM ACTIVE";

  cameraStatus.style.color = "#22c55e";
};

async function capturePhoto() {

  if (button.disabled) return;

  button.disabled = true;

  button.innerText = "CAPTURING PHOTO...";

  result.innerText =
    "Capturing photograph...";

  try {

    const response = await fetch("/capture", {
      method: "POST"
    });

    const data = await response.json();

    if (!response.ok || !data.success) {

      throw new Error(
        data.message || "Capture failed"
      );
    }

    result.innerText =
      "✓ Photo captured. Sending to Gmail...";

    button.innerText = "PHOTO CAPTURED";

    polling = true;

    checkEmailStatus();

  } catch(error) {

    result.innerText =
      "✗ " + error.message;

    button.disabled = false;

    button.innerText = "📸 CAPTURE PHOTO";
  }
}

async function checkEmailStatus() {

  if (!polling) return;

  try {

    const response = await fetch(
      "/status?t=" + Date.now(),
      { cache: "no-store" }
    );

    const data = await response.json();

    if (data.status === "PHOTO SENT") {

      result.innerText =
        "✓ PHOTO SUCCESSFULLY SENT TO GMAIL!";

      polling = false;

      button.disabled = false;

      button.innerText = "📸 CAPTURE PHOTO";

      return;
    }

    if (
      data.status === "EMAIL FAILED" ||
      data.status === "TASK FAILED"
    ) {

      result.innerText =
        "✗ " + data.status +
        ". Check Serial Monitor.";

      polling = false;

      button.disabled = false;

      button.innerText = "📸 CAPTURE PHOTO";

      return;
    }

    result.innerText =
      "Sending photo to Gmail...";

  } catch(error) {

    result.innerText =
      "Checking email status...";

  }

  setTimeout(checkEmailStatus, 2000);
}

</script>

</body>

</html>

)rawliteral";

  httpd_resp_set_type(req, "text/html");

  httpd_resp_set_hdr(
    req,
    "Cache-Control",
    "no-store"
  );

  return httpd_resp_send(
    req,
    html,
    HTTPD_RESP_USE_STRLEN
  );
}

// =====================================================
// 17. LIVE CAMERA STREAM HANDLER
// =====================================================

static esp_err_t stream_handler(httpd_req_t* req) {

  char part_buf[64];

  esp_err_t res = httpd_resp_set_type(
    req,
    STREAM_CONTENT_TYPE
  );

  if (res != ESP_OK) return res;

  httpd_resp_set_hdr(
    req,
    "Access-Control-Allow-Origin",
    "*"
  );

  httpd_resp_set_hdr(
    req,
    "Cache-Control",
    "no-store"
  );

  while (true) {

    if (
      cameraMutex == NULL ||
      xSemaphoreTake(
        cameraMutex,
        pdMS_TO_TICKS(1000)
      ) != pdTRUE
    ) {
      res = ESP_FAIL;
      break;
    }

    // Lock only while obtaining the camera frame.
    // NEVER hold cameraMutex during slow Wi-Fi transmission:
    // the TFT preview needs to obtain its own frames too.
    camera_fb_t* fb = esp_camera_fb_get();
    xSemaphoreGive(cameraMutex);

    if (fb == NULL) {
      res = ESP_FAIL;
      break;
    }

    res = httpd_resp_send_chunk(
      req,
      STREAM_BOUNDARY,
      strlen(STREAM_BOUNDARY)
    );

    if (res == ESP_OK) {

      size_t headerLength = snprintf(
        part_buf,
        sizeof(part_buf),
        STREAM_PART,
        fb->len
      );

      res = httpd_resp_send_chunk(
        req,
        part_buf,
        headerLength
      );
    }

    if (res == ESP_OK) {

      res = httpd_resp_send_chunk(
        req,
        (const char*)fb->buf,
        fb->len
      );
    }

    // Return the frame after sending; cameraMutex is not held
    // because this is a driver buffer operation, not network I/O.
    esp_camera_fb_return(fb);

    if (res != ESP_OK) {
      break;
    }
  }

  return res;
}

// =====================================================
// 18. START WEB SERVERS
// =====================================================

void startCameraServer() {

  // Main dashboard server

  httpd_config_t config =
    HTTPD_DEFAULT_CONFIG();

  config.server_port = 80;
  config.ctrl_port = 32768;

  config.max_uri_handlers = 5;

  config.lru_purge_enable = true;

  httpd_uri_t index_uri = {
    .uri = "/",
    .method = HTTP_GET,
    .handler = index_handler,
    .user_ctx = NULL
  };

  httpd_uri_t capture_uri = {
    .uri = "/capture",
    .method = HTTP_POST,
    .handler = capture_handler,
    .user_ctx = NULL
  };

  httpd_uri_t photo_uri = {
    .uri = "/photo",
    .method = HTTP_GET,
    .handler = photo_handler,
    .user_ctx = NULL
  };

  httpd_uri_t status_uri = {
    .uri = "/status",
    .method = HTTP_GET,
    .handler = status_handler,
    .user_ctx = NULL
  };

  if (httpd_start(&camera_httpd, &config) == ESP_OK) {

    httpd_register_uri_handler(
      camera_httpd,
      &index_uri
    );

    httpd_register_uri_handler(
      camera_httpd,
      &capture_uri
    );

    httpd_register_uri_handler(
      camera_httpd,
      &status_uri
    );

    httpd_register_uri_handler(
      camera_httpd,
      &photo_uri
    );

    Serial.println("DASHBOARD SERVER STARTED");
  }

  // Camera stream server

  httpd_config_t streamConfig =
    HTTPD_DEFAULT_CONFIG();

  streamConfig.server_port = 81;
  streamConfig.ctrl_port = 32769;

  streamConfig.max_uri_handlers = 2;

  streamConfig.lru_purge_enable = true;

  httpd_uri_t stream_uri = {
    .uri = "/stream",
    .method = HTTP_GET,
    .handler = stream_handler,
    .user_ctx = NULL
  };

  if (
    httpd_start(
      &stream_httpd,
      &streamConfig
    ) == ESP_OK
  ) {

    httpd_register_uri_handler(
      stream_httpd,
      &stream_uri
    );

    Serial.println("CAMERA STREAM SERVER STARTED");
  }
}

// =====================================================
// 19. ST7735 LIVE CAMERA PREVIEW
// =====================================================

void showLiveTFT() {
  if (!tftReady || cameraMutex == NULL) return;

  // Briefly lock only to acquire a frame. The app stream no
  // longer holds this mutex while transmitting over Wi-Fi.
  if (xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(100)) != pdTRUE) {
    return;
  }

  camera_fb_t* fb = esp_camera_fb_get();
  xSemaphoreGive(cameraMutex);

  if (fb == NULL) {
    return;
  }

  if (fb->format == PIXFORMAT_JPEG) {
    TJpgDec.setJpgScale(fb->width >= 640 ? 4 : 2);
    jpegCropOffsetX = 0;
    jpegCropOffsetY = 0;
    drawTFTJpeg(fb->buf, fb->len);
  } else {
    Serial.println("TFT: frame is not JPEG");
  }

  esp_camera_fb_return(fb);
}


// =====================================================
// 19A. PHYSICAL BUTTON PHOTO WORKFLOW
// Long press in LIVE mode (>= 1.5 seconds): capture and freeze.
// Short press while frozen: send the frozen image to Gmail.
// After the email task finishes, return to live mode and re-arm the button.
// =====================================================

void showFrozenPhoto() {
  if (frozenPhoto == NULL || frozenPhotoSize == 0) return;

  const uint8_t frozenScale = highResolutionCaptureEnabled ? 8 : 4;
  TJpgDec.setJpgScale(frozenScale);
  jpegCropOffsetX = highResolutionCaptureEnabled ? 20 : 0;
  jpegCropOffsetY = highResolutionCaptureEnabled ? 15 : 0;
  if (tftFrameBuffer == NULL || tftDisplayBuffer == NULL) return;
  memset(tftFrameBuffer, 0, TFT_FRAME_PIXELS * sizeof(uint16_t));
  JRESULT result = TJpgDec.drawJpg(
    0, 0, frozenPhoto, frozenPhotoSize
  );
  jpegCropOffsetX = 0;
  jpegCropOffsetY = 0;
  TJpgDec.setJpgScale(4);

  if (result == JDR_OK) {
    transformTFTFrame();
    tft.drawRGBBitmap(0, 4, tftDisplayBuffer, 160, 120);
    tft.fillRect(0, 108, 160, 20, ST77XX_BLACK);
    tft.setTextSize(1);
    tft.setTextColor(ST77XX_YELLOW);
    tft.setCursor(3, 114);
    tft.print("PHOTO FROZEN");
  } else {
    Serial.printf("Captured photo decode error: %d\\n", (int)result);
    showTFT("PHOTO DECODE ERROR", "Please capture", "again", "");
  }
}

bool capturePhysicalPhoto() {
  if (emailSending || cameraMutex == NULL) return false;

  if (xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(3000)) != pdTRUE) {
    showTFT("CAMERA BUSY", "Please try again", "", "");
    return false;
  }

  if (!switchToPhotoResolution()) {
    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);
    showTFT("CAMERA ERROR", "Photo mode failed", "", "");
    return false;
  }

  camera_fb_t* fb = esp_camera_fb_get();
  if (fb == NULL) {
    restorePreviewResolution();
    xSemaphoreGive(cameraMutex);
    showTFT("CAPTURE FAILED", "No camera frame", "", "");
    return false;
  }

  Serial.printf("BUTTON STILL: %ux%u\n",
                (unsigned int)fb->width, (unsigned int)fb->height);
  uint8_t* copy = (uint8_t*)ps_malloc(fb->len);
  if (copy == NULL) copy = (uint8_t*)malloc(fb->len);

  if (copy != NULL) {
    memcpy(copy, fb->buf, fb->len);
  }

  size_t copiedSize = fb->len;
  esp_camera_fb_return(fb);
  restorePreviewResolution();
  xSemaphoreGive(cameraMutex);

  if (copy == NULL) {
    showTFT("MEMORY ERROR", "Could not save", "photo", "");
    return false;
  }

  if (frozenPhoto != NULL) free(frozenPhoto);
  frozenPhoto = copy;
  frozenPhotoSize = copiedSize;
  photoFrozen = true;

  Serial.printf("BUTTON PHOTO CAPTURED: %u bytes\\n",
                (unsigned int)frozenPhotoSize);
  showFrozenPhoto();
  Serial.println("PHOTO FROZEN: AUTOMATICALLY SENDING TO GMAIL");

  // Start Gmail immediately after a successful capture; no second button press.
  if (!startButtonPhotoEmail()) {
    Serial.println("BUTTON ERROR: AUTO EMAIL COULD NOT START - RESUMING LIVE PREVIEW");
    resumeLiveAfterButtonEmail();
  }
  return true;
}

bool startButtonPhotoEmail() {
  if (!photoFrozen || frozenPhoto == NULL || frozenPhotoSize == 0) {
    showTFT("NO PHOTO", "Capture first", "", "");
    return false;
  }

  if (WiFi.status() != WL_CONNECTED) {
    tft.fillRect(0, 108, 160, 20, ST77XX_BLACK);
    tft.setTextColor(ST77XX_RED);
    tft.setCursor(3, 114);
    tft.print("WIFI DISCONNECTED");
    return false;
  }

  if (emailSending) return false;

  uint8_t* emailCopy = (uint8_t*)ps_malloc(frozenPhotoSize);
  if (emailCopy == NULL) emailCopy = (uint8_t*)malloc(frozenPhotoSize);

  if (emailCopy == NULL) {
    tft.fillRect(0, 108, 160, 20, ST77XX_BLACK);
    tft.setTextColor(ST77XX_RED);
    tft.setCursor(3, 114);
    tft.print("EMAIL MEMORY ERROR");
    return false;
  }

  memcpy(emailCopy, frozenPhoto, frozenPhotoSize);

  EmailJob* job = new EmailJob;
  if (job == NULL) {
    free(emailCopy);
    return false;
  }

  job->data = emailCopy;
  job->size = frozenPhotoSize;

  emailSending = true;
  emailFromButton = true;
  buttonEmailResultPending = false;
  setEmailStatus("SENDING");

  BaseType_t result = xTaskCreate(
    emailTask,
    "ButtonEmailTask",
    12288,
    job,
    1,
    NULL
  );

  if (result != pdPASS) {
    free(emailCopy);
    delete job;
    emailSending = false;
    emailFromButton = false;
    setEmailStatus("TASK FAILED");
    return false;
  }

  tft.fillRect(0, 108, 160, 20, ST77XX_BLACK);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(3, 114);
  tft.print("SENDING TO GMAIL...");
  Serial.println("BUTTON: SENDING FROZEN PHOTO TO GMAIL");
  return true;
}

void processPhysicalButton() {
  const bool rawState = digitalRead(CAPTURE_BUTTON_PIN);
  const unsigned long now = millis();
#if BUTTON_DIAGNOSTICS
  if (now - lastButtonDiagnosticAt >= 500) {
    lastButtonDiagnosticAt = now;
    Serial.printf("GPIO%d raw=%s pressed=%s\\n", CAPTURE_BUTTON_PIN,
                  rawState == HIGH ? "HIGH" : "LOW",
                  rawState == BUTTON_ACTIVE_STATE ? "YES" : "NO");
  }
#endif

  // After an email operation, ignore any button state already in progress.
  // This prevents a held/stale press from leaving the button state machine stuck.
  if (buttonIgnoreUntilRelease) {
    if (rawState == HIGH) {
      buttonIgnoreUntilRelease = false;
      buttonRawLast = HIGH;
      buttonStableState = HIGH;
      buttonPressedAt = 0;
      buttonDebounceAt = now;
      Serial.println("BUTTON: RE-ARMED - READY FOR NEXT CAPTURE");
    } else {
      buttonRawLast = LOW;
      buttonStableState = LOW;
      buttonDebounceAt = now;
    }
    return;
  }

  if (rawState != buttonRawLast) {
    buttonRawLast = rawState;
    buttonDebounceAt = now;
  }
  if ((now - buttonDebounceAt) < 40) return;
  if (rawState == buttonStableState) return;

  buttonStableState = rawState;
  if (buttonStableState == BUTTON_ACTIVE_STATE) {
    buttonPressedAt = now;
    Serial.println("BUTTON GPIO4: DOWN");
    return;
  }

  const unsigned long heldFor = now - buttonPressedAt;
  const bool longPress = heldFor >= LONG_PRESS_MS;
  Serial.printf("BUTTON GPIO4: UP after %lu ms (%s)\\n",
                heldFor, longPress ? "LONG" : "SHORT");

  if (!photoFrozen) {
    if (longPress) {
      Serial.println("BUTTON ACTION: CAPTURE AND FREEZE");
      if (!capturePhysicalPhoto()) {
        Serial.println("BUTTON ERROR: CAPTURE FAILED - LIVE PREVIEW CONTINUES");
        photoFrozen = false;
      }
    } else {
      Serial.println("BUTTON ACTION: SHORT PRESS IGNORED - HOLD TO CAPTURE");
    }
    return;
  }

  // A frozen photo is sent automatically by capturePhysicalPhoto().
  // Ignore further button actions until the email task completes.
  if (emailSending) {
    Serial.println("BUTTON ACTION: IGNORED - AUTOMATIC EMAIL IN PROGRESS");
  } else {
    Serial.println("BUTTON ACTION: IGNORED - PHOTO IS FROZEN");
  }
}

void resumeLiveAfterButtonEmail() {
  // The email task owns a separate image copy, so the frozen image can be freed.
  photoFrozen = false;
  if (frozenPhoto != NULL) {
    free(frozenPhoto);
    frozenPhoto = NULL;
  }
  frozenPhotoSize = 0;

  // Re-arm immediately if the button is already released.
  // Only wait for release when the button is physically still being held.
  const bool currentButtonState = digitalRead(CAPTURE_BUTTON_PIN);
  buttonIgnoreUntilRelease = (currentButtonState == BUTTON_ACTIVE_STATE);
  buttonRawLast = currentButtonState;
  buttonStableState = currentButtonState;
  buttonPressedAt = 0;
  buttonDebounceAt = millis();

  Serial.println(buttonIgnoreUntilRelease
    ? "BUTTON: WAITING FOR RELEASE BEFORE RE-ARM"
    : "BUTTON: RE-ARMED - READY FOR NEXT CAPTURE");
}

void showButtonEmailResult() {
  if (!buttonEmailResultPending) return;

  buttonEmailResultPending = false;
  if (buttonEmailSucceeded) {
    Serial.println("BUTTON EMAIL RESULT: SUCCESS - RESUMING LIVE PREVIEW");
  } else {
    Serial.println("BUTTON EMAIL RESULT: FAILED - RESUMING LIVE PREVIEW");
  }

  // Resume live preview after either success or failure, then re-arm the button.
  resumeLiveAfterButtonEmail();
}

// =====================================================
// 20. SETUP
// =====================================================

void setup() {

  Serial.begin(115200);

  // GPIO4 button wiring: connect the push button between GPIO4 and GND.
  // Internal pull-up means released=HIGH, pressed=LOW; no external
  // resistor is required. GPIO4 also drives the onboard flash LED.
  pinMode(CAPTURE_BUTTON_PIN, INPUT_PULLUP);
  buttonRawLast = digitalRead(CAPTURE_BUTTON_PIN);
  buttonStableState = buttonRawLast;
  buttonDebounceAt = millis();

  delay(1000);

  Serial.println();
  Serial.println("==============================");
  Serial.println("ARDUINOTECH ROBOT");
  Serial.println("==============================");

  // Create camera mutex

  cameraMutex = xSemaphoreCreateMutex();

  if (cameraMutex == NULL) {

    Serial.println("CAMERA MUTEX FAILED");

    while (true) {
      delay(1000);
    }
  }

  // ST7735 initialization: exact settings confirmed
  // by the user's working standalone TFT test.
  SPI.begin(TFT_SCLK, -1, TFT_MOSI, TFT_CS);
  tft.initR(INITR_BLACKTAB);
  tft.setRotation(TFT_ROTATION);
  tft.setSPISpeed(TFT_SPI_HZ);  // Stable 10 MHz TFT SPI
  tft.fillScreen(ST77XX_BLACK);
  tftReady = true;

  showTFT(
    "System Starting",
    "Please wait...",
    "Camera: WAITING",
    "ROBOT: STARTING"
  );

  Serial.println("ST7735 TFT READY");
  delay(1000);

  // Allocate TFT frame buffers from PSRAM before camera initialization.
  if (!allocateTFTBuffers()) {
    showTFT("PSRAM ERROR", "TFT buffers", "allocation failed", "Check PSRAM");
    while (true) delay(1000);
  }

  // Camera initialization

  showTFT(
    "Camera Starting",
    "Initializing...",
    "Please wait",
    "ROBOT: STARTING"
  );

  if (!initCamera()) {

    showTFT(
      "Camera ERROR",
      "Check camera",
      "Initialization",
      "FAILED"
    );

    while (true) {
      delay(1000);
    }
  }

  // Adafruit_GFX drawRGBBitmap expects the decoder's
  // RGB565 data in its normal order; keep swapping disabled.
  TJpgDec.setSwapBytes(false);
  TJpgDec.setJpgScale(4);
  TJpgDec.setCallback(tftJpegCallback);

  // WiFi initialization

  WiFi.mode(WIFI_STA);

  WiFi.setSleep(false);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD
  );

  showTFT(
    "Camera: READY",
    "WiFi CONNECTING",
    "Please wait...",
    "ROBOT: STARTING"
  );

  Serial.print("Connecting to WiFi");

  int attempts = 0;

  while (
    WiFi.status() != WL_CONNECTED &&
    attempts < 40
  ) {

    delay(500);

    Serial.print(".");

    attempts++;
  }

  Serial.println();

  if (WiFi.status() != WL_CONNECTED) {

    Serial.println("WIFI CONNECTION FAILED");

    showTFT(
      "Camera: READY",
      "WiFi: FAILED",
      "Check password",
      "ROBOT: OFFLINE"
    );

    return;
  }

  Serial.println("WIFI CONNECTED");

  // Time synchronization for TLS
  // The SMTP certificate verification is
  // disabled in this prototype.

  configTime(
    0,
    0,
    "pool.ntp.org",
    "time.google.com"
  );

  IPAddress ip = WiFi.localIP();

  Serial.print("IP ADDRESS: ");
  Serial.println(ip);

  // Start HTTP servers

  startCameraServer();

  // OLED network status

  showTFT(
    "Camera: READY",
    "WiFi: CONNECTED",
    ip.toString(),
    "ROBOT: READY"
  );

  Serial.println("==============================");

  Serial.println("ARDUINOTECH ROBOT READY");

  Serial.print("DASHBOARD: http://");
  Serial.println(ip);

  Serial.print("STREAM: http://");
  Serial.print(ip);
  Serial.println(":81/stream");

  delay(3000);

  showTFT(
    "LIVE CAMERA",
    "Starting preview",
    "",
    ""
  );
}

// =====================================================
// 21. MAIN LOOP
// =====================================================

void loop() {

  processPhysicalButton();
  showButtonEmailResult();

  if (WiFi.status() != WL_CONNECTED) {

    if (millis() - lastWiFiReconnectAttempt >= WIFI_RECONNECT_INTERVAL) {
      lastWiFiReconnectAttempt = millis();
      Serial.println("WiFi disconnected. Attempting to reconnect...");
      WiFi.reconnect();

      if (!photoFrozen) {
        showTFT(
          "Camera: READY",
          "WiFi: RECONNECTING",
          "Please wait...",
          "ROBOT: OFFLINE"
        );
      }
    }

    delay(10);
    return;
  }

  // Keep the captured photo on screen until the button tells us
  // to resume live preview. Do not overwrite the frozen frame.
  if (!photoFrozen) {
    showLiveTFT();
  }

  delay(5);
}