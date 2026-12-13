#include "web_ui.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "auth.h"
#include "auth_codec.h"
#include "camera_sensor.h"
#include "config_store.h"
#include "cpu_temp.h"
#include "flow_controller.h"
#include "illumination.h"
#include "image_pipeline.h"
#include "net_wifi.h"

static const char *TAG = "web_ui";

// RAM-only maintenance flag (lost on reboot): reads and inference are
// suspended while set so POST /model/update can rewrite flash safely.
static bool s_maintenance;

void web_ui_set_maintenance(bool enabled)
{
    s_maintenance = enabled;
    ESP_LOGI(TAG, "maintenance mode %s", enabled ? "on" : "off");
}

bool web_ui_in_maintenance(void)
{
    return s_maintenance;
}

// POST /rois/set carries up to 16 ROIs.
#define MAX_JSON_BODY 4096
// 8KB, not the 4KB default: GET /classify runs the whole read pipeline
// (JPEG decode, warps, resizes, inference, float logging) on this task.
#define HTTPD_STACK_SIZE 16384
// Setup requests keep the camera awake this long afterwards, so
// consecutive clicks don't each pay the ~4s wake-up.
#define CAMERA_LINGER_MS 30000

extern const uint8_t setup_html_gz_start[] asm("_binary_setup_html_gz_start");
extern const uint8_t setup_html_gz_end[] asm("_binary_setup_html_gz_end");
extern const uint8_t app_html_gz_start[] asm("_binary_app_html_gz_start");
extern const uint8_t app_html_gz_end[] asm("_binary_app_html_gz_end");

static esp_err_t serve_embedded(httpd_req_t *req, const uint8_t *start, const uint8_t *end)
{
    // Pages are embedded pre-gzipped at build time (see gzip_pages.py);
    // browsers decode Content-Encoding: gzip transparently.
    httpd_resp_set_type(req, "text/html");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    return httpd_resp_send(req, (const char *)start, end - start);
}

static esp_err_t read_json_body(httpd_req_t *req, cJSON **out)
{
    if (req->content_len <= 0 || req->content_len > MAX_JSON_BODY) {
        return ESP_ERR_INVALID_SIZE;
    }

    char *buf = malloc(req->content_len + 1);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }

    int received = 0;
    while (received < req->content_len) {
        int r = httpd_req_recv(req, buf + received, req->content_len - received);
        if (r <= 0) {
            free(buf);
            return ESP_FAIL;
        }
        received += r;
    }
    buf[received] = '\0';

    cJSON *json = cJSON_Parse(buf);
    free(buf);
    if (json == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    *out = json;
    return ESP_OK;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (body == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr(req, body);
    free(body);
    return err;
}

// Fixed decimals instead of cJSON's shortest round-trip form, which
// prints floats like 7.2 as 7.1999998092651367.
static void add_fixed(cJSON *obj, const char *key, double value, int decimals)
{
    if (isnan(value)) {
        cJSON_AddNullToObject(obj, key);
        return;
    }
    char buf[32];
    snprintf(buf, sizeof(buf), "%.*f", decimals, value);
    cJSON_AddRawToObject(obj, key, buf);
}

static bool query_value(httpd_req_t *req, const char *key, char *out, size_t out_len)
{
    char query[64];
    return httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
           httpd_query_key_value(query, key, out, out_len) == ESP_OK;
}

// --- HTTP Basic Auth -------------------------------------------------------

static esp_err_t send_unauthorized(httpd_req_t *req)
{
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"esp32-s3-meter\"");
    httpd_resp_send(req, "unauthorized", HTTPD_RESP_USE_STRLEN);
    return ESP_FAIL;
}

// Longest admin password accepted when one is set: the parser below
// decodes into ADMIN_PASSWORD_MAX_LEN + 1 bytes. A longer value would
// hash fine but could never authenticate, so it is rejected up front
// instead of locking the owner out.
#define ADMIN_PASSWORD_MAX_LEN 63

static bool check_auth(httpd_req_t *req)
{
    config_t cfg;
    config_store_load(&cfg);
    // No password configured means the whole UI (and its OTA, model and
    // config endpoints) is open. Auth is opt-in: it exists only once a
    // password has been set.
    if (!cfg.auth.is_set) {
        return true;
    }

    char header[256];
    if (httpd_req_get_hdr_value_str(req, "Authorization", header, sizeof(header)) != ESP_OK) {
        return false;
    }

    char user[32];
    char pass[ADMIN_PASSWORD_MAX_LEN + 1];
    if (!auth_parse_basic(header, user, sizeof(user), pass, sizeof(pass))) {
        return false;
    }

    uint8_t hash[32];
    if (auth_hash_password(pass, hash) != ESP_OK) {
        return false;
    }

    return strcmp(user, "admin") == 0 && memcmp(hash, cfg.auth.password_sha256, sizeof(hash)) == 0;
}

// --- Setup mode (SoftAP) ----------------------------------------------------

// First boot has no admin password yet, so the page is necessarily open.
// Once one exists -- the fallback AP after WiFi failed -- the same page
// requires it: the AP is open, and a passer-by must not be able to take
// the device over or wipe its configuration.
static bool setup_authorized(httpd_req_t *req)
{
    config_t cfg;
    config_store_load(&cfg);
    return !cfg.auth.is_set || check_auth(req);
}

static esp_err_t setup_form_handler(httpd_req_t *req)
{
    if (!setup_authorized(req)) {
        return send_unauthorized(req);
    }
    return serve_embedded(req, setup_html_gz_start, setup_html_gz_end);
}

static esp_err_t setup_post_handler(httpd_req_t *req)
{
    if (!setup_authorized(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(json, "ssid");
    const cJSON *wifi_password = cJSON_GetObjectItemCaseSensitive(json, "wifi_password");
    const cJSON *admin_password = cJSON_GetObjectItemCaseSensitive(json, "admin_password");

    // Starts from the stored config: fixing WiFi from the fallback AP
    // keeps ROIs, MQTT and TFTP settings.
    config_t cfg;
    config_store_load(&cfg);
    bool new_password = cJSON_IsString(admin_password) && admin_password->valuestring[0] != '\0';

    if (!cJSON_IsString(ssid) || strlen(ssid->valuestring) == 0) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ssid is required");
        return ESP_FAIL;
    }
    if (new_password) {
        size_t len = strlen(admin_password->valuestring);
        if (len < 8 || len > ADMIN_PASSWORD_MAX_LEN) {
            cJSON_Delete(json);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "admin password must be 8-63 characters (leave it empty for no auth)");
            return ESP_FAIL;
        }
    }

    memset(&cfg.wifi, 0, sizeof(cfg.wifi));
    strncpy(cfg.wifi.ssid, ssid->valuestring, sizeof(cfg.wifi.ssid) - 1);
    if (cJSON_IsString(wifi_password)) {
        strncpy(cfg.wifi.password, wifi_password->valuestring, sizeof(cfg.wifi.password) - 1);
    }

    esp_err_t err = ESP_OK;
    if (new_password) {
        err = auth_hash_password(admin_password->valuestring, cfg.auth.password_sha256);
        cfg.auth.is_set = (err == ESP_OK);
    }
    // An empty field keeps whatever auth was configured: the open fallback
    // AP must not let a passer-by drop the password. Turning auth on or off
    // afterwards is the app's Security form.
    cJSON_Delete(json);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to hash password");
        return ESP_FAIL;
    }

    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save config");
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "ok, restarting");
    ESP_LOGI(TAG, "setup complete, restarting into STA mode");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

// Networks for the setup page's SSID list.
static esp_err_t setup_scan_handler(httpd_req_t *req)
{
    if (!setup_authorized(req)) {
        return send_unauthorized(req);
    }
    net_wifi_network_t networks[16];
    int count = net_wifi_scan(networks, 16);
    cJSON *root = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON *network = cJSON_CreateObject();
        cJSON_AddStringToObject(network, "ssid", networks[i].ssid);
        cJSON_AddNumberToObject(network, "rssi", networks[i].rssi);
        cJSON_AddBoolToObject(network, "secure", networks[i].secure);
        cJSON_AddItemToArray(root, network);
    }
    return send_json(req, root);
}

// Turns the optional password on or off. Already behind check_auth, so it
// is only reachable with the password once one is set.
static esp_err_t auth_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(json, "password");
    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enabled (bool) is required");
        return ESP_FAIL;
    }

    config_t cfg;
    config_store_load(&cfg);
    esp_err_t err = ESP_OK;
    if (cJSON_IsTrue(enabled)) {
        size_t len = cJSON_IsString(password) ? strlen(password->valuestring) : 0;
        if (!cJSON_IsString(password) || len < 8 || len > ADMIN_PASSWORD_MAX_LEN) {
            cJSON_Delete(json);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                "a password of 8-63 characters is required to enable auth");
            return ESP_FAIL;
        }
        err = auth_hash_password(password->valuestring, cfg.auth.password_sha256);
        cfg.auth.is_set = (err == ESP_OK);
    } else {
        memset(cfg.auth.password_sha256, 0, sizeof(cfg.auth.password_sha256));
        cfg.auth.is_set = false;
    }
    cJSON_Delete(json);

    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to hash password");
        return ESP_FAIL;
    }
    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save config");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, cfg.auth.is_set ? "saved -- a password is now required"
                                            : "saved -- the web UI is now open");
    return ESP_OK;
}

esp_err_t web_ui_start_setup(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = HTTPD_STACK_SIZE;
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t form_uri = { .uri = "/", .method = HTTP_GET, .handler = setup_form_handler };
    httpd_register_uri_handler(server, &form_uri);

    httpd_uri_t post_uri = { .uri = "/setup", .method = HTTP_POST, .handler = setup_post_handler };
    httpd_register_uri_handler(server, &post_uri);

    httpd_uri_t scan_uri = { .uri = "/scan", .method = HTTP_GET, .handler = setup_scan_handler };
    httpd_register_uri_handler(server, &scan_uri);

    ESP_LOGI(TAG, "setup server started at http://192.168.4.1/");
    return ESP_OK;
}

// --- Full mode (STA, HTTP Basic Auth) -------------------------------------

static esp_err_t index_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    return serve_embedded(req, app_html_gz_start, app_html_gz_end);
}

static esp_err_t last_frame_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    uint8_t *jpeg = NULL;
    size_t len = 0;
    if (!flow_controller_get_last_frame(&jpeg, &len)) {
        httpd_resp_set_status(req, "204 No Content");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)jpeg, len);
    free(jpeg);
    return err;
}

static esp_err_t capture_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    if (camera_sensor_session_begin() != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "camera unavailable");
        return ESP_FAIL;
    }

    esp_err_t err;
    camera_fb_t *fb = camera_sensor_capture();
    if (fb == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "capture failed");
        err = ESP_FAIL;
    } else {
        httpd_resp_set_type(req, "image/jpeg");
        err = httpd_resp_send(req, (const char *)fb->buf, fb->len);
        camera_sensor_release(fb);
    }
    camera_sensor_session_end(CAMERA_LINGER_MS);
    return err;
}

static const char *classifier_type_name(classifier_type_t type)
{
    return type == CLASSIFIER_TYPE_DIAL ? "dial" : "digit";
}

static void add_model(cJSON *models, const char *key, flow_model_slot_t slot)
{
    cJSON *model = cJSON_AddObjectToObject(models, key);
    cJSON_AddStringToObject(model, "source", flow_controller_model_source(slot));
    int width, height;
    if (flow_controller_model_input(slot, &width, &height)) {
        cJSON_AddNumberToObject(model, "width", width);
        cJSON_AddNumberToObject(model, "height", height);
    }
}

static esp_err_t info_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    const camera_sensor_info_t *info = camera_sensor_get_info();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "sensor", info ? info->name : "unknown");
    const esp_partition_t *running = esp_ota_get_running_partition();
    cJSON_AddStringToObject(root, "partition", running != NULL ? running->label : "?");
    const camera_exposure_t *exposure = camera_sensor_get_exposure();
    if (exposure->valid) {
        cJSON *e = cJSON_AddObjectToObject(root, "exposure");
        cJSON_AddNumberToObject(e, "rows", (double)exposure->exposure_rows);
        cJSON_AddNumberToObject(e, "vts_rows", (double)exposure->vts_rows);
        cJSON_AddNumberToObject(e, "gain_x", exposure->gain_x);
        cJSON_AddBoolToObject(e, "night_mode", exposure->night_mode);
    }
    cJSON *models = cJSON_AddObjectToObject(root, "models");
    add_model(models, "digit", FLOW_MODEL_DIGIT);
    add_model(models, "analog", FLOW_MODEL_ANALOG);
    return send_json(req, root);
}

// Setup state for the web UI -- everything but secrets.
static esp_err_t config_get_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    config_t cfg;
    config_store_load(&cfg);
    cJSON *root = cJSON_CreateObject();
    add_fixed(root, "rotation", cfg.rotation_deg, 2);
    cJSON_AddBoolToObject(root, "mirror", cfg.mirror);
    cJSON_AddNumberToObject(root, "zoom", cfg.zoom);
    cJSON_AddNumberToObject(root, "zoom_x", cfg.zoom_x);
    cJSON_AddNumberToObject(root, "zoom_y", cfg.zoom_y);
    cJSON_AddNumberToObject(root, "decimals", cfg.decimals);
    // Whether a password is required; the hash itself never leaves the device.
    cJSON *auth = cJSON_AddObjectToObject(root, "auth");
    cJSON_AddBoolToObject(auth, "is_set", cfg.auth.is_set);
    cJSON_AddItemToObject(root, "rois", config_rois_to_json(cfg.rois, cfg.roi_count));
    cJSON *post = cJSON_AddObjectToObject(root, "postprocess");
    cJSON_AddBoolToObject(post, "use_previous", cfg.postprocess.use_previous);
    cJSON_AddBoolToObject(post, "check_digit_increase", cfg.postprocess.check_digit_increase);
    cJSON_AddBoolToObject(post, "allow_negative_rate", cfg.postprocess.allow_negative_rate);
    cJSON_AddNumberToObject(post, "max_rate", cfg.postprocess.max_rate);
    cJSON_AddNumberToObject(post, "change_rate_threshold", cfg.postprocess.change_rate_threshold);
    cJSON_AddNumberToObject(post, "pre_value_age_s", cfg.postprocess.pre_value_age_s);
    cJSON *mqtt = cJSON_AddObjectToObject(root, "mqtt");
    cJSON_AddBoolToObject(mqtt, "enabled", cfg.mqtt.enabled);
    cJSON_AddStringToObject(mqtt, "host", cfg.mqtt.host);
    cJSON_AddNumberToObject(mqtt, "port", cfg.mqtt.port);
    cJSON_AddStringToObject(mqtt, "username", cfg.mqtt.username);
    cJSON_AddStringToObject(mqtt, "unit", cfg.mqtt.unit);
    cJSON_AddStringToObject(mqtt, "meter_type", config_meter_type_name(cfg.mqtt.meter_type));
    cJSON_AddStringToObject(mqtt, "device_name", cfg.mqtt.device_name);
    cJSON *tftp = cJSON_AddObjectToObject(root, "tftp");
    cJSON_AddBoolToObject(tftp, "enabled", cfg.tftp.enabled);
    cJSON_AddStringToObject(tftp, "host", cfg.tftp.host);
    cJSON_AddNumberToObject(tftp, "port", cfg.tftp.port);
    cJSON_AddStringToObject(tftp, "remote_dir", cfg.tftp.remote_dir);
    return send_json(req, root);
}

static esp_err_t classify_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    if (s_maintenance) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_send(req, "maintenance mode -- readings suspended", HTTPD_RESP_USE_STRLEN);
        return ESP_FAIL;
    }

    flow_result_t flow;
    esp_err_t err = flow_controller_run_once(&flow, NULL, CAMERA_LINGER_MS);
    if (err != ESP_OK || !flow.ok) {
        ESP_LOGW(TAG, "classify failed: err=%s ok=%d", esp_err_to_name(err), (int)flow.ok);
    }
    if (err == ESP_ERR_INVALID_STATE) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_sendstr(req, "no reading windows saved, or a window's model is missing");
        return ESP_FAIL;
    }
    if (err == ESP_ERR_NO_MEM) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "out of PSRAM -- reduce the window size or sensor zoom, or reboot the device");
        return ESP_FAIL;
    }
    if (err != ESP_OK || !flow.ok) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "read failed -- no usable model, or a window leaves the frame (see log)");
        return ESP_FAIL;
    }

    config_t cfg;
    config_store_load(&cfg);
    cJSON *root = cJSON_CreateObject();
    add_fixed(root, "value", flow.value_valid ? flow.value : NAN, flow.precision);
    add_fixed(root, "raw_value", flow.value_valid ? flow.raw_value : NAN, flow.precision);
    cJSON_AddBoolToObject(root, "accepted", flow.reading_accepted);
    cJSON_AddStringToObject(root, "postprocess",
                            flow.value_valid ? meter_postprocess_status_name(flow.postprocess_status) : "no_value");
    cJSON_AddStringToObject(root, "raw_text", flow.raw_text);
    meter_postprocess_report_t report = {
        .value_valid = flow.value_valid,
        .n_filled = flow.n_filled,
        .rollover_adjusted = flow.rollover_adjusted,
        .status = flow.postprocess_status,
        .raw_text = flow.raw_text,
        .reported_value = flow.value,
    };
    char error[160];
    meter_postprocess_status_text(&report, error, sizeof(error));
    cJSON_AddStringToObject(root, "error", error);
    add_fixed(root, "confidence", flow.confidence, 3);
    cJSON *rois = cJSON_AddArrayToObject(root, "rois");
    for (int i = 0; i < flow.roi_count; i++) {
        cJSON *roi = cJSON_CreateObject();
        cJSON_AddStringToObject(roi, "name", i < cfg.roi_count ? cfg.rois[i].name : "");
        cJSON_AddStringToObject(roi, "type", classifier_type_name(flow.rois[i].type));
        add_fixed(roi, "raw", flow.rois[i].raw, 1);
        add_fixed(roi, "value", flow.rois[i].value, 2);
        add_fixed(roi, "confidence", flow.rois[i].confidence, 3);
        cJSON_AddItemToArray(rois, roi);
    }
    return send_json(req, root);
}

// Upload file names: letters, digits, '-' and '_' only.
static void sanitize_roi_name(config_roi_t *roi, int index)
{
    for (char *p = roi->name; *p != '\0'; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_') {
            *p = '_';
        }
    }
    if (roi->name[0] == '\0') {
        snprintf(roi->name, sizeof(roi->name), "%s%u", roi->type == CONFIG_ROI_ANALOG ? "ana" : "dig",
                 (unsigned)(uint8_t)(index + 1));
    }
}

static esp_err_t rois_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *rotation = cJSON_GetObjectItemCaseSensitive(json, "rotation");
    const cJSON *decimals = cJSON_GetObjectItemCaseSensitive(json, "decimals");
    const cJSON *rois = cJSON_GetObjectItemCaseSensitive(json, "rois");
    if (!cJSON_IsNumber(rotation) || !cJSON_IsNumber(decimals) || decimals->valueint < 0 ||
        decimals->valueint > 8 || !cJSON_IsArray(rois) || cJSON_GetArraySize(rois) > CONFIG_MAX_ROIS) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "rotation, decimals (0-8) and up to 16 rois are required");
        return ESP_FAIL;
    }

    // Per-dial fractional decimals: analog only, 0-2. Validate the raw
    // JSON here; the stored-config decode path clamps instead.
    const cJSON *roi_item;
    cJSON_ArrayForEach(roi_item, rois) {
        const cJSON *d = cJSON_IsObject(roi_item) ? cJSON_GetObjectItemCaseSensitive(roi_item, "decimals") : NULL;
        if (d != NULL) {
            const cJSON *type = cJSON_GetObjectItemCaseSensitive(roi_item, "type");
            bool analog = cJSON_IsString(type) && type->valuestring != NULL && strcmp(type->valuestring, "analog") == 0;
            if (!analog || !cJSON_IsNumber(d) || d->valueint < 0 || d->valueint > 2 ||
                (double)d->valueint != d->valuedouble) {
                cJSON_Delete(json);
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                    "decimals is analog-only and must be 0, 1 or 2");
                return ESP_FAIL;
            }
        }
        const cJSON *points =
            cJSON_IsObject(roi_item) ? cJSON_GetObjectItemCaseSensitive(roi_item, "scale_points") : NULL;
        if (points != NULL) {
            const cJSON *type = cJSON_GetObjectItemCaseSensitive(roi_item, "type");
            bool analog = cJSON_IsString(type) && type->valuestring != NULL && strcmp(type->valuestring, "analog") == 0;
            bool valid = analog && cJSON_IsArray(points) &&
                         cJSON_GetArraySize(points) <= CONFIG_ANALOG_INTERMEDIATE_POINTS_MAX;
            const cJSON *point;
            if (valid) {
                cJSON_ArrayForEach(point, points)
                {
                    valid = cJSON_IsObject(point) &&
                            cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(point, "angle")) &&
                            cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(point, "value"));
                    if (!valid) {
                        break;
                    }
                }
            }
            if (!valid) {
                cJSON_Delete(json);
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                    "scale_points must be an array of {angle,value} on analog windows (max 8)");
                return ESP_FAIL;
            }
        }
    }

    config_roi_t parsed[CONFIG_MAX_ROIS];
    int count = config_rois_from_json(rois, parsed, CONFIG_MAX_ROIS);
    float rotation_deg = (float)rotation->valuedouble;
    int decimal_count = decimals->valueint;
    bool mirror = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "mirror"));
    cJSON_Delete(json);
    // The windows' places are authoritative: normalize derives any missing
    // place from the old order + decimals, then sorts most significant
    // first and recomputes decimals.
    if (!config_rois_normalize(parsed, &count, &decimal_count)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "reading windows must occupy consecutive places, e.g. 100x, 10x, 1x, 0.1x");
        return ESP_FAIL;
    }
    for (int i = 0; i < count; i++) {
        const img_rect_t *r = &parsed[i].rect;
        if (r->width < 4 || r->height < 4 || r->width > 2048 || r->height > 2048) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "every window needs a width and height of 4-2048 px");
            return ESP_FAIL;
        }
        sanitize_roi_name(&parsed[i], i);
    }

    config_t cfg;
    config_store_load(&cfg);
    cfg.rotation_deg = rotation_deg;
    cfg.mirror = mirror;
    cfg.decimals = decimal_count;
    cfg.roi_count = count;
    memcpy(cfg.rois, parsed, sizeof(parsed[0]) * (size_t)count);

    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save reading windows");
        return ESP_FAIL;
    }
    // The scale changed: a baseline from the old geometry would only
    // produce bogus rate rejections.
    flow_controller_reset_previous();
    httpd_resp_sendstr(req, "saved");
    return ESP_OK;
}

static esp_err_t prevalue_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(json, "value");
    if (!cJSON_IsNumber(value)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing value");
        return ESP_FAIL;
    }
    double v = value->valuedouble;
    cJSON_Delete(json);
    flow_controller_set_previous(v);
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static esp_err_t postprocess_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *use_previous = cJSON_GetObjectItemCaseSensitive(json, "use_previous");
    const cJSON *check_digit_increase = cJSON_GetObjectItemCaseSensitive(json, "check_digit_increase");
    const cJSON *allow_negative = cJSON_GetObjectItemCaseSensitive(json, "allow_negative_rate");
    const cJSON *max_rate = cJSON_GetObjectItemCaseSensitive(json, "max_rate");
    const cJSON *threshold = cJSON_GetObjectItemCaseSensitive(json, "change_rate_threshold");
    const cJSON *age = cJSON_GetObjectItemCaseSensitive(json, "pre_value_age_s");

    if (!cJSON_IsBool(use_previous) || !cJSON_IsBool(check_digit_increase) || !cJSON_IsBool(allow_negative) ||
        !cJSON_IsNumber(max_rate) || !cJSON_IsNumber(threshold) || !cJSON_IsNumber(age) ||
        max_rate->valuedouble < 0 || threshold->valuedouble < 0 || age->valueint < 0) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "post-processing settings are required and non-negative");
        return ESP_FAIL;
    }

    config_t cfg;
    config_store_load(&cfg);
    cfg.postprocess.use_previous = cJSON_IsTrue(use_previous);
    cfg.postprocess.check_digit_increase = cJSON_IsTrue(check_digit_increase);
    cfg.postprocess.allow_negative_rate = cJSON_IsTrue(allow_negative);
    cfg.postprocess.max_rate = max_rate->valuedouble;
    cfg.postprocess.change_rate_threshold = threshold->valuedouble;
    cfg.postprocess.pre_value_age_s = (unsigned)age->valueint;
    cJSON_Delete(json);

    // The next read reloads config, so this takes effect without a reboot.
    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save post-processing settings");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(req, "saved");
    return ESP_OK;
}

static esp_err_t roi_preview_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    char value[8];
    int index = query_value(req, "i", value, sizeof(value)) ? atoi(value) : -1;
    bool resized = query_value(req, "resized", value, sizeof(value)) && atoi(value) != 0;

    uint8_t *jpeg = NULL;
    size_t len = 0;
    esp_err_t err = flow_controller_roi_preview(index, resized, &jpeg, &len, CAMERA_LINGER_MS);
    if (err == ESP_ERR_NOT_FOUND) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no saved window with that index");
        return ESP_FAIL;
    }
    if (err == ESP_ERR_NO_MEM) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "preview failed: out of PSRAM (crop too large at this zoom)");
        return ESP_FAIL;
    }
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "preview failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/jpeg");
    err = httpd_resp_send(req, (const char *)jpeg, len);
    free(jpeg);
    return err;
}

static esp_err_t roi_samples_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    char value[8];
    bool resized = query_value(req, "resized", value, sizeof(value)) && atoi(value) != 0;
    int filter = -1;
    if (query_value(req, "type", value, sizeof(value))) {
        if (strcmp(value, "digit") == 0) {
            filter = 0;
        } else if (strcmp(value, "analog") == 0) {
            filter = 1;
        }
    }

    uint8_t *buf = NULL;
    size_t len = 0;
    esp_err_t err = flow_controller_sample_crops(resized, filter, &buf, &len, CAMERA_LINGER_MS);
    if (err == ESP_ERR_NOT_FOUND) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no saved reading windows");
        return ESP_FAIL;
    }
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "capture failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/octet-stream");
    err = httpd_resp_send(req, (const char *)buf, len);
    free(buf);
    return err;
}

static esp_err_t roi_angle_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    char value[8];
    int index = query_value(req, "i", value, sizeof(value)) ? atoi(value) : -1;

    float angle, confidence;
    esp_err_t err = flow_controller_roi_read(index, &angle, &confidence, CAMERA_LINGER_MS);
    if (err == ESP_ERR_NOT_FOUND) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no saved window with that index");
        return ESP_FAIL;
    }
    if (err == ESP_ERR_INVALID_ARG) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a dial window");
        return ESP_FAIL;
    }
    if (err == ESP_ERR_NO_MEM) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "capture or inference failed: out of PSRAM (crop too large at this zoom)");
        return ESP_FAIL;
    }
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "capture or inference failed (see log; the window's model must be loaded)");
        return ESP_FAIL;
    }

    cJSON *root = cJSON_CreateObject();
    add_fixed(root, "angle", angle, 1);
    add_fixed(root, "confidence", confidence, 3);
    return send_json(req, root);
}

static esp_err_t mqtt_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(json, "host");
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(json, "port");
    const cJSON *username = cJSON_GetObjectItemCaseSensitive(json, "username");
    const cJSON *password = cJSON_GetObjectItemCaseSensitive(json, "password");
    const cJSON *unit = cJSON_GetObjectItemCaseSensitive(json, "unit");
    const cJSON *meter_type = cJSON_GetObjectItemCaseSensitive(json, "meter_type");
    const cJSON *device_name = cJSON_GetObjectItemCaseSensitive(json, "device_name");

    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enabled (bool) is required");
        return ESP_FAIL;
    }
    // Optional: absent keeps the stored name, empty resets to the
    // default, anything else must be a valid device name.
    if (device_name != NULL &&
        (!cJSON_IsString(device_name) || device_name->valuestring == NULL ||
         !config_mqtt_device_name_is_valid(device_name->valuestring))) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "device_name must be empty or 1-24 characters of [a-z0-9_-]");
        return ESP_FAIL;
    }
    bool enable_mqtt = cJSON_IsTrue(enabled);
    if (enable_mqtt && (!cJSON_IsString(host) || strlen(host->valuestring) == 0)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "broker host is required when MQTT is enabled");
        return ESP_FAIL;
    }
    int mqtt_port = cJSON_IsNumber(port) ? port->valueint : 1883;
    if (enable_mqtt && (mqtt_port <= 0 || mqtt_port > 65535)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "broker port must be 1-65535");
        return ESP_FAIL;
    }

    config_t cfg;
    config_store_load(&cfg);
    cfg.mqtt.enabled = enable_mqtt;
    if (cJSON_IsString(host)) {
        strncpy(cfg.mqtt.host, host->valuestring, sizeof(cfg.mqtt.host) - 1);
        cfg.mqtt.host[sizeof(cfg.mqtt.host) - 1] = '\0';
    }
    cfg.mqtt.port = (mqtt_port > 0 && mqtt_port <= 65535) ? mqtt_port : 1883;
    if (cJSON_IsString(username)) {
        strncpy(cfg.mqtt.username, username->valuestring, sizeof(cfg.mqtt.username) - 1);
        cfg.mqtt.username[sizeof(cfg.mqtt.username) - 1] = '\0';
    }
    // Empty keeps the stored password: the UI never gets it back to resend.
    if (cJSON_IsString(password) && password->valuestring[0] != '\0') {
        strncpy(cfg.mqtt.password, password->valuestring, sizeof(cfg.mqtt.password) - 1);
        cfg.mqtt.password[sizeof(cfg.mqtt.password) - 1] = '\0';
    }
    if (cJSON_IsString(unit)) {
        strncpy(cfg.mqtt.unit, unit->valuestring, sizeof(cfg.mqtt.unit) - 1);
        cfg.mqtt.unit[sizeof(cfg.mqtt.unit) - 1] = '\0';
    }
    if (cJSON_IsString(meter_type) && meter_type->valuestring != NULL) {
        cfg.mqtt.meter_type = config_meter_type_from_name(meter_type->valuestring);
    }
    if (device_name != NULL) {
        // Validated above; an empty value resets to the default name.
        strncpy(cfg.mqtt.device_name, device_name->valuestring, sizeof(cfg.mqtt.device_name) - 1);
        cfg.mqtt.device_name[sizeof(cfg.mqtt.device_name) - 1] = '\0';
    }
    cJSON_Delete(json);

    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save MQTT settings");
        return ESP_FAIL;
    }

    // MQTT initializes once at boot: restart to apply.
    httpd_resp_sendstr(req, "ok, restarting");
    ESP_LOGI(TAG, "MQTT settings saved, restarting");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t tftp_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(json, "host");
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(json, "port");
    const cJSON *remote_dir = cJSON_GetObjectItemCaseSensitive(json, "remote_dir");

    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enabled (bool) is required");
        return ESP_FAIL;
    }
    bool enable_tftp = cJSON_IsTrue(enabled);
    if (enable_tftp && (!cJSON_IsString(host) || strlen(host->valuestring) == 0)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "server host is required when TFTP is enabled");
        return ESP_FAIL;
    }
    int tftp_port = cJSON_IsNumber(port) ? port->valueint : 69;
    if (enable_tftp && (tftp_port <= 0 || tftp_port > 65535)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "server port must be 1-65535");
        return ESP_FAIL;
    }

    config_t cfg;
    config_store_load(&cfg);
    cfg.tftp.enabled = enable_tftp;
    if (cJSON_IsString(host)) {
        strncpy(cfg.tftp.host, host->valuestring, sizeof(cfg.tftp.host) - 1);
        cfg.tftp.host[sizeof(cfg.tftp.host) - 1] = '\0';
    }
    cfg.tftp.port = (tftp_port > 0 && tftp_port <= 65535) ? tftp_port : 69;
    if (cJSON_IsString(remote_dir)) {
        strncpy(cfg.tftp.remote_dir, remote_dir->valuestring, sizeof(cfg.tftp.remote_dir) - 1);
        cfg.tftp.remote_dir[sizeof(cfg.tftp.remote_dir) - 1] = '\0';
    }
    cJSON_Delete(json);

    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save TFTP settings");
        return ESP_FAIL;
    }

    // TFTP settings are copied once at boot: restart to apply.
    httpd_resp_sendstr(req, "ok, restarting");
    ESP_LOGI(TAG, "TFTP settings saved, restarting");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t led_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *on = cJSON_GetObjectItemCaseSensitive(json, "on");
    if (!cJSON_IsBool(on)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing on");
        return ESP_FAIL;
    }
    // Setup-time check for glare, not a persistent setting: the camera
    // power state owns the LEDs and re-decides on the next wake/sleep.
    illumination_set(cJSON_IsTrue(on));
    cJSON_Delete(json);
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *root = cJSON_CreateObject();
    flow_status_t st;
    if (flow_controller_get_status(&st)) {
        const flow_result_t *flow = &st.result;
        add_fixed(root, "value", flow->value_valid ? flow->value : NAN, flow->precision);
        add_fixed(root, "raw_value", flow->value_valid ? flow->raw_value : NAN, flow->precision);
        add_fixed(root, "confidence", flow->confidence, 3);
        cJSON_AddBoolToObject(root, "value_valid", flow->value_valid);
        cJSON_AddBoolToObject(root, "accepted", flow->reading_accepted);
        cJSON_AddStringToObject(root, "raw_text", flow->raw_text);
        cJSON_AddNumberToObject(root, "read_at", (double)st.read_at_s);
        cJSON_AddNumberToObject(root, "rounds", (double)st.rounds);
        if (st.previous_valid) {
            cJSON_AddNumberToObject(root, "previous_value", st.previous_value);
        } else {
            cJSON_AddNullToObject(root, "previous_value");
        }

        meter_postprocess_report_t report = {
            .value_valid = flow->value_valid,
            .n_filled = flow->n_filled,
            .rollover_adjusted = flow->rollover_adjusted,
            .status = flow->postprocess_status,
            .raw_text = flow->raw_text,
            .reported_value = flow->value,
        };
        char error[160];
        meter_postprocess_status_text(&report, error, sizeof(error));
        cJSON_AddStringToObject(root, "error", error);
        cJSON_AddStringToObject(root, "postprocess",
                                flow->value_valid ? meter_postprocess_status_name(flow->postprocess_status)
                                                  : "no_value");

        config_t cfg;
        config_store_load(&cfg);
        cJSON *rois = cJSON_AddArrayToObject(root, "rois");
        for (int i = 0; i < flow->roi_count; i++) {
            cJSON *roi = cJSON_CreateObject();
            cJSON_AddStringToObject(roi, "name", i < cfg.roi_count ? cfg.rois[i].name : "");
            cJSON_AddStringToObject(roi, "type", classifier_type_name(flow->rois[i].type));
            add_fixed(roi, "raw", flow->rois[i].raw, 1);
            add_fixed(roi, "value", flow->rois[i].value, 2);
            add_fixed(roi, "confidence", flow->rois[i].confidence, 3);
            cJSON_AddItemToArray(rois, roi);
        }
        cJSON_AddNumberToObject(root, "precision", flow->precision);
        cJSON_AddBoolToObject(root, "has_read", true);
    } else {
        cJSON_AddBoolToObject(root, "has_read", false);
        cJSON_AddNullToObject(root, "value");
        cJSON_AddNullToObject(root, "raw_value");
        cJSON_AddStringToObject(root, "error", "no reading yet");
        cJSON_AddNumberToObject(root, "rounds", 0);
        if (st.previous_valid) {
            cJSON_AddNumberToObject(root, "previous_value", st.previous_value);
        } else {
            cJSON_AddNullToObject(root, "previous_value");
        }
    }

    // System info: cheap, no camera. RSSI/temperature omitted when absent.
    cJSON_AddBoolToObject(root, "maintenance", s_maintenance);
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "heap_internal", (double)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root, "heap_psram", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddNumberToObject(root, "heap_psram_largest",
                            (double)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        cJSON_AddNumberToObject(root, "rssi", ap.rssi);
    }

    // Internal temperature sensor: owned by cpu_temp, never fatal.
    float celsius;
    if (cpu_temp_read(&celsius)) {
        cJSON_AddNumberToObject(root, "cpu_temp_c", celsius);
    }
    return send_json(req, root);
}

static esp_err_t camera_zoom_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }
    const cJSON *zoom = cJSON_GetObjectItemCaseSensitive(json, "zoom");
    if (!cJSON_IsNumber(zoom) || zoom->valuedouble < 1.0 || zoom->valuedouble > 8.0) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "zoom must be 1.0 to 8.0");
        return ESP_FAIL;
    }
    float z = (float)zoom->valuedouble;
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(json, "x");
    const cJSON *y = cJSON_GetObjectItemCaseSensitive(json, "y");
    float cx = cJSON_IsNumber(x) ? (float)x->valuedouble : -1.0f;
    float cy = cJSON_IsNumber(y) ? (float)y->valuedouble : -1.0f;
    cJSON_Delete(json);

    config_t cfg;
    config_store_load(&cfg);
    cfg.zoom = z;
    if (cx >= 0.0f) cfg.zoom_x = cx > 1.0f ? 1.0f : cx;
    if (cy >= 0.0f) cfg.zoom_y = cy > 1.0f ? 1.0f : cy;
    if (config_store_save(&cfg) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "failed to save zoom");
        return ESP_FAIL;
    }
    // The sensor window is applied at power-up: drop the camera so the
    // next wake-up uses the new zoom. Also drop the retained decoded
    // frame (sized for the old framesize tier): growing it in place can
    // fail permanently on a fragmented heap. Blocks until any in-flight
    // read finishes.
    flow_controller_reset_buffers();
    camera_sensor_restart();
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static esp_err_t maintenance_set_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }

    cJSON *json;
    if (read_json_body(req, &json) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid JSON body");
        return ESP_FAIL;
    }

    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(json, "enabled");
    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "missing enabled");
        return ESP_FAIL;
    }
    web_ui_set_maintenance(cJSON_IsTrue(enabled));
    cJSON_Delete(json);

    httpd_resp_sendstr(req, s_maintenance ? "maintenance on (readings suspended)" : "maintenance off");
    return ESP_OK;
}

// Streams a raw .tflite body straight into a model slot
// (FLOW_MODEL_HDR_LEN header + file bytes). Requires maintenance mode.
// Any failure leaves the slot invalid, which boots without it -- so a
// failed upload is retried, never bricked.
#define MODEL_UPLOAD_CHUNK 4096

static esp_err_t model_update_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    if (!s_maintenance) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enable maintenance mode first (POST /maintenance/set)");
        return ESP_FAIL;
    }

    char slot_name[16] = "digit";
    query_value(req, "slot", slot_name, sizeof(slot_name));
    flow_model_slot_t slot;
    if (strcmp(slot_name, "digit") == 0) {
        slot = FLOW_MODEL_DIGIT;
    } else if (strcmp(slot_name, "analog") == 0) {
        slot = FLOW_MODEL_ANALOG;
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "slot must be digit or analog");
        return ESP_FAIL;
    }

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, FLOW_MODEL_PARTITION_SUBTYPE, FLOW_MODEL_PARTITION_LABEL);
    size_t base = flow_model_slot_offset(slot);
    size_t slot_size = flow_model_slot_size(slot);
    if (part == NULL || part->size < base + slot_size) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no model slot in this partition table");
        return ESP_FAIL;
    }

    size_t total = req->content_len;
    if (total < 1024 || total > slot_size - FLOW_MODEL_HDR_LEN) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "model does not fit its flash slot");
        return ESP_FAIL;
    }

    uint8_t *chunk = malloc(MODEL_UPLOAD_CHUNK);
    if (chunk == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }

    // The first chunk is checked before the slot is erased: a wrong file
    // must not cost the model that is running.
    esp_err_t err = ESP_OK;
    size_t head = 0;
    while (err == ESP_OK && head < 8) {
        int r = httpd_req_recv(req, (char *)chunk + head, MODEL_UPLOAD_CHUNK - head);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        err = r > 0 ? ESP_OK : ESP_FAIL;
        head += r > 0 ? (size_t)r : 0;
    }
    if (err != ESP_OK || memcmp(chunk + 4, "TFL3", 4) != 0) {
        free(chunk);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not a .tflite file (no TFL3 identifier)");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "model upload: %u bytes into the %s slot", (unsigned)total, slot_name);
    // Waits out an in-flight read and keeps reads off the model while
    // its flash changes.
    flow_controller_begin_model_write(slot);
    size_t erase_len = (FLOW_MODEL_HDR_LEN + total + 4095) & ~(size_t)4095;
    err = esp_partition_erase_range(part, base, erase_len);
    if (err == ESP_OK) {
        err = esp_partition_write(part, base + FLOW_MODEL_HDR_LEN, chunk, head);
    }
    size_t received = head;
    while (err == ESP_OK && received < total) {
        size_t want = total - received > MODEL_UPLOAD_CHUNK ? MODEL_UPLOAD_CHUNK : total - received;
        int r = httpd_req_recv(req, (char *)chunk, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            break;
        }
        err = esp_partition_write(part, base + FLOW_MODEL_HDR_LEN + received, chunk, (size_t)r);
        received += (size_t)r;
    }
    free(chunk);

    // Header last: until the length is written the slot reads as erased
    // (0xFFFFFFFF), so an interrupted upload boots without it, never
    // with a truncated model.
    if (err == ESP_OK) {
        uint8_t hdr[FLOW_MODEL_HDR_LEN] = {
            (uint8_t)(total & 0xff), (uint8_t)((total >> 8) & 0xff),
            (uint8_t)((total >> 16) & 0xff), (uint8_t)((total >> 24) & 0xff),
        };
        err = esp_partition_write(part, base, hdr, sizeof(hdr));
    }
    flow_controller_end_model_write();

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "model upload failed (%s) -- slot left invalid", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "model write failed -- retry the upload, or reboot");
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "ok, restarting into the new model");
    ESP_LOGI(TAG, "model upload written (%u bytes), restarting", (unsigned)total);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t ota_update_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_unauthorized(req);
    }
    if (!s_maintenance) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "enable maintenance mode first (POST /maintenance/set)");
        return ESP_FAIL;
    }

    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "no spare OTA slot -- flash the two-slot partition table first");
        return ESP_FAIL;
    }
    size_t total = req->content_len;
    if (total < 64 * 1024 || total > target->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "firmware does not fit the OTA slot");
        return ESP_FAIL;
    }

    uint8_t *chunk = malloc(MODEL_UPLOAD_CHUNK);
    if (chunk == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "out of memory");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA: %u bytes into %s at 0x%lx", (unsigned)total, target->label,
             (unsigned long)target->address);
    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(target, OTA_SIZE_UNKNOWN, &handle);
    size_t received = 0;
    while (err == ESP_OK && received < total) {
        size_t want = total - received > MODEL_UPLOAD_CHUNK ? MODEL_UPLOAD_CHUNK : total - received;
        int r = httpd_req_recv(req, (char *)chunk, want);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(handle, chunk, (size_t)r);
        received += (size_t)r;
    }
    free(chunk);

    // esp_ota_end verifies the image and frees the handle; on failure it is
    // esp_ota_abort that frees it. Never both.
    if (err == ESP_OK && received < total) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        err = esp_ota_end(handle);
    } else if (handle != 0) {
        esp_ota_abort(handle);
    }
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(target);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed (%s) -- staying on the running image", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "firmware update failed -- the device is still on the current image");
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "ok, restarting into the new firmware");
    ESP_LOGI(TAG, "OTA written, booting %s", target->label);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

esp_err_t web_ui_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = HTTPD_STACK_SIZE;
    config.max_uri_handlers = 24;
    // A live view that was never closed cleanly still holds a socket;
    // recycle the oldest instead of refusing new connections.
    config.lru_purge_enable = true;
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_handler },
        { .uri = "/capture", .method = HTTP_GET, .handler = capture_handler },
        { .uri = "/last_frame", .method = HTTP_GET, .handler = last_frame_handler },
        { .uri = "/info", .method = HTTP_GET, .handler = info_handler },
        { .uri = "/status", .method = HTTP_GET, .handler = status_handler },
        { .uri = "/config", .method = HTTP_GET, .handler = config_get_handler },
        { .uri = "/classify", .method = HTTP_GET, .handler = classify_handler },
        { .uri = "/roi/preview", .method = HTTP_GET, .handler = roi_preview_handler },
        { .uri = "/roi/samples", .method = HTTP_GET, .handler = roi_samples_handler },
        { .uri = "/roi/angle", .method = HTTP_GET, .handler = roi_angle_handler },
        { .uri = "/rois/set", .method = HTTP_POST, .handler = rois_set_handler },
        { .uri = "/postprocess/set", .method = HTTP_POST, .handler = postprocess_set_handler },
        { .uri = "/prevalue/set", .method = HTTP_POST, .handler = prevalue_set_handler },
        { .uri = "/camera/zoom", .method = HTTP_POST, .handler = camera_zoom_handler },
        { .uri = "/mqtt/set", .method = HTTP_POST, .handler = mqtt_set_handler },
        { .uri = "/tftp/set", .method = HTTP_POST, .handler = tftp_set_handler },
        { .uri = "/maintenance/set", .method = HTTP_POST, .handler = maintenance_set_handler },
        { .uri = "/auth/set", .method = HTTP_POST, .handler = auth_set_handler },
        { .uri = "/led/set", .method = HTTP_POST, .handler = led_set_handler },
        { .uri = "/model/update", .method = HTTP_POST, .handler = model_update_handler },
        { .uri = "/ota", .method = HTTP_POST, .handler = ota_update_handler },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(server, &routes[i]);
    }

    ESP_LOGI(TAG, "web UI started");
    return ESP_OK;
}
