#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "cyw43.h"
#include "hub75.hpp"
#include "pico_graphics.hpp"

#include "lwip/pbuf.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/tcp.h"

using namespace pimoroni;

constexpr int WIDTH = 256;
constexpr int HEIGHT = 64;
constexpr int LINE_COUNT = 4;
constexpr int TEXT_SCALE = 2;
constexpr int LINE_HEIGHT = HEIGHT / LINE_COUNT;
constexpr bool BOLD_TEXT = false;
constexpr int FRAME_DELAY_MS = 8;
constexpr int SCROLL_TEXT_MAX = 96;
constexpr int HTTP_REQUEST_MAX = 3072;
constexpr int HTTP_RESPONSE_MAX = 8192;
constexpr float MIN_SPEED = 0.1f;
constexpr float MAX_SPEED = 2.0f;
constexpr uint32_t HOLD_MS = 1500;
#include "wifi_config.h"  // defines WIFI_SSID / WIFI_PASSWORD (see wifi_config.h.example)

enum AnimationMode {
    ANIM_NONE = 0,
    ANIM_SPARKLES,
    ANIM_SCANLINES,
    ANIM_WIPE,
    ANIM_DOTS,
};

enum PictureMode {
    PIC_NONE = 0,
    PIC_HEART,
    PIC_SMILEY,
    PIC_STAR,
    PIC_ROCKET,
};

struct Rgb {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

struct ScrollLine {
    char text[SCROLL_TEXT_MAX];
    Rgb color;
    float x;
    float speed;
    int direction;
    bool hold_enabled;
    bool holding;
    bool held_this_cycle;
    uint32_t hold_until;
};

Hub75 hub75(WIDTH, HEIGHT, nullptr, PANEL_GENERIC, false);
PicoGraphics_PenRGB888 graphics(WIDTH, HEIGHT, nullptr);

ScrollLine lines[LINE_COUNT] = {
    {"Raspberry Pi Interstate 75 W", {0, 150, 30}, WIDTH, 0.4f, -1, false, false, false, 0},
    {"256x64 dual-panel scrolling text", {20, 120, 255}, WIDTH, 0.55f, -1, false, false, false, 0},
    {"Connecting to Wi-Fi", {255, 180, 0}, WIDTH, 0.7f, -1, false, false, false, 0},
    {"Waiting for DHCP address", {255, 40, 120}, WIDTH, 0.85f, -1, false, false, false, 0},
};

char request_buffer[HTTP_REQUEST_MAX];
char current_ip[16] = "connecting";
uint8_t brightness_level = 6;
AnimationMode animation_mode = ANIM_NONE;
PictureMode picture_mode = PIC_NONE;
uint32_t frame_counter = 0;

struct HttpConnection {
    char request[HTTP_REQUEST_MAX];
    char response[HTTP_RESPONSE_MAX];
    size_t length;
    size_t response_len;
    size_t response_sent;
    bool responded;
};

err_t http_sent(void *arg, struct tcp_pcb *pcb, u16_t len);

void __isr dma_complete() {
    hub75.dma_complete();
}

int line_text_width(int index) {
    return graphics.measure_text(lines[index].text, TEXT_SCALE);
}

void reset_line_motion(int index) {
    if (index < 0 || index >= LINE_COUNT) return;
    int text_width = line_text_width(index);
    if (lines[index].direction == 0) {
        lines[index].x = (WIDTH - text_width) / 2.0f;
    } else {
        lines[index].x = lines[index].direction < 0 ? WIDTH : -text_width;
    }
    lines[index].holding = false;
    lines[index].held_this_cycle = false;
    lines[index].hold_until = 0;
}

void set_line(int index, const char *text, Rgb color) {
    if (index < 0 || index >= LINE_COUNT) return;
    std::snprintf(lines[index].text, sizeof(lines[index].text), "%s", text);
    lines[index].color = color;
    reset_line_motion(index);
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parse_hex_color(const char *value, Rgb &color) {
    if (value[0] == '#') value++;
    if (std::strlen(value) != 6) return false;

    int parts[6];
    for (int i = 0; i < 6; i++) {
        parts[i] = hex_value(value[i]);
        if (parts[i] < 0) return false;
    }

    color.r = (parts[0] << 4) | parts[1];
    color.g = (parts[2] << 4) | parts[3];
    color.b = (parts[4] << 4) | parts[5];
    return true;
}

void color_to_hex(const Rgb &color, char *out) {
    std::snprintf(out, 8, "#%02X%02X%02X", color.r, color.g, color.b);
}

float clamp_speed(float speed) {
    return std::max(MIN_SPEED, std::min(MAX_SPEED, speed));
}

uint8_t clamp_brightness(int value) {
    return (uint8_t)std::max(1, std::min(10, value));
}

AnimationMode parse_animation(const char *value) {
    if (std::strcmp(value, "sparkles") == 0) return ANIM_SPARKLES;
    if (std::strcmp(value, "scanlines") == 0) return ANIM_SCANLINES;
    if (std::strcmp(value, "wipe") == 0) return ANIM_WIPE;
    if (std::strcmp(value, "dots") == 0) return ANIM_DOTS;
    return ANIM_NONE;
}

PictureMode parse_picture(const char *value) {
    if (std::strcmp(value, "heart") == 0) return PIC_HEART;
    if (std::strcmp(value, "smiley") == 0) return PIC_SMILEY;
    if (std::strcmp(value, "star") == 0) return PIC_STAR;
    if (std::strcmp(value, "rocket") == 0) return PIC_ROCKET;
    return PIC_NONE;
}

void url_decode(const char *src, char *dst, size_t dst_len) {
    size_t out = 0;
    for (size_t i = 0; src[i] != '\0' && out + 1 < dst_len; i++) {
        if (src[i] == '+') {
            dst[out++] = ' ';
        } else if (src[i] == '%' && std::isxdigit((unsigned char)src[i + 1]) && std::isxdigit((unsigned char)src[i + 2])) {
            dst[out++] = (char)((hex_value(src[i + 1]) << 4) | hex_value(src[i + 2]));
            i += 2;
        } else {
            dst[out++] = src[i];
        }
    }
    dst[out] = '\0';
}

void html_escape(const char *src, char *dst, size_t dst_len) {
    size_t out = 0;
    for (size_t i = 0; src[i] != '\0' && out + 1 < dst_len; i++) {
        const char *entity = nullptr;
        switch (src[i]) {
            case '&': entity = "&amp;"; break;
            case '"': entity = "&quot;"; break;
            case '<': entity = "&lt;"; break;
            case '>': entity = "&gt;"; break;
            default: break;
        }
        if (entity) {
            size_t len = std::strlen(entity);
            if (out + len >= dst_len) break;
            std::memcpy(dst + out, entity, len);
            out += len;
        } else {
            dst[out++] = src[i];
        }
    }
    dst[out] = '\0';
}

const char *find_header_value(const char *request, const char *header) {
    const char *line = std::strstr(request, header);
    if (!line) return nullptr;
    line += std::strlen(header);
    while (*line == ' ') line++;
    return line;
}

int content_length(const char *request) {
    const char *value = find_header_value(request, "Content-Length:");
    return value ? std::atoi(value) : 0;
}

bool request_is_complete(const char *request) {
    const char *body = std::strstr(request, "\r\n\r\n");
    if (!body) return false;
    return (int)std::strlen(body + 4) >= content_length(request);
}

void apply_form_field(const char *name, const char *value) {
    char decoded[SCROLL_TEXT_MAX];
    url_decode(value, decoded, sizeof(decoded));

    if (std::strcmp(name, "brightness") == 0) {
        brightness_level = clamp_brightness(std::atoi(decoded));
        hub75.brightness = brightness_level;
        return;
    }

    if (std::strcmp(name, "animation") == 0) {
        animation_mode = parse_animation(decoded);
        return;
    }

    if (std::strcmp(name, "picture") == 0) {
        picture_mode = parse_picture(decoded);
        return;
    }

    for (int i = 0; i < LINE_COUNT; i++) {
        char text_key[8];
        char color_key[8];
        char speed_key[8];
        char direction_key[8];
        char hold_key[8];
        std::snprintf(text_key, sizeof(text_key), "t%d", i + 1);
        std::snprintf(color_key, sizeof(color_key), "c%d", i + 1);
        std::snprintf(speed_key, sizeof(speed_key), "s%d", i + 1);
        std::snprintf(direction_key, sizeof(direction_key), "d%d", i + 1);
        std::snprintf(hold_key, sizeof(hold_key), "h%d", i + 1);

        if (std::strcmp(name, text_key) == 0) {
            std::snprintf(lines[i].text, sizeof(lines[i].text), "%s", decoded);
            reset_line_motion(i);
            return;
        }

        if (std::strcmp(name, color_key) == 0) {
            parse_hex_color(decoded, lines[i].color);
            return;
        }

        if (std::strcmp(name, speed_key) == 0) {
            lines[i].speed = clamp_speed(std::strtof(decoded, nullptr));
            return;
        }

        if (std::strcmp(name, direction_key) == 0) {
            int new_direction = 0;
            if (std::strcmp(decoded, "left") == 0) {
                new_direction = -1;
            } else if (std::strcmp(decoded, "right") == 0) {
                new_direction = 1;
            }
            if (lines[i].direction != new_direction) {
                lines[i].direction = new_direction;
                reset_line_motion(i);
            }
            return;
        }

        if (std::strcmp(name, hold_key) == 0) {
            bool new_hold = std::strcmp(decoded, "1") == 0;
            if (lines[i].hold_enabled != new_hold) {
                lines[i].hold_enabled = new_hold;
                reset_line_motion(i);
            }
            return;
        }
    }
}

void parse_form_body(const char *body) {
    const char *field = body;
    while (*field != '\0') {
        const char *equals = std::strchr(field, '=');
        if (!equals) break;

        const char *amp = std::strchr(equals + 1, '&');
        size_t name_len = std::min<size_t>(equals - field, 15);
        size_t value_len = amp ? (size_t)(amp - equals - 1) : std::strlen(equals + 1);

        char name[16];
        char value[SCROLL_TEXT_MAX * 2];
        std::memcpy(name, field, name_len);
        name[name_len] = '\0';
        value_len = std::min(value_len, sizeof(value) - 1);
        std::memcpy(value, equals + 1, value_len);
        value[value_len] = '\0';

        apply_form_field(name, value);
        if (!amp) break;
        field = amp + 1;
    }
}

void make_page(char *out, size_t out_len) {
    char t[LINE_COUNT][SCROLL_TEXT_MAX * 2];
    char c[LINE_COUNT][8];
    char s[LINE_COUNT][8];
    const char *dir_left[LINE_COUNT];
    const char *dir_static[LINE_COUNT];
    const char *dir_right[LINE_COUNT];
    const char *hold_checked[LINE_COUNT];
    for (int i = 0; i < LINE_COUNT; i++) {
        html_escape(lines[i].text, t[i], sizeof(t[i]));
        color_to_hex(lines[i].color, c[i]);
        std::snprintf(s[i], sizeof(s[i]), "%.1f", lines[i].speed);
        dir_left[i] = lines[i].direction < 0 ? " selected" : "";
        dir_static[i] = lines[i].direction == 0 ? " selected" : "";
        dir_right[i] = lines[i].direction > 0 ? " selected" : "";
        hold_checked[i] = lines[i].hold_enabled ? " checked" : "";
    }
    const char *anim_none = animation_mode == ANIM_NONE ? " selected" : "";
    const char *anim_sparkles = animation_mode == ANIM_SPARKLES ? " selected" : "";
    const char *anim_scanlines = animation_mode == ANIM_SCANLINES ? " selected" : "";
    const char *anim_wipe = animation_mode == ANIM_WIPE ? " selected" : "";
    const char *anim_dots = animation_mode == ANIM_DOTS ? " selected" : "";
    const char *pic_none = picture_mode == PIC_NONE ? " selected" : "";
    const char *pic_heart = picture_mode == PIC_HEART ? " selected" : "";
    const char *pic_smiley = picture_mode == PIC_SMILEY ? " selected" : "";
    const char *pic_star = picture_mode == PIC_STAR ? " selected" : "";
    const char *pic_rocket = picture_mode == PIC_ROCKET ? " selected" : "";

    std::snprintf(out, out_len,
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n\r\n"
        "<!doctype html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Interstate 75 W</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,Segoe UI,sans-serif;background:#101418;color:#edf2f7;margin:0;padding:22px}"
        "main{max-width:560px;margin:auto}h1{font-size:24px;margin:0 0 18px}form{display:grid;gap:14px}"
        ".line{display:grid;grid-template-columns:1fr 70px;gap:10px;align-items:center}"
        ".speed{grid-column:1/-1;display:grid;grid-template-columns:auto 1fr 42px;gap:10px;align-items:center}"
        ".opts{grid-column:1/-1;display:grid;grid-template-columns:1fr 1fr;gap:10px;align-items:end}"
        ".panel{display:grid;grid-template-columns:1fr;gap:10px;border-top:1px solid #2c3642;padding-top:14px}"
        "label{display:block;font-size:13px;color:#aab6c2;margin:0 0 5px}"
        "input[type=text]{box-sizing:border-box;width:100%%;font-size:16px;padding:10px;border:1px solid #3a4652;background:#17202a;color:#fff;border-radius:6px}"
        "input[type=color]{width:70px;height:42px;border:1px solid #3a4652;background:#17202a;border-radius:6px}"
        "select{box-sizing:border-box;width:100%%;font-size:15px;padding:9px;border:1px solid #3a4652;background:#17202a;color:#fff;border-radius:6px}"
        ".check{display:flex;gap:8px;align-items:center;color:#c9d4df;font-size:15px}.check input{width:18px;height:18px}"
        "input[type=range]{width:100%%}.speed span{font-variant-numeric:tabular-nums;color:#c9d4df;text-align:right}"
        "button{font-size:17px;font-weight:700;padding:12px 14px;border:0;border-radius:6px;background:#23c483;color:#07130d}"
        "p{color:#aab6c2;line-height:1.4}"
        "</style></head><body><main><h1>Interstate 75 W Display</h1>"
        "<form method='post' action='/set'>"
        "<div class='panel'><div class='line'><div><label>Line 1</label><input name='t1' type='text' maxlength='95' value=\"%s\"></div><input name='c1' type='color' value='%s'><div class='speed'><label>Speed</label><input name='s1' type='range' min='0.1' max='2.0' step='0.1' value='%s' oninput='this.nextElementSibling.textContent=this.value'><span>%s</span></div><div class='opts'><div><label>Mode</label><select name='d1'><option value='left'%s>Left</option><option value='static'%s>Static</option><option value='right'%s>Right</option></select></div><label class='check'><input type='hidden' name='h1' value='0'><input name='h1' type='checkbox' value='1'%s>Hold</label></div></div></div>"
        "<div class='panel'><div class='line'><div><label>Line 2</label><input name='t2' type='text' maxlength='95' value=\"%s\"></div><input name='c2' type='color' value='%s'><div class='speed'><label>Speed</label><input name='s2' type='range' min='0.1' max='2.0' step='0.1' value='%s' oninput='this.nextElementSibling.textContent=this.value'><span>%s</span></div><div class='opts'><div><label>Mode</label><select name='d2'><option value='left'%s>Left</option><option value='static'%s>Static</option><option value='right'%s>Right</option></select></div><label class='check'><input type='hidden' name='h2' value='0'><input name='h2' type='checkbox' value='1'%s>Hold</label></div></div></div>"
        "<div class='panel'><div class='line'><div><label>Line 3</label><input name='t3' type='text' maxlength='95' value=\"%s\"></div><input name='c3' type='color' value='%s'><div class='speed'><label>Speed</label><input name='s3' type='range' min='0.1' max='2.0' step='0.1' value='%s' oninput='this.nextElementSibling.textContent=this.value'><span>%s</span></div><div class='opts'><div><label>Mode</label><select name='d3'><option value='left'%s>Left</option><option value='static'%s>Static</option><option value='right'%s>Right</option></select></div><label class='check'><input type='hidden' name='h3' value='0'><input name='h3' type='checkbox' value='1'%s>Hold</label></div></div></div>"
        "<div class='panel'><div class='line'><div><label>Line 4</label><input name='t4' type='text' maxlength='95' value=\"%s\"></div><input name='c4' type='color' value='%s'><div class='speed'><label>Speed</label><input name='s4' type='range' min='0.1' max='2.0' step='0.1' value='%s' oninput='this.nextElementSibling.textContent=this.value'><span>%s</span></div><div class='opts'><div><label>Mode</label><select name='d4'><option value='left'%s>Left</option><option value='static'%s>Static</option><option value='right'%s>Right</option></select></div><label class='check'><input type='hidden' name='h4' value='0'><input name='h4' type='checkbox' value='1'%s>Hold</label></div></div></div>"
        "<div class='panel'><div><label>Brightness</label><input name='brightness' type='range' min='1' max='10' step='1' value='%u' oninput='this.nextElementSibling.textContent=this.value'><span>%u</span></div>"
        "<div><label>Animation</label><select name='animation'><option value='none'%s>None</option><option value='sparkles'%s>Sparkles</option><option value='scanlines'%s>Scanlines</option><option value='wipe'%s>Color wipe</option><option value='dots'%s>Bouncing dots</option></select></div>"
        "<div><label>Picture</label><select name='picture'><option value='none'%s>None</option><option value='heart'%s>Heart</option><option value='smiley'%s>Smiley</option><option value='star'%s>Star</option><option value='rocket'%s>Rocket</option></select></div></div>"
        "<button type='submit'>Apply</button></form>"
        "<p>Network: %s<br>Address: http://%s</p>"
        "</main></body></html>",
        t[0], c[0], s[0], s[0], dir_left[0], dir_static[0], dir_right[0], hold_checked[0],
        t[1], c[1], s[1], s[1], dir_left[1], dir_static[1], dir_right[1], hold_checked[1],
        t[2], c[2], s[2], s[2], dir_left[2], dir_static[2], dir_right[2], hold_checked[2],
        t[3], c[3], s[3], s[3], dir_left[3], dir_static[3], dir_right[3], hold_checked[3],
        brightness_level, brightness_level,
        anim_none, anim_sparkles, anim_scanlines, anim_wipe, anim_dots,
        pic_none, pic_heart, pic_smiley, pic_star, pic_rocket,
        WIFI_SSID, current_ip);
}

void handle_http_request(const char *request, char *response, size_t response_len) {
    const char *body = std::strstr(request, "\r\n\r\n");
    if (std::strncmp(request, "POST /set ", 10) == 0 && body) {
        parse_form_body(body + 4);
    }

    make_page(response, response_len);
}

err_t http_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    HttpConnection *conn = static_cast<HttpConnection *>(arg);
    if (!p) {
        if (conn && !conn->responded) {
            delete conn;
        }
        tcp_arg(pcb, nullptr);
        tcp_close(pcb);
        return ERR_OK;
    }
    if (err != ERR_OK) {
        pbuf_free(p);
        delete conn;
        tcp_arg(pcb, nullptr);
        tcp_close(pcb);
        return err;
    }

    if (!conn) {
        pbuf_free(p);
        tcp_close(pcb);
        return ERR_MEM;
    }

    size_t remaining = HTTP_REQUEST_MAX - 1 - conn->length;
    size_t copy_len = std::min<size_t>(p->tot_len, remaining);
    pbuf_copy_partial(p, conn->request + conn->length, copy_len, 0);
    conn->length += copy_len;
    conn->request[conn->length] = '\0';
    tcp_recved(pcb, p->tot_len);
    pbuf_free(p);

    if (!request_is_complete(conn->request)) {
        return ERR_OK;
    }

    handle_http_request(conn->request, conn->response, sizeof(conn->response));
    conn->response_len = std::strlen(conn->response);
    conn->response_sent = 0;
    conn->responded = true;
    return http_sent(arg, pcb, 0);
}

err_t http_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    HttpConnection *conn = static_cast<HttpConnection *>(arg);
    if (!conn) return ERR_OK;

    while (conn->response_sent < conn->response_len) {
        size_t remaining = conn->response_len - conn->response_sent;
        size_t chunk = std::min<size_t>(remaining, 1024);
        u16_t sndbuf = tcp_sndbuf(pcb);
        if (sndbuf == 0) break;
        chunk = std::min<size_t>(chunk, sndbuf);

        err_t write_err = tcp_write(pcb, conn->response + conn->response_sent, chunk, TCP_WRITE_FLAG_COPY);
        if (write_err == ERR_MEM) break;
        if (write_err != ERR_OK) return write_err;
        conn->response_sent += chunk;
    }

    tcp_output(pcb);

    if (conn->response_sent >= conn->response_len) {
        delete conn;
        tcp_arg(pcb, nullptr);
        tcp_recv(pcb, nullptr);
        tcp_sent(pcb, nullptr);
        tcp_close(pcb);
    }
    return ERR_OK;
}

void http_error(void *arg, err_t err) {
    HttpConnection *conn = static_cast<HttpConnection *>(arg);
    delete conn;
}

err_t http_accept(void *arg, struct tcp_pcb *new_pcb, err_t err) {
    if (err != ERR_OK || !new_pcb) return ERR_VAL;
    HttpConnection *conn = new HttpConnection{ {}, {}, 0, 0, 0, false };
    if (!conn) {
        tcp_close(new_pcb);
        return ERR_MEM;
    }
    tcp_arg(new_pcb, conn);
    tcp_recv(new_pcb, http_recv);
    tcp_sent(new_pcb, http_sent);
    tcp_err(new_pcb, http_error);
    return ERR_OK;
}

bool start_http_server() {
    cyw43_arch_lwip_begin();
    struct tcp_pcb *server = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!server) {
        cyw43_arch_lwip_end();
        return false;
    }
    if (tcp_bind(server, IP_ANY_TYPE, 80) != ERR_OK) {
        tcp_close(server);
        cyw43_arch_lwip_end();
        return false;
    }
    server = tcp_listen(server);
    tcp_accept(server, http_accept);
    cyw43_arch_lwip_end();
    return true;
}

bool start_wifi_client() {
    if (cyw43_arch_init() != 0) {
        return false;
    }

    cyw43_arch_enable_sta_mode();
    if (cyw43_arch_wifi_connect_timeout_ms(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK, 30000) != 0) {
        return false;
    }

    cyw43_arch_lwip_begin();
    ip4addr_ntoa_r(netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]), current_ip, sizeof(current_ip));
    cyw43_arch_lwip_end();

    char address_line[SCROLL_TEXT_MAX];
    std::snprintf(address_line, sizeof(address_line), "Open http://%s", current_ip);
    char status_line[SCROLL_TEXT_MAX];
    std::snprintf(status_line, sizeof(status_line), "Wi-Fi connected: %s", WIFI_SSID);
    set_line(2, status_line, {255, 180, 0});
    set_line(3, address_line, {255, 40, 120});

    return start_http_server();
}

uint32_t now_ms() {
    return (uint32_t)to_ms_since_boot(get_absolute_time());
}

void draw_background() {
    switch (animation_mode) {
        case ANIM_SPARKLES:
            for (int i = 0; i < 28; i++) {
                int x = (i * 53 + frame_counter * 5) % WIDTH;
                int y = (i * 29 + frame_counter * 7) % HEIGHT;
                int level = 28 + ((i * 11 + frame_counter) % 50);
                graphics.set_pen(level, level, level);
                graphics.circle(Point(x, y), 1);
            }
            break;

        case ANIM_SCANLINES:
            graphics.set_pen(0, 18, 38);
            for (int y = (frame_counter / 2) % 6; y < HEIGHT; y += 6) {
                graphics.line(Point(0, y), Point(WIDTH - 1, y));
            }
            break;

        case ANIM_WIPE: {
            int x = (frame_counter * 4) % (WIDTH + 72) - 72;
            graphics.set_pen(34, 0, 54);
            graphics.rectangle(Rect(x, 0, 72, HEIGHT));
            graphics.set_pen(0, 34, 48);
            graphics.rectangle(Rect(x + 20, 0, 20, HEIGHT));
            break;
        }

        case ANIM_DOTS:
            for (int i = 0; i < 6; i++) {
                int x = (frame_counter * (i + 1) + i * 48) % (WIDTH * 2);
                if (x >= WIDTH) x = WIDTH * 2 - x;
                int y = (frame_counter * (i + 2) + i * 17) % (HEIGHT * 2);
                if (y >= HEIGHT) y = HEIGHT * 2 - y;
                graphics.set_pen(22 + i * 18, 12 + i * 10, 56 + i * 18);
                graphics.circle(Point(x, y), 5);
            }
            break;

        case ANIM_NONE:
        default:
            break;
    }
}

void draw_heart(int cx, int cy) {
    graphics.set_pen(255, 30, 80);
    graphics.circle(Point(cx - 8, cy - 7), 8);
    graphics.circle(Point(cx + 8, cy - 7), 8);
    graphics.rectangle(Rect(cx - 16, cy - 7, 32, 12));
    for (int i = 0; i < 16; i++) {
        graphics.line(Point(cx - 16 + i, cy + 5), Point(cx, cy + 22));
        graphics.line(Point(cx + 16 - i, cy + 5), Point(cx, cy + 22));
    }
    graphics.set_pen(255, 120, 150);
    graphics.circle(Point(cx - 7, cy - 9), 3);
}

void draw_smiley(int cx, int cy) {
    graphics.set_pen(255, 210, 40);
    graphics.circle(Point(cx, cy), 19);
    graphics.set_pen(20, 20, 20);
    graphics.circle(Point(cx - 7, cy - 5), 2);
    graphics.circle(Point(cx + 7, cy - 5), 2);
    graphics.line(Point(cx - 9, cy + 7), Point(cx - 4, cy + 11));
    graphics.line(Point(cx - 4, cy + 11), Point(cx + 4, cy + 11));
    graphics.line(Point(cx + 4, cy + 11), Point(cx + 9, cy + 7));
}

void draw_star(int cx, int cy) {
    graphics.set_pen(255, 220, 40);
    for (int i = 0; i < 6; i++) {
        graphics.line(Point(cx, cy - 22), Point(cx - 5 + i, cy + 8));
        graphics.line(Point(cx, cy - 22), Point(cx + 5 - i, cy + 8));
        graphics.line(Point(cx - 22, cy - 3), Point(cx + 8, cy + 2 - i));
        graphics.line(Point(cx + 22, cy - 3), Point(cx - 8, cy + 2 - i));
    }
    graphics.set_pen(255, 255, 130);
    graphics.circle(Point(cx, cy), 5);
}

void draw_rocket(int cx, int cy) {
    graphics.set_pen(200, 220, 255);
    graphics.rectangle(Rect(cx - 7, cy - 18, 14, 28));
    graphics.set_pen(255, 60, 60);
    graphics.line(Point(cx - 7, cy - 18), Point(cx, cy - 29));
    graphics.line(Point(cx + 7, cy - 18), Point(cx, cy - 29));
    graphics.line(Point(cx - 7, cy - 18), Point(cx + 7, cy - 18));
    graphics.set_pen(50, 120, 255);
    graphics.circle(Point(cx, cy - 8), 4);
    graphics.set_pen(255, 90, 30);
    graphics.line(Point(cx - 5, cy + 10), Point(cx - 12, cy + 22));
    graphics.line(Point(cx + 5, cy + 10), Point(cx + 12, cy + 22));
    graphics.set_pen(255, 210, 40);
    graphics.rectangle(Rect(cx - 4, cy + 10, 8, 16));
}

void draw_picture() {
    int cx = WIDTH - 32;
    int cy = HEIGHT / 2;
    switch (picture_mode) {
        case PIC_HEART:
            draw_heart(cx, cy);
            break;
        case PIC_SMILEY: {
            int margin = 20;
            int travel_x = (WIDTH - margin * 2) * 2;
            int travel_y = (HEIGHT - margin * 2) * 2;
            int sx = (frame_counter * 2) % travel_x;
            int sy = frame_counter % travel_y;
            if (sx > WIDTH - margin * 2) sx = travel_x - sx;
            if (sy > HEIGHT - margin * 2) sy = travel_y - sy;
            draw_smiley(margin + sx, margin + sy);
            break;
        }
        case PIC_STAR:
            draw_star(cx, cy);
            break;
        case PIC_ROCKET:
            draw_rocket(cx, cy);
            break;
        case PIC_NONE:
        default:
            break;
    }
}

void update_line_motion(int index, int text_width) {
    ScrollLine &line = lines[index];
    if (line.direction == 0) {
        line.x = (WIDTH - text_width) / 2.0f;
        return;
    }

    uint32_t now = now_ms();

    if (line.holding) {
        if (now < line.hold_until) {
            return;
        }
        line.holding = false;
    }

    line.x += line.direction * line.speed;

    if (line.hold_enabled && !line.held_this_cycle) {
        float center = (WIDTH - text_width) / 2.0f;
        bool reached_center = line.direction < 0 ? line.x <= center : line.x >= center;
        if (reached_center) {
            line.x = center;
            line.holding = true;
            line.held_this_cycle = true;
            line.hold_until = now + HOLD_MS;
            return;
        }
    }

    bool offscreen = line.direction < 0 ? line.x < -text_width : line.x > WIDTH;
    if (offscreen) {
        reset_line_motion(index);
    }
}

void draw_scroller() {
    Pen black = graphics.create_pen(0, 0, 0);
    graphics.set_pen(black);
    graphics.clear();
    draw_background();
    draw_picture();

    for (int i = 0; i < LINE_COUNT; i++) {
        graphics.set_pen(lines[i].color.r, lines[i].color.g, lines[i].color.b);
        int y = i * LINE_HEIGHT;
        graphics.text(lines[i].text, Point((int)lines[i].x, y), -1, TEXT_SCALE);
        if (BOLD_TEXT) {
            graphics.text(lines[i].text, Point((int)lines[i].x + 1, y), -1, TEXT_SCALE);
        }

        int text_width = graphics.measure_text(lines[i].text, TEXT_SCALE);
        update_line_motion(i, text_width);
    }

    hub75.update(&graphics);
    frame_counter++;
}

int main() {
    stdio_init_all();
    hub75.start(dma_complete);
    bool wifi_ok = start_wifi_client();
    if (!wifi_ok) {
        char fail_line[SCROLL_TEXT_MAX];
        std::snprintf(fail_line, sizeof(fail_line), "Wi-Fi failed: %s", WIFI_SSID);
        set_line(0, fail_line, {255, 0, 0});
        set_line(1, "Check SSID/password/signal", {255, 180, 0});
    }

    while (true) {
        draw_scroller();
        sleep_ms(FRAME_DELAY_MS);
    }
}
