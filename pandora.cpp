/*
 * pandora.cpp - Fox_ESP32_FW subsystem: on-ESP32 Pandora D-605 keyfob emulator
 * bridge. Ported from D4C1-Labs/arm-cortex-m3-emulator-for-flipper (ESP-IDF).
 *
 * The emulator CORE (pandora_thumb_core.c / pandora_emulator.c / pandora_ihex.c)
 * is portable C and is used UNCHANGED. This file replaces the IDF entry point
 * (main.c's app_main + the IDF-UART-driver uart_proto.c) with:
 *   - a modal loop driven from the "pandora" AT command, and
 *   - the Pandora binary wire framing (protocol.h) over Arduino's HardwareSerial.
 *
 * On entry UART0 switches from the Fox AT console (SERIAL_BAUD) to the binary
 * Pandora protocol (PANDORA_BAUD); on exit it is restored. Nothing else may write
 * to Serial while in this mode, so all the upstream ESP_LOG* calls are compiled
 * out (PA_DBG) - the only bytes on the wire are protocol frames.
 */
#include "pandora.h"
#include "config.h"

#include <Arduino.h>
#include <esp_timer.h>
#include <string.h>
#include <stdlib.h>

extern "C" {
#include "pandora_protocol.h"
#include "pandora_thumb_core.h"
#include "pandora_emulator.h"
#include "pandora_ihex.h"
}

namespace FoxPandora {

// ----------------------------------------------------------------- tunables --
#define PANDORA_BAUD            SERIAL_BAUD // = 115200; single-baud with the companion
                                            // for now. Bump BOTH sides together (and
                                            // teach the companion to parse the announced
                                            // baud) to speed up framebuffer throughput.
#define EMU_INSN_PER_TICK       120000u  // emulated instructions per service pass
#define FB_PUSH_INTERVAL_MS     50       // min framebuffer push interval (ms)
#define BTN_HOLD_THRESHOLD_MS   350u     // >= this held bitmask time => long press
#define FW_PROGRESS_EVERY       16384u   // report upload progress every N hex bytes
#define FW_FLAT_WINDOW          0x00044000u // agnostic flat-flash window for the parser
#define PANDORA_IDLE_TIMEOUT_MS 10000u   // no inbound bytes this long => leave mode

// In this mode UART0 carries the binary protocol, so NOTHING else may print to
// Serial. Debug is a no-op (route to Serial1 if you wire a separate debug UART).
#define PA_DBG(...) do {} while(0)

// ----------------------------------------------------- app context (ported) --
typedef struct {
    EmuState* emu;
    uint32_t last_oled_frames;
    uint8_t  last_rf_mode, last_rf_mod;
    uint32_t last_rf_freq;
    uint8_t  btn_mask;
    int64_t  btn_down_us[BTN_COUNT];
    uint32_t last_beep_push_ms;

    bool emu_ready; // a firmware is loaded + booted
    bool loading;   // between FW_BEGIN and FW_END
    const ArmProfile* load_prof;
    uint8_t* flat;  // temporary flat image filled by the parser
    uint32_t flat_cap;
    ihex_parser_t hex;
    uint32_t next_progress;
    int load_err;

    bool want_exit; // set by PROTO_MSG_STOP -> leave the modal loop
} AppCtx;

// --------------------------------------------- outbound framing over Serial --
// CRC-8 (poly 0x07, init 0x00) over TYPE + LEN(2 LE) + PAYLOAD (same as the
// receiver's frame_crc + protocol.h proto_crc8).
static uint8_t pa_frame_crc(uint8_t type, uint16_t len, const uint8_t* payload) {
    uint8_t buf[3] = {type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
    uint8_t c = 0x00u;
    for(int i = 0; i < 3; i++) {
        c ^= buf[i];
        for(int b = 0; b < 8; b++)
            c = (c & 0x80u) ? (uint8_t)((c << 1) ^ 0x07u) : (uint8_t)(c << 1);
    }
    for(uint16_t i = 0; i < len; i++) {
        c ^= payload[i];
        for(int b = 0; b < 8; b++)
            c = (c & 0x80u) ? (uint8_t)((c << 1) ^ 0x07u) : (uint8_t)(c << 1);
    }
    return c;
}

static void pa_send(uint8_t type, const uint8_t* payload, uint16_t len) {
    if(len > PROTO_MAX_PAYLOAD) return;
    if(len && !payload) len = 0;
    uint8_t hdr[4] = {PROTO_SYNC, type, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
    uint8_t crc = pa_frame_crc(type, len, payload);
    Serial.write(hdr, 4);
    if(len) Serial.write(payload, len);
    Serial.write(&crc, 1);
}

// ---------------------------------------------------- outbound helpers (ported)
static void push_fb(AppCtx* a) {
    uint8_t fb[OLED_FB_SIZE];
    emu_get_fb(a->emu, fb);
    pa_send(PROTO_MSG_FB, fb, (uint16_t)sizeof(fb));
    a->last_oled_frames = a->emu->oled_frames;
}

static void push_rf_if_changed(AppCtx* a) {
    EmuState* e = a->emu;
    if(e->rf_mode == a->last_rf_mode && e->rf_mod == a->last_rf_mod &&
       e->rf_freq_hz == a->last_rf_freq)
        return;
    proto_rf_mode_t m;
    m.mode = e->rf_mode;
    m.modulation = e->rf_mod;
    m.freq_hz = e->rf_freq_hz;
    pa_send(PROTO_MSG_RF_MODE, (const uint8_t*)&m, (uint16_t)sizeof(m));
    a->last_rf_mode = e->rf_mode;
    a->last_rf_mod = e->rf_mod;
    a->last_rf_freq = e->rf_freq_hz;
}

static void push_tx_edges(AppCtx* a) {
    RfEdge e;
    uint8_t buf[PROTO_MAX_PAYLOAD];
    uint16_t off = 2; // reserve a uint16 count prefix
    uint16_t count = 0;
    while(off + sizeof(proto_rf_edge_t) <= sizeof(buf) && emu_tx_pop_edge(a->emu, &e)) {
        proto_rf_edge_t pe;
        pe.level = (uint8_t)(e.level ? 1 : 0);
        pe.duration_us = e.duration;
        memcpy(buf + off, &pe, sizeof(pe));
        off += sizeof(pe);
        count++;
    }
    if(count) {
        buf[0] = (uint8_t)(count & 0xFF);
        buf[1] = (uint8_t)(count >> 8);
        pa_send(PROTO_MSG_RF_TX, buf, off);
    }
}

// --------------------------------------------- firmware-load handlers (ported)
static void load_cleanup(AppCtx* a) {
    if(a->flat) {
        free(a->flat);
        a->flat = NULL;
    }
    a->loading = false;
    a->flat_cap = 0;
    a->load_err = 0;
}

static void fw_begin(AppCtx* a, const uint8_t* payload, uint16_t len) {
    if(len < sizeof(proto_fw_begin_t)) return;
    proto_fw_begin_t hb;
    memcpy(&hb, payload, sizeof(hb));
    (void)hb;

    load_cleanup(a);

    a->load_prof = &PROFILE_PANDORA_HW;
    a->flat_cap = FW_FLAT_WINDOW;
    a->flat = (uint8_t*)malloc(a->flat_cap);
    if(!a->flat) {
        a->load_err = -100; // OOM
        return;
    }
    memset(a->flat, 0xFF, a->flat_cap); // erased flash = 0xFF
    ihex_init(&a->hex, a->flat, a->flat_cap);
    a->loading = true;
    a->next_progress = FW_PROGRESS_EVERY;
}

static void fw_chunk(AppCtx* a, const uint8_t* payload, uint16_t len) {
    if(!a->loading || !a->flat) return;
    if(a->load_err) return;
    int rc = ihex_feed(&a->hex, payload, len);
    if(rc != IHEX_OK) {
        a->load_err = rc;
        return;
    }
    if(a->hex.hex_bytes >= a->next_progress) {
        proto_fw_progress_t pr;
        pr.hex_bytes_seen = a->hex.hex_bytes;
        pr.flat_bytes = a->hex.highest;
        pa_send(PROTO_MSG_FW_PROGRESS, (const uint8_t*)&pr, sizeof(pr));
        a->next_progress += FW_PROGRESS_EVERY;
    }
}

static void fw_end(AppCtx* a, const uint8_t* payload, uint16_t len) {
    (void)payload;
    (void)len;
    proto_fw_ack_t ack;
    ack.ok = 0;
    ack.flat_size = 0;

    if(!a->loading || !a->flat) {
        pa_send(PROTO_MSG_FW_ACK, (const uint8_t*)&ack, sizeof(ack));
        return;
    }
    if(a->load_err == 0 && a->hex.line_len > 0) {
        int rc = ihex_feed(&a->hex, (const uint8_t*)"\n", 1); // flush trailing line
        if(rc != IHEX_OK) a->load_err = rc;
    }
    if(a->load_err != 0) {
        load_cleanup(a);
        pa_send(PROTO_MSG_FW_ACK, (const uint8_t*)&ack, sizeof(ack));
        return;
    }

    if(a->emu_ready) {
        emu_deinit(a->emu);
        a->emu_ready = false;
    }

    uint32_t image_len = a->hex.highest ? a->hex.highest : a->flat_cap;
    int ir = emu_init(a->emu, a->load_prof, a->flat, image_len);
    if(ir != 0) {
        load_cleanup(a);
        pa_send(PROTO_MSG_FW_ACK, (const uint8_t*)&ack, sizeof(ack));
        return;
    }
    free(a->flat);
    a->flat = NULL;
    a->loading = false;

    // Boot WITHOUT a knock; the Flipper drives unlock later via PROTO_MSG_UNLOCK.
    emu_set_knock(a->emu, NULL, 0, -1);
    emu_reset_and_unlock(a->emu);
    a->emu_ready = true;

    ack.ok = 1;
    ack.flat_size = a->hex.highest;
    pa_send(PROTO_MSG_FW_ACK, (const uint8_t*)&ack, sizeof(ack));

    push_fb(a);
    push_rf_if_changed(a);
}

static void fw_unlock(AppCtx* a, const uint8_t* payload, uint16_t len) {
    if(!a->emu_ready) return;
    if(len < sizeof(proto_unlock_t)) return;
    proto_unlock_t uh;
    memcpy(&uh, payload, sizeof(uh));
    const uint8_t* steps = payload + sizeof(uh);
    size_t avail = len - sizeof(uh);
    uint8_t count = uh.count;
    if(count > PROTO_KNOCK_MAX_STEPS) count = PROTO_KNOCK_MAX_STEPS;
    if((size_t)count * sizeof(proto_knock_step_t) > avail)
        count = (uint8_t)(avail / sizeof(proto_knock_step_t));

    uint8_t seq[PROTO_KNOCK_MAX_STEPS];
    for(uint8_t i = 0; i < count; i++) {
        proto_knock_step_t st;
        memcpy(&st, steps + (size_t)i * sizeof(st), sizeof(st));
        seq[i] = st.button;
    }
    int gate = (uh.gate == PROTO_BTN_ID_NONE) ? -1 : (int)uh.gate;

    emu_set_knock(a->emu, count ? seq : NULL, count, gate);
    emu_reset_and_unlock(a->emu);

    push_fb(a);
    push_rf_if_changed(a);
}

static void rx_service_pending(AppCtx* a) {
    if(!a->emu) return;
    for(uint32_t i = 0; i < 8u; i++) emu_run_burst(a->emu, 30000u);
}

// ----------------------------------------------------- inbound dispatch (ported)
static void on_frame(uint8_t type, const uint8_t* payload, uint16_t len, void* ctx) {
    AppCtx* a = (AppCtx*)ctx;

    switch(type) {
    case PROTO_MSG_STOP:
        if(a->emu_ready) {
            for(int b = 0; b < BTN_COUNT; b++) {
                emu_set_button(a->emu, b, false);
                a->btn_down_us[b] = 0;
            }
            a->btn_mask = 0;
            a->emu->rf_mode = PROTO_RF_IDLE;
            a->emu->tx_head = a->emu->tx_tail = 0;
            emu_deinit(a->emu);
            memset(a->emu, 0, sizeof(*a->emu));
            a->emu_ready = false;
        }
        a->want_exit = true; // leave the modal loop, restore the AT console
        return;
    case PROTO_MSG_FW_BEGIN:
        fw_begin(a, payload, len);
        return;
    case PROTO_MSG_FW_CHUNK:
        fw_chunk(a, payload, len);
        return;
    case PROTO_MSG_FW_END:
        fw_end(a, payload, len);
        return;
    case PROTO_MSG_PING: {
        const char* banner = a->emu_ready ? "PANDORA-ESP32 READY" : "PANDORA-ESP32 NO-FW";
        pa_send(PROTO_MSG_PONG, (const uint8_t*)banner, (uint16_t)strlen(banner));
        return;
    }
    default:
        break;
    }

    if(!a->emu_ready) return;

    switch(type) {
    case PROTO_MSG_BTN: {
        if(len < 1) break;
        uint8_t mask = payload[0];
        uint8_t prev = a->btn_mask;
        uint8_t rising = mask & (uint8_t)~prev;
        uint8_t falling = prev & (uint8_t)~mask;
        a->btn_mask = mask;

        static const struct {
            uint8_t bit;
            int button;
        } button_map[] = {
            {PROTO_BTN_UP, B_UP},     {PROTO_BTN_DOWN, B_DOWN}, {PROTO_BTN_OK, B_OK},
            {PROTO_BTN_BACK, B_BACK}, {PROTO_BTN_B5, B5},       {PROTO_BTN_B6, B6},
        };
        int64_t now_us = esp_timer_get_time();
        for(size_t i = 0; i < sizeof(button_map) / sizeof(button_map[0]); i++) {
            int btn = button_map[i].button;
            if(rising & button_map[i].bit) {
                a->btn_down_us[btn] = now_us ? now_us : 1;
            }
            if(falling & button_map[i].bit) {
                int64_t t0 = a->btn_down_us[btn];
                uint32_t held_ms =
                    (t0 > 0 && now_us > t0) ? (uint32_t)((now_us - t0) / 1000) : 0u;
                a->btn_down_us[btn] = 0;
                bool hold = held_ms >= BTN_HOLD_THRESHOLD_MS;
                emu_press_button(a->emu, btn, hold);
            }
        }
        break;
    }
    case PROTO_MSG_RX_EDGE: {
        if(len < sizeof(proto_rf_edge_t)) break;
        proto_rf_edge_t e;
        memcpy(&e, payload, sizeof(e));
        emu_rx_inject_edge(a->emu, e.level != 0, e.duration_us);
        rx_service_pending(a);
        break;
    }
    case PROTO_MSG_RX_EDGES: {
        if(len < sizeof(uint16_t)) break;
        uint16_t count = (uint16_t)(payload[0] | ((uint16_t)payload[1] << 8));
        const uint8_t* edges = payload + sizeof(uint16_t);
        size_t available = len - sizeof(uint16_t);
        if(count > available / sizeof(proto_rf_edge_t))
            count = (uint16_t)(available / sizeof(proto_rf_edge_t));
        for(uint16_t i = 0; i < count; i++) {
            proto_rf_edge_t edge;
            memcpy(&edge, edges + (size_t)i * sizeof(edge), sizeof(edge));
            emu_rx_inject_edge(a->emu, edge.level != 0, edge.duration_us);
            rx_service_pending(a);
        }
        break;
    }
    case PROTO_MSG_REQ_FB: {
        uint8_t fb[OLED_FB_SIZE];
        emu_get_fb(a->emu, fb);
        pa_send(PROTO_MSG_FB, fb, (uint16_t)sizeof(fb));
        break;
    }
    case PROTO_MSG_UNLOCK:
        fw_unlock(a, payload, len);
        break;
    case PROTO_MSG_RESET:
        emu_reset_and_unlock(a->emu);
        break;
    default:
        break;
    }
}

// ------------------------------------------- inbound framing poll over Serial --
enum { RX_SYNC = 0, RX_TYPE, RX_LEN0, RX_LEN1, RX_PAYLOAD, RX_CRC };
typedef struct {
    uint8_t state;
    uint8_t type;
    uint16_t len;
    uint16_t got;
    uint8_t lenbuf[2];
    uint8_t payload[PROTO_MAX_PAYLOAD];
} RxSm;

// Drain the UART RX FIFO, dispatch complete valid frames to on_frame(). Returns
// the number of bytes consumed (used by the caller to reset the idle timer).
static int pa_poll(RxSm* rx, AppCtx* a) {
    int bytes = 0;
    while(Serial.available() > 0) {
        int ib = Serial.read();
        if(ib < 0) break;
        uint8_t byte = (uint8_t)ib;
        bytes++;
        switch(rx->state) {
        case RX_SYNC:
            if(byte == PROTO_SYNC) rx->state = RX_TYPE;
            break;
        case RX_TYPE:
            rx->type = byte;
            rx->state = RX_LEN0;
            break;
        case RX_LEN0:
            rx->lenbuf[0] = byte;
            rx->state = RX_LEN1;
            break;
        case RX_LEN1:
            rx->lenbuf[1] = byte;
            rx->len = (uint16_t)(rx->lenbuf[0] | (rx->lenbuf[1] << 8));
            rx->got = 0;
            if(rx->len > PROTO_MAX_PAYLOAD) {
                rx->state = RX_SYNC; // bad length, resync
            } else {
                rx->state = rx->len ? RX_PAYLOAD : RX_CRC;
            }
            break;
        case RX_PAYLOAD:
            rx->payload[rx->got++] = byte;
            if(rx->got >= rx->len) rx->state = RX_CRC;
            break;
        case RX_CRC: {
            uint8_t want = pa_frame_crc(rx->type, rx->len, rx->payload);
            if(want == byte) {
                on_frame(rx->type, rx->len ? rx->payload : NULL, rx->len, a);
            }
            rx->state = RX_SYNC;
            break;
        }
        default:
            rx->state = RX_SYNC;
            break;
        }
        if(a->want_exit) break; // STOP frame handled; stop draining
    }
    return bytes;
}

// --------------------------------------------------------- modal session run --
static void run() {
    // Handshake + baud switch. The companion is listening at SERIAL_BAUD for this
    // line, then switches to PANDORA_BAUD itself.
    Serial.print("PANDORA ENTER ");
    Serial.println(PANDORA_BAUD);
    Serial.flush();
    Serial.updateBaudRate(PANDORA_BAUD);
    delay(10);
    while(Serial.available()) Serial.read(); // drop baud-switch transient bytes

    EmuState* emu = (EmuState*)calloc(1, sizeof(EmuState));
    if(!emu) {
        Serial.flush();
        Serial.updateBaudRate(SERIAL_BAUD);
        Serial.println("PANDORA EXIT OOM");
        return;
    }
    AppCtx a;
    memset(&a, 0, sizeof(a));
    a.emu = emu;
    RxSm rx;
    memset(&rx, 0, sizeof(rx));

    uint32_t last_rx_ms = millis();
    int64_t last_fb = esp_timer_get_time();

    for(;;) {
        int n = pa_poll(&rx, &a);
        if(n > 0) last_rx_ms = millis();
        if(a.want_exit) break;

        if(a.emu_ready) {
            emu_run_burst(emu, EMU_INSN_PER_TICK);

            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if(emu->buzzer_event && (uint32_t)(now_ms - a.last_beep_push_ms) >= 20u) {
                emu->buzzer_event = false;
                a.last_beep_push_ms = now_ms;
                pa_send(PROTO_MSG_BEEP, NULL, 0);
            }

            push_tx_edges(&a);
            push_rf_if_changed(&a);

            int64_t now = esp_timer_get_time();
            bool changed = (emu->oled_frames != a.last_oled_frames);
            if(changed || (now - last_fb) >= (int64_t)FB_PUSH_INTERVAL_MS * 1000) {
                push_fb(&a);
                last_fb = now;
            }
        }

        if((uint32_t)(millis() - last_rx_ms) >= PANDORA_IDLE_TIMEOUT_MS) {
            break; // companion vanished; don't wedge the firmware here
        }
        delay(1); // yield to FreeRTOS / feed the watchdog
    }

    if(a.emu_ready) emu_deinit(emu);
    load_cleanup(&a);
    free(emu);

    Serial.flush();
    Serial.updateBaudRate(SERIAL_BAUD);
    Serial.println("PANDORA EXIT");
}

// --------------------------------------------------------------- dispatch API --
bool handleCommand(const String& line, Print& out) {
    if(line != "pandora") return false;
    // Binary protocol needs the real serial link; reject the HTTP/WS path.
    if(&out != &Serial) {
        out.println("pandora: available on the physical UART only");
        return true;
    }
    run();
    return true;
}

}  // namespace FoxPandora
