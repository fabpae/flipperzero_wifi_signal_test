#include <furi.h>
#include <furi_hal.h>
#include <furi_hal_power.h>
#include <furi_hal_serial.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

#define UART_BAUD 115200
#define MAX_APS 32
#define ESSID_MAX 33
#define BSSID_LEN 18
#define LINE_BUF_MAX 192
#define RX_RING_CAP 1024

typedef enum {
    ScreenMainMenu = 0,
    ScreenApList,
    ScreenSelectAp,
    ScreenLiveRssi,
    ScreenApInfo,
} ScreenMode;

typedef enum {
    MainItemScan = 0,
    MainItemListAp,
    MainItemSelectAp,
    MainItemInfo,
    MainItemLiveRssi,
    MainItemReset,
    MainItemCount,
} MainMenuItem;

typedef struct {
    bool used;
    char bssid[BSSID_LEN];
    char essid[ESSID_MAX];
    int16_t rssi;
    uint8_t channel;
} ApEntry;

typedef struct {
    FuriMutex* mutex;
    FuriThread* rx_thread;
    FuriHalSerialHandle* serial;
    FuriStreamBuffer* rx_stream;
    FuriMessageQueue* event_queue;
    ViewPort* view_port;
    Gui* gui;
    volatile bool running;

    ScreenMode screen;
    MainMenuItem main_idx;
    uint8_t scan_cmd_opt; // 0 = ap, 1 = stop
    bool scanning;

    ApEntry aps[MAX_APS];
    size_t ap_count;

    size_t list_cursor;
    int selected_idx[2];
    uint8_t selected_count;

    uint8_t live_focus;
    uint8_t info_focus;
    bool live_zoomed;
    int single_view_idx;

    uint32_t anim_tick;

    char line_buf[LINE_BUF_MAX];
    size_t line_len;
} AppState;

static const char* rssi_quality_en(int16_t rssi) {
    if(rssi >= -50) return "Excellent";
    if(rssi >= -60) return "Very Good";
    if(rssi >= -70) return "Good";
    if(rssi >= -80) return "Fair";
    return "Weak";
}

static void trim_ws(char* str) {
    size_t len = strlen(str);
    while(len > 0 && (str[len - 1] == ' ' || str[len - 1] == '\r' || str[len - 1] == '\n' ||
                       str[len - 1] == '\t')) {
        str[len - 1] = '\0';
        len--;
    }
}

static const char* find_ci(const char* h, const char* n) {
    if(!h || !n || !n[0]) return NULL;
    size_t n_len = strlen(n);
    for(const char* p = h; *p; p++) {
        size_t i = 0;
        while(i < n_len && p[i] &&
              tolower((unsigned char)p[i]) == tolower((unsigned char)n[i])) {
            i++;
        }
        if(i == n_len) return p;
    }
    return NULL;
}

static void send_cmd(AppState* app, const char* cmd) {
    if(!app || !app->running || !app->serial || !cmd) return;
    furi_hal_serial_tx(app->serial, (const uint8_t*)cmd, strlen(cmd));
    const uint8_t eol[2] = {'\r', '\n'};
    furi_hal_serial_tx(app->serial, eol, sizeof(eol));
}

static void rx_cb(FuriHalSerialHandle* handle, FuriHalSerialRxEvent event, void* ctx) {
    AppState* app = ctx;
    if(!app || !app->running || !app->rx_stream || !handle) return;
    if(event & FuriHalSerialRxEventData) {
        uint8_t buf[32];
        size_t i = 0;
        while(i < sizeof(buf) && furi_hal_serial_async_rx_available(handle)) {
            buf[i++] = furi_hal_serial_async_rx(handle);
        }
        if(i > 0 && app->running && app->rx_stream) {
            furi_stream_buffer_send(app->rx_stream, buf, i, 0);
        }
    }
}

static bool parse_ap_line(
    const char* line,
    int16_t* rssi_out,
    uint8_t* ch_out,
    char* bssid_out,
    char* essid_out) {
    const char* p_rssi = find_ci(line, "RSSI:");
    const char* p_ch = find_ci(line, "Ch:");
    const char* p_bssid = find_ci(line, "BSSID:");
    const char* p_essid = find_ci(line, "ESSID:");
    if(!p_essid) p_essid = find_ci(line, "SSID:");
    if(!p_rssi || !p_ch || !p_bssid || !p_essid) return false;

    int rssi = 0;
    int ch = 0;
    if(sscanf(p_rssi + 5, "%d", &rssi) != 1) return false;
    if(sscanf(p_ch + 3, "%d", &ch) != 1) return false;

    const char* b_start = p_bssid + 6;
    while(*b_start == ' ') b_start++;
    size_t b_len = 0;
    while(b_start[b_len] && b_start[b_len] != ' ' && b_len < BSSID_LEN - 1) {
        b_len++;
    }
    if(b_len < 11) return false;
    memcpy(bssid_out, b_start, b_len);
    bssid_out[b_len] = '\0';

    const char* e_start = (find_ci(p_essid, "ESSID:") == p_essid) ? (p_essid + 6) :
                                                                         (p_essid + 5);
    if(*e_start == ' ') e_start++;
    snprintf(essid_out, ESSID_MAX, "%s", e_start);
    trim_ws(essid_out);
    if(essid_out[0] == '\0') {
        snprintf(essid_out, ESSID_MAX, "<Hidden>");
    }

    *rssi_out = (int16_t)rssi;
    *ch_out = (uint8_t)ch;
    return true;
}

static int find_by_bssid_locked(const AppState* app, const char* bssid) {
    if(!bssid || !bssid[0]) return -1;
    for(size_t i = 0; i < app->ap_count; i++) {
        if(app->aps[i].used && strncmp(app->aps[i].bssid, bssid, BSSID_LEN) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static size_t list_total_rows(const AppState* app) {
    if(app->screen == ScreenApList) {
        return app->ap_count + 1;
    }
    return app->ap_count;
}

static void sort_locked(AppState* app) {
    char cur_bssid[BSSID_LEN] = {0};
    if(app->ap_count > 0) {
        if(app->screen == ScreenApList) {
            if(app->list_cursor > 0 && (app->list_cursor - 1) < app->ap_count) {
                snprintf(cur_bssid, BSSID_LEN, "%s", app->aps[app->list_cursor - 1].bssid);
            }
        } else if(app->list_cursor < app->ap_count) {
            snprintf(cur_bssid, BSSID_LEN, "%s", app->aps[app->list_cursor].bssid);
        }
    }

    char sel_bssid[2][BSSID_LEN] = {{0}, {0}};
    uint8_t old_sel = app->selected_count;
    if(old_sel > 2) old_sel = 2;
    for(uint8_t s = 0; s < old_sel; s++) {
        int idx = app->selected_idx[s];
        if(idx >= 0 && (size_t)idx < app->ap_count) {
            snprintf(sel_bssid[s], BSSID_LEN, "%s", app->aps[idx].bssid);
        }
    }

    char single_bssid[BSSID_LEN] = {0};
    if(app->single_view_idx >= 0 && (size_t)app->single_view_idx < app->ap_count) {
        snprintf(single_bssid, BSSID_LEN, "%s", app->aps[app->single_view_idx].bssid);
    }

    for(size_t i = 0; i < app->ap_count; i++) {
        for(size_t j = i + 1; j < app->ap_count; j++) {
            if(app->aps[j].rssi > app->aps[i].rssi) {
                ApEntry tmp = app->aps[i];
                app->aps[i] = app->aps[j];
                app->aps[j] = tmp;
            }
        }
    }

    if(cur_bssid[0]) {
        int c = find_by_bssid_locked(app, cur_bssid);
        if(c >= 0) {
            app->list_cursor = (app->screen == ScreenApList) ? (size_t)(c + 1) : (size_t)c;
        } else {
            app->list_cursor = 0;
        }
    } else if(app->screen != ScreenApList) {
        app->list_cursor = 0;
    }

    app->selected_idx[0] = -1;
    app->selected_idx[1] = -1;
    app->selected_count = 0;
    for(uint8_t s = 0; s < old_sel; s++) {
        if(sel_bssid[s][0]) {
            int idx = find_by_bssid_locked(app, sel_bssid[s]);
            if(idx >= 0 && app->selected_count < 2) {
                app->selected_idx[app->selected_count++] = idx;
            }
        }
    }
    if(single_bssid[0]) {
        app->single_view_idx = find_by_bssid_locked(app, single_bssid);
    }
    if(app->selected_count > 0 && app->live_focus >= app->selected_count) {
        app->live_focus = 0;
    }
    if(app->selected_count > 0 && app->info_focus >= app->selected_count) {
        app->info_focus = 0;
    }
}

static void upsert_locked(AppState* app, const char* bssid, const char* essid, int16_t rssi, uint8_t ch) {
    for(size_t i = 0; i < app->ap_count; i++) {
        if(app->aps[i].used && strncmp(app->aps[i].bssid, bssid, BSSID_LEN) == 0) {
            app->aps[i].rssi = rssi;
            app->aps[i].channel = ch;
            if(strcmp(essid, "<Hidden>") != 0) {
                snprintf(app->aps[i].essid, ESSID_MAX, "%s", essid);
            }
            sort_locked(app);
            return;
        }
    }
    if(app->ap_count < MAX_APS) {
        ApEntry* e = &app->aps[app->ap_count++];
        memset(e, 0, sizeof(*e));
        e->used = true;
        snprintf(e->bssid, BSSID_LEN, "%s", bssid);
        snprintf(e->essid, ESSID_MAX, "%s", essid);
        e->rssi = rssi;
        e->channel = ch;
        sort_locked(app);
    }
}

static void restart_scan_locked(AppState* app) {
    send_cmd(app, "stopscan");
    furi_delay_ms(20);
    memset(app->aps, 0, sizeof(app->aps));
    app->ap_count = 0;
    app->list_cursor = 0;
    app->selected_idx[0] = -1;
    app->selected_idx[1] = -1;
    app->selected_count = 0;
    app->single_view_idx = -1;
    app->live_focus = 0;
    app->info_focus = 0;
    app->live_zoomed = false;
    app->scan_cmd_opt = 0;
    app->scanning = true;
    send_cmd(app, "scanap");
}

static void apply_scan_opt_locked(AppState* app) {
    if(app->scan_cmd_opt == 0) {
        restart_scan_locked(app);
    } else {
        app->scanning = false;
        send_cmd(app, "stopscan");
    }
}

static void process_line(AppState* app, char* line) {
    if(!app || !app->running || !line) return;
    trim_ws(line);
    if(!line[0]) return;
    int16_t rssi = 0;
    uint8_t ch = 0;
    char bssid[BSSID_LEN] = {0};
    char essid[ESSID_MAX] = {0};
    if(parse_ap_line(line, &rssi, &ch, bssid, essid)) {
        if(app->running && app->mutex &&
           furi_mutex_acquire(app->mutex, furi_ms_to_ticks(30)) == FuriStatusOk) {
            if(app->running) {
                upsert_locked(app, bssid, essid, rssi, ch);
            }
            furi_mutex_release(app->mutex);
        }
    }
}

static int32_t rx_thread_fn(void* ctx) {
    AppState* app = ctx;
    if(!app) return 0;
    uint8_t ch = 0;
    while(app->running && app->rx_stream) {
        size_t got = furi_stream_buffer_receive(app->rx_stream, &ch, 1, furi_ms_to_ticks(50));
        if(!app->running) break;
        if(got == 1) {
            if(ch == '\n') {
                app->line_buf[app->line_len] = '\0';
                process_line(app, app->line_buf);
                app->line_len = 0;
            } else if(ch != '\r') {
                if(app->line_len < LINE_BUF_MAX - 1) {
                    app->line_buf[app->line_len++] = (char)ch;
                } else {
                    app->line_len = 0;
                }
            }
        }
    }
    return 0;
}

static int get_slot(const AppState* app, int idx) {
    for(uint8_t s = 0; s < app->selected_count && s < 2; s++) {
        if(app->selected_idx[s] == idx) return (int)s;
    }
    return -1;
}

static void toggle_sel_locked(AppState* app, int idx) {
    if(idx < 0 || (size_t)idx >= app->ap_count) return;
    int ex = get_slot(app, idx);
    if(ex >= 0) {
        for(uint8_t s = (uint8_t)ex; s + 1 < app->selected_count; s++) {
            app->selected_idx[s] = app->selected_idx[s + 1];
        }
        app->selected_count--;
        app->selected_idx[app->selected_count] = -1;
        return;
    }
    if(app->selected_count < 2) {
        app->selected_idx[app->selected_count++] = idx;
    } else {
        app->selected_idx[0] = app->selected_idx[1];
        app->selected_idx[1] = idx;
    }
}

static void draw_scrollbar(Canvas* c, size_t total, size_t pos) {
    const uint8_t x = 125;
    const uint8_t y = 1;
    const uint8_t h = 62;
    canvas_draw_line(c, x + 1, y, x + 1, y + h);
    if(total <= 1) {
        canvas_draw_box(c, x, y, 3, h);
        return;
    }
    uint8_t thumb_h = (uint8_t)(h / total);
    if(thumb_h < 6) thumb_h = 6;
    if(thumb_h > h) thumb_h = h;
    uint8_t max_travel = (uint8_t)(h - thumb_h);
    uint8_t thumb_y = (uint8_t)(y + ((pos * max_travel) / (total - 1)));
    canvas_draw_box(c, x, thumb_y, 3, thumb_h);
}

static void draw_marauder_row(
    Canvas* c,
    uint8_t y,
    bool selected,
    const char* label,
    const char* right_val,
    bool inline_selector) {
    const uint8_t row_h = 15;
    if(selected) {
        canvas_set_color(c, ColorBlack);
        canvas_draw_box(c, 0, y, 122, row_h);
        canvas_set_color(c, ColorWhite);
    } else {
        canvas_set_color(c, ColorBlack);
    }

    canvas_set_font(c, FontPrimary);
    canvas_draw_str(c, 4, y + 11, label);

    if(right_val && right_val[0]) {
        char buf[24];
        if(inline_selector) {
            snprintf(buf, sizeof(buf), "< %s >", right_val);
        } else {
            snprintf(buf, sizeof(buf), "%s >", right_val);
        }
        uint8_t w = canvas_string_width(c, buf);
        uint8_t x = (w < 114) ? (uint8_t)(120 - w) : 56;
        canvas_draw_str(c, x, y + 11, buf);
    }

    canvas_set_color(c, ColorBlack);
}

static void draw_name_fit(
    Canvas* c,
    uint8_t x,
    uint8_t y,
    uint8_t max_w,
    const char* text,
    bool scroll_active,
    uint32_t tick) {
    char buf[ESSID_MAX];
    snprintf(buf, sizeof(buf), "%s", text);
    uint8_t text_w = canvas_string_width(c, buf);

    if(!scroll_active || text_w <= max_w) {
        while(canvas_string_width(c, buf) > max_w && strlen(buf) > 1) {
            buf[strlen(buf) - 1] = '\0';
        }
        canvas_draw_str(c, x, y, buf);
        return;
    }

    size_t len = strlen(buf);
    uint16_t shift = (uint16_t)((tick / 3) % (len + 4));
    if(shift < len) {
        canvas_draw_str(c, x, y, &buf[shift]);
    } else {
        canvas_draw_str(c, x, y, buf);
    }
}

static void draw_bar(Canvas* c, uint8_t x, uint8_t y, uint8_t w, uint8_t h, int16_t rssi) {
    canvas_draw_frame(c, x, y, w, h);
    if(w > 2 && h > 2) {
        int16_t clamped = rssi;
        if(clamped < -95) clamped = -95;
        if(clamped > -35) clamped = -35;
        uint8_t fill = (uint8_t)(((int32_t)(clamped - (-95)) * (w - 2)) / 60);
        if(fill > 0) canvas_draw_box(c, x + 1, y + 1, fill, h - 2);
    }
}

static void draw_single_ap_monitor(Canvas* c, const ApEntry* ap, const char* tag, uint32_t tick) {
    canvas_set_font(c, FontSecondary);
    char hdr[36];
    snprintf(hdr, sizeof(hdr), "%s  Ch:%u", tag, (unsigned)ap->channel);
    canvas_draw_str(c, 0, 10, hdr);
    canvas_draw_line(c, 0, 12, 127, 12);

    canvas_set_font(c, FontPrimary);
    draw_name_fit(c, 0, 25, 126, ap->essid, true, tick);

    canvas_set_font(c, FontBigNumbers);
    char rssi_b[12];
    snprintf(rssi_b, sizeof(rssi_b), "%d", ap->rssi);
    canvas_draw_str(c, 0, 46, rssi_b);

    canvas_set_font(c, FontSecondary);
    canvas_draw_str(c, 50, 35, "dBm");
    canvas_draw_str(c, 50, 46, rssi_quality_en(ap->rssi));
    draw_bar(c, 0, 50, 127, 13, ap->rssi);
}

static void draw_ap_info_view(Canvas* c, const AppState* app) {
    canvas_set_font(c, FontSecondary);

    const ApEntry* ap = NULL;
    char title[36];

    if(app->selected_count > 0) {
        uint8_t f = (app->info_focus < app->selected_count) ? app->info_focus : 0;
        int idx = app->selected_idx[f];
        if(idx >= 0 && (size_t)idx < app->ap_count) {
            ap = &app->aps[idx];
            snprintf(
                title,
                sizeof(title),
                "AP Info [%u/%u]",
                (unsigned)(f + 1),
                (unsigned)app->selected_count);
        }
    } else if(app->ap_count > 0) {
        size_t idx = (app->list_cursor > 0 && app->screen == ScreenApList) ? (app->list_cursor - 1) :
                     (app->list_cursor < app->ap_count) ? app->list_cursor :
                                                           0;
        ap = &app->aps[idx];
        snprintf(title, sizeof(title), "AP Info (Top)");
    }

    canvas_draw_str(c, 0, 10, title);
    canvas_draw_line(c, 0, 12, 127, 12);

    if(!ap) {
        canvas_draw_str(c, 0, 28, "No AP data yet.");
        canvas_draw_str(c, 0, 42, "Start scan or select AP.");
        return;
    }

    draw_name_fit(c, 0, 22, 126, ap->essid, true, app->anim_tick);

    char mac_line[32];
    snprintf(mac_line, sizeof(mac_line), "MAC: %s", ap->bssid);
    canvas_draw_str(c, 0, 34, mac_line);

    char ch_rssi_line[40];
    snprintf(
        ch_rssi_line,
        sizeof(ch_rssi_line),
        "Ch:%u  RSSI:%d dBm",
        (unsigned)ap->channel,
        ap->rssi);
    canvas_draw_str(c, 0, 46, ch_rssi_line);

    char qual_line[36];
    snprintf(qual_line, sizeof(qual_line), "Signal: %s", rssi_quality_en(ap->rssi));
    canvas_draw_str(c, 0, 58, qual_line);
}

static void draw_cb(Canvas* canvas, void* ctx) {
    AppState* app = ctx;
    if(!app || !app->running || !app->mutex) return;
    if(furi_mutex_acquire(app->mutex, furi_ms_to_ticks(15)) != FuriStatusOk) return;
    if(!app->running) {
        furi_mutex_release(app->mutex);
        return;
    }

    app->anim_tick++;
    canvas_clear(canvas);

    if(app->screen == ScreenMainMenu) {
        char list_val[16];
        snprintf(list_val, sizeof(list_val), "ap (%zu)", app->ap_count);

        char sel_val[16];
        snprintf(sel_val, sizeof(sel_val), "%u/2", (unsigned)app->selected_count);

        const char* scan_opt = (app->scan_cmd_opt == 0) ? "ap" : "stop";
        const char* labels[MainItemCount] = {"Scan", "List", "Select", "Info", "Live", "Reset"};
        const char* rvals[MainItemCount] = {scan_opt, list_val, sel_val, "ap", "rssi", "scan"};
        const bool sel_mode[MainItemCount] = {true, false, false, false, false, false};

        const size_t vis = 4;
        size_t start = (app->main_idx >= vis) ? (size_t)(app->main_idx - vis + 1) : 0;
        for(size_t row = 0; row < vis; row++) {
            size_t idx = start + row;
            if(idx >= MainItemCount) break;
            draw_marauder_row(
                canvas,
                (uint8_t)(row * 16),
                (idx == (size_t)app->main_idx),
                labels[idx],
                rvals[idx],
                sel_mode[idx]);
        }
        draw_scrollbar(canvas, MainItemCount, (size_t)app->main_idx);
        furi_mutex_release(app->mutex);
        return;
    }

    if(app->screen == ScreenApInfo) {
        draw_ap_info_view(canvas, app);
        furi_mutex_release(app->mutex);
        return;
    }

    if(app->screen == ScreenApList || app->screen == ScreenSelectAp) {
        canvas_set_font(canvas, FontSecondary);
        char hdr[40];
        if(app->screen == ScreenSelectAp) {
            snprintf(hdr, sizeof(hdr), "Select ap (%u/2)", (unsigned)app->selected_count);
        } else {
            snprintf(
                hdr,
                sizeof(hdr),
                "List ap (%zu) %s",
                app->ap_count,
                app->scanning ? "SCAN" : "PAUS");
        }
        canvas_draw_str(canvas, 0, 10, hdr);
        canvas_draw_line(canvas, 0, 12, 122, 12);

        size_t total_rows = list_total_rows(app);
        if(total_rows == 0) {
            canvas_set_font(canvas, FontPrimary);
            canvas_draw_str(canvas, 4, 30, app->scanning ? "Scanning APs..." : "Scan stopped");
            canvas_set_font(canvas, FontSecondary);
            canvas_draw_str(canvas, 4, 46, "Back: Menu  < / >: ap/stop");
            furi_mutex_release(app->mutex);
            return;
        }

        const size_t vis = 3;
        size_t start = (app->list_cursor >= vis) ? (app->list_cursor - vis + 1) : 0;
        for(size_t r = 0; r < vis; r++) {
            size_t row_idx = start + r;
            if(row_idx >= total_rows) break;
            bool is_cur = (row_idx == app->list_cursor);
            uint8_t ry = (uint8_t)(15 + r * 16);

            if(is_cur) {
                canvas_set_color(canvas, ColorBlack);
                canvas_draw_box(canvas, 0, ry, 122, 15);
                canvas_set_color(canvas, ColorWhite);
            } else {
                canvas_set_color(canvas, ColorBlack);
            }

            canvas_set_font(canvas, FontSecondary);
            if(app->screen == ScreenApList && row_idx == 0) {
                canvas_draw_str(canvas, 3, ry + 11, "[ Reset List & Scan ]");
            } else {
                size_t ap_i = (app->screen == ScreenApList) ? (row_idx - 1) : row_idx;
                if(ap_i < app->ap_count) {
                    const ApEntry* ap = &app->aps[ap_i];
                    int slot = get_slot(app, (int)ap_i);
                    char prefix = (slot >= 0) ? (char)('1' + slot) : ' ';

                    char right_info[22];
                    snprintf(
                        right_info,
                        sizeof(right_info),
                        "%d %s",
                        ap->rssi,
                        rssi_quality_en(ap->rssi));
                    uint8_t right_w = canvas_string_width(canvas, right_info);

                    char left_prefix[4];
                    snprintf(left_prefix, sizeof(left_prefix), "%c", prefix);
                    uint8_t prefix_w = canvas_string_width(canvas, left_prefix);
                    canvas_draw_str(canvas, 2, ry + 11, left_prefix);

                    uint8_t name_x = (uint8_t)(2 + prefix_w + 1);
                    uint8_t right_x = (uint8_t)(120 - right_w);
                    uint8_t max_name_w =
                        (right_x > name_x + 4) ? (uint8_t)(right_x - name_x - 3) : 24;

                    draw_name_fit(
                        canvas,
                        name_x,
                        ry + 11,
                        max_name_w,
                        ap->essid,
                        is_cur,
                        app->anim_tick);
                    canvas_draw_str(canvas, right_x, ry + 11, right_info);
                }
            }
            canvas_set_color(canvas, ColorBlack);
        }
        draw_scrollbar(canvas, total_rows, app->list_cursor);
        furi_mutex_release(app->mutex);
        return;
    }

    if(app->single_view_idx >= 0 && (size_t)app->single_view_idx < app->ap_count) {
        draw_single_ap_monitor(canvas, &app->aps[app->single_view_idx], "AP", app->anim_tick);
        furi_mutex_release(app->mutex);
        return;
    }

    if(app->selected_count == 0) {
        if(app->ap_count > 0) {
            draw_single_ap_monitor(canvas, &app->aps[0], "TOP AP", app->anim_tick);
        } else {
            canvas_set_font(canvas, FontPrimary);
            canvas_draw_str(canvas, 4, 30, "No APs yet");
        }
        furi_mutex_release(app->mutex);
        return;
    }

    if(app->selected_count == 1) {
        int idx = app->selected_idx[0];
        if(idx >= 0 && (size_t)idx < app->ap_count) {
            draw_single_ap_monitor(canvas, &app->aps[idx], "[1]", app->anim_tick);
        }
        furi_mutex_release(app->mutex);
        return;
    }

    uint8_t f = (app->live_focus < 2) ? app->live_focus : 0;
    int f_idx = app->selected_idx[f];
    if(app->live_zoomed && f_idx >= 0 && (size_t)f_idx < app->ap_count) {
        char ztag[12];
        snprintf(ztag, sizeof(ztag), "ZOOM [%u]", (unsigned)(f + 1));
        draw_single_ap_monitor(canvas, &app->aps[f_idx], ztag, app->anim_tick);
        furi_mutex_release(app->mutex);
        return;
    }

    canvas_set_font(canvas, FontSecondary);
    char hdr[36];
    snprintf(hdr, sizeof(hdr), "Live [%u] %s", (unsigned)(f + 1), app->scanning ? "SCAN" : "PAUS");
    canvas_draw_str(canvas, 0, 10, hdr);
    canvas_draw_line(canvas, 0, 12, 127, 12);

    for(uint8_t s = 0; s < 2; s++) {
        int idx = app->selected_idx[s];
        uint8_t by = (uint8_t)(15 + s * 24);
        if(idx < 0 || (size_t)idx >= app->ap_count) continue;
        const ApEntry* ap = &app->aps[idx];
        char prefix[5];
        snprintf(
            prefix,
            sizeof(prefix),
            "%c%u:",
            (app->live_focus == s) ? '>' : ' ',
            (unsigned)(s + 1));
        canvas_draw_str(canvas, 0, by + 8, prefix);

        char tail[20];
        snprintf(tail, sizeof(tail), "%d %s", ap->rssi, rssi_quality_en(ap->rssi));
        uint8_t tail_w = canvas_string_width(canvas, tail);
        uint8_t tail_x = (uint8_t)(127 - tail_w);
        uint8_t name_x = 20;
        uint8_t max_nw = (tail_x > name_x + 3) ? (uint8_t)(tail_x - name_x - 2) : 20;

        draw_name_fit(
            canvas,
            name_x,
            by + 8,
            max_nw,
            ap->essid,
            app->live_focus == s,
            app->anim_tick);
        canvas_draw_str(canvas, tail_x, by + 8, tail);
        draw_bar(canvas, 0, by + 10, 127, 9, ap->rssi);
    }

    furi_mutex_release(app->mutex);
}

static void input_cb(InputEvent* ev, void* ctx) {
    FuriMessageQueue* q = ctx;
    if(q && ev) {
        furi_message_queue_put(q, ev, 0);
    }
}

int32_t wifi_signal_test_app(void* p) {
    UNUSED(p);
    AppState* app = malloc(sizeof(AppState));
    if(!app) return -1;
    memset(app, 0, sizeof(*app));
    app->selected_idx[0] = -1;
    app->selected_idx[1] = -1;
    app->single_view_idx = -1;
    app->running = true;
    app->scanning = true;

    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->rx_stream = furi_stream_buffer_alloc(RX_RING_CAP, 1);
    app->event_queue = furi_message_queue_alloc(16, sizeof(InputEvent));

    app->serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    if(app->serial) {
        furi_hal_serial_init(app->serial, UART_BAUD);
        furi_hal_serial_async_rx_start(app->serial, rx_cb, app, false);
    }

    app->rx_thread = furi_thread_alloc_ex("WifiSigRx", 4096, rx_thread_fn, app);
    if(app->rx_thread) {
        furi_thread_start(app->rx_thread);
    }
    send_cmd(app, "scanap");

    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, draw_cb, app);
    view_port_input_callback_set(app->view_port, input_cb, app->event_queue);

    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    InputEvent ev;
    while(app->running) {
        if(furi_message_queue_get(app->event_queue, &ev, furi_ms_to_ticks(150)) == FuriStatusOk) {
            if(furi_mutex_acquire(app->mutex, furi_ms_to_ticks(100)) == FuriStatusOk) {
                if(ev.type == InputTypeLong && ev.key == InputKeyOk) {
                    restart_scan_locked(app);
                } else if(ev.type == InputTypeShort) {
                    if(app->screen == ScreenMainMenu) {
                        if(ev.key == InputKeyBack) {
                            app->running = false;
                        } else if(ev.key == InputKeyUp) {
                            if(app->main_idx == 0) app->main_idx = MainItemCount - 1;
                            else app->main_idx--;
                        } else if(ev.key == InputKeyDown) {
                            app->main_idx = (MainMenuItem)((app->main_idx + 1) % MainItemCount);
                        } else if(ev.key == InputKeyLeft || ev.key == InputKeyRight) {
                            if(app->main_idx == MainItemScan) {
                                app->scan_cmd_opt = (app->scan_cmd_opt == 0) ? 1 : 0;
                            }
                        } else if(ev.key == InputKeyOk) {
                            if(app->main_idx == MainItemScan) {
                                apply_scan_opt_locked(app);
                            } else if(app->main_idx == MainItemListAp) {
                                app->list_cursor = 0;
                                app->screen = ScreenApList;
                            } else if(app->main_idx == MainItemSelectAp) {
                                app->list_cursor = 0;
                                app->screen = ScreenSelectAp;
                            } else if(app->main_idx == MainItemInfo) {
                                app->info_focus = 0;
                                app->screen = ScreenApInfo;
                            } else if(app->main_idx == MainItemLiveRssi) {
                                app->single_view_idx = -1;
                                app->live_focus = 0;
                                app->live_zoomed = false;
                                app->screen = ScreenLiveRssi;
                            } else if(app->main_idx == MainItemReset) {
                                restart_scan_locked(app);
                            }
                        }
                    } else if(app->screen == ScreenApInfo) {
                        if(ev.key == InputKeyBack || ev.key == InputKeyLeft) {
                            app->screen = ScreenMainMenu;
                        } else if(app->selected_count == 2) {
                            if(ev.key == InputKeyUp) app->info_focus = 0;
                            else if(ev.key == InputKeyDown) app->info_focus = 1;
                        }
                    } else if(app->screen == ScreenApList || app->screen == ScreenSelectAp) {
                        size_t total_rows = list_total_rows(app);
                        if(ev.key == InputKeyBack) {
                            app->screen = ScreenMainMenu;
                        } else if(ev.key == InputKeyLeft || ev.key == InputKeyRight) {
                            app->scanning = !app->scanning;
                            app->scan_cmd_opt = app->scanning ? 0 : 1;
                            send_cmd(app, app->scanning ? "scanap" : "stopscan");
                        } else if(ev.key == InputKeyUp && app->list_cursor > 0) {
                            app->list_cursor--;
                        } else if(ev.key == InputKeyDown && total_rows > 0 &&
                                  app->list_cursor + 1 < total_rows) {
                            app->list_cursor++;
                        } else if(ev.key == InputKeyOk && total_rows > 0) {
                            if(app->screen == ScreenApList && app->list_cursor == 0) {
                                restart_scan_locked(app);
                            } else {
                                size_t ap_i = (app->screen == ScreenApList) ? (app->list_cursor - 1) :
                                                                            app->list_cursor;
                                if(ap_i < app->ap_count) {
                                    if(app->screen == ScreenSelectAp) {
                                        toggle_sel_locked(app, (int)ap_i);
                                    } else {
                                        app->single_view_idx = (int)ap_i;
                                        app->live_zoomed = false;
                                        app->screen = ScreenLiveRssi;
                                    }
                                }
                            }
                        }
                    } else if(app->screen == ScreenLiveRssi) {
                        if(ev.key == InputKeyBack) {
                            if(app->live_zoomed) {
                                app->live_zoomed = false;
                            } else {
                                app->single_view_idx = -1;
                                app->screen = ScreenMainMenu;
                            }
                        } else if(ev.key == InputKeyLeft || ev.key == InputKeyRight) {
                            app->scanning = !app->scanning;
                            app->scan_cmd_opt = app->scanning ? 0 : 1;
                            send_cmd(app, app->scanning ? "scanap" : "stopscan");
                        } else if(app->single_view_idx < 0 && app->selected_count == 2) {
                            if(ev.key == InputKeyUp) app->live_focus = 0;
                            else if(ev.key == InputKeyDown) app->live_focus = 1;
                            else if(ev.key == InputKeyOk) app->live_zoomed = !app->live_zoomed;
                        }
                    }
                }
                furi_mutex_release(app->mutex);
            }
        }
        if(app->running && app->view_port) {
            view_port_update(app->view_port);
        }
    }

    // 1. Laufende Schleifen & Callbacks stoppen
    app->running = false;
    if(app->serial) {
        furi_hal_serial_tx(app->serial, (const uint8_t*)"stopscan\r\n", 10);
        furi_delay_ms(20);
        furi_hal_serial_async_rx_stop(app->serial);
    }

    // 2. RX-Thread sauber beenden
    if(app->rx_thread) {
        furi_thread_join(app->rx_thread);
        furi_thread_free(app->rx_thread);
        app->rx_thread = NULL;
    }

    // 3. UART freigeben
    if(app->serial) {
        furi_hal_serial_deinit(app->serial);
        furi_hal_serial_control_release(app->serial);
        app->serial = NULL;
    }

    // 4. GUI sauber abmelden
    if(app->gui && app->view_port) {
        view_port_enabled_set(app->view_port, false);
        gui_remove_view_port(app->gui, app->view_port);
        view_port_free(app->view_port);
        app->view_port = NULL;
        furi_record_close(RECORD_GUI);
        app->gui = NULL;
    }

    // 5. Kernel-Objekte freigeben
    if(app->event_queue) {
        furi_message_queue_free(app->event_queue);
        app->event_queue = NULL;
    }
    if(app->rx_stream) {
        furi_stream_buffer_free(app->rx_stream);
        app->rx_stream = NULL;
    }
    if(app->mutex) {
        furi_mutex_free(app->mutex);
        app->mutex = NULL;
    }

    free(app);
    return 0;
}