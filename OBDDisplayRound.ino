#include <lvgl.h>
#include <LovyanGFX.hpp>
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

// Backlight GPIO (Geekble ESP32-C3 GC9A01)
#define GFX_BL 3

static const uint32_t screenWidth  = 240;
static const uint32_t screenHeight = 240;

// Dubbele buffer: 2 * 240 * 30 * 2 bytes ≈ 28.8 KB (veilig op ESP32-C3)
#define BUF_SIZE 30
static lv_disp_draw_buf_t draw_buf;
static lv_color_t buf[2][screenWidth * BUF_SIZE];

// Font-fallback als LV_FONT_MONTSERRAT_28 in lv_conf.h nog uitstaat
#if defined(LV_FONT_MONTSERRAT_28) && LV_FONT_MONTSERRAT_28
  #define OBD_VALUE_FONT (&lv_font_montserrat_28)
#else
  #define OBD_VALUE_FONT (&lv_font_montserrat_14)
#endif

// Netwerk-instellingen (OBDSniffer AP)
const char* ssid      = "OBDSniffer";
const char* password  = "";
const char* serverIp  = "192.168.4.1";
const char* configUrl = "/monitor.html";
const char* dataUrl   = "/get-value";

// Dynamische variabelen (worden gevuld via de redirect)
String gaugeLabel    = "Temperatuur";
float  gaugeMin      = -48.0f;
float  gaugeMax      = 200.0f;
int    gaugeInterval = 500;

class LGFX : public lgfx::LGFX_Device {
private:
    lgfx::Panel_GC9A01 _panel_instance;
    lgfx::Bus_SPI      _bus_instance;

public:
    LGFX(void) {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_host    = SPI2_HOST;
            cfg.spi_mode    = 0;
            cfg.freq_write  = 40000000;
            cfg.freq_read   = 20000000;
            cfg.spi_3wire   = true;
            cfg.use_lock    = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk    = 6;
            cfg.pin_mosi    = 7;
            cfg.pin_miso    = -1;
            cfg.pin_dc      = 2;
            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }
        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs           = 10;
            cfg.pin_rst          = -1;
            cfg.pin_busy         = -1;
            cfg.memory_width     = 240;
            cfg.memory_height    = 240;
            cfg.panel_width      = 240;
            cfg.panel_height     = 240;
            cfg.offset_x         = 0;
            cfg.offset_y         = 0;
            cfg.offset_rotation  = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits  = 1;
            cfg.readable         = false;
            cfg.invert           = true;
            cfg.rgb_order        = false;
            cfg.dlen_16bit       = false;
            cfg.bus_shared       = false;
            _panel_instance.config(cfg);
        }
        setPanel(&_panel_instance);
    }
};

LGFX tft;

// LVGL UI-elementen
static lv_obj_t *ui_gauge;
static lv_obj_t *ui_value_label;
static lv_obj_t *ui_label_text;
static lv_obj_t *ui_status_label;

// Stabiele flush zonder DMA-race
void my_disp_flush(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *color_p) {
    uint32_t w = area->x2 - area->x1 + 1;
    uint32_t h = area->y2 - area->y1 + 1;

    tft.waitDMA();
    tft.startWrite();
    tft.setAddrWindow(area->x1, area->y1, w, h);
    tft.pushImage(area->x1, area->y1, w, h, reinterpret_cast<lgfx::rgb565_t *>(color_p));
    tft.endWrite();

    lv_disp_flush_ready(disp);
}

String getUrl(const char* page) {
    return String("http://") + serverIp + page;
}

void parseConfigFromUrl(String url) {
    auto getParam = [&](String key) -> String {
        int start = url.indexOf(key + "=");
        if (start == -1) return "";
        start += key.length() + 1;
        int end = url.indexOf("&", start);
        return (end == -1) ? url.substring(start) : url.substring(start, end);
    };

    String rawLabel = getParam("label");
    String rawMax   = getParam("max");
    String rawMin   = getParam("min");
    String rawMs    = getParam("ms");

    if (rawLabel != "") {
        gaugeLabel = rawLabel;
        gaugeLabel.replace("%20", " ");
        gaugeLabel.replace("+", " ");
    }
    if (rawMax != "") gaugeMax = rawMax.toFloat();
    if (rawMin != "") gaugeMin = rawMin.toFloat();
    if (rawMs != "") {
        gaugeInterval = rawMs.toInt();
        if (gaugeInterval < 50) gaugeInterval = 500;
    }

    Serial.printf("Config -> Label: %s | Min: %.1f | Max: %.1f | ms: %d\n",
                  gaugeLabel.c_str(), gaugeMin, gaugeMax, gaugeInterval);
}

void fetchConfigViaRedirect() {
    HTTPClient http;
    http.setTimeout(2500);
    http.begin(getUrl(configUrl));
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);

    int httpCode = http.GET();
    String finalUrl = "";

    if (httpCode == 301 || httpCode == 302) {
        finalUrl = http.getLocation();
    } else if (httpCode == 200) {
        finalUrl = configUrl;
    }

    Serial.println("final URL: " + finalUrl);
    http.end();

    if (finalUrl.length() > 0) {
        parseConfigFromUrl(finalUrl);
    } else {
        Serial.printf("Fout bij ophalen config. Code: %d\n", httpCode);
    }
}

static void build_obd_gauge_ui() {
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    ui_gauge = lv_arc_create(scr);
    lv_obj_set_size(ui_gauge, 214, 214);
    lv_obj_center(ui_gauge);
    lv_arc_set_range(ui_gauge, 0, 1000);
    lv_arc_set_bg_angles(ui_gauge, 135, 45);
    lv_arc_set_value(ui_gauge, 0);
    lv_obj_remove_style(ui_gauge, NULL, LV_PART_KNOB);
    lv_obj_clear_flag(ui_gauge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(ui_gauge, 14, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ui_gauge, lv_color_hex(0x2104), LV_PART_MAIN);
    lv_obj_set_style_arc_width(ui_gauge, 14, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui_gauge, lv_color_hex(0x0699), LV_PART_INDICATOR);

    ui_value_label = lv_label_create(scr);
    lv_obj_set_style_text_color(ui_value_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(ui_value_label, OBD_VALUE_FONT, 0);
    lv_label_set_text(ui_value_label, "--");
    lv_obj_align(ui_value_label, LV_ALIGN_CENTER, 0, -10);

    ui_label_text = lv_label_create(scr);
    lv_obj_set_style_text_color(ui_label_text, lv_color_hex(0xC0C6D0), 0);
    lv_obj_set_style_text_font(ui_label_text, &lv_font_montserrat_14, 0);
    lv_label_set_text(ui_label_text, gaugeLabel.c_str());
    lv_obj_align(ui_label_text, LV_ALIGN_CENTER, 0, 32);

    ui_status_label = lv_label_create(scr);
    lv_obj_set_style_text_font(ui_status_label, &lv_font_montserrat_14, 0);
    lv_label_set_text(ui_status_label, "OFFLINE");
    lv_obj_set_style_text_color(ui_status_label, lv_color_hex(0xFF4D4D), 0);
    lv_obj_align(ui_status_label, LV_ALIGN_CENTER, 0, 62);
}

void updateGauge(float val, bool online) {
    float span = gaugeMax - gaugeMin;
    float percentage = (span != 0.0f) ? (val - gaugeMin) / span : 0.0f;
    percentage = constrain(percentage, 0.0f, 1.0f);

    if (online) {
        lv_arc_set_value(ui_gauge, (int16_t)(percentage * 1000.0f));
        lv_label_set_text_fmt(ui_value_label, "%d", (int)round(val));
        lv_label_set_text(ui_status_label, "LIVE");
        lv_obj_set_style_text_color(ui_status_label, lv_color_hex(0x0699), 0);
    } else {
        lv_label_set_text(ui_status_label, "OFFLINE");
        lv_obj_set_style_text_color(ui_status_label, lv_color_hex(0xFF4D4D), 0);
    }
}

void fetchAndDisplayData() {
    HTTPClient http;
    http.setTimeout(1500);
    http.begin(getUrl(dataUrl));
    int httpCode = http.GET();

    if (httpCode == HTTP_CODE_OK) {
        String payload = http.getString();
        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, payload);

        if (!err) {
            float val = (doc["waarde"].is<float>() || doc["waarde"].is<int>())
                            ? doc["waarde"].as<float>()
                            : doc.as<float>();
            updateGauge(val, true);
        } else {
            Serial.printf("JSON fout: %s\n", err.c_str());
            updateGauge(0.0f, false);
        }
    } else {
        Serial.printf("HTTP fout op /get-value: %d\n", httpCode);
        updateGauge(0.0f, false);
    }
    http.end();
}

void setup() {
    delay(1000);
    Serial.begin(115200);
    Serial.println("OBD sniffer LVGL start");

    pinMode(GFX_BL, OUTPUT);
    digitalWrite(GFX_BL, HIGH);

    tft.init();
    tft.initDMA();
    tft.setRotation(0);
    tft.fillScreen(TFT_BLACK);

    lv_init();
    lv_disp_draw_buf_init(&draw_buf, buf[0], buf[1], screenWidth * BUF_SIZE);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = screenWidth;
    disp_drv.ver_res  = screenHeight;
    disp_drv.flush_cb = my_disp_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);

    build_obd_gauge_ui();
    lv_label_set_text(ui_status_label, "WIFI...");
    lv_timer_handler();

    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, password);

    uint32_t wifiStart = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 15000) {
        lv_tick_inc(100);
        lv_timer_handler();
        delay(100);
    }

    if (WiFi.status() == WL_CONNECTED) {
        fetchConfigViaRedirect();
        lv_label_set_text(ui_label_text, gaugeLabel.c_str());
        fetchAndDisplayData();
    } else {
        Serial.println("WiFi time-out");
        updateGauge(0.0f, false);
    }
}

void loop() {
    static uint32_t lastTick  = 0;
    static uint32_t lastFetch = 0;

    uint32_t now = millis();
    lv_tick_inc(now - lastTick);
    lastTick = now;

    if (now - lastFetch >= (uint32_t)gaugeInterval) {
        lastFetch = now;
        if (WiFi.status() == WL_CONNECTED) {
            fetchAndDisplayData();
        } else {
            updateGauge(0.0f, false);
        }
    }

    lv_timer_handler();
    delay(5);
}
