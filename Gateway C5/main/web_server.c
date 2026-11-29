
#include "web_server.h"

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_littlefs.h"
#include "esp_wifi.h"

#include "wifi_channel.h"
#include "wifi_ap.h"

// HTTP server configuration.
#define HTTP_SERVER_PORT       80
#define HTTP_SERVER_CTRL_PORT  32768

// LittleFS configuration.
#define LITTLEFS_BASE_PATH     "/littlefs"
#define LITTLEFS_PARTITION     "littlefs"

#define FILE_BUFFER_SIZE       1024

// Wi-Fi API configuration.
#define WIFI_CHANNEL_BODY_SIZE 64

static const char *TAG = "WEB_SERVER";

static httpd_handle_t http_server = NULL;

static bool littlefs_ready = false;

// Embedded HTML file symbols.
extern const uint8_t web_page_html_start[]
    asm("_binary_web_page_html_start");

extern const uint8_t web_page_html_end[]
    asm("_binary_web_page_html_end");

// Function prototype.
static esp_err_t send_wifi_channel_error(
    httpd_req_t *req,
    const char *status,
    const char *message
);

// Initialize the LittleFS partition.
static esp_err_t littlefs_init(void)
{
    const esp_vfs_littlefs_conf_t config = {
        .base_path = LITTLEFS_BASE_PATH,
        .partition_label = LITTLEFS_PARTITION,
        .format_if_mount_failed = false,
        .read_only = true,
        .dont_mount = false,
        .grow_on_mount = false
    };

    esp_err_t ret = esp_vfs_littlefs_register(&config);

    if (ret != ESP_OK) {
        ESP_LOGW(
            TAG,
            "LittleFS unavailable: %s",
            esp_err_to_name(ret)
        );

        littlefs_ready = false;

        return ESP_OK;
    }

    littlefs_ready = true;

    ESP_LOGI(TAG, "LittleFS mounted successfully");

    size_t total_bytes = 0;
    size_t used_bytes = 0;

    ret = esp_littlefs_info(
        LITTLEFS_PARTITION,
        &total_bytes,
        &used_bytes
    );

    if (ret == ESP_OK) {
        ESP_LOGI(
            TAG,
            "LittleFS: total=%u, used=%u bytes",
            (unsigned int)total_bytes,
            (unsigned int)used_bytes
        );
    } else {
        ESP_LOGW(
            TAG,
            "Cannot get LittleFS information: %s",
            esp_err_to_name(ret)
        );
    }

    return ESP_OK;
}

// Serve the embedded HTML page.
static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(
        req,
        "text/html; charset=utf-8"
    );

    httpd_resp_set_hdr(
        req,
        "Cache-Control",
        "no-cache"
    );

    size_t html_size =
        (size_t)(web_page_html_end - web_page_html_start);

    esp_err_t ret = httpd_resp_send(
        req,
        (const char *)web_page_html_start,
        html_size
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot send HTML page");
    }

    return ret;
}

// Serve the background image from LittleFS.
static esp_err_t background_handler(httpd_req_t *req)
{
    if (!littlefs_ready) {
        ESP_LOGW(TAG, "LittleFS is not available");

        httpd_resp_send_err(
            req,
            HTTPD_404_NOT_FOUND,
            "Background image not available"
        );

        return ESP_OK;
    }

    const char *file_path =
        LITTLEFS_BASE_PATH "/background.jpg";

    FILE *file = fopen(file_path, "rb");

    if (file == NULL) {
        ESP_LOGW(TAG, "Cannot open %s", file_path);

        httpd_resp_send_err(
            req,
            HTTPD_404_NOT_FOUND,
            "background.jpg not found"
        );

        return ESP_OK;
    }

    httpd_resp_set_type(req, "image/jpeg");

    httpd_resp_set_hdr(
        req,
        "Cache-Control",
        "public, max-age=86400"
    );

    char buffer[FILE_BUFFER_SIZE];

    size_t bytes_read;

    while ((bytes_read = fread(
                buffer,
                1,
                sizeof(buffer),
                file)) > 0) {

        esp_err_t ret = httpd_resp_send_chunk(
            req,
            buffer,
            bytes_read
        );

        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Error sending background image");

            fclose(file);
            return ret;
        }
    }

    if (ferror(file)) {
        ESP_LOGE(TAG, "Error reading background image");

        fclose(file);
        return ESP_FAIL;
    }

    fclose(file);

    return httpd_resp_send_chunk(req, NULL, 0);
}

// Return the currently active Wi-Fi channel.
static esp_err_t wifi_channel_get_handler(httpd_req_t *req)
{
    uint8_t channel;
    wifi_second_chan_t secondary_channel;

    esp_err_t ret = esp_wifi_get_channel(
        &channel,
        &secondary_channel
    );

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Cannot get active Wi-Fi channel: %s",
            esp_err_to_name(ret)
        );

        return send_wifi_channel_error(
            req,
            "500 Internal Server Error",
            "Cannot read active Wi-Fi channel"
        );
    }

    char response[32];

    snprintf(
        response,
        sizeof(response),
        "{\"channel\":%u}",
        (unsigned int)channel
    );

    httpd_resp_set_type(req, "application/json");

    httpd_resp_set_hdr(
        req,
        "Cache-Control",
        "no-store"
    );

    ESP_LOGI(
        TAG,
        "Active Wi-Fi channel: %u",
        (unsigned int)channel
    );

    return httpd_resp_sendstr(req, response);
}

// Send a JSON error response.
static esp_err_t send_wifi_channel_error(
    httpd_req_t *req,
    const char *status,
    const char *message
)
{
    char response[160];

    snprintf(
        response,
        sizeof(response),
        "{\"success\":false,\"error\":\"%s\"}",
        message
    );

    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    return httpd_resp_sendstr(req, response);
}

// Receive a new Wi-Fi channel and apply it immediately.
static esp_err_t wifi_channel_post_handler(httpd_req_t *req)
{
    if (req->content_len == 0 ||
        req->content_len >= WIFI_CHANNEL_BODY_SIZE) {

        return send_wifi_channel_error(
            req,
            "400 Bad Request",
            "Invalid request body size"
        );
    }

    char body[WIFI_CHANNEL_BODY_SIZE] = {0};

    int received = httpd_req_recv(
        req,
        body,
        req->content_len
    );

    if (received <= 0 ||
        received != req->content_len) {

        return send_wifi_channel_error(
            req,
            "400 Bad Request",
            "Cannot receive request body"
        );
    }

    body[received] = '\0';

    unsigned int channel = 0;
    char extra;

    // Accept JSON in the form {"channel":36}.
    if (sscanf(
            body,
            " { \"channel\" : %u } %c",
            &channel,
            &extra
        ) != 1) {

        return send_wifi_channel_error(
            req,
            "400 Bad Request",
            "Invalid JSON format"
        );
    }

    if (channel > UINT8_MAX ||
        !wifi_channel_is_valid((uint8_t)channel)) {

        ESP_LOGW(
            TAG,
            "Rejected Wi-Fi channel: %u",
            channel
        );

        return send_wifi_channel_error(
            req,
            "400 Bad Request",
            "Unsupported Wi-Fi channel"
        );
    }

    uint8_t previous_channel = wifi_channel_config_get();

    // Apply the new channel immediately.
    esp_err_t ret = wifi_ap_set_channel((uint8_t)channel);

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Cannot apply Wi-Fi channel %u: %s",
            channel,
            esp_err_to_name(ret)
        );

        if (ret == ESP_ERR_INVALID_STATE) {
            return send_wifi_channel_error(
                req,
                "409 Conflict",
                "Current Wi-Fi band does not support this channel change"
            );
        }

        return send_wifi_channel_error(
            req,
            "500 Internal Server Error",
            "Cannot apply Wi-Fi channel"
        );
    }

    bool changed = (previous_channel != (uint8_t)channel);

    ESP_LOGI(
        TAG,
        "Wi-Fi channel applied: %u, changed=%d",
        channel,
        changed
    );

    char response[128];

    snprintf(
        response,
        sizeof(response),
        "{\"success\":true,\"channel\":%u,\"changed\":%s}",
        channel,
        changed ? "true" : "false"
    );

    httpd_resp_set_type(req, "application/json");

    httpd_resp_set_hdr(
        req,
        "Cache-Control",
        "no-store"
    );

    return httpd_resp_sendstr(req, response);
}

// Initialize the HTTP server.
esp_err_t web_server_init(void)
{
    // Mount LittleFS before starting the server.
    esp_err_t ret = littlefs_init();

    if (ret != ESP_OK) {
        return ret;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();

    config.server_port = HTTP_SERVER_PORT;
    config.ctrl_port = HTTP_SERVER_CTRL_PORT;

    config.max_open_sockets = 7;
    config.max_uri_handlers = 4;

    config.stack_size = 6144;

    config.lru_purge_enable = true;

    ret = httpd_start(&http_server, &config);

    if (ret != ESP_OK) {
        ESP_LOGE(
            TAG,
            "Cannot start HTTP server: %s",
            esp_err_to_name(ret)
        );

        return ret;
    }

    // Register the root page endpoint.
    const httpd_uri_t root_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = root_handler,
        .user_ctx = NULL
    };

    ret = httpd_register_uri_handler(
        http_server,
        &root_uri
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register root URI");

        httpd_stop(http_server);
        http_server = NULL;

        return ret;
    }

    // Register the background image endpoint.
    const httpd_uri_t background_uri = {
        .uri = "/background.jpg",
        .method = HTTP_GET,
        .handler = background_handler,
        .user_ctx = NULL
    };

    ret = httpd_register_uri_handler(
        http_server,
        &background_uri
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register background URI");

        httpd_stop(http_server);
        http_server = NULL;

        return ret;
    }

    // Register the Wi-Fi channel GET endpoint.
    const httpd_uri_t wifi_channel_get_uri = {
        .uri = "/api/wifi/channel",
        .method = HTTP_GET,
        .handler = wifi_channel_get_handler,
        .user_ctx = NULL
    };

    ret = httpd_register_uri_handler(
        http_server,
        &wifi_channel_get_uri
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register Wi-Fi channel GET URI");

        httpd_stop(http_server);
        http_server = NULL;

        return ret;
    }

    // Register the Wi-Fi channel POST endpoint.
    const httpd_uri_t wifi_channel_post_uri = {
        .uri = "/api/wifi/channel",
        .method = HTTP_POST,
        .handler = wifi_channel_post_handler,
        .user_ctx = NULL
    };

    ret = httpd_register_uri_handler(
        http_server,
        &wifi_channel_post_uri
    );

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Cannot register Wi-Fi channel POST URI");

        httpd_stop(http_server);
        http_server = NULL;

        return ret;
    }

    ESP_LOGI(
        TAG,
        "HTTP server started on port %d",
        HTTP_SERVER_PORT
    );

    ESP_LOGI(TAG, "Wi-Fi channel API registered");

    return ESP_OK;
}
