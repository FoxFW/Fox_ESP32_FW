#include "keeloq_bf.h"

#if FOX_HAS_BLE

#include "ble_bridge.h"
#include <string.h>

namespace {

#define KL_NLF 0x3A5C742EUL

static inline uint32_t klbit(uint64_t x, uint8_t n) {
    return (uint32_t)((x >> n) & 1U);
}

static inline uint8_t klg5(uint32_t x, uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint8_t e) {
    return (uint8_t)(
        klbit(x, a) + klbit(x, b) * 2 + klbit(x, c) * 4 + klbit(x, d) * 8 + klbit(x, e) * 16);
}

// Identical to subghz_protocol_keeloq_common_decrypt (528 rounds).
static uint32_t kl_decrypt(uint32_t data, uint64_t key) {
    uint32_t x = data;
    for(uint32_t r = 0; r < 528; r++) {
        x = (x << 1) ^ klbit(x, 31) ^ klbit(x, 15) ^ klbit(key, (uint8_t)((15 - r) & 63)) ^
            klbit(KL_NLF, klg5(x, 0, 8, 19, 25, 30));
    }
    return x;
}

// magic_serial_type1/2/3_learning; cand is the 32-bit search candidate (man).
static uint64_t kl_magic_serial(uint8_t type, uint32_t data, uint32_t cand) {
    uint64_t man = (uint64_t)cand;
    switch(type) {
    case 6:
        return (man & 0xFFFFFFFFULL) | ((uint64_t)data << 40) |
               ((uint64_t)(((data & 0xff) + ((data >> 8) & 0xFF)) & 0xFF) << 32);
    case 7: {
        uint8_t* p = (uint8_t*)&data;
        uint8_t* m = (uint8_t*)&man;
        m[7] = p[0];
        m[6] = p[1];
        m[5] = p[2];
        m[4] = p[3];
        return man;
    }
    case 8:
        return (man & 0xFFFFFFFFFF000000ULL) | (uint64_t)(data & 0xFFFFFF);
    default:
        return man;
    }
}

// Mirrors subghz_protocol_keeloq_check_decrypt's acceptance test.
static inline bool kl_check(uint32_t d, uint8_t btn, uint8_t end_serial) {
    uint8_t ser = (uint8_t)((d >> 16) & 0xFF);
    return ((uint8_t)(d >> 28) == btn) && ((ser == end_serial) || (ser == 0));
}

struct KlReq {
    uint8_t learn_type;
    uint32_t fix;
    uint32_t hop;
    uint32_t hop2;
    uint32_t serial;
};

volatile bool g_running = false;
volatile bool g_cancel = false;
KlReq g_req;

static void kl_send_progress(uint32_t keys_tested, uint32_t kps) {
    uint8_t msg[10];
    msg[0] = 0x11;
    msg[1] = 0x00;
    memcpy(msg + 2, &keys_tested, 4);
    memcpy(msg + 6, &kps, 4);
    FoxBle::writeRaw(msg, sizeof(msg));
}

// found_flag: 1 = candidate (carries mfkey), 2 = done.
static void kl_send_result(uint8_t found_flag, uint64_t mfkey, uint32_t cnt, uint8_t learn_type) {
    uint8_t msg[27];
    memset(msg, 0, sizeof(msg));
    msg[0] = 0x12;
    msg[1] = found_flag;
    memcpy(msg + 2, &mfkey, 8);
    memcpy(msg + 18, &cnt, 4);
    msg[26] = learn_type;
    FoxBle::writeRaw(msg, sizeof(msg));
}

static void kl_brute_task(void* arg) {
    (void)arg;
    uint8_t types[3];
    uint8_t ntypes;
    if(g_req.learn_type == 0) {
        types[0] = 6;
        types[1] = 7;
        types[2] = 8;
        ntypes = 3;
    } else {
        types[0] = g_req.learn_type;
        ntypes = 1;
    }
    uint8_t end_serial = (uint8_t)(g_req.fix & 0xFF);
    uint8_t btn = (uint8_t)(g_req.fix >> 28);

    bool found = false;
    uint64_t found_key = 0;
    uint32_t found_cnt = 0;
    uint8_t found_type = 0;
    uint32_t start = millis();

    for(uint64_t cand = 0; cand < 0x100000000ULL && !g_cancel && !found; cand++) {
        for(uint8_t ti = 0; ti < ntypes; ti++) {
            uint64_t key = kl_magic_serial(types[ti], g_req.fix, (uint32_t)cand);
            uint32_t d1 = kl_decrypt(g_req.hop, key);
            if(!kl_check(d1, btn, end_serial)) continue;
            uint32_t d2 = kl_decrypt(g_req.hop2, key);
            if(!kl_check(d2, btn, end_serial)) continue;
            found = true;
            found_key = key;
            found_cnt = d1 & 0xFFFFU;
            found_type = types[ti];
            break;
        }
        if((cand & 0xFFFFFULL) == 0) {
            uint32_t el = (millis() - start) / 1000U;
            if(el == 0) el = 1;
            kl_send_progress((uint32_t)cand, (uint32_t)(cand / el));
            vTaskDelay(1);
        }
    }

    if(found) {
        kl_send_result(1, found_key, found_cnt, found_type);
    }
    kl_send_result(2, 0, 0, 0);

    g_running = false;
    vTaskDelete(NULL);
}

} // namespace

namespace FoxKeeloqBf {

bool onBleData(const uint8_t* data, size_t len) {
    if(len < 1) return false;
    if(data[0] == 0x13) {
        g_cancel = true;
        return true;
    }
    if(data[0] == 0x10 && len >= 18) {
        if(g_running) return true;
        g_req.learn_type = data[1];
        memcpy(&g_req.fix, data + 2, 4);
        memcpy(&g_req.hop, data + 6, 4);
        memcpy(&g_req.hop2, data + 10, 4);
        memcpy(&g_req.serial, data + 14, 4);
        g_cancel = false;
        g_running = true;
        xTaskCreatePinnedToCore(kl_brute_task, "klbf", 4096, nullptr, 1, nullptr, 1);
        return true;
    }
    return false;
}

} // namespace FoxKeeloqBf

#endif // FOX_HAS_BLE
