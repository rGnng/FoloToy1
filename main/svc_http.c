#include "svc_http.h"
#include "svc_settings.h"
#include "svc_storage.h"
#include "svc_tts.h"
#include "ui_host.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "esp_http_server.h"
#include "esp_log.h"

static const char *TAG = "svc_http";

static httpd_handle_t s_httpd = NULL;
static portMUX_TYPE s_http_mux = portMUX_INITIALIZER_UNLOCKED;
static svc_http_launch_cb_t s_launch_cb = NULL;

static const char k_index_html[] =
"<!doctype html><html><head><meta charset=utf-8>"
"<meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>FoloPlay</title><style>"
"body{font:14px/1.4 system-ui,sans-serif;max-width:520px;margin:16px auto;padding:0 12px;color:#111;background:#fafafa}"
"h1{font-size:18px;margin:0 0 10px}h2{font-size:14px;margin:0 0 8px;border-bottom:1px solid #ddd;padding-bottom:3px}"
".box{background:#fff;border:1px solid #ddd;padding:10px;border-radius:4px;margin-bottom:12px}"
".row{display:flex;align-items:center;gap:8px;padding:5px 0;border-bottom:1px solid #eee}"
".row:last-child{border-bottom:0}.nm{flex:1;word-break:break-all}.sz{font-size:12px;color:#666}"
"button,a.b{padding:4px 8px;border:1px solid #333;background:#222;color:#fff;border-radius:3px;cursor:pointer;font-size:12px;text-decoration:none}"
"button.s,a.b{background:#fff;color:#222}"
"</style></head><body>"
"<h1>FoloPlay</h1>"
"<div class=box><h2>Upload</h2>"
"<input id=f type=file multiple style='width:100%;margin-bottom:8px'>"
"<button onclick=up()>Upload</button> <span id=st style='font-size:12px;color:#444'></span></div>"
"<div class=box><h2>Files <span id=mt style='font-weight:normal;font-size:12px;color:#666'></span></h2>"
"<div id=ls>Loading...</div></div>"
"<script>"
"const $=i=>document.getElementById(i);"
"const fmt=b=>b>=1048576?(b/1048576).toFixed(2)+' MB':b>=1024?(b/1024).toFixed(1)+' KB':b+' B';"
"async function ld(){const j=await(await fetch('/api/list')).json();"
"$('mt').textContent='('+fmt(j.used)+' / '+fmt(j.total)+')';"
"j.files.sort((a,b)=>a.name.localeCompare(b.name));"
"$('ls').innerHTML=j.files.map(x=>{"
"const u='/api/file?name='+encodeURIComponent(x.name);"
"const e=x.name.toLowerCase().endsWith('.elf');"
"return '<div class=row><span class=nm>'+x.name+'</span><span class=sz>'+fmt(x.size)+'</span>'"
"+(e?`<button onclick=\"rn('${x.name}')\">Run</button>`:'')"
"+`<a class=b href=\"${u}\" target=_blank>Open</a>`"
"+`<button class=s onclick=\"dl('${x.name}')\">Del</button></div>`;"
"}).join('')||'Empty';}"
"async function up(){const fs=$('f').files;if(!fs.length)return;"
"for(const f of fs){let n=f.name.replace(/[^A-Za-z0-9._-]/g,'_');"
"if(n.length>30){const d=n.lastIndexOf('.');n=d>0?n.slice(0,30-(n.length-d))+n.slice(d):n.slice(0,30);}"
"$('st').textContent='Uploading '+n+'...';"
"const r=await fetch('/api/upload?name='+encodeURIComponent(n),{method:'POST',body:f});"
"if(!r.ok){$('st').textContent='Error: '+await r.text();return;}}"
"$('f').value='';$('st').textContent='Done';ld();}"
"async function dl(n){if(!confirm('Delete '+n+'?'))return;"
"await fetch('/api/file?name='+encodeURIComponent(n),{method:'DELETE'});ld();}"
"async function rn(n){await fetch('/api/run?name='+encodeURIComponent(n),{method:'POST'});$('st').textContent='Launched '+n;}"
"ld();</script></body></html>";

static bool is_valid_name(const char *name)
{
    if (!name || !name[0]) return false;
    size_t len = strlen(name);
    if (len > 30) return false;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (c == '/' || c == '\\' || c < 0x21 || c > 0x7E) return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    return true;
}

static void url_decode(const char *src, char *dst, size_t dst_sz)
{
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
            char hex[3] = { src[i + 1], src[i + 2], '\0' };
            dst[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (src[i] == '+') {
            dst[j++] = ' ';
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static bool extract_query_name(httpd_req_t *req, char *out, size_t out_sz)
{
    char q[96] = {0};
    char raw[64] = {0};
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK) return false;
    if (httpd_query_key_value(q, "name", raw, sizeof(raw)) != ESP_OK) return false;
    url_decode(raw, out, out_sz);
    return is_valid_name(out);
}

static const char *content_type_for(const char *name)
{
    const char *ext = strrchr(name, '.');
    if (!ext) return "application/octet-stream";
    if (strcasecmp(ext, ".png") == 0) return "image/png";
    if (strcasecmp(ext, ".jpg") == 0 || strcasecmp(ext, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(ext, ".gif") == 0) return "image/gif";
    return "application/octet-stream";
}

static esp_err_t h_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, k_index_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t h_list(httpd_req_t *req)
{
    size_t total = 0, used = 0;
    svc_storage_get_info(&total, &used);

    httpd_resp_set_type(req, "application/json");
    char buf[160];
    snprintf(buf, sizeof(buf), "{\"used\":%u,\"total\":%u,\"files\":[",
             (unsigned)used, (unsigned)total);
    httpd_resp_sendstr_chunk(req, buf);

    DIR *d = opendir(FOLO_STORAGE_MOUNT_POINT);
    bool first = true;
    if (d) {
        struct dirent *ent;
        while ((ent = readdir(d)) != NULL) {
            if (ent->d_name[0] == '.') continue;
            char path[64];
            snprintf(path, sizeof(path), "%s/%.48s", FOLO_STORAGE_MOUNT_POINT, ent->d_name);
            struct stat st;
            unsigned sz = (stat(path, &st) == 0) ? (unsigned)st.st_size : 0;
            snprintf(buf, sizeof(buf), "%s{\"name\":\"%.48s\",\"size\":%u}",
                     first ? "" : ",", ent->d_name, sz);
            first = false;
            httpd_resp_sendstr_chunk(req, buf);
        }
        closedir(d);
    }

    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t h_get_file(httpd_req_t *req)
{
    char name[36];
    if (!extract_query_name(req, name, sizeof(name))) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid name");
    }

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
    }

    httpd_resp_set_type(req, content_type_for(name));
    uint8_t *buf = (uint8_t *)malloc(1024);
    if (!buf) {
        fclose(fp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
    }

    esp_err_t err = ESP_OK;
    while (1) {
        size_t n = fread(buf, 1, 1024, fp);
        if (n == 0) break;
        err = httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)n);
        if (err != ESP_OK) break;
    }
    free(buf);
    fclose(fp);
    if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);
    return err;
}

static esp_err_t h_upload(httpd_req_t *req)
{
    char name[36];
    if (!extract_query_name(req, name, sizeof(name))) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid name (max 30 chars)");
    }

    size_t total_len = req->content_len;
    if (total_len == 0) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty body");
    }

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);

    size_t st_total = 0, st_used = 0;
    svc_storage_get_info(&st_total, &st_used);
    struct stat st_old;
    size_t old_sz = (stat(path, &st_old) == 0) ? (size_t)st_old.st_size : 0;
    if (total_len > (st_total - st_used + old_sz)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "not enough storage space");
    }

    bool is_vpk = (strcmp(name, "voice.pak") == 0);
    if (is_vpk) svc_tts_unload_pack();

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        if (is_vpk) svc_tts_reload_pack();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
    }

    uint8_t *buf = (uint8_t *)malloc(1024);
    if (!buf) {
        fclose(fp);
        unlink(path);
        if (is_vpk) svc_tts_reload_pack();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
    }

    size_t rem = total_len;
    bool ok = true;
    while (rem > 0) {
        int want = rem > 1024 ? 1024 : (int)rem;
        int got = httpd_req_recv(req, (char *)buf, want);
        if (got <= 0) {
            if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
            ok = false;
            break;
        }
        if (fwrite(buf, 1, (size_t)got, fp) != (size_t)got) {
            ok = false;
            break;
        }
        rem -= (size_t)got;
    }

    free(buf);
    fclose(fp);

    if (!ok) {
        unlink(path);
        if (is_vpk) svc_tts_reload_pack();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");
    }

    if (is_vpk) svc_tts_reload_pack();
    svc_sleep_timer_kick();
    ui_host_refresh_apps();
    ESP_LOGI(TAG, "HTTP uploaded '%s' (%u B)", name, (unsigned)total_len);
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t h_delete_file(httpd_req_t *req)
{
    char name[36];
    if (!extract_query_name(req, name, sizeof(name))) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid name");
    }

    bool is_vpk = (strcmp(name, "voice.pak") == 0);
    if (is_vpk) svc_tts_unload_pack();

    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);
    if (unlink(path) != 0) {
        if (is_vpk) svc_tts_reload_pack();
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "delete failed");
    }

    ui_host_refresh_apps();
    ESP_LOGI(TAG, "HTTP deleted '%s'", name);
    return httpd_resp_sendstr(req, "OK");
}

static esp_err_t h_run_elf(httpd_req_t *req)
{
    char name[36];
    if (!extract_query_name(req, name, sizeof(name))) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid name");
    }
    char path[64];
    snprintf(path, sizeof(path), "%s/%s", FOLO_STORAGE_MOUNT_POINT, name);
    esp_err_t err = httpd_resp_sendstr(req, "OK");
    if (s_launch_cb) s_launch_cb(path);
    return err;
}

void svc_http_set_launch_cb(svc_http_launch_cb_t cb)
{
    s_launch_cb = cb;
}

esp_err_t svc_http_start(void)
{
    if (s_httpd) return ESP_OK;

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 4096;
    cfg.max_open_sockets = 4;
    cfg.max_uri_handlers = 8;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/",           .method = HTTP_GET,    .handler = h_index },
        { .uri = "/api/list",   .method = HTTP_GET,    .handler = h_list },
        { .uri = "/api/file",   .method = HTTP_GET,    .handler = h_get_file },
        { .uri = "/api/upload", .method = HTTP_POST,   .handler = h_upload },
        { .uri = "/api/file",   .method = HTTP_DELETE, .handler = h_delete_file },
        { .uri = "/api/run",    .method = HTTP_POST,   .handler = h_run_elf },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_register_uri_handler(s_httpd, &uris[i]);
    }

    ESP_LOGI(TAG, "Web File Manager started on port %d", cfg.server_port);
    return ESP_OK;
}

void svc_http_stop(void)
{
    portENTER_CRITICAL(&s_http_mux);
    httpd_handle_t h = s_httpd;
    s_httpd = NULL;
    portEXIT_CRITICAL(&s_http_mux);
    if (!h) return;
    httpd_stop(h);
    ESP_LOGI(TAG, "Web File Manager stopped");
}

bool svc_http_is_running(void)
{
    return s_httpd != NULL;
}
