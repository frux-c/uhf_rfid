// Tests of the reader code against a simulated module. Run tests/run.sh.

#include "sim.h"
#include "test.h"
#include "../uhf_editor.h"
#include "../uhf_tag_chip.h"

// Three real tags
#define EPC_A "E280 6995 0000 500D 5BE7 F5E7"
#define TID_A "E280 6995 2000 500D 5BE7 F5E7"
#define EPC_B "E280 1191 A502 0000 0015 5663"
#define TID_B "E280 6995 2000 5005 8371 963D"
#define EPC_C "1539 0811 7419"
#define TID_C "E280 6915 2000 4017 ABE9 29C4"
#define RFU   "0000 0000"

int checks, failures;
const char* test_name;

static bool has_bank(const uint8_t* data, size_t size, const char* hex) {
    uint8_t expected[UHF_BANK_MAX_BYTES];
    return sim_hex(hex, expected) == size && memcmp(data, expected, size) == 0;
}
#define HAS_EPC(tag, hex) has_bank((tag)->epc.data, (tag)->epc.size, hex)
#define HAS_TID(tag, hex) has_bank((tag)->tid.data, (tag)->tid.size, hex)
#define HAS_RFU(tag, hex) has_bank((tag)->rfu.data, (tag)->rfu.size, hex)

// The module is as the user left it: right power, and ready to find tags
static void check_module_restored(UHFWorker* worker, uint16_t power) {
    CHECK(sim.power == power);
    CHECK(worker->module->transmitting_power == power);
    CHECK(sim.query_q == 4 && sim.hopping);
    CHECK(sim.bad_polls == 0);
}

// Finding the module

static void test_detect(void) {
    UHFWorker* worker = sim_worker();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(sim_run_time() < 100);
    CHECK(!strcmp(worker->module->info->hw_version, "M100 26dBm V1.0"));
    // without saved settings, detecting changes nothing
    check_module_restored(worker, 26);
    CHECK(sim.region == WR_CHINA_900 && worker->module->region == WR_CHINA_900);
    sim_worker_free(worker);
}

static void test_detect_slow_boot(void) {
    sim.boots_at = furi_get_tick() + 1500;
    UHFWorker* worker = sim_worker();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(sim_run_time() < 2000);
    sim_worker_free(worker);
}

static void test_detect_missing(void) {
    sim.missing = true;
    UHFWorker* worker = sim_worker();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventFail);
    CHECK(sim_run_time() >= 3000 && sim_run_time() < 5000);
    CHECK(worker->module->uart->baudrate == 115200);
    // plugged in now: Retry finds it
    sim.missing = false;
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    sim_worker_free(worker);
}

static void test_detect_other_baudrate(void) {
    sim.baudrate = 19200;
    UHFWorker* worker = sim_worker();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->module->uart->baudrate == 19200);
    sim_worker_free(worker);
}

static void test_fast_baudrate(void) {
    sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = sim_worker();
    worker->settings.fast_baud = true;
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->module->uart->baudrate == 384000 && sim.baudrate == 384000);
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
    sim_worker_free(worker);
    // the app was cut off, and the module kept its power
    worker = sim_worker();
    worker->settings.fast_baud = true;
    uint32_t start = furi_get_tick();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->module->uart->baudrate == 384000 && furi_get_tick() - start < 1000);
    CHECK(m100_set_baudrate(worker->module, 115200) && sim.baudrate == 115200);
    sim_worker_free(worker);
    // the setting is from another version, or the module was found by trying them all
    sim.baudrate = 384000;
    worker = sim_worker();
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->module->uart->baudrate == 384000);
    sim_worker_free(worker);
}

static void test_fast_baudrate_refused(void) {
    sim.max_baudrate = 115200;
    UHFWorker* worker = sim_worker();
    worker->settings.fast_baud = true;
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->module->uart->baudrate == 115200);
    CHECK(!m100_set_baudrate(worker->module, 384000));
    CHECK(worker->module->uart->baudrate == 115200);
    CHECK(m100_get_transmitting_power(worker->module));
    sim_worker_free(worker);
}

static void test_detect_can_be_left(void) {
    sim.missing = true;
    UHFWorker* worker = sim_worker();
    sim_run(worker, UHFWorkerStateVerify, 500);
    CHECK(sim_run_time() < 1000);
    sim_worker_free(worker);
}

static void test_settings_restored(void) {
    UHFWorker* worker = sim_worker();
    worker->settings.power = 16;
    worker->settings.region = WR_US;
    sim.expected_power = 16;
    sim.query_q = 1; // left over from an app that was cut off
    CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
    check_module_restored(worker, 16);
    CHECK(sim.region == WR_US && worker->module->region == WR_US);
    // and it stays that way when reading
    sim_add_tag(EPC_A, TID_A, "", RFU);
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
    check_module_restored(worker, 16);
    sim_worker_free(worker);
}

// Reading one tag

static UHFWorker* ready_worker(void) {
    UHFWorker* worker = sim_worker();
    sim_run(worker, UHFWorkerStateVerify, 10000);
    return worker;
}

static void test_read_tag(void) {
    sim_add_tag(EPC_A, TID_A, "1111 2222 3333", "0000 0001 0000 0002");
    UHFWorker* worker = ready_worker();
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
    UHFTag* tag = worker->uhf_tag_wrapper->uhf_tag;
    CHECK(HAS_EPC(tag, EPC_A));
    CHECK(HAS_TID(tag, TID_A));
    CHECK(has_bank(tag->user.data, tag->user.size, "1111 2222 3333"));
    CHECK(HAS_RFU(tag, "0000 0001 0000 0002"));
    CHECK(sim_run_time() < 800);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// A garbled reply must not be taken for the end of a bank
static void test_read_garbled(void) {
    size_t complete = 0;
    uint32_t total = 0;
    for(uint8_t garbled = 20; garbled <= 60; garbled += 20) {
        for(size_t i = 0; i < 50; i++) {
            sim.tag_count = 0;
            sim_add_tag(EPC_A, TID_A, "", RFU)->garbled = garbled;
            UHFWorker* worker = ready_worker();
            CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 30000) == UHFWorkerEventSuccess);
            if(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A)) complete++;
            total += sim_run_time();
            check_module_restored(worker, 26);
            sim_worker_free(worker);
        }
    }
    CHECK(complete == 150);
    CHECK(total / 150 < 1500);
}

// Some tags can only be read at a certain power
static void test_read_needs_other_power(void) {
    static const uint8_t ranges[][2] = {{12, 19}, {21, 24}, {17, 20}, {25, 30}, {23, 25}};
    for(size_t i = 0; i < COUNT_OF(ranges); i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_C, TID_C, "", RFU);
        tag->min_power = ranges[i][0];
        tag->max_power = ranges[i][1];
        tag->garbled = 10;
        UHFWorker* worker = ready_worker();
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 30000) == UHFWorkerEventSuccess);
        CHECK(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_C));
        CHECK(HAS_RFU(worker->uhf_tag_wrapper->uhf_tag, RFU));
        CHECK(sim_run_time() < 1500);
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// The select mask of a short EPC also matches longer ones that start the same
static void test_read_right_tag(void) {
    sim_add_tag("1539 0811 7419 0000 0000 0001", TID_A, "", RFU);
    sim_add_tag(EPC_C, TID_C, "", RFU);
    UHFWorker* worker = ready_worker();
    UHFEpc target = sim.tags[1].tag.epc;
    uhf_worker_set_target(worker, &target, true);
    sim_run(worker, UHFWorkerStateReadSelected, 20000);
    UHFTag* tag = worker->uhf_tag_wrapper->uhf_tag;
    // nothing rather than the other tag's
    CHECK(tag->tid.size == 0 || HAS_TID(tag, TID_C));
    CHECK(tag->rfu.size == 0 || HAS_RFU(tag, RFU));
    sim_worker_free(worker);
}

// The closest tag is read, not the first one that answers. If it isn't clear which one that is,
// the strongest one is read.
static void test_read_closest(void) {
    size_t right = 0, guessed = 0;
    uint32_t total = 0;
    for(size_t i = 0; i < 300; i++) {
        const bool clear = i % 3;
        sim.tag_count = 0;
        SimTag* far = sim_add_tag(EPC_C, TID_C, "", RFU);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->rssi = -45;
        far->rssi = clear ? -60 : -49;
        tag->garbled = i % 4 * 10;
        tag->quiet = i % 5 * 10;
        UHFWorker* worker = ready_worker();
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
        CHECK(sim_run_time() < 2500);
        total += sim_run_time();
        UHFTag* read = worker->uhf_tag_wrapper->uhf_tag;
        CHECK(HAS_TID(read, HAS_EPC(read, EPC_A) ? TID_A : TID_C));
        if(HAS_EPC(read, EPC_A)) *(clear ? &right : &guessed) += 1;
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
    CHECK(right >= 197); // of 200
    CHECK(guessed >= 55); // of 100
    CHECK(total / 300 < 1200);
    // more than the app keeps track of: still reads one
    sim.tag_count = 0;
    for(size_t i = 0; i <= UHF_WORKER_NEAR_TAGS_MAX; i++) {
        char epc[8];
        snprintf(epc, sizeof(epc), "%04X", (unsigned)(0x1000 + i));
        sim_add_tag(epc, TID_C, "", RFU);
    }
    UHFWorker* worker = ready_worker();
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
    CHECK(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_C));
    sim_worker_free(worker);
}

// Now and then another tag answers than the selected one: 1 in 60 reads on a real module
static void test_read_stray_answers(void) {
    for(size_t i = 0; i < 20; i++) {
        sim.tag_count = 0;
        sim_add_tag(EPC_A, TID_A, "", RFU);
        sim_add_tag(EPC_C, TID_C, "AAAA BBBB", "1111 2222 3333 4444");
        sim_add_tag("E280 1191 A502 0000 0015 5663", "E280 6995 2000 5005 8371 963D", "CCCC", RFU);
        sim.strays = 20;
        UHFWorker* worker = ready_worker();
        UHFEpc target = sim.tags[0].tag.epc;
        uhf_worker_set_target(worker, &target, false);
        CHECK(sim_run(worker, UHFWorkerStateReadSelected, 20000) == UHFWorkerEventSuccess);
        UHFTag* tag = worker->uhf_tag_wrapper->uhf_tag;
        CHECK(HAS_TID(tag, TID_A) && HAS_RFU(tag, RFU) && tag->user.size == 0);
        sim_worker_free(worker);
    }
}

static void test_read_tag_removed(void) {
    SimTag* sim_tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = ready_worker();
    UHFEpc target = sim_tag->tag.epc;
    sim_tag->absent = true;
    uhf_worker_set_target(worker, &target, true);
    sim_run(worker, UHFWorkerStateReadSelected, 60000);
    CHECK(sim_run_time() < 8000); // gives up
    sim_run(worker, UHFWorkerStateDetectSingle, 500);
    CHECK(sim_run_time() < 1000); // Back works while waiting for a tag
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// A reply that is too short is no reply
static void test_read_short_reply(void) {
    sim_add_tag(EPC_A, TID_A, "", RFU)->short_reads = true;
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectSingle, 30000);
    CHECK(worker->uhf_tag_wrapper->uhf_tag->tid.size <= 4);
    sim_worker_free(worker);
}

// Whatever gets lost on the serial line, the module ends up as the user left it and no
// wrong data gets in
static void test_read_noisy_line(void) {
    size_t complete = 0;
    for(size_t i = 0; i < 100; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->max_power = 22;
        UHFWorker* worker = sim_worker();
        worker->settings.region = i % 2 ? WR_US : 0; // or as it is
        worker->settings.power = 24;
        sim.expected_power = 24;
        sim.lost = sim.damaged = 3;
        if(sim_run(worker, UHFWorkerStateVerify, 10000) != UHFWorkerEventSuccess) {
            sim_worker_free(worker);
            continue;
        }
        CHECK(sim.region == (i % 2 ? WR_US : WR_CHINA_900));
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 30000) == UHFWorkerEventSuccess);
        const UHFTag* read = worker->uhf_tag_wrapper->uhf_tag;
        CHECK(HAS_EPC(read, EPC_A));
        CHECK(!memcmp(read->tid.data, tag->tag.tid.data, read->tid.size));
        if(HAS_TID(read, TID_A)) complete++;
        CHECK(sim.power == 24 && sim.query_q == 4);
        sim_worker_free(worker);
    }
    CHECK(complete >= 98);
}

// Reading many tags

static size_t list_count_complete(UHFWorker* worker) {
    size_t complete = 0;
    UHFTag tag;
    for(size_t i = 0; uhf_tag_list_get_tag(worker->tag_list, i, &tag); i++) {
        for(size_t k = 0; k < sim.tag_count; k++) {
            const UHFTag* real = &sim.tags[k].tag;
            if(uhf_epc_equal(&real->epc, &tag.epc) && real->tid.size == tag.tid.size &&
               !memcmp(real->tid.data, tag.tid.data, tag.tid.size) &&
               real->rfu.size == tag.rfu.size)
                complete++;
        }
    }
    return complete;
}

static void add_tags(size_t count) {
    for(size_t i = 0; i < count; i++) {
        char epc[32], tid[64];
        snprintf(epc, sizeof(epc), "E280 1160 6000 0209 0000 %04X", (unsigned)i);
        snprintf(tid, sizeof(tid), "E280 1160 2000 0000 0000 %04X", (unsigned)i);
        sim_add_tag(epc, tid, "", RFU);
    }
}

static void test_inventory(void) {
    add_tags(10);
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 15000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 10);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 10);
    CHECK(list_count_complete(worker) == 10);
    check_module_restored(worker, 26);

    // nothing is left to read, so nothing is read again
    size_t reads = 0, reads_after = 0;
    for(size_t i = 0; i < sim.tag_count; i++)
        reads += sim.tags[i].reads;
    sim_run(worker, UHFWorkerStateDetectMultiple, 15000);
    for(size_t i = 0; i < sim.tag_count; i++)
        reads_after += sim.tags[i].reads;
    CHECK(reads == reads_after);

    // opening a finished tag doesn't need the tag
    sim.tags[3].absent = true;
    UHFEpc target = sim.tags[3].tag.epc;
    uhf_worker_set_target(worker, &target, true);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 5000) == UHFWorkerEventSuccess);
    CHECK(sim_run_time() < 50);
    CHECK(worker->uhf_tag_wrapper->uhf_tag->tid.size == 12);
    // but Retry really reads it again
    sim.tags[3].absent = false;
    reads = sim.tags[3].reads;
    sim_run(worker, UHFWorkerStateReadSelected, 5000);
    CHECK(sim.tags[3].reads > reads);
    sim_worker_free(worker);
}

static void test_inventory_epc_only(void) {
    add_tags(5);
    UHFWorker* worker = ready_worker();
    worker->settings.read_banks = false;
    sim_run(worker, UHFWorkerStateDetectMultiple, 10000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 5);
    for(size_t i = 0; i < sim.tag_count; i++)
        CHECK(sim.tags[i].reads == 0);
    sim_worker_free(worker);
}

// Finding tags comes before reading them
static void test_inventory_new_tags_first(void) {
    add_tags(20);
    uint32_t start = furi_get_tick();
    // one more tag every 400 ms: it is never quiet for long
    for(size_t i = 0; i < 20; i++)
        sim.tags[i].arrives_at = start + 400 * i;
    // one that never answers a read, to keep the reader busy
    sim_add_tag(EPC_C, TID_C, "", RFU)->min_power = 99;
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 400 * 19 + 800);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 21);
    UHFTagListEntry entry;
    size_t reads = 0;
    for(size_t i = 0; i < 20; i++)
        reads += sim.tags[i].reads;
    CHECK(reads <= 10); // one short window, if a new tag was heard late
    // a late tag shows up at once, even with the reader busy
    sim.tags[0].absent = true;
    sim_run(worker, UHFWorkerStateDetectMultiple, 20000);
    SimTag* late = sim_add_tag(EPC_B, TID_B, "", RFU);
    late->arrives_at = furi_get_tick() + 3000;
    uint32_t arrives_at = late->arrives_at;
    sim_run(worker, UHFWorkerStateDetectMultiple, 3000 + 1500);
    CHECK(uhf_tag_list_find(worker->tag_list, &late->tag.epc, &entry));
    CHECK(!late->first_read_at || late->first_read_at >= arrives_at + 500);
    sim_worker_free(worker);
}

static void test_inventory_difficult_tags(void) {
    // the three real tags, each needing another power
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->max_power = 21;
    tag->garbled = 20;
    tag = sim_add_tag(EPC_B, TID_B, "", RFU);
    tag->min_power = 23;
    tag->garbled = 60;
    tag = sim_add_tag(EPC_C, TID_C, "", RFU);
    tag->min_power = 17;
    tag->max_power = 24;
    tag->garbled = 30;
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 12000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 3);
    CHECK(list_count_complete(worker) == 3);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// Weakly heard at first: not finished until all of it was read
static void test_inventory_comes_closer(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->min_power = 99;
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 60000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 1);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 0);
    tag->min_power = 0;
    sim_run(worker, UHFWorkerStateDetectMultiple, 7000);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 1);
    CHECK(list_count_complete(worker) == 1);
    sim_worker_free(worker);
}

// Next to the antenna, a tag answers on some channels only, and takes writes on fewer still
static void test_few_channels(void) {
    uint32_t reads = 0, writes = 0;
    for(size_t i = 0; i < 100; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "1111 2222", RFU);
        tag->first_channel = i % 40;
        tag->last_channel = tag->first_channel + 9;
        tag->first_write_channel = tag->last_channel - 1;
        tag->weak_below = 26;
        UHFWorker* worker = sim_worker();
        worker->settings.power = 26;
        worker->settings.region = WR_US;
        sim_run(worker, UHFWorkerStateVerify, 10000);
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 30000) == UHFWorkerEventSuccess);
        CHECK(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A));
        reads += sim_run_time();
        check_module_restored(worker, 26);
        sim_run(worker, UHFWorkerStateDetectMultiple, 5000);
        CHECK(list_count_complete(worker) == 1);
        check_module_restored(worker, 26);
        UHFTag* source = uhf_tag_alloc();
        *source = *worker->uhf_tag_wrapper->uhf_tag;
        source->epc.data[3] ^= 0x55;
        source->user.data[0] = 0x99;
        uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, source);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(tag->tag.user.data[0] == 0x99 && tag->tag.epc.data[3] == source->epc.data[3]);
        writes += sim_run_time();
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
    CHECK(reads / 100 < 1500);
    CHECK(writes / 100 < 6000);
}

// Hopping turned off in the settings: the module's channel is the user's choice
static void test_hopping_off(void) {
    sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = ready_worker();
    m100_set_freq_hopping(worker->module, false);
    sim.channel = 7;
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
    CHECK(!sim.hopping && sim.channel == 7);
    sim_run(worker, UHFWorkerStateDetectMultiple, 3000);
    CHECK(!sim.hopping && sim.channel == 7);
    sim_worker_free(worker);
}

// Without knowing the region, the app must not pick channels: the simulated module only takes
// those that its region has
static void test_region_unknown(void) {
    sim.hides_region = true;
    sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = sim_worker();
    worker->module->region = WR_US;
    sim_run(worker, UHFWorkerStateVerify, 10000);
    for(size_t i = 0; i < 20; i++) {
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 10000) == UHFWorkerEventSuccess);
        sim_run(worker, UHFWorkerStateDetectMultiple, 1000);
    }
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// Half a second in front of the antenna is enough, even with the reader busy
static void test_inventory_passing_by(void) {
    size_t found = 0;
    for(size_t i = 0; i < 50; i++) {
        sim.tag_count = 0;
        for(size_t k = 0; k < 4; k++) {
            char epc[32];
            snprintf(epc, sizeof(epc), "E280 1160 6000 0209 0000 %04X", (unsigned)k);
            sim_add_tag(epc, TID_B, "", RFU)->min_power = 99; // busy with these
        }
        UHFWorker* worker = ready_worker();
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->arrives_at = furi_get_tick() + 5000 + sim_random(1000);
        uint32_t leaves_at = tag->arrives_at + 500;
        sim_run(worker, UHFWorkerStateDetectMultiple, leaves_at - furi_get_tick());
        UHFTagListEntry entry;
        if(uhf_tag_list_find(worker->tag_list, &tag->tag.epc, &entry)) found++;
        sim_worker_free(worker);
    }
    CHECK(found >= 48);
}

// The more tags there are, the more slots they get to answer in
static void test_inventory_slots(void) {
    const struct {
        size_t tags;
        uint8_t q;
    } cases[] = {{0, 4}, {1, 3}, {8, 3}, {12, 4}, {30, 5}, {50, 6}};
    for(size_t i = 0; i < COUNT_OF(cases); i++) {
        sim_reset();
        add_tags(cases[i].tags);
        UHFWorker* worker = ready_worker();
        worker->settings.read_banks = false;
        sim_run(worker, UHFWorkerStateDetectMultiple, 20000);
        CHECK(uhf_tag_list_get_live_count(worker->tag_list) == cases[i].tags);
        CHECK(sim.polled_at_q == cases[i].q && !sim.bad_polls);
        CHECK(sim.query_q == 4); // as other apps expect it
        sim_worker_free(worker);
    }
}

// Tags that are carried around, with a noisy serial line on top
static void test_inventory_moving_tags(void) {
    size_t complete = 0, read = 0;
    for(size_t i = 0; i < 30; i++) {
        sim_reset();
        for(size_t k = 0; k < i * 7; k++)
            sim_random(2);
        sim.lost = sim.damaged = i % 3;
        add_tags(8);
        for(size_t k = 0; k < sim.tag_count; k++) {
            sim.tags[k].moving = 1500 + 400 * k;
            sim.tags[k].garbled = 25;
        }
        UHFWorker* worker = ready_worker();
        sim_run(worker, UHFWorkerStateDetectMultiple, 40000);
        CHECK(uhf_tag_list_get_count(worker->tag_list) == 8); // and nothing made up
        complete += list_count_complete(worker);
        read += uhf_tag_list_get_read_count(worker->tag_list);
        CHECK(sim.power == 26 && sim.query_q == 4);
        sim_worker_free(worker);
    }
    CHECK(complete >= 235 && read >= 235); // of 240
}

static void test_inventory_full_list(void) {
    add_tags(UHF_TAG_LIST_MAX + 8);
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 90000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == UHF_TAG_LIST_MAX);
    CHECK(list_count_complete(worker) == UHF_TAG_LIST_MAX);
    CHECK(sim.polled_at_q == 6 && !sim.bad_polls);
    // starting over frees everything
    uhf_tag_list_reset(worker->tag_list);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 0);
    sim_worker_free(worker);
}

// Writing

// A worker that is about to write tag A's data with another EPC, TID and passwords. Only the
// EPC is turned on.
static UHFWorker* writing_worker(const char* epc) {
    UHFWorker* worker = ready_worker();
    UHFTag* tag = uhf_tag_alloc();
    uint8_t data[UHF_BANK_MAX_BYTES];
    uhf_tag_set_epc(tag, data, sim_hex(epc, data));
    uhf_tag_set_epc_pc(tag, uhf_tag_get_epc_size(tag) / 2 << 11);
    uhf_tag_set_tid(tag, data, sim_hex("E280 1160 2000 1234 5678 9ABC", data));
    uhf_tag_set_rfu(tag, data, sim_hex("0102 0304 0506 0708", data));
    uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, tag);
    m100_disable_write_mask(worker->module, WRITE_USER | WRITE_RFU);
    return worker;
}

static void test_write_epc(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B));
    CHECK(HAS_TID(&tag->tag, TID_A) && HAS_RFU(&tag->tag, RFU)); // not enabled
    CHECK(tag->writes == 1);
    check_module_restored(worker, 26);
    // a shorter one
    sim_worker_free(worker);
    worker = writing_worker(EPC_C);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_C));
    sim_worker_free(worker);
}

// The tag took the new EPC, but its answer got lost. Calling it by the old one goes on
// forever.
static void test_write_lost_reply(void) {
    for(uint8_t lost = 1; lost <= 3; lost++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->lost_write_replies = lost;
        UHFWorker* worker = writing_worker(EPC_B);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B));
        CHECK(sim_run_time() < 3500);
        sim_worker_free(worker);
    }
}

static void test_write_all_banks(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
    tag->garbled = 40;
    tag->max_power = 21;
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_TID);
    m100_enable_write_mask(worker->module, WRITE_USER); // nothing to write there
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B));
    CHECK(HAS_TID(&tag->tag, "E280 1160 2000 1234 5678 9ABC"));
    CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708")); // written under the new EPC
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

static void test_write_refused(void) {
    for(size_t way = 0; way < 3; way++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->tid_locked = way == 0;
        tag->tid_ignores_writes = way == 1;
        UHFWorker* worker =
            writing_worker(way == 2 ? "0000 0000 0000 0000 0000 0000 0000 0001" : EPC_A);
        if(way != 2) m100_enable_write_mask(worker->module, WRITE_TID);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
        CHECK(worker->refused == (way == 2 ? WRITE_EPC : WRITE_TID));
        CHECK(sim_run_time() < 3000);
        CHECK(HAS_TID(&tag->tag, TID_A) && HAS_EPC(&tag->tag, EPC_A));
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// Put a hex string into a bank
static void set_bank(UHFBank* bank, const char* hex) {
    bank->size = sim_hex(hex, bank->data);
}

// Out of the box everything but the TID is written, and nothing that the tag held before is
// left, also if the new data is shorter or there is none
static void test_write_replaces_all(void) {
    static const struct {
        const char *old, *new, *result;
        uint8_t written;
    } cases[] = {
        {"1111 2222 3333 4444", "", "0000 0000 0000 0000", WRITE_EPC | WRITE_USER | WRITE_RFU},
        {"1111 2222 3333 4444", "AAAA", "AAAA 0000 0000 0000", WRITE_EPC | WRITE_USER | WRITE_RFU},
        {"1111 2222", "AAAA BBBB", "AAAA BBBB", WRITE_EPC | WRITE_USER | WRITE_RFU},
        // zeros that don't fit are no loss
        {"1111", "AAAA 0000 0000", "AAAA", WRITE_EPC | WRITE_USER | WRITE_RFU},
        {"", "0000 0000", "", WRITE_EPC | WRITE_RFU},
        {"", "", "", WRITE_EPC | WRITE_RFU},
    };
    M100Module* new_module = m100_module_alloc();
    const uint16_t default_mask = new_module->write_mask;
    m100_module_free(new_module);
    for(size_t i = 0; i < 4 * COUNT_OF(cases); i++) {
        size_t k = i % COUNT_OF(cases);
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, cases[k].old, "0000 0000 0000 0000");
        tag->garbled = i / COUNT_OF(cases) * 15;
        tag->tid_locked = true;
        UHFWorker* worker = writing_worker(EPC_B);
        worker->module->write_mask = default_mask;
        UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
        set_bank(&source->user, cases[k].new);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventSuccess);
        CHECK(has_bank(tag->tag.user.data, tag->tag.user.size, cases[k].result));
        CHECK(HAS_EPC(&tag->tag, EPC_B) && HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
        CHECK(HAS_TID(&tag->tag, TID_A) && worker->written == cases[k].written);
        CHECK(has_bank(source->user.data, source->user.size, cases[k].new)); // still the file's
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// Data that was never read is not the same as no data
static void test_write_unread_user(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1111 2222", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_USER);
    worker->uhf_tag_wrapper->uhf_tag->user_unread = true;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(has_bank(tag->tag.user.data, 4, "1111 2222") && worker->written == WRITE_EPC);
    sim_worker_free(worker);
}

// The calibration of a temperature sensor lies in its User bank
static void test_write_keeps_calibration(void) {
    SimTag* tag = sim_add_tag(EPC_A, "E281 9100", "1111 2222", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(has_bank(tag->tag.user.data, 4, "1111 2222"));
    sim_worker_free(worker);
}

// A bank that the tag refuses doesn't stop the others, and the user gets to know which
static void test_write_tells_refused(void) {
    // too big for the tag
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1111", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
    m100_enable_write_mask(worker->module, WRITE_USER | WRITE_RFU);
    set_bank(&source->user, "AAAA BBBB");
    set_bank(&source->rfu, "0000 0000 0000 0000"); // like a UCODE 9: no access password
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
    CHECK(worker->refused == WRITE_USER && worker->too_big == WRITE_USER);
    CHECK(worker->written == (WRITE_EPC | WRITE_RFU) && HAS_EPC(&tag->tag, EPC_B));
    CHECK(has_bank(tag->tag.user.data, 2, "1111"));
    sim_worker_free(worker);

    // locked: all of them are tried, and those that hold the right data already are fine
    sim.tag_count = 0;
    tag = sim_add_tag(EPC_A, TID_A, "1111", "0000 0000 1234 5678");
    tag->locked = true;
    worker = writing_worker(EPC_B);
    source = worker->uhf_tag_wrapper->uhf_tag;
    m100_enable_write_mask(worker->module, WRITE_USER | WRITE_RFU);
    set_bank(&source->user, "1111");
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventLocked);
    CHECK(worker->refused == (WRITE_EPC | WRITE_RFU) && !worker->too_big);
    CHECK(worker->written == WRITE_USER && tag->writes == 0);
    // with the password, the rest follows
    worker->access_pwd = 0x12345678;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(!worker->refused && worker->written == (WRITE_EPC | WRITE_USER | WRITE_RFU));
    CHECK(HAS_EPC(&tag->tag, EPC_B) && HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
    sim_worker_free(worker);
}

static void test_write_unreadable_passwords(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
    tag->rfu_unreadable = true;
    UHFWorker* worker = writing_worker(EPC_A);
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
    sim_worker_free(worker);
}

// With several tags around and none clearly closest nothing is written, not even when one of
// them already has the new EPC or starts like it
static void test_write_many_tags(void) {
    static const char* const others[] = {EPC_C, EPC_B, EPC_A " 0000"};
    for(size_t i = 0; i < COUNT_OF(others); i++) {
        sim.tag_count = 0;
        sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
        sim_add_tag(others[i], TID_B, "", "0000 0000 0000 0000");
        UHFWorker* worker = writing_worker(EPC_B);
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
        CHECK(sim.tags[0].writes == 0 && sim.tags[1].writes == 0);
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// The tag under the antenna is written, and none of those further away, even if one of them
// has the new EPC already
static void test_write_closest(void) {
    static const char* const others[] = {EPC_C, EPC_B, EPC_B " 0000"};
    for(size_t i = 0; i < 1000 * COUNT_OF(others); i++) {
        sim.tag_count = 0;
        SimTag* far = sim_add_tag(others[i % COUNT_OF(others)], TID_B, "", "0000 0000 0000 0000");
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
        SimTag* farther = sim_add_tag("1234", TID_C, "", "0000 0000 0000 0000");
        tag->rssi = -40;
        far->rssi = -56;
        farther->rssi = -70;
        tag->garbled = i % 4 * 10;
        tag->max_power = i % 2 ? 24 : 30;
        if(i % 7 < 3) { // hard to find again
            tag->first_channel = i % 13;
            tag->last_channel = tag->first_channel + 6;
            far->first_channel = i % 17;
            far->last_channel = far->first_channel + 2;
            farther->last_channel = 2;
        }
        if(i % 5 == 1) tag->lost_write_replies = 2;
        if(i % 5 == 2) tag->dies_after = 1 + i % 6;
        UHFWorker* worker = writing_worker(EPC_B);
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
        CHECK(far->writes == 0 && farther->writes == 0);
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// Not close enough to tell
static void test_write_not_the_closest(void) {
    static const struct {
        const char* other;
        int8_t rssi;
        uint8_t quiet;
        UHFWorkerEvent event;
    } cases[] = {
        {EPC_C, -42, 0, UHFWorkerEventManyTags},
        {EPC_C, -54, 0, UHFWorkerEventSuccess},
        {EPC_A " 0000", -70, 0, UHFWorkerEventSuccess},
        {EPC_A " 0000", -42, 0, UHFWorkerEventManyTags},
        // as measured with one under the antenna and one 15 cm away
        {EPC_C, -45, 85, UHFWorkerEventSuccess},
        {EPC_C, -38, 60, UHFWorkerEventManyTags},
        {EPC_C, -34, 60, UHFWorkerEventManyTags},
    };
    for(size_t i = 0; i < COUNT_OF(cases); i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        SimTag* other = sim_add_tag(cases[i].other, TID_C, "", RFU);
        tag->rssi = -40;
        other->rssi = cases[i].rssi;
        other->quiet = cases[i].quiet;
        UHFWorker* worker = writing_worker(EPC_B);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == cases[i].event);
        CHECK(!other->writes && !tag->writes == (cases[i].event == UHFWorkerEventManyTags));
        sim_worker_free(worker);
    }
    // more than the app keeps track of
    sim.tag_count = 0;
    sim_add_tag(EPC_A, TID_A, "", RFU)->rssi = -40;
    for(size_t i = 0; i < UHF_WORKER_NEAR_TAGS_MAX; i++) {
        char epc[8];
        snprintf(epc, sizeof(epc), "%04X", (unsigned)(0x1000 + i));
        sim_add_tag(epc, TID_C, "", RFU)->rssi = -70;
    }
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
    CHECK(!sim.tags[0].writes);
    sim_worker_free(worker);
}

// The tag ignores the new EPC, and the one it should be a copy of lies nearby
// Other random numbers for each of several runs
static void sim_start(size_t run) {
    sim_reset();
    for(size_t i = 0; i < run; i++)
        sim_random(2);
}

// Tags further away whose EPC is the same as that of the one to write, or starts the same. That
// comes from cloning, or from making an EPC shorter.
static void test_write_near_alike(void) {
    static const struct {
        const char *near, *far, *new;
    } epcs[] = {
        {EPC_A, EPC_B, "E280 6995"},
        {EPC_A, "E280 6995 0000 400D 5BE7 F5E8", "E280 6995"},
        {"E280 6995", EPC_A, "E280 6995 0000 5000"},
        {"E280 6995", EPC_A, "1234"},
        {"E280", EPC_A, EPC_A},
        {EPC_C, EPC_C, "1539 0811"},
        {EPC_C, EPC_C, "1539 0811 7419 0000"},
        {EPC_C, "1539 0811 7419 AAAA", EPC_B},
    };
    // their signals overlap, so now and then the wrong one looks closer
    size_t wrong = 0, guessed = 0;
    for(size_t i = 0; i < COUNT_OF(epcs) * 12; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(epcs[i % COUNT_OF(epcs)].near, TID_A, "", RFU);
        SimTag* far = sim_add_tag(epcs[i % COUNT_OF(epcs)].far, TID_C, "", RFU);
        SimTag* other = sim_add_tag(EPC_B, TID_B, "", RFU);
        tag->rssi = -45;
        far->rssi = -60;
        other->rssi = -62;
        if(i & 1) tag->garbled = 30;
        if(i & 2) tag->lost_write_replies = 3;
        const UHFTag far_before = far->tag, other_before = other->tag;
        const char* new = epcs[i % COUNT_OF(epcs)].new;
        UHFWorker* worker = writing_worker(new);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        check_module_restored(worker, 26);
        CHECK(!memcmp(&other->tag, &other_before, sizeof(other_before)) && !other->writes);
        if(far->writes) {
            CHECK(!tag->writes);
            wrong++;
            sim_worker_free(worker);
            continue;
        }
        CHECK(HAS_EPC(&tag->tag, new) && worker->written == WRITE_EPC);
        CHECK(!memcmp(&far->tag, &far_before, sizeof(far_before)));
        // the same EPC next to each other: there is no telling which one is meant
        far->rssi = tag->rssi;
        uhf_tag_set_epc_id(&far->tag, &tag->tag.epc);
        const size_t writes = tag->writes;
        if(sim_run(worker, UHFWorkerStateWriteSingle, 60000) != UHFWorkerEventManyTags) {
            guessed++;
        } else {
            CHECK(tag->writes == writes && !far->writes);
        }
        sim_worker_free(worker);
    }
    CHECK(wrong <= 3 && guessed <= 6);
}

static UHFWorker* reading_worker(const SimTag* tag);

// The part after the serial number isn't always the same. It isn't another tag, then.
static void test_changing_tid(void) {
    static const char* const tid = "E200 3412 013A F800 0C32 6267 021B 016A 1005 5FFB FFFF DC40";
    for(size_t i = 0; i < 12; i++) {
        sim_reset();
        SimTag* tag =
            sim_add_tag("3757 4000 0000 0000 0000 0000", tid, "1234 5678", "0102 0304 0506 0708");
        SimTag* far = sim_add_tag(EPC_C, TID_A, "", RFU);
        SimTag* copy = sim_add_tag(EPC_C, TID_B, "", RFU);
        tag->tid_changes = true;
        tag->tid_locked = true;
        tag->rssi = -53;
        far->rssi = copy->rssi = -64;
        if(i & 1) tag->garbled = 30;
        UHFWorker* worker = writing_worker("3757 4000 0033");
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, "3757 4000 0033") && (tag->tag.epc.pc & ~UHF_PC_UMI) == 0x1800);
        worker->uhf_tag_wrapper->uhf_tag->tid = tag->tag.tid;
        CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventSuccess);
        CHECK(worker->writable[0] == UHFWritableYes && worker->writable[1] == UHFWritableNo);
        worker->lock_banks = WRITE_EPC;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventSuccess);
        CHECK(tag->locks && !far->lock_tries && !copy->lock_tries);
        CHECK(!far->writes && !copy->writes);
        sim_worker_free(worker);
    }
}

// Two tags at the same distance: data that was edited goes to the tag that it came from
static void test_write_edited_several(void) {
    for(size_t i = 0; i < 20; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        SimTag* other = sim_add_tag(i & 1 ? EPC_A : EPC_C, TID_C, "", RFU);
        UHFWorker* worker = writing_worker("E280 6995");
        UHFTag* data = worker->uhf_tag_wrapper->uhf_tag;
        data->tid = tag->tag.tid;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
        CHECK(!tag->writes && !other->writes);
        data->edited = WRITE_EPC;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, "E280 6995") && !other->writes);
        // but not to any other one if that is gone
        tag->absent = true;
        SimTag* third = sim_add_tag(EPC_B, TID_B, "", RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
        CHECK(!other->writes && !third->writes);
        sim_worker_free(worker);
    }
}

// The next tag of the roll has the same TID except for the bit that the check changes
static void test_check_writable_next_tid(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    SimTag* next = sim_add_tag(EPC_C, "E280 6995 2000 500D 5BE7 F5E6", "", RFU);
    UHFWorker* worker = reading_worker(tag);
    CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventManyTags);
    CHECK(!next->writes && !next->changes && !worker->not_put_back);
    next->absent = true;
    CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventSuccess);
    CHECK(worker->writable[1] == UHFWritableYes);
    CHECK(tag->tag.tid.data[11] == 0xE7);
    sim_worker_free(worker);
}

// Without a serial number in the TID, tags with the same EPC can't be told apart
static void test_write_near_alike_no_serial(void) {
    SimTag* tag = sim_add_tag(EPC_A, "E280 6995", "", RFU);
    SimTag* far = sim_add_tag(EPC_A, "E280 6915", "", RFU);
    far->rssi = -70;
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventManyTags);
    CHECK(!tag->writes && !far->writes);
    sim_worker_free(worker);
}

static void test_write_ignored_near_original(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    SimTag* original = sim_add_tag(EPC_B, TID_B, "", RFU);
    tag->epc_ignores_writes = true;
    tag->rssi = -40;
    original->rssi = -60;
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
    CHECK(!original->writes);
    sim_worker_free(worker);
}

// The passwords are written before the EPC, so they reach the tag even if another one
// with the new EPC turns up meanwhile
static void test_write_epc_last(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
    SimTag* twin = sim_add_tag(EPC_B, TID_B, "", "0000 0000 0000 0000");
    twin->arrives_at = furi_get_tick() + 1300;
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B) && HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
    CHECK(twin->writes == 0);
    sim_worker_free(worker);
}

// Claims success but keeps the old EPC, or the old PC
static void test_write_ignored(void) {
    for(size_t way = 0; way < 2; way++) {
        sim.tag_count = 0;
        sim_add_tag(EPC_A, TID_A, "", RFU)->epc_ignores_writes = true;
        UHFWorker* worker = writing_worker(way ? EPC_A : EPC_B);
        if(way) uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, 0x3001);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
        CHECK(sim_run_time() < 7000);
        sim_worker_free(worker);
    }
}

static void test_write_only_what_is_known(void) {
    // passwords that were never read or entered stay as they are
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "1111 1111 2222 2222");
    UHFWorker* worker = writing_worker(EPC_A);
    UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
    m100_enable_write_mask(worker->module, WRITE_RFU);
    source->rfu.size = 0;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(&tag->tag, "1111 1111 2222 2222"));
    source->rfu.size = 4; // just the kill password
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(&tag->tag, "0102 0304 2222 2222"));
    source->rfu.size = 6; // the access password was cut off
    source->rfu.data[3] = 5;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(&tag->tag, "0102 0305 2222 2222"));
    sim_worker_free(worker);
}

// The target has less room than the source: it gets the passwords, also if it says that the
// rest is locked. One that is locked for real still leads to asking for the password.
static void test_write_short_rfu(void) {
    for(size_t way = 0; way < 3; way++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", way < 2 ? RFU " " RFU : "0000 0000 1234 5678");
        tag->rfu_end_locked = way == 1;
        tag->locked = way == 2;
        UHFWorker* worker = writing_worker(EPC_A);
        worker->uhf_tag_wrapper->uhf_tag->rfu.size = 12;
        worker->uhf_tag_wrapper->uhf_tag->rfu.data[11] = 1;
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(
            sim_run(worker, UHFWorkerStateWriteSingle, 20000) ==
            (way < 2 ? UHFWorkerEventSuccess : UHFWorkerEventLocked));
        CHECK(HAS_RFU(&tag->tag, way < 2 ? "0102 0304 0506 0708" : "0000 0000 1234 5678"));
        sim_worker_free(worker);
    }
}

// What was edited gets written, also if it is off in the settings. A TID that can't be changed
// doesn't keep the rest from being written.
static void test_write_edited(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000", "0000 0000 0000 0000");
    tag->tid_locked = true;
    UHFWorker* worker = writing_worker(EPC_B);
    UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
    uhf_tag_set_user(source, (const uint8_t[]){0x12, 0x34}, 2);
    source->edited = WRITE_USER;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B) && tag->tag.user.data[0] == 0x12);
    CHECK(HAS_TID(&tag->tag, TID_A) && HAS_RFU(&tag->tag, "0000 0000 0000 0000"));
    uhf_tag_set_epc(source, (const uint8_t[]){0xAB, 0xCD}, 2);
    uhf_tag_set_epc_pc(source, 0x0800);
    source->edited = WRITE_EPC;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, "ABCD") && HAS_TID(&tag->tag, TID_A));
    source->edited = WRITE_TID | WRITE_RFU;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
    CHECK(HAS_EPC(&tag->tag, "ABCD") && HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
    CHECK(HAS_TID(&tag->tag, TID_A) && worker->refused == WRITE_TID);
    CHECK(worker->written == (WRITE_EPC | WRITE_RFU) && !worker->too_big);
    tag->tid_locked = false;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_TID(&tag->tag, "E280 1160 2000 1234 5678 9ABC") && worker->written & WRITE_TID);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// Opening the tag from the list again must not show what it held before
static void test_write_updates_list(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1111", RFU);
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 5000);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 1);
    UHFEpc target = tag->tag.epc;
    uhf_worker_set_target(worker, &target, true);
    sim_run(worker, UHFWorkerStateReadSelected, 5000);
    worker->uhf_tag_wrapper->uhf_tag->user.data[0] = 0x99;
    m100_enable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    uhf_worker_set_target(worker, &target, true);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 5000) == UHFWorkerEventSuccess);
    CHECK(worker->uhf_tag_wrapper->uhf_tag->user.data[0] == 0x99);
    sim_worker_free(worker);
}

// The module missed the command to look for other tags
static void test_write_look_again(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    sim_add_tag(EPC_C, TID_C, "", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
    CHECK(tag->writes == 0 && sim.tags[1].writes == 0);
    sim.tag_count = 1;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    sim_worker_free(worker);
}

// More than fits into one command
static void test_write_long_user_bank(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->tag.user.size = UHF_BANK_MAX_BYTES;
    tag->garbled = 30;
    UHFWorker* worker = writing_worker(EPC_A);
    UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
    for(size_t i = 0; i < 100; i++)
        source->user.data[i] = i + 1;
    source->user.size = 100;
    m100_enable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventSuccess);
    CHECK(memcmp(tag->tag.user.data, source->user.data, 100) == 0);
    CHECK(tag->tag.user.data[100] == 0);
    sim_worker_free(worker);
}

// At some power levels a tag answers, but can't write
static void test_write_needs_other_power(void) {
    for(uint16_t power = 20; power <= 22; power += 2) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000 0000 0000");
        tag->min_write_power = power;
        tag->max_power = 22;
        UHFWorker* worker = writing_worker(EPC_B);
        UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
        source->rfu.size = 12; // it fits, so it must not be cut down to the passwords
        source->rfu.data[11] = 0x77;
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && tag->tag.rfu.data[11] == 0x77);
        sim_worker_free(worker);
    }
}

// Close to the antenna, but it only gets a few of the commands, and needs a lot of power for
// writing. Don't waste most of the time on levels that can't work.
static void test_write_weak_tag(void) {
    uint32_t total = 0;
    for(size_t i = 0; i < 40; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->garbled = 90;
        tag->weak_below = 24;
        UHFWorker* worker = writing_worker(EPC_B);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B));
        total += sim_run_time();
        sim_worker_free(worker);
    }
    if(getenv("VERBOSE")) printf("  weak: %u ms\n", (unsigned)total / 40);
    CHECK(total / 40 < 5200);
}

// A tag that loses power halfway through its new EPC answers to neither
static void test_write_half_epc(void) {
    static const char* const epcs[] = {EPC_B, "1539 0028 0228", "3E00 0000 0306 70E6 642F 7F76"};
    for(size_t e = 0; e < COUNT_OF(epcs); e++) {
        for(uint8_t words = 1; words <= 6; words++) {
            sim.tag_count = 0;
            SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
            UHFWorker* worker = writing_worker(epcs[e]);
            UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
            tag->dies_after = words;
            CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
            CHECK(uhf_epc_equal(&tag->tag.epc, &source->epc));
            check_module_restored(worker, 26);
            sim_worker_free(worker);
        }
    }
}

// A tag that is locked with an access password
static void test_access_password(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 0000", "0000 0001 AAAA BBBB");
    tag->locked = true;
    UHFWorker* worker = writing_worker(EPC_B);
    // without the password its RFU bank stays closed, and it refuses writes
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventLocked);
    CHECK(HAS_EPC(&tag->tag, EPC_A));
    worker->access_pwd = 0x12345678; // wrong
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventLocked);
    CHECK(HAS_EPC(&tag->tag, EPC_A));
    // with it, everything can be written, the password itself too, even if replies get lost
    for(uint8_t lost = 0; lost < 3; lost++) {
        const uint32_t used = uhf_pwd_to_number(uhf_tag_get_access_pwd(&tag->tag));
        worker->access_pwd = used;
        UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
        source->rfu.data[7] = 0x10 + lost;
        source->epc.data[11] = lost;
        tag->lost_write_replies = lost;
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(!memcmp(tag->tag.rfu.data, source->rfu.data, 8));
        CHECK(uhf_epc_equal(&tag->tag.epc, &source->epc));
        CHECK(worker->access_pwd == used); // the setting is the user's
    }
    check_module_restored(worker, 26);
    // and the RFU bank can be read
    worker->access_pwd = 0x05060712;
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(worker->uhf_tag_wrapper->uhf_tag, "0102 0304 0506 0712"));
    worker->access_pwd = 0;
    CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(worker->uhf_tag_wrapper->uhf_tag->rfu.size == 0);
    CHECK(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A));
    sim_worker_free(worker);
}

// A password only fits some tags. It must not get in the way of the others, which deny
// even what is open to everyone when they get a wrong one.
static void test_wrong_password(void) {
    for(size_t weak = 0; weak < 2; weak++) {
        sim.tag_count = 0;
        SimTag* open_tag = sim_add_tag(EPC_A, TID_A, "1234", "0000 0000 0000 0000");
        if(weak) {
            open_tag->max_power = 21;
            open_tag->garbled = 30;
        }
        UHFWorker* worker = writing_worker(EPC_B);
        UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
        worker->access_pwd = 0x12345678;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 40000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&open_tag->tag, EPC_B));
        // passwords can be set on a new tag, too
        uhf_tag_set_rfu(source, (const uint8_t[]){0, 0, 0, 1, 0, 0, 0, 2}, 8);
        m100_enable_write_mask(worker->module, WRITE_RFU);
        open_tag->lost_write_replies = 1;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_RFU(&open_tag->tag, "0000 0001 0000 0002"));
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 20000) == UHFWorkerEventSuccess);
        UHFTag* read = worker->uhf_tag_wrapper->uhf_tag;
        CHECK(HAS_TID(read, TID_A) && HAS_RFU(read, "0000 0001 0000 0002"));
        CHECK(read->user.size == 2 && !worker->tag_locked);
        CHECK(worker->access_pwd == 0x12345678);
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// A UCODE 9 has only a kill password, and says that the rest is locked
static void test_not_locked(void) {
    for(size_t i = 0; i < 2; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        tag->rfu_end_locked = true;
        tag->garbled = i ? 30 : 0;
        UHFWorker* worker = ready_worker();
        worker->bank_hints[2] = i ? 4 : 2;
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_RFU(worker->uhf_tag_wrapper->uhf_tag, RFU) && !worker->tag_locked);
        sim_worker_free(worker);
    }
}

// Unlock: read a tag again with the password that was asked for
static void test_unlock(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0001 AAAA BBBB");
    sim_add_tag(EPC_C, TID_C, "", "0000 0000 0000 0000");
    tag->locked = true;
    UHFWorker* worker = ready_worker();
    worker->settings.read_banks = true;
    CHECK(sim_run(worker, UHFWorkerStateDetectMultiple, 10000) == UHFWorkerEventAborted);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 2);
    UHFEpc target = tag->tag.epc;
    // picked from the list: known to be locked without asking the tag again
    uhf_worker_set_target(worker, &target, true);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->tag_locked && HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A));
    worker->access_pwd = 0x12345678; // wrong
    uhf_worker_set_target(worker, &target, false);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 10000) == UHFWorkerEventSuccess);
    CHECK(worker->tag_locked && HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A));
    worker->access_pwd = 0xAAAABBBB;
    uhf_worker_set_target(worker, &target, false);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 10000) == UHFWorkerEventSuccess);
    CHECK(!worker->tag_locked);
    CHECK(HAS_RFU(worker->uhf_tag_wrapper->uhf_tag, "0000 0001 AAAA BBBB"));
    // the list has it now, and a multi-read with a password still reads the other tags
    uhf_worker_set_target(worker, &target, true);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 10000) == UHFWorkerEventSuccess);
    CHECK(!worker->tag_locked);
    uhf_tag_list_reset(worker->tag_list);
    CHECK(sim_run(worker, UHFWorkerStateDetectMultiple, 10000) == UHFWorkerEventAborted);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 2);
    UHFTag read;
    for(size_t i = 0; uhf_tag_list_get_tag(worker->tag_list, i, &read); i++) {
        CHECK(read.tid.size == 12 && read.rfu.size == 8);
    }
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// At low power a locked tag gives another reason for refusing
static void test_locked_and_weak(void) {
    for(uint8_t i = 0; i < 30; i++) {
        const uint16_t power = 18 + i % 5 * 2;
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0001 AAAA BBBB");
        tag->locked = true;
        tag->min_write_power = power;
        UHFWorker* worker = writing_worker(EPC_B);
        worker->write_tries = i / 5; // the last try can be at any power
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventLocked);
        worker->access_pwd = 0xAAAABBBB;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        sim_worker_free(worker);
    }
}

// The password was changed, but the write didn't get to its end
static void test_password_changed_before(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0001 AAAA BBBB");
    tag->locked = true;
    tag->epc_ignores_writes = true;
    UHFWorker* worker = writing_worker(EPC_B);
    worker->access_pwd = 0xAAAABBBB;
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventFail);
    CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
    tag->epc_ignores_writes = false;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B) && worker->access_pwd == 0xAAAABBBB);
    sim_worker_free(worker);
}

// The tag goes away in the middle of its new EPC, and another one comes near
static bool swap_tags(UHFWorker* worker) {
    UNUSED(worker);
    if(sim.tags[0].writes) {
        sim.tags[0].absent = true;
        sim.tags[1].absent = false;
    }
    return false;
}
static void test_write_not_the_next_tag(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    SimTag* next = sim_add_tag("E200 0011 2233 4455 6677 8899", TID_C, "", RFU);
    next->absent = true;
    tag->dies_after = 3;
    UHFWorker* worker = writing_worker(EPC_B);
    sim_watch = swap_tags;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 10000) == UHFWorkerEventAborted);
    sim_watch = NULL;
    CHECK(tag->writes && !next->writes && HAS_EPC(&next->tag, "E200 0011 2233 4455 6677 8899"));
    sim_worker_free(worker);
}

// The tag has a mix of both EPCs now, and calling it by that would call another one, too
static void test_write_mix_calls_another(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    SimTag* other = sim_add_tag("E280 1191 A502 500D 5BE7 F5E7 0000", TID_B, "", RFU);
    tag->dies_after = 3;
    tag->rssi = -40;
    other->rssi = -60;
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B) && !other->writes);
    sim_worker_free(worker);
}

static void test_write_can_be_left(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->min_power = 99;
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 5000) == UHFWorkerEventAborted);
    CHECK(sim_run_time() < 6000);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// The EPC was written, but the User bank wants a password. On the second try the original
// answers to the same EPC, and must not be taken for its copy.
static void test_write_again_beside_original(void) {
    for(size_t i = 0; i < 60; i++) {
        const bool same_pwd = i % 3; // all of the owner's tags may have the same one
        const char* user = i % 3 == 2 ? "ABCD 1111" : "ABCD 2222"; // the original's, or edited
        sim.tag_count = 0;
        SimTag* copy = sim_add_tag(EPC_A, TID_A, "0000 0000", "0000 0000 1234 5678");
        SimTag* original = sim_add_tag(
            EPC_B, TID_B, "ABCD 1111", same_pwd ? "0000 0000 1234 5678" : "0000 0000 0000 0000");
        copy->rssi = -40;
        original->rssi = -65;
        copy->locks = 0x002; // User
        if(same_pwd) original->locks = 0x002;
        UHFWorker* worker = writing_worker(EPC_B);
        m100_enable_write_mask(worker->module, WRITE_USER);
        set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, user);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventLocked);
        CHECK(worker->written == WRITE_EPC && !original->changes);
        worker->access_pwd = 0x12345678;
        UHFWorkerEvent event = sim_run(worker, UHFWorkerStateWriteSingle, 60000);
        CHECK(event != UHFWorkerEventSuccess || has_bank(copy->tag.user.data, 4, user));
        CHECK(!original->changes);
        sim_worker_free(worker);
    }
}

// A tag writes a password as two words. Without power in between it is left with half of the new
// one, and must not stay locked with that.
static void test_half_password(void) {
    for(uint8_t words = 1; words <= 4; words++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0001 AAAA BBBB");
        tag->locked = true;
        tag->dies_in_rfu = words;
        UHFWorker* worker = writing_worker(EPC_B);
        m100_enable_write_mask(worker->module, WRITE_RFU);
        worker->access_pwd = 0xAAAABBBB;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
        CHECK(HAS_EPC(&tag->tag, EPC_B));
        sim_worker_free(worker);
    }
}

// The bank has only room for a kill password. The access password doesn't fit, even if it ends
// in zeros.
static void test_password_too_long(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000");
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_RFU);
    set_bank(&worker->uhf_tag_wrapper->uhf_tag->rfu, "0102 0304 1234 0000");
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventFail);
    CHECK(worker->too_big == WRITE_RFU && HAS_RFU(&tag->tag, "0000 0000"));
    sim_worker_free(worker);
}

// Banks that are locked, but without a password, close when the tag gets its first one
static void test_first_password_closes_epc(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
    tag->locks = 0x0A0; // EPC and access password
    UHFWorker* worker = writing_worker(EPC_B);
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventSuccess);
    CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708") && HAS_EPC(&tag->tag, EPC_B));
    sim_worker_free(worker);
}

// The User bank goes in parts. If only the first one arrives the user must know.
static void test_first_part_written(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->tag.user.size = 66;
    tag->user_ends_early = true;
    UHFWorker* worker = writing_worker(EPC_B);
    m100_disable_write_mask(worker->module, WRITE_EPC);
    m100_enable_write_mask(worker->module, WRITE_USER);
    UHFBank* user = &worker->uhf_tag_wrapper->uhf_tag->user;
    user->size = 66;
    memset(user->data, 0x55, 66);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventFail);
    CHECK(tag->tag.user.data[0] == 0x55 && !tag->tag.user.data[64]);
    CHECK(worker->written == WRITE_USER && worker->refused == WRITE_USER);
    sim_worker_free(worker);
}

// The calibration of a temperature sensor stays, also when its chip is hard to read
static void test_weak_sensor(void) {
    for(uint8_t i = 0; i < 40; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, "E281 9100", "", RFU);
        tag->tag.user.size = 64;
        memset(tag->tag.user.data + 58, 0x55, 6);
        tag->garbled = 60 + i % 8 * 5;
        UHFWorker* worker = writing_worker(EPC_B);
        m100_enable_write_mask(worker->module, WRITE_USER);
        sim_run(worker, UHFWorkerStateWriteSingle, 120000);
        CHECK(tag->tag.user.data[58] == 0x55);
        sim_worker_free(worker);
    }
}

// Without its TID a tag can't be told from a copy, so nothing may be locked for good
static void test_lock_unknown_tid(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = writing_worker(EPC_A);
    worker->uhf_tag_wrapper->uhf_tag->tid.size = 0;
    worker->lock_banks = WRITE_EPC;
    worker->lock_action = M100LockForever;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventNoAnswer);
    CHECK(!tag->locks);
    sim_worker_free(worker);
}

static void test_kill(void) {
    UHFWorker* worker = writing_worker(EPC_A);
    worker->kill_pwd = 0x01020304;
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0102 0304");
    worker->uhf_tag_wrapper->uhf_tag->tid = tag->tag.tid;
    tag->max_power = 21;
    tag->garbled = 30;
    // never another tag than the one that was read
    SimTag* other = sim_add_tag(EPC_C, TID_C, "", "0102 0304");
    other->rssi = -80;
    tag->absent = true;
    CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventWrongTag);
    CHECK(!tag->kill_tries && !other->kill_tries && !other->absent);
    tag->absent = false;
    worker->kill_pwd = 0x01020305; // wrong
    CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventFail);
    CHECK(!tag->absent);
    worker->kill_pwd = 0x01020304;
    CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventSuccess);
    CHECK(tag->absent && !other->kill_tries && !other->absent);
    other->absent = true;
    check_module_restored(worker, 26);
    // a tag without a kill password can't be killed
    sim_add_tag(EPC_A, TID_A, "", RFU);
    CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventFail);
    CHECK(!sim.tags[2].absent);
    sim_worker_free(worker);
}

// Two copies of a tag look like one. Only their TIDs differ.
static void test_kill_not_a_copy(void) {
    for(size_t i = 0; i < 20; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0102 0304");
        SimTag* copy = sim_add_tag(EPC_A, TID_B, "", "0102 0304");
        UHFWorker* worker = writing_worker(EPC_A);
        worker->uhf_tag_wrapper->uhf_tag->tid = tag->tag.tid;
        worker->kill_pwd = 0x01020304;
        tag->absent = i & 1;
        CHECK(
            sim_run(worker, UHFWorkerStateKillTag, 20000) ==
            (i & 1 ? UHFWorkerEventWrongTag : UHFWorkerEventSuccess));
        CHECK(tag->absent && !copy->kill_tries && !copy->absent);
        // a copy of the TID, too
        tag->absent = copy->absent = false;
        tag->kill_tries = 0;
        copy->tag.tid = tag->tag.tid;
        set_bank(&copy->tag.tid, TID_A);
        UHFEpc epc = {.pc = 0x3000, .size = 12, .data = {0x12}};
        uhf_tag_set_epc_id(&copy->tag, &epc);
        CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventManyTags);
        CHECK(!tag->kill_tries && !copy->kill_tries);
        sim_worker_free(worker);
    }
}

#define USER "0011 2233 4455 6677"

// A worker that has read the tag in front of it
static UHFWorker* reading_worker(const SimTag* tag) {
    UHFWorker* worker = writing_worker(EPC_A);
    worker->uhf_tag_wrapper->uhf_tag->tid = tag->tag.tid;
    return worker;
}

// The bits as the Gen2 standard has them, not as the module's code works them out
static void lock_commands(bool silent) {
    static const struct {
        WriteMask bank;
        uint16_t locked, forever, open_forever;
    } parts[] = {
        {WRITE_RFU, 0x280, 0x3C0, 0x140},
        {WRITE_EPC, 0x020, 0x030, 0x010},
        {WRITE_TID, 0x008, 0x00C, 0x004},
        {WRITE_USER, 0x002, 0x003, 0x001},
    };
    for(size_t i = 0; i < COUNT_OF(parts); i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
        tag->lock_silent = silent;
        sim_set_pc(tag, 0x3400);
        const UHFTag before = tag->tag;
        UHFWorker* worker = reading_worker(tag);
        worker->lock_banks = parts[i].bank;
        worker->lock_action = M100LockWithPassword;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == parts[i].locked && worker->written == parts[i].bank);
        CHECK(worker->lock_pwd == 0x11223344); // it was there to read
        if(parts[i].bank == WRITE_RFU) worker->access_pwd = 0x11223344; // not any more
        worker->lock_action = M100LockOpen;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == 0);
        worker->lock_action = M100LockForever;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == parts[i].forever);
        worker->lock_action = M100LockOpen;
        // passwords that are locked for good can't be read, so ours is used
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventFail);
        CHECK(tag->locks == parts[i].forever && worker->refused == parts[i].bank);
        check_module_restored(worker, 26);

        // open for good, also from being locked, and no lock closes it again
        tag->locks = parts[i].locked;
        worker->lock_action = M100LockOpenForever;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == parts[i].open_forever);
        for(M100LockAction action = M100LockWithPassword; action <= M100LockForever; action += 2) {
            worker->lock_action = action;
            CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventFail);
            CHECK(tag->locks == parts[i].open_forever);
        }
        CHECK(!memcmp(&tag->tag, &before, sizeof(before)) && !worker->not_put_back);
        sim_worker_free(worker);
    }
}

static void test_lock_commands(void) {
    lock_commands(false);
    lock_commands(true);
}

static void test_lock_weak_signal(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    tag->garbled = 30;
    tag->first_channel = 3;
    tag->last_channel = 12;
    tag->first_write_channel = 10; // needs more power than reading
    tag->lost_write_replies = 2;
    sim_set_pc(tag, 0x3400);
    const UHFTag before = tag->tag;
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC | WRITE_USER | WRITE_RFU;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventSuccess);
    CHECK(tag->locks == (0x280 | 0x020 | 0x002));
    CHECK(worker->written == worker->lock_banks && !worker->refused);
    CHECK(!memcmp(&tag->tag, &before, sizeof(before))); // it may have looked if it is locked
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// A tag can be close enough to read, but not to write. That isn't a lock.
static void test_lock_unheard(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 2233", "0102 0304 1122 3344");
    tag->unheard = 100;
    tag->umi_word = 0x1F00;
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_USER | WRITE_EPC;
    for(M100LockAction action = M100LockWithPassword; action <= M100LockForever; action++) {
        worker->lock_action = action;
        worker->lock_tried = 0;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 120000) == UHFWorkerEventNoAnswer);
        CHECK(worker->lock_tried == WRITE_USER && !worker->written && !worker->refused);
    }
    CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 120000) == UHFWorkerEventSuccess);
    for(size_t i = 0; i < 3; i++)
        CHECK(worker->writable[i] == UHFWritableUnheard);
    worker->written_tid = tag->tag.tid;
    worker->written_epc = tag->tag.epc;
    worker->wanted_umi = UHF_PC_UMI;
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 120000) == UHFWorkerEventNoAnswer);
    CHECK(!tag->changes && !worker->not_put_back);
    sim_worker_free(worker);
}

// What a real Higgs 3 does, all at once
static void test_lock_like_higgs3(void) {
    for(size_t i = 0; i < 40; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "1234 2233", "0102 0304 1122 3344");
        tag->umi_word = 0x1F00;
        tag->umi_silent = tag->lock_silent = tag->tid_locked = true;
        tag->unheard = 60;
        tag->shy = 50;
        tag->stray_denials = 5;
        sim_set_pc(tag, 0x3400);
        const UHFTag before = tag->tag;
        UHFWorker* worker = reading_worker(tag);
        worker->lock_banks = WRITE_EPC | WRITE_USER | WRITE_RFU;
        worker->access_pwd = 0x11223344;
        worker->lock_action = M100LockWithPassword;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == (0x280 | 0x020 | 0x002));
        // somebody else's password doesn't lock it again
        worker->access_pwd = 0xAABBCCDD;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventLocked);
        worker->access_pwd = 0x11223344;
        worker->lock_action = i % 2 ? M100LockOpen : M100LockForever;
        CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventSuccess);
        CHECK(tag->locks == (i % 2 ? 0 : 0x3C0 | 0x030 | 0x003));
        CHECK(!memcmp(&tag->tag, &before, sizeof(before)) && !worker->not_put_back);
        sim_worker_free(worker);
    }
}

static void test_lock_needs_password(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, RFU);
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC;
    // anyone could unlock a tag without a password
    worker->access_pwd = 0x11223344; // that of some other tag
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventNoPassword);
    CHECK(!tag->lock_tries);
    // but not one that is locked for good
    worker->lock_action = M100LockForever;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
    CHECK(tag->locks == 0x030 && worker->lock_pwd == 0);

    // the password is hidden
    sim.tag_count = 0;
    tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    tag->locks = 0x280 | 0x020;
    worker->lock_action = M100LockOpen;
    worker->access_pwd = 0;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventLocked);
    CHECK(!tag->lock_tries);
    worker->access_pwd = 0x11223345; // wrong
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventLocked);
    CHECK(tag->locks == (0x280 | 0x020));
    worker->access_pwd = 0x11223344;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventSuccess);
    CHECK(tag->locks == 0x280);
    sim_worker_free(worker);
}

// A bank that can't be locked is no reason to leave out the rest
static void test_lock_refused(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    tag->locks = 0x003; // User, for good
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_USER | WRITE_EPC;
    worker->lock_action = M100LockOpen;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventFail);
    CHECK(worker->refused == WRITE_USER && worker->written == WRITE_EPC);
    CHECK(tag->locks == 0x003);
    sim_worker_free(worker);
}

// An answer that comes too late isn't taken for that of the next bank
static void test_late_lock_reply(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, RFU);
    tag->locks = 0x030; // EPC, for good
    UHFWorker* worker = reading_worker(tag);
    worker->module->freq_hopping = false; // no other commands in between
    worker->lock_banks = WRITE_TID | WRITE_EPC;
    worker->lock_action = M100LockOpen;
    sim.hold_read = true;
    M100Module* module = worker->module;
    CHECK(m100_set_select(module, &tag->tag) == M100SuccessResponse);
    CHECK(m100_set_query_q(module, M100_QUERY_Q_SELECTED));
    CHECK(m100_lock(module, &tag->tag, WRITE_TID, M100LockOpen) == M100EmptyResponse);
    CHECK(m100_lock(module, &tag->tag, WRITE_EPC, M100LockOpen) == M100MemoryLocked);
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventFail);
    CHECK(worker->refused == WRITE_EPC && worker->lock_tried == WRITE_TID);
    sim_worker_free(worker);
}

static bool stop_when_locked(UHFWorker* worker) {
    UNUSED(worker);
    return sim.tags[0].locks;
}

// Left halfway, the user hears which banks may be locked now
static void test_lock_stopped(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_USER | WRITE_EPC;
    worker->lock_action = M100LockWithPassword;
    tag->lost_write_replies = 1;
    sim_watch = stop_when_locked;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventAborted);
    sim_watch = NULL;
    CHECK(tag->locks == 0x002 && worker->lock_tried == WRITE_USER);
    sim_worker_free(worker);
}

static void test_lock_only_the_right_tag(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0102 0304 1122 3344");
    SimTag* other = sim_add_tag(EPC_C, TID_C, "", "0102 0304 1122 3344");
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC;
    const UHFTag before = other->tag;
    const UHFWorkerState states[] = {UHFWorkerStateLockTag, UHFWorkerStateCheckWritable};
    for(size_t i = 0; i < COUNT_OF(states) * 3; i++) {
        const UHFWorkerState state = states[i % COUNT_OF(states)];
        // the second time it is a copy, which differs only in the TID
        if(i == 2) other->tag.epc = tag->tag.epc;
        // and then the tag has another EPC than when it was read
        if(i == 4) uhf_tag_set_epc_id(&tag->tag, &before.epc);
        tag->absent = true;
        CHECK(sim_run(worker, state, 20000) == UHFWorkerEventWrongTag);
        tag->absent = false;
        CHECK(sim_run(worker, state, 60000) == UHFWorkerEventSuccess);
        CHECK(!other->lock_tries && !other->writes);
    }
    CHECK(tag->lock_tries && tag->locks && !other->locks);
    sim_worker_free(worker);
}

static void check_writable(
    UHFWorker* worker,
    UHFWritable epc,
    UHFWritable tid,
    UHFWritable user,
    UHFWritable rfu) {
    SimTag* tag = &sim.tags[0];
    const UHFTag before = tag->tag;
    CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventSuccess);
    CHECK(worker->writable[0] == epc);
    CHECK(worker->writable[1] == tid);
    CHECK(worker->writable[2] == user);
    CHECK(worker->writable[3] == rfu);
    CHECK(worker->check_step / UHF_CHECK_STEPS == UHF_CHECK_BANKS);
    // whatever it tried, the tag is what it was, except for a UMI bit of its own
    UHFTag after = tag->tag;
    if(!tag->keeps_umi && (after.epc.pc ^ before.epc.pc) == UHF_PC_UMI) after.epc = before.epc;
    CHECK(!memcmp(&after, &before, sizeof(before)));
    CHECK(!tag->lock_tries && !worker->not_put_back);
    check_module_restored(worker, 26);
}

static void check_writable_tag(bool accepts_same, bool keeps_umi, bool umi_silent) {
    const UHFWritable yes = UHFWritableYes, with_pwd = UHFWritableWithPassword,
                      unknown = UHFWritableUnknown, no = UHFWritableNo, none = UHFWritableNoBank;
    sim_reset();
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    tag->accepts_same = accepts_same;
    tag->keeps_umi = keeps_umi;
    tag->umi_silent = umi_silent;
    if(umi_silent) sim_set_pc(tag, 0x3400);
    UHFWorker* worker = reading_worker(tag);
    check_writable(worker, yes, yes, yes, yes);
    CHECK(tag->changes);
    tag->lost_write_replies = 3;
    check_writable(worker, yes, yes, yes, yes);
    tag->tid_ignores_writes = true;
    check_writable(worker, yes, no, yes, yes);
    tag->tid_ignores_writes = false;
    tag->tid_locked = true;
    tag->garbled = 30;
    tag->first_write_channel = 10;
    check_writable(worker, yes, no, yes, yes);
    tag->locks = 0x020 | 0x003;
    check_writable(worker, with_pwd, no, no, yes);
    // The password is hidden, and we don't know it. Then there is no telling what it opens.
    tag->locks = 0x280 | 0x020;
    check_writable(worker, unknown, unknown, yes, unknown);
    worker->access_pwd = 0x11223345; // wrong
    check_writable(worker, unknown, unknown, yes, unknown);
    worker->access_pwd = 0x11223344;
    check_writable(worker, with_pwd, no, yes, with_pwd);
    tag->locks = 0x3C0;
    check_writable(worker, yes, no, yes, no);

    // no User memory, and no password that could open anything
    sim.tag_count = 0;
    tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->accepts_same = accepts_same;
    tag->keeps_umi = keeps_umi;
    tag->umi_silent = umi_silent;
    tag->locks = 0x030;
    tag->tid_locked = true;
    check_writable(worker, no, no, none, yes);
    sim_worker_free(worker);
}

static void test_check_writable(void) {
    for(int i = 0; i < 6; i++)
        check_writable_tag(i & 1, i & 2, i & 4);
}

static UHFTag stop_before;
static bool stop_when_changed(UHFWorker* worker) {
    UNUSED(worker);
    return memcmp(&sim.tags[0].tag, &stop_before, sizeof(stop_before));
}

static bool take_away_when_changed(UHFWorker* worker) {
    if(!stop_when_changed(worker)) return false;
    sim.tag_count = 0;
    return true;
}

// Left halfway: the tag still gets its bit back, or the user is told if it is gone
static void test_check_writable_stopped(void) {
    for(int i = 0; i < 3; i++) {
        sim_reset();
        SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, RFU);
        tag->keeps_umi = true;
        if(i == 2) tag->lost_write_replies = 3;
        UHFWorker* worker = reading_worker(tag);
        if(i == 2) tag->garbled = 80;
        stop_before = tag->tag;
        sim_watch = i == 1 ? take_away_when_changed : stop_when_changed;
        CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventAborted);
        sim_watch = NULL;
        CHECK(tag->changes);
        CHECK(worker->not_put_back == (i == 1));
        CHECK(!memcmp(&tag->tag, &stop_before, sizeof(stop_before)) == (i != 1));
        sim_worker_free(worker);
    }
}

static void test_kill_reply_lost(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0102 0304");
    tag->kill_reply_lost = true;
    UHFWorker* worker = writing_worker(EPC_A);
    worker->uhf_tag_wrapper->uhf_tag->tid = tag->tag.tid;
    worker->kill_pwd = 0x01020304;
    CHECK(sim_run(worker, UHFWorkerStateKillTag, 20000) == UHFWorkerEventNoAnswer);
    CHECK(tag->absent && tag->kill_tries == 1);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// Extra functions

static void test_led(void) {
    SimTag* tag = sim_add_tag(EPC_A, "E281 D016 0000", "", "0000 0000 0000 0000 0000");
    tag->max_power = 21;
    UHFWorker* worker = ready_worker();
    UHFTag* current = uhf_tag_alloc();
    *current = tag->tag;
    uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, current);
    sim_run(worker, UHFWorkerStateFlashLed, 5000);
    CHECK(tag->led_reads > 50);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

static void test_temperature(void) {
    char user[5 * 32 + 1] = "BEEF"; // word 0, which must survive
    for(size_t i = 1; i < 32; i++) {
        strcat(user, i == 29 ? " 114C" : i == 30 ? " 4FD4" : i == 31 ? " 165B" : " 0000");
    }
    SimTag* tag = sim_add_tag(EPC_A, "E281 9001 0000", user, "0000 0000 0000 0000");
    tag->sensor_code = 453;
    tag->garbled = 5;
    UHFWorker* worker = ready_worker();
    UHFTag* current = uhf_tag_alloc();
    *current = tag->tag;
    uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, current);
    CHECK(sim_run(worker, UHFWorkerStateReadTemperature, 20000) == UHFWorkerEventSuccess);
    CHECK(worker->temperature == 263); // the example in the maker's application note
    CHECK(tag->tag.user.data[0] == 0xBE && tag->tag.user.data[1] == 0xEF);
    // any other tag has no such sensor, and isn't written to
    sim.tag_count = 0;
    tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    CHECK(sim_run(worker, UHFWorkerStateReadTemperature, 20000) == UHFWorkerEventFail);
    CHECK(tag->writes == 0);
    // nor with another tag around
    sim_add_tag(EPC_C, TID_C, user, RFU);
    CHECK(sim_run(worker, UHFWorkerStateReadTemperature, 20000) == UHFWorkerEventManyTags);
    CHECK(tag->writes == 0 && sim.tags[1].writes == 0);
    check_module_restored(worker, 26);
    sim_worker_free(worker);
}

// Editor

static void test_editor(void) {
    UHFEditor editor;
    UHFTag* tag = &sim_add_tag(EPC_A, TID_A, "", RFU)->tag;
    CHECK(uhf_tag_get_epc_crc(tag) == 0x10A3); // what the real tag reports
    uhf_editor_begin(&editor, tag);
    CHECK(!uhf_editor_get_changes(&editor, tag));
    // turn it into tag C; the PC and CRC follow
    uhf_editor_set_words(&editor, EPCBank, 3);
    CHECK(uhf_editor_load_bytes(&editor, UHFEditEpc) == 6);
    sim_hex(EPC_C, editor.bytes);
    CHECK(uhf_editor_store_bytes(&editor));
    CHECK(editor.tag.epc.pc == 0x1800 && editor.tag.epc.crc == 0xA6AD);
    CHECK(uhf_editor_get_changes(&editor, tag));
    // longer again: what was cut off is back
    uhf_editor_set_words(&editor, EPCBank, 6);
    CHECK(editor.tag.epc.data[11] == 0xE7);
    // no half passwords, in either direction
    const uint8_t rfu_words[][3] = {{0, 1, 2}, {2, 3, 4}, {4, 3, 2}, {2, 1, 0}, {0, 5, 5}};
    for(size_t i = 0; i < COUNT_OF(rfu_words); i++) {
        uhf_editor_set_words(&editor, RFUBank, rfu_words[i][0]);
        uhf_editor_set_words(&editor, RFUBank, rfu_words[i][1]);
        CHECK(uhf_editor_get_words(&editor, RFUBank) == rfu_words[i][2]);
    }
    uhf_editor_set_words(&editor, RFUBank, 2);
    CHECK(uhf_editor_min_words(TIDBank) == 2);
    // no bank gets longer than allowed, and the PC's length follows
    uhf_editor_set_words(&editor, EPCBank, 200);
    CHECK(editor.tag.epc.size == UHF_EPC_MAX_BYTES && editor.tag.epc.pc >> 11 == 31);
    uhf_editor_set_words(&editor, UserBank, 255);
    CHECK(editor.tag.user.size == UHF_BANK_MAX_BYTES);
    uhf_editor_set_words(&editor, EPCBank, 6);
    uhf_editor_load_bytes(&editor, UHFEditPc);
    // a PC stays as it was entered, and the EPC gets the length it stands for
    static const struct {
        uint16_t pc;
        size_t size;
    } pcs[] = {{0x1500, 4}, {0xFFFF, UHF_EPC_MAX_BYTES}, {0x0000, 0}, {0x37FF, 12}};
    for(size_t i = 0; i < COUNT_OF(pcs); i++) {
        editor.bytes[0] = pcs[i].pc >> 8;
        editor.bytes[1] = pcs[i].pc & 0xFF;
        CHECK(uhf_editor_get_pc_words(&editor) == pcs[i].size / 2);
        CHECK(uhf_editor_store_bytes(&editor));
        CHECK(editor.tag.epc.pc == pcs[i].pc && editor.tag.epc.size == pcs[i].size);
    }
    CHECK(editor.tag.epc.data[11] == 0xE7); // nothing got lost on the way
    // or the PC gets the length that the EPC has
    uhf_editor_set_words(&editor, EPCBank, 5);
    editor.bytes[0] = 0x15;
    editor.bytes[1] = 0x00;
    CHECK(uhf_editor_get_fixed_pc(&editor) == 0x2D00);
    uhf_editor_fix_pc(&editor);
    CHECK(uhf_editor_store_bytes(&editor));
    CHECK(editor.tag.epc.pc == 0x2D00 && editor.tag.epc.size == 10);
    uhf_editor_set_words(&editor, EPCBank, 6);
    // an access password needs room in the RFU bank
    CHECK(uhf_editor_load_bytes(&editor, UHFEditAccessPwd) == 4);
    editor.bytes[3] = 9;
    uhf_editor_store_bytes(&editor);
    CHECK(HAS_RFU(&editor.tag, "0000 0000 0000 0009"));
}

static void test_editor_blank(void) {
    UHFTag tag;
    UHFEditor editor;
    memset(&tag, 0xFF, sizeof(tag));
    uhf_editor_make_blank(&tag);
    CHECK(HAS_EPC(&tag, "0000 0000 0000 0000 0000 0000"));
    CHECK(uhf_tag_get_epc_pc(&tag) == 0x3000 && uhf_tag_get_epc_crc(&tag) == 0x0DAD);
    CHECK(!tag.tid.size && !tag.user.size && !tag.rfu.size);
    uhf_editor_begin(&editor, &tag);
    CHECK(!uhf_editor_get_changes(&editor, &tag));
}

// Opening an empty bank gives it a usual length, and leaving without typing takes it back
static void test_editor_empty_bank(void) {
    static const struct {
        UHFEditTarget target;
        uint8_t size;
        uint8_t change;
    } banks[] = {
        {UHFEditTid, 12, WRITE_TID},
        {UHFEditUser, 8, WRITE_USER},
        {UHFEditRfu, 8, WRITE_RFU},
        {UHFEditEpc, 12, WRITE_EPC},
    };
    UHFTag tag = {0};
    for(size_t i = 0; i < COUNT_OF(banks); i++) {
        UHFEditor editor;
        uhf_editor_begin(&editor, &tag);
        uhf_editor_fill_empty(&editor, banks[i].target);
        CHECK(uhf_editor_load_bytes(&editor, banks[i].target) == banks[i].size);
        uhf_editor_undo_fill(&editor);
        CHECK(!uhf_editor_get_changes(&editor, &tag));
        uhf_editor_fill_empty(&editor, banks[i].target);
        uhf_editor_load_bytes(&editor, banks[i].target);
        editor.bytes[0] = 1;
        CHECK(uhf_editor_store_bytes(&editor));
        uhf_editor_undo_fill(&editor);
        CHECK(uhf_editor_get_changes(&editor, &tag) == banks[i].change);
        // it isn't empty any more, so nothing is taken back now
        uhf_editor_fill_empty(&editor, banks[i].target);
        uhf_editor_undo_fill(&editor);
        CHECK(uhf_editor_load_bytes(&editor, banks[i].target) == banks[i].size);
        CHECK(editor.bytes[0] == 1);
    }
}

// Every field on its own: loads, stores, and counts as a change
static void test_editor_fields(void) {
    static const UHFEditTarget targets[] = {
        UHFEditPc,
        UHFEditEpc,
        UHFEditTid,
        UHFEditUser,
        UHFEditRfu,
        UHFEditKillPwd,
        UHFEditAccessPwd};
    const UHFTag* tag = &sim_add_tag(EPC_A, TID_A, "1111 2222", "0000 0001 0000 0002")->tag;
    for(size_t i = 0; i < COUNT_OF(targets); i++) {
        UHFEditor editor;
        uhf_editor_begin(&editor, tag);
        uint8_t size = uhf_editor_load_bytes(&editor, targets[i]);
        CHECK(size > 0);
        CHECK(uhf_editor_store_bytes(&editor) && !uhf_editor_get_changes(&editor, tag));
        editor.bytes[size - 1] ^= 0x55;
        CHECK(uhf_editor_store_bytes(&editor) && uhf_editor_get_changes(&editor, tag));
        uint8_t changed = editor.bytes[size - 1];
        CHECK(uhf_editor_load_bytes(&editor, targets[i]) == size);
        CHECK(editor.bytes[size - 1] == changed);
    }
}

static void test_editor_tid(void) {
    UHFEditor editor;
    uhf_editor_begin(&editor, &sim_add_tag(EPC_A, TID_A, "", RFU)->tag);
    uhf_editor_begin_tid(&editor);
    CHECK(editor.tid.value[UHFTidMdid] == 0x006 && editor.tid.value[UHFTidTmn] == 0x995);
    CHECK(uhf_editor_load_bytes(&editor, UHFEditTidSerial) == 6);
    // looking at it changes nothing, not even one with more than the fields show
    CHECK(uhf_editor_store_bytes(&editor) && !uhf_editor_store_tid(&editor));
    CHECK(HAS_TID(&editor.tag, TID_A));
    uhf_editor_load_bytes(&editor, UHFEditTidSerial);
    editor.bytes[5] = 0xE8;
    CHECK(uhf_editor_store_bytes(&editor) && uhf_editor_store_tid(&editor));
    CHECK(HAS_TID(&editor.tag, "E280 6995 2000 500D 5BE7 F5E8"));
    editor.target = UHFEditTidNumber;
    editor.number_field = UHFTidMdid;
    sim_hex("0200", editor.bytes); // 9 bits at most
    CHECK(!uhf_editor_store_bytes(&editor));
    editor.number_field = UHFTidTmn;
    sim_hex("1000", editor.bytes); // 12 bits at most
    CHECK(!uhf_editor_store_bytes(&editor));
    // without a maker there is no valid TID
    uhf_editor_set_words(&editor, TIDBank, 0);
    uhf_editor_begin_tid(&editor);
    CHECK(!uhf_editor_store_tid(&editor) && !uhf_editor_tid_changed(&editor));
    editor.tid.value[UHFTidTmn] = 1;
    CHECK(!uhf_editor_store_tid(&editor) && uhf_editor_tid_changed(&editor));
}

// GS1 TDS 2.2, chapter 16
static void test_tid_standard(void) {
    UHFTidSpec spec = {0};
    uint8_t tid[UHF_TID_MAX_BYTES];
    spec.value[UHFTidXtid] = 1;
    spec.value[UHFTidSerialSize] = 1;
    spec.value[UHFTidHasCommands] = 1;
    spec.value[UHFTidHasBlocks] = 1;
    spec.value[UHFTidHasUser] = 1;
    spec.value[UHFTidMaxEpc] = 6;
    spec.value[UHFTidWriteSize] = 0xAB;
    spec.value[UHFTidEraseSize] = 0xCD;
    spec.value[UHFTidUserSize] = 0x1234;
    spec.value[UHFTidPermalockSize] = 0x5678;
    // the header 0011110000000000 is the standard's example. What describes a command has
    // to be 0 when the commands say that there is none.
    CHECK(has_bank(
        tid,
        uhf_tid_encode(&spec, tid),
        "E280 0000 3C00 0000 0000 0000 0006 0000 0000 0000 0000 0000 1234"));
    spec.value[UHFTidCmdPermalock] = 1;
    spec.value[UHFTidCmdErase] = 1;
    spec.value[UHFTidCmdWrite] = 1;
    CHECK(has_bank(
        tid,
        uhf_tid_encode(&spec, tid),
        "E280 0000 3C00 0000 0000 0000 1C06 0000 00CD 0000 00AB 5678 1234"));
    // each flag at its own place in the header; 0000110000000000 is in the standard too
    static const struct {
        UHFTidField flag;
        const char* tid;
    } flags[] = {
        {UHFTidHasCommands, "E280 0000 1000 0000"},
        {UHFTidHasBlocks, "E280 0000 0800 0000 0000 0000 0000"},
        {UHFTidHasUser, "E280 0000 0400 0000 0000"},
        {UHFTidHasLock, "E280 0000 0200 0000"},
    };
    for(size_t i = 0; i < COUNT_OF(flags); i++) {
        spec = (UHFTidSpec){0};
        spec.value[UHFTidXtid] = 1;
        spec.value[flags[i].flag] = 1;
        CHECK(has_bank(tid, uhf_tid_encode(&spec, tid), flags[i].tid));
    }
    spec = (UHFTidSpec){0};
    spec.value[UHFTidXtid] = 1;
    spec.value[UHFTidHasLock] = 1;
    spec.value[UHFTidLockEpcPwd] = 1;
    spec.value[UHFTidLockFilePerma] = 1;
    CHECK(has_bank(tid, uhf_tid_encode(&spec, tid), "E280 0000 0200 0021"));

    // anything that can be built comes apart into the same fields
    for(size_t round = 0; round < 20000; round++) {
        UHFTidSpec decoded;
        uint8_t again[UHF_TID_MAX_BYTES];
        for(size_t i = 0; i < UHFTidFieldCount; i++) {
            spec.value[i] = sim_random((uint32_t)uhf_tid_field_max(i) + 1);
        }
        for(size_t i = 0; i < sizeof(spec.serial); i++)
            spec.serial[i] = sim_random(256);
        size_t size = uhf_tid_encode(&spec, tid);
        bool same = size % 2 == 0 && uhf_tid_decode(&decoded, tid, size);
        for(size_t i = 0; i < UHFTidFieldCount; i++) {
            if(uhf_tid_field_present(&spec, i)) same &= spec.value[i] == decoded.value[i];
        }
        same &= uhf_tid_encode(&decoded, again) == size && !memcmp(tid, again, size);
        if(!same) {
            CHECK(!"a TID changed when taken apart");
            break;
        }
        uhf_tid_decode(&decoded, tid, sim_random(size)); // cut off: must not read past it
    }
}

static void test_chips(void) {
    UHFTagChip chip;
    CHECK(uhf_tag_get_chip(&sim_add_tag(EPC_A, TID_A, "", RFU)->tag, &chip));
    CHECK(!strcmp(uhf_tag_chip_short_name(&chip), "UCODE 9"));
    CHECK(!uhf_tag_chip_has_led(&chip) && !uhf_tag_chip_has_temperature(&chip));
    CHECK(uhf_tag_get_chip(&sim_add_tag(EPC_B, "E281 D211", "", "")->tag, &chip));
    CHECK(uhf_tag_chip_has_led(&chip));
    CHECK(!uhf_tag_get_chip(&sim_add_tag(EPC_C, "E280", "", "")->tag, &chip));
}

static void test_stray_errors(void) {
    size_t wrong = 0;
    for(size_t i = 0; i < 200; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        sim_add_tag(EPC_A, TID_A, "1111 2222 3333", "0000 0001 0000 0002");
        sim_add_tag(EPC_C, TID_C, "", RFU);
        sim.strays = 2;
        UHFWorker* worker = ready_worker();
        UHFEpc target = sim.tags[0].tag.epc;
        uhf_worker_set_target(worker, &target, false);
        sim_run(worker, UHFWorkerStateReadSelected, 20000);
        UHFTag* tag = worker->uhf_tag_wrapper->uhf_tag;
        if(!HAS_TID(tag, TID_A) || !HAS_RFU(tag, "0000 0001 0000 0002") || tag->user.size != 6)
            wrong++;
        sim_worker_free(worker);
    }
    CHECK(wrong == 0);
}
static void test_restart(void) {
    UHFWorker* worker = ready_worker();
    worker->settings.read_banks = false;
    SimTag* late = sim_add_tag(EPC_A, TID_A, "", RFU);
    late->arrives_at = furi_get_tick() + 300000;
    sim_run(worker, UHFWorkerStateDetectMultiple, 305000);
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 1);
    sim_worker_free(worker);
}
static void test_weak_target(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = ready_worker();
    worker->settings.read_banks = false;
    sim_run(worker, UHFWorkerStateDetectMultiple, 1000);
    tag->min_power = 99;
    UHFEpc target = tag->tag.epc;
    uhf_worker_set_target(worker, &target, true);
    sim_run(worker, UHFWorkerStateReadSelected, 60000);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 0);
    sim_worker_free(worker);
}
static void test_late_other(void) {
    for(uint32_t at = 50; at <= 200; at += 50) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        UHFWorker* worker = writing_worker(EPC_B);
        sim_add_tag(EPC_C, TID_C, "", RFU)->arrives_at = furi_get_tick() + at;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventManyTags);
        CHECK(tag->writes == 0);
        sim_worker_free(worker);
    }
}
static void test_stray_inventory(void) {
    size_t cut = 0;
    for(size_t i = 0; i < 50; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        for(size_t t = 0; t < 10; t++) {
            char epc[32], tid[64];
            snprintf(epc, sizeof(epc), "E280 1160 6000 0209 0000 %04X", (unsigned)t);
            snprintf(tid, sizeof(tid), "E280 1160 2000 0000 0000 %04X", (unsigned)t);
            sim_add_tag(
                epc, tid, t % 2 ? "1111 2222 3333 4444" : "", t % 2 ? "0000 0001 0000 0002" : RFU);
        }
        sim.strays = 2;
        UHFWorker* worker = ready_worker();
        sim_run(worker, UHFWorkerStateDetectMultiple, 20000);
        cut += uhf_tag_list_get_read_count(worker->tag_list) - list_count_complete(worker);
        sim_worker_free(worker);
    }
    CHECK(cut == 0);
}

static void test_umi(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1111 2222", RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B));
    sim_worker_free(worker);
}

// An answer that comes too late isn't taken for that of the next read
static void test_late_read_reply(void) {
    SimTag* target = sim_add_tag(EPC_A, "E280 1160 6000 0209", "1111 2222 3333 4444", RFU);
    UHFWorker* worker = ready_worker();
    UHFTag* tag = &target->tag;
    M100Module* module = worker->module;
    const uint8_t* data;
    size_t size;
    CHECK(m100_set_select(module, tag) == M100SuccessResponse);
    CHECK(m100_set_query_q(module, M100_QUERY_Q_SELECTED));
    sim.hold_read = true;
    CHECK(m100_read_words(module, tag, TIDBank, 0, 4, &data, &size) == M100EmptyResponse);
    CHECK(m100_read_words(module, tag, UserBank, 0, 4, &data, &size) == M100SuccessResponse);
    CHECK(size == 8 && data[0] == 0x11 && data[7] == 0x44);
    sim_worker_free(worker);
}

// Write EPC_B with this PC. Returns what differs in the one that the tag shows.
static uint16_t pc_difference(uint16_t pc, const char* user, uint16_t* shown) {
    sim.tag_count = 0;
    SimTag* tag = sim_add_tag(EPC_A, TID_A, user, RFU);
    UHFWorker* worker = writing_worker(EPC_B);
    uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, pc);
    m100_disable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(HAS_EPC(&tag->tag, EPC_B));
    uint16_t difference = uhf_worker_get_pc_difference(worker);
    *shown = worker->written_pc;
    CHECK(*shown == tag->tag.epc.pc);
    // writing something else says nothing about the PC
    m100_disable_write_mask(worker->module, WRITE_EPC);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(!uhf_worker_get_pc_difference(worker));
    sim_worker_free(worker);
    return difference;
}

static void test_pc_difference(void) {
    uint16_t shown;
    CHECK(pc_difference(0x3000, "1111 2222", &shown) == UHF_PC_UMI && shown == 0x3400);
    CHECK(pc_difference(0x3400, "", &shown) == UHF_PC_UMI && shown == 0x3000);
    CHECK(pc_difference(0x3000, "", &shown) == 0 && shown == 0x3000);
    CHECK(pc_difference(0x3400, "1111 2222", &shown) == 0 && shown == 0x3400);
}

// Switch the UMI bit of the only tag. Returns what the worker says.
static UHFWorkerEvent switch_pc(UHFWorker* worker, uint16_t umi) {
    worker->wanted_umi = umi;
    UHFWorkerEvent event = sim_run(worker, UHFWorkerStateSwitchPc, 60000);
    check_module_restored(worker, 26);
    CHECK(!worker->not_put_back);
    return event;
}

static UHFWorker* switching_worker(SimTag* tag) {
    UHFWorker* worker = reading_worker(tag);
    worker->written_tid = tag->tag.tid;
    worker->written_epc = tag->tag.epc;
    return worker;
}

static void test_switch_pc(void) {
    static const struct {
        bool keeps_umi, fixed_umi, umi_silent;
        uint16_t umi_word;
        const char *user, *user_on, *user_off; // before, and what it has with the bit on and off
    } cases[] = {
        {true, false, false, 0, "1234 5678", "1234 5678", "1234 5678"},
        {true, false, false, 0, "", "", ""},
        {false, false, false, 0x1F00, "0000 5678", "0100 5678", "0000 5678"},
        {false, false, false, 0x1F00, "E0AA 5678", "E1AA 5678", "E0AA 5678"},
        {false, false, false, 0xFFFF, "0000 5678", "0100 5678", "0000 5678"},
        {false, true, false, 0, "0034 5678", NULL, NULL},
        {false, true, false, 0, "", NULL, NULL},
        {false, false, true, 0x1F00, "0000 5678", "0100 5678", "0000 5678"},
        {false, true, true, 0, "", NULL, NULL},
    };
    for(size_t i = 0; i < 3 * COUNT_OF(cases); i++) {
        sim_reset();
        const size_t c = i / 3;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, cases[c].user, "0102 0304 1122 3344");
        tag->keeps_umi = cases[c].keeps_umi;
        tag->fixed_umi = cases[c].fixed_umi;
        tag->umi_silent = cases[c].umi_silent;
        tag->umi_word = cases[c].umi_word;
        if(i % 3 == 1) {
            tag->garbled = 30;
            tag->lost_write_replies = 3;
            sim.lost = sim.damaged = 5;
        }
        if(i % 3 == 2) tag->locks = 0x022; // the password is there to read
        const UHFTag before = tag->tag;
        UHFWorker* worker = switching_worker(tag);
        if(!cases[c].user_on) {
            CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventFail);
            CHECK(!memcmp(&tag->tag, &before, sizeof(before)));
            sim_worker_free(worker);
            continue;
        }
        CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSuccess);
        CHECK(tag->tag.epc.pc == 0x3400 && HAS_EPC(&tag->tag, EPC_A));
        CHECK(has_bank(tag->tag.user.data, tag->tag.user.size, cases[c].user_on));
        CHECK(worker->written_pc == 0x3400);
        CHECK(
            (worker->old_user_word != worker->new_user_word) ==
            !!strcmp(cases[c].user, cases[c].user_on));
        // once more: there is nothing to do
        const size_t changes = tag->changes;
        CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSamePc);
        CHECK(tag->changes == changes);
        CHECK(switch_pc(worker, 0) == UHFWorkerEventSuccess);
        CHECK(tag->tag.epc.pc == 0x3000 && worker->written_pc == 0x3000);
        CHECK(has_bank(tag->tag.user.data, tag->tag.user.size, cases[c].user_off));
        sim_worker_free(worker);
    }
}

// The list of a multi-read shows the PC that a tag has now
static void test_list_new_pc(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 2000);
    sim_set_pc(tag, 0x3400);
    sim_run(worker, UHFWorkerStateDetectMultiple, 2000);
    UHFTagListEntry entry;
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 1);
    CHECK(uhf_tag_list_get(worker->tag_list, 0, &entry) && entry.epc.pc == 0x3400);
    sim_worker_free(worker);
}

// Turning it off may take the whole word. If something else keeps it on, the word comes back.
static void test_switch_pc_off(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1234 5678", RFU);
    tag->umi_word = 0x1F00;
    sim_set_pc(tag, 0x3400);
    UHFWorker* worker = switching_worker(tag);
    CHECK(switch_pc(worker, 0) == UHFWorkerEventSuccess);
    CHECK(has_bank(tag->tag.user.data, 4, "0034 5678"));
    CHECK(worker->old_user_word == 0x1234 && worker->new_user_word == 0x0034);
    tag->umi_word = 0xFFFF;
    sim_set_pc(tag, 0x3400);
    CHECK(switch_pc(worker, 0) == UHFWorkerEventSuccess);
    CHECK(has_bank(tag->tag.user.data, 4, "0000 5678"));
    set_bank(&tag->tag.user, "1234 5678");
    tag->umi_word = 0;
    tag->fixed_umi = true;
    sim_set_pc(tag, 0x3400);
    CHECK(switch_pc(worker, 0) == UHFWorkerEventFail);
    CHECK(has_bank(tag->tag.user.data, 4, "1234 5678"));
    // locked with a password that we don't know
    set_bank(&tag->tag.rfu, "0102 0304 1122 3344");
    tag->locks = 0x280 | 0x022;
    CHECK(switch_pc(worker, 0) == UHFWorkerEventLocked);
    worker->access_pwd = 0x11223345; // wrong
    CHECK(switch_pc(worker, 0) == UHFWorkerEventLocked);
    CHECK(has_bank(tag->tag.user.data, 4, "1234 5678") && tag->tag.epc.pc == 0x3400);
    sim_worker_free(worker);
}

// The User word comes back when the user leaves in the middle
static void test_switch_pc_stopped(void) {
    for(int i = 0; i < 2; i++) {
        sim_reset();
        SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, RFU);
        tag->fixed_umi = true;
        UHFWorker* worker = switching_worker(tag);
        worker->wanted_umi = UHF_PC_UMI;
        stop_before = tag->tag;
        sim_watch = i ? take_away_when_changed : stop_when_changed;
        CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventAborted);
        sim_watch = NULL;
        CHECK(tag->changes);
        CHECK(worker->not_put_back == (i == 1));
        if(i) CHECK(worker->changed_bank == UserBank && worker->changed_from == 0x0011);
        CHECK(!memcmp(&tag->tag, &stop_before, sizeof(stop_before)) == (i == 0));
        sim_worker_free(worker);
    }
}

static uint32_t stop_at;
static bool stop_later(UHFWorker* worker) {
    if(!stop_when_changed(worker)) return false;
    if(!stop_at) stop_at = furi_get_tick();
    return furi_get_tick() - stop_at >= sim_random(200);
}

// Whenever that is, either all is as it was, or the user is told
static void test_switch_pc_stopped_anytime(void) {
    for(size_t i = 0; i < 200; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "1234 5678", RFU);
        tag->umi_word = 0x1F00;
        tag->keeps_umi = i % 2;
        sim_set_pc(tag, 0x3400);
        UHFWorker* worker = switching_worker(tag);
        stop_before = tag->tag;
        stop_at = 0;
        sim_watch = stop_later;
        sim_run(worker, UHFWorkerStateSwitchPc, 60000);
        sim_watch = NULL;
        const bool as_before = !memcmp(&tag->tag, &stop_before, sizeof(stop_before));
        CHECK(as_before || worker->maybe_switched);
        CHECK(!worker->not_put_back);
        sim_worker_free(worker);
    }
}

// With a very bad signal, the password that opened the bank must also close the matter
static void test_switch_pc_puts_back_locked(void) {
    for(size_t i = 0; i < 100; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "0034 5678", "0102 0304 1122 3344");
        tag->fixed_umi = true;
        tag->locks = 0x022;
        tag->garbled = 80;
        sim.lost = 10;
        const UHFTag before = tag->tag;
        UHFWorker* worker = switching_worker(tag);
        worker->wanted_umi = UHF_PC_UMI;
        UHFWorkerEvent event = sim_run(worker, UHFWorkerStateSwitchPc, 300000);
        CHECK(event != UHFWorkerEventAborted && event != UHFWorkerEventSuccess);
        CHECK(!memcmp(&tag->tag, &before, sizeof(before)));
        sim_worker_free(worker);
    }
}

// Some tags show their new PC only after a while, when the EPC was checked already
static void test_late_pc(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 0000", RFU);
    tag->umi_word = 0xFFFF;
    UHFWorker* worker = writing_worker(EPC_B);
    set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "1234 5678");
    m100_enable_write_mask(worker->module, WRITE_USER);
    tag->late_umi = 2;
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(tag->tag.epc.pc == 0x3400 && worker->written_pc == 0x3400);
    CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
    sim_worker_free(worker);
}

// A Higgs 3 gives no answer to an EPC whose PC has another UMI bit than it shows itself. It still
// takes the EPC, and then that can be told and fixed.
static void test_write_silent_umi(void) {
    for(size_t on = 0; on < 2; on++) {
        for(size_t by_epc = 0; by_epc < 2; by_epc++) {
            sim_reset();
            SimTag* tag = sim_add_tag(
                EPC_A, by_epc ? "E280 1160 6000" : TID_A, on ? "1234 5678" : "0000 5678", RFU);
            tag->umi_word = 0x1F00;
            tag->umi_silent = true;
            const uint16_t shown = on ? 0x3400 : 0x3000;
            sim_set_pc(tag, shown);
            UHFWorker* worker = writing_worker(EPC_B);
            uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, shown ^ UHF_PC_UMI);
            CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
            CHECK(HAS_EPC(&tag->tag, EPC_B) && tag->tag.epc.pc == shown);
            CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
            CHECK(switch_pc(worker, ~shown & UHF_PC_UMI) == UHFWorkerEventSuccess);
            CHECK(tag->tag.epc.pc == (shown ^ UHF_PC_UMI));
            sim_worker_free(worker);
        }
    }
}

// For a Higgs 3 there is no need to find that out by trying
static void test_higgs3_is_known(void) {
    static const char* const higgs3 = "E200 3412 013A F800 0C32 6267";
    for(size_t on = 0; on < 2; on++) {
        sim_start(on);
        SimTag* tag = sim_add_tag(EPC_A, higgs3, on ? "1234 5678" : "0000 5678", RFU);
        tag->umi_word = 0x1F00;
        tag->umi_silent = true;
        const uint16_t shown = on ? 0x3400 : 0x3000;
        sim_set_pc(tag, shown);
        UHFWorker* worker = writing_worker(EPC_B);
        uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, shown ^ UHF_PC_UMI);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && tag->tag.epc.pc == shown);
        CHECK(sim_run_time() < 1500);
        CHECK(switch_pc(worker, ~shown & UHF_PC_UMI) == UHFWorkerEventSuccess);
        CHECK(tag->tag.epc.pc == (shown ^ UHF_PC_UMI));
        CHECK(sim_run_time() < 1600);
        sim_worker_free(worker);
    }
    // another chip with a copy of its TID
    sim_start(0);
    SimTag* tag = sim_add_tag(EPC_A, higgs3, "", RFU);
    tag->keeps_umi = true;
    UHFWorker* worker = switching_worker(tag);
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSuccess && tag->tag.epc.pc == 0x3400);
    sim_worker_free(worker);
}

// A tag that can be read, but never answers a write, doesn't keep the user waiting forever
static void test_write_unheard(void) {
    for(size_t by_epc = 0; by_epc < 2; by_epc++) {
        sim_start(by_epc);
        SimTag* tag = sim_add_tag(EPC_A, by_epc ? "E280 1160 6000" : TID_A, "0000 5678", RFU);
        tag->unheard = 100;
        UHFWorker* worker = writing_worker(EPC_B);
        set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "1234 5678");
        m100_enable_write_mask(worker->module, WRITE_USER);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventFail);
        CHECK(worker->refused == (WRITE_EPC | WRITE_USER) && worker->unheard == worker->refused);
        CHECK(!worker->written && !worker->needs_pwd && !tag->changes);
        CHECK(sim_run_time() < 20000);
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
    // the other banks still get written
    sim_start(0);
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
    tag->locks = 0x003;
    tag->shy = 100;
    UHFWorker* worker = writing_worker(EPC_B);
    set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "1234 5678");
    m100_enable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventFail);
    CHECK(worker->refused == WRITE_USER && worker->unheard == WRITE_USER);
    CHECK(worker->written == WRITE_EPC && HAS_EPC(&tag->tag, EPC_B));
    sim_worker_free(worker);
    // passwords that can't be read either are locked
    sim_start(0);
    tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 1122 3344");
    tag->locks = 0x280;
    tag->shy = 100;
    worker = writing_worker(EPC_A);
    set_bank(&worker->uhf_tag_wrapper->uhf_tag->rfu, "0000 0000 5566 7788");
    m100_disable_write_mask(worker->module, WRITE_EPC);
    m100_enable_write_mask(worker->module, WRITE_RFU);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventLocked);
    CHECK(worker->refused == WRITE_RFU && !worker->unheard);
    sim_worker_free(worker);
}

// Few writes get through, but that isn't never
static void test_write_rarely_heard(void) {
    for(size_t i = 0; i < 60; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
        tag->unheard = 80;
        tag->umi_silent = i % 2;
        tag->umi_word = 0x1F00;
        UHFWorker* worker = writing_worker(EPC_B);
        set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "1234 5678");
        m100_enable_write_mask(worker->module, WRITE_USER);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && has_bank(tag->tag.user.data, 4, "1234 5678"));
        sim_worker_free(worker);
    }
}

// A module that loses its power for a moment forgets which tag was meant. Then no other tag may
// get what was for that one.
static void test_power_dip(void) {
    static const UHFWorkerState states[] = {
        UHFWorkerStateLockTag,
        UHFWorkerStateWriteSingle,
        UHFWorkerStateCheckWritable,
        UHFWorkerStateSwitchPc,
        UHFWorkerStateKillTag,
    };
    for(size_t i = 0; i < 100 * COUNT_OF(states); i++) {
        const UHFWorkerState state = states[i % COUNT_OF(states)];
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", "0102 0304 1122 3344");
        SimTag* other = sim_add_tag(EPC_C, TID_C, "0000 9999", "0102 0304 1122 3344");
        tag->umi_word = other->umi_word = 0x1F00;
        tag->lock_silent = other->lock_silent = i % 2;
        other->rssi = -75;
        const UHFTag other_before = other->tag;
        UHFWorker* worker = switching_worker(tag);
        worker->wanted_umi = UHF_PC_UMI;
        worker->lock_banks = WRITE_EPC | WRITE_USER | WRITE_RFU;
        worker->lock_action = M100LockWithPassword;
        worker->kill_pwd = 0x01020304;
        if(state == UHFWorkerStateWriteSingle) {
            uhf_tag_set_epc(
                worker->uhf_tag_wrapper->uhf_tag, (const uint8_t[]){1, 2, 3, 4, 5, 6}, 6);
            uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, 0x1800);
            set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "0000 1234");
            m100_enable_write_mask(worker->module, WRITE_USER);
        }
        sim.resets_at = furi_get_tick() + 10 + i / COUNT_OF(states) * 17;
        const UHFWorkerEvent event = sim_run(worker, state, 60000);
        // without an answer, the kill may have worked
        CHECK(
            event == UHFWorkerEventSuccess ||
            (state == UHFWorkerStateKillTag && event == UHFWorkerEventNoAnswer && tag->absent));
        CHECK(!memcmp(&other->tag, &other_before, sizeof(other_before)));
        CHECK(!other->locks && !other->lock_tries && !other->writes && !other->kill_tries);
        if(state == UHFWorkerStateLockTag) CHECK(tag->locks == (0x280 | 0x020 | 0x002));
        sim_worker_free(worker);
    }
}

// A bad signal looks like a wrong password now and then. That doesn't make the right one wrong.
static void test_stray_denials(void) {
    for(size_t i = 0; i < 60; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", "0102 0304 1122 3344");
        tag->locks = 0x280 | 0x020 | 0x002;
        tag->unheard = 70;
        tag->stray_denials = 10;
        tag->write_denials = 50;
        UHFWorker* worker = writing_worker(EPC_B);
        worker->access_pwd = 0x11223344;
        set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, "1234 5678");
        m100_enable_write_mask(worker->module, WRITE_USER);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && has_bank(tag->tag.user.data, 4, "1234 5678"));
        uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, uhf_tag_alloc());
        *worker->uhf_tag_wrapper->uhf_tag = tag->tag;
        CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 120000) == UHFWorkerEventSuccess);
        CHECK(worker->writable[0] == UHFWritableWithPassword);
        CHECK(worker->writable[2] == UHFWritableWithPassword);
        sim_worker_free(worker);
    }
}

// The reason why a tag wasn't killed
static void test_kill_fail(void) {
    static const struct {
        const char* rfu;
        uint16_t locks;
        uint8_t unheard;
        UHFKillFail fail;
        bool tries; // whether a kill is sent
    } cases[] = {
        {"0102 0304", 0, 100, UHFKillTooWeak, true},
        {"0102 0305", 0, 0, UHFKillWrongPassword, false},
        {"0000 0000", 0, 0, UHFKillNoPassword, false},
        {"0102 0305 1122 3344", 0x200, 0, UHFKillUnsure, true}, // it can't be read
        {"0000 0000 1122 3344", 0x200, 0, UHFKillRefused, true},
    };
    for(size_t i = 0; i < COUNT_OF(cases); i++) {
        sim_start(0);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", cases[i].rfu);
        tag->locks = cases[i].locks;
        tag->unheard = cases[i].unheard;
        UHFWorker* worker = reading_worker(tag);
        worker->kill_pwd = 0x01020304;
        CHECK(sim_run(worker, UHFWorkerStateKillTag, 60000) == UHFWorkerEventFail);
        CHECK(worker->kill_fail == cases[i].fail);
        CHECK(!tag->absent && !tag->kill_tries == !cases[i].tries);
        CHECK(worker->changes_tag == cases[i].tries);
        sim_worker_free(worker);
    }
    // with the right password it goes on for longer
    for(size_t i = 0; i < 40; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0102 0304");
        tag->unheard = 95;
        UHFWorker* worker = reading_worker(tag);
        worker->kill_pwd = 0x01020304;
        CHECK(sim_run(worker, UHFWorkerStateKillTag, 60000) == UHFWorkerEventSuccess);
        sim_worker_free(worker);
    }
}

// Near the antenna only a few channels can write, and not every time
static void test_temperature_weak(void) {
    char user[5 * 32 + 1] = "BEEF";
    for(size_t i = 1; i < 32; i++) {
        strcat(user, i == 29 ? " 114C" : i == 30 ? " 4FD4" : i == 31 ? " 165B" : " 0000");
    }
    for(size_t i = 0; i < 42; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, "E281 9001 0000", user, "0000 0000 0000 0000");
        tag->sensor_code = 453;
        tag->unheard = 50;
        tag->first_write_channel = 15;
        if(i >= 40) tag->locks = 0x003; // it can't be done without writing
        UHFWorker* worker = reading_worker(tag);
        const UHFWorkerEvent event = sim_run(worker, UHFWorkerStateReadTemperature, 60000);
        CHECK(event == (i < 40 ? UHFWorkerEventSuccess : UHFWorkerEventFail));
        if(i < 40) CHECK(worker->temperature == 263);
        sim_worker_free(worker);
    }
}

// New User data can change the PC of a tag that keeps its EPC, too
static void test_user_changes_pc(void) {
    for(size_t on = 0; on < 2; on++) {
        sim.tag_count = 0;
        const char* const users[] = {"0000 5678", "1234 5678"};
        SimTag* tag = sim_add_tag(EPC_A, TID_A, users[!on], RFU);
        tag->umi_word = 0x1F00;
        const uint16_t before = on ? 0x3000 : 0x3400;
        sim_set_pc(tag, before);
        UHFWorker* worker = writing_worker(EPC_B);
        uhf_tag_set_epc_pc(worker->uhf_tag_wrapper->uhf_tag, 0x3000);
        const UHFEpc source = worker->uhf_tag_wrapper->uhf_tag->epc;
        set_bank(&worker->uhf_tag_wrapper->uhf_tag->user, users[on]);
        m100_disable_write_mask(worker->module, WRITE_EPC);
        m100_enable_write_mask(worker->module, WRITE_USER);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_A) && tag->tag.epc.pc == (before ^ UHF_PC_UMI));
        CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
        CHECK(worker->written_epc.pc == before);
        CHECK(switch_pc(worker, before & UHF_PC_UMI) == UHFWorkerEventSuccess);
        CHECK(tag->tag.epc.pc == before && !uhf_worker_get_pc_difference(worker));
        CHECK(!memcmp(&worker->uhf_tag_wrapper->uhf_tag->epc, &source, sizeof(source)));
        sim_worker_free(worker);
    }
}

// After writing a copy, it is the copy that gets the original's PC
static void test_switch_pc_written(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 0000", RFU);
    tag->umi_word = 0x1F00;
    UHFWorker* worker = writing_worker(EPC_B);
    UHFTag* from = worker->uhf_tag_wrapper->uhf_tag;
    uhf_tag_set_epc_pc(from, 0x3400);
    set_bank(&from->tid, TID_B);
    m100_disable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
    const UHFTag from_before = *from;
    // not the original, nor with that around
    SimTag* original = sim_add_tag(EPC_B, TID_B, "0000 0000", RFU);
    sim_set_pc(original, 0x3400);
    tag->absent = true;
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventWrongTag);
    tag->absent = false;
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSuccess);
    CHECK(tag->tag.epc.pc == 0x3400 && !uhf_worker_get_pc_difference(worker));
    CHECK(!memcmp(from, &from_before, sizeof(from_before)));
    CHECK(!original->changes);
    original->absent = true;

    // a full copy even has its TID, so only the PC tells them apart
    set_bank(&tag->tag.user, "0000 0000");
    sim_set_pc(tag, 0x3000);
    m100_enable_write_mask(worker->module, WRITE_TID);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
    CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
    original->absent = false;
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventManyTags);
    tag->absent = true; // nor is the original the copy with its PC fixed
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSamePc);
    CHECK(uhf_worker_get_pc_difference(worker) == UHF_PC_UMI);
    CHECK(!original->changes);
    tag->absent = false;
    original->absent = true;
    CHECK(switch_pc(worker, UHF_PC_UMI) == UHFWorkerEventSuccess);
    sim_worker_free(worker);
}

static void test_lock_never_taken(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC | WRITE_USER;
    tag->first_write_channel = 60; // never takes the lock
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 3000) == UHFWorkerEventAborted);
    CHECK(!tag->locks && !worker->written);
    sim_worker_free(worker);
}

static void test_switch_pc_shows_late(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
    tag->umi_word = 0x1F00;
    tag->late_umi = 3;
    UHFWorker* worker = switching_worker(tag);
    worker->wanted_umi = UHF_PC_UMI;
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventSuccess);
    sim_worker_free(worker);
}
static bool lost_one;
static bool lose_answer_then_stop(UHFWorker* w) {
    if(!lost_one && sim.tags[0].writes) { // the PC write is through: lose the next answer
        lost_one = true;
        sim.tags[0].lost_write_replies = 1;
    }
    return stop_when_changed(w);
}

static void test_switch_pc_stopped_unheard(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
    tag->umi_word = 0x1F00;
    UHFWorker* worker = switching_worker(tag);
    worker->wanted_umi = UHF_PC_UMI;
    stop_before = tag->tag;
    lost_one = false;
    sim_watch = lose_answer_then_stop;
    sim_run(worker, UHFWorkerStateSwitchPc, 60000);
    sim_watch = NULL;
    CHECK(tag->changes);
    CHECK(worker->not_put_back || has_bank(tag->tag.user.data, 4, "0000 5678"));
    sim_worker_free(worker);
}
static bool gone_after_first_read(UHFWorker* w) {
    UNUSED(w);
    if(sim.tags[0].reads) sim.tags[0].absent = true;
    return false;
}

static void test_lock_tag_gone(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC;
    sim_watch = gone_after_first_read;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 20000) == UHFWorkerEventNoAnswer);
    sim_watch = NULL;
    CHECK(!tag->lock_tries);
    sim_worker_free(worker);
}

static void test_switch_pc_written_unknown(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->keeps_umi = true;
    UHFWorker* worker = switching_worker(tag);
    worker->written_tid.size = 0;
    worker->wanted_umi = UHF_PC_UMI;
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventNoAnswer);
    CHECK(!tag->changes);
    sim_worker_free(worker);
}

static void test_switch_pc_starts_fresh(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
    tag->umi_word = 0x1F00;
    UHFWorker* worker = switching_worker(tag);
    worker->not_put_back = true;
    worker->old_user_word = 1;
    CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 60000) == UHFWorkerEventSuccess);
    CHECK(!worker->not_put_back);
    worker->not_put_back = true;
    worker->wanted_umi = 0; // nothing to do
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventSamePc);
    CHECK(!worker->not_put_back);
    CHECK(worker->old_user_word == worker->new_user_word);
    sim_worker_free(worker);
}

static void test_lock_needs_channel(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, USER, "0102 0304 1122 3344");
    tag->first_write_channel = 17;
    UHFWorker* worker = reading_worker(tag);
    worker->lock_banks = WRITE_EPC;
    CHECK(sim_run(worker, UHFWorkerStateLockTag, 60000) == UHFWorkerEventSuccess);
    CHECK(!worker->refused && tag->lock_tries > 1);
    sim_worker_free(worker);
}

static void test_switch_pc_updates_list(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", RFU);
    tag->umi_word = 0x1F00;
    UHFWorker* worker = switching_worker(tag);
    worker->settings.read_banks = true;
    sim_run(worker, UHFWorkerStateDetectMultiple, 8000);
    UHFTagListEntry entry;
    CHECK(uhf_tag_list_get(worker->tag_list, 0, &entry) && entry.has_tid);
    worker->wanted_umi = UHF_PC_UMI;
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventSuccess);
    CHECK(uhf_tag_list_get(worker->tag_list, 0, &entry) && !entry.has_tid);
    sim_worker_free(worker);
}

static void test_switch_pc_locked(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", "0102 0304 1122 3344");
    tag->fixed_umi = true;
    tag->locks = 0x020; // the PC only
    UHFWorker* worker = switching_worker(tag);
    tag->rfu_unreadable = true;
    worker->wanted_umi = UHF_PC_UMI;
    CHECK(sim_run(worker, UHFWorkerStateSwitchPc, 60000) == UHFWorkerEventLocked);
    sim_worker_free(worker);
}

// Two tags with the same EPC, but another PC, never end up as one with the data of both
static void test_inventory_same_epc(void) {
    for(size_t i = 0; i < 20; i++) {
        sim_reset();
        for(size_t k = 0; k < i; k++)
            sim_random(2);
        sim_add_tag(EPC_A, TID_A, "1111", "1111 1111");
        SimTag* other = sim_add_tag(EPC_A, TID_B, "2222", "2222 2222");
        sim_set_pc(other, 0x3400);
        UHFWorker* worker = ready_worker();
        sim_run(worker, UHFWorkerStateDetectMultiple, 5000);
        UHFTag* tag = uhf_tag_alloc();
        if(uhf_tag_list_find_read_tag(worker->tag_list, &other->tag.epc, tag)) {
            const UHFTag* real = &sim.tags[tag->epc.pc == 0x3400].tag;
            CHECK(!memcmp(&tag->tid, &real->tid, sizeof(real->tid)));
            CHECK(!memcmp(&tag->user, &real->user, sizeof(real->user)));
            CHECK(!memcmp(&tag->rfu, &real->rfu, sizeof(real->rfu)));
        }
        uhf_tag_free(tag);
        sim_worker_free(worker);
    }
}

// With the original around, there is no telling whose PC was read
static void test_pc_of_original(void) {
    sim_add_tag(EPC_A, TID_A, "1111 2222", RFU)->rssi = -40;
    SimTag* original = sim_add_tag(EPC_B, "E280 1160 0000 0002", "", RFU);
    original->rssi = -70;
    UHFWorker* worker = writing_worker(EPC_B);
    m100_disable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
    CHECK(!original->changes && worker->written & WRITE_EPC);
    CHECK(!uhf_worker_get_pc_difference(worker));
    sim_worker_free(worker);
}

static void test_weak_password(void) {
    size_t complete = 0;
    for(size_t i = 0; i < 50; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0001 AAAA BBBB");
        tag->locked = true;
        tag->garbled = 40;
        UHFWorker* worker = ready_worker();
        worker->access_pwd = 0xAAAABBBB;
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 30000) == UHFWorkerEventSuccess);
        if(!worker->tag_locked && worker->uhf_tag_wrapper->uhf_tag->rfu.size == 8) complete++;
        sim_worker_free(worker);
    }
    CHECK(complete >= 48); // of 50
}

static void test_second_part(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->tag.user.size = UHF_BANK_MAX_BYTES;
    tag->user_ends_early = true;
    UHFWorker* worker = writing_worker(EPC_A);
    UHFTag* source = worker->uhf_tag_wrapper->uhf_tag;
    for(size_t i = 0; i < 100; i++)
        source->user.data[i] = i + 1;
    source->user.size = 100;
    m100_enable_write_mask(worker->module, WRITE_USER);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 30000) == UHFWorkerEventFail);
    sim_worker_free(worker);
}
static void test_unanswered_unreadable(void) {
    for(size_t i = 0; i < 50; i++) {
        sim.tag_count = 0;
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", "0000 0000 0000 0000");
        tag->rfu_unreadable = true;
        tag->garbled = 70;
        UHFWorker* worker = writing_worker(EPC_A);
        m100_enable_write_mask(worker->module, WRITE_RFU);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(HAS_RFU(&tag->tag, "0102 0304 0506 0708"));
        sim_worker_free(worker);
    }
}

// Tags that show up but can't be read must not keep the others from being finished
static void test_unreadable_neighbors(void) {
    add_tags(8);
    for(size_t i = 0; i < 6; i++) {
        char epc[32];
        snprintf(epc, sizeof(epc), "DEAD 0000 %04X", (unsigned)i);
        sim_add_tag(epc, TID_B, "", RFU)->min_power = 99;
    }
    UHFWorker* worker = ready_worker();
    sim_run(worker, UHFWorkerStateDetectMultiple, 15000);
    CHECK(uhf_tag_list_get_read_count(worker->tag_list) == 8);
    sim_worker_free(worker);
}

#define TEST(name) {#name, test_##name}

// The module is unplugged in the middle, at a tick picked by lose_module_after

static uint32_t module_gone_at;

static bool unplug_module(UHFWorker* worker) {
    UNUSED(worker);
    if(!sim.missing && furi_get_tick() >= module_gone_at) {
        sim.missing = true;
        sim.polling = false; // it has no power any more
    }
    return false;
}

static UHFWorker* worker_for_unplugging(UHFWorkerState state, size_t seed) {
    sim_reset();
    for(size_t k = 0; k < seed; k++)
        sim_random(2);
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "1234 5678", "0000 0001 0000 0002");
    UHFWorker* worker = sim_worker();
    UHFTag* uhf_tag = uhf_tag_alloc();
    *uhf_tag = tag->tag;
    uhf_tag_wrapper_set_tag(worker->uhf_tag_wrapper, uhf_tag);
    uhf_worker_set_target(worker, &tag->tag.epc, false);
    worker->kill_pwd = 1;
    worker->access_pwd = 2;
    worker->lock_action = M100LockWithPassword;
    worker->lock_banks = WRITE_EPC | WRITE_USER;
    if(state == UHFWorkerStateWriteSingle) {
        // onto a tag with other data
        tag->tag.epc.data[0] ^= 0xFF;
        tag->tag.user.data[0] ^= 0xFF;
        worker->module->write_mask = WRITE_EPC | WRITE_USER;
    }
    if(state == UHFWorkerStateSwitchPc) {
        worker->written_epc = tag->tag.epc;
        worker->written_tid = tag->tag.tid;
        worker->wanted_umi = tag->tag.epc.pc & UHF_PC_UMI ? 0 : UHF_PC_UMI;
    }
    return worker;
}

static const UHFWorkerState states_to_unplug[] = {
    UHFWorkerStateDetectSingle,
    UHFWorkerStateReadSelected,
    UHFWorkerStateDetectMultiple,
    UHFWorkerStateWriteSingle,
    UHFWorkerStateFlashLed,
    UHFWorkerStateReadTemperature,
    UHFWorkerStateKillTag,
    UHFWorkerStateLockTag,
    UHFWorkerStateCheckWritable,
    UHFWorkerStateSwitchPc,
};

static void test_unplugged(void) {
    for(size_t i = 0; i < COUNT_OF(states_to_unplug); i++) {
        const UHFWorkerState state = states_to_unplug[i];
        size_t lost = 0;
        uint32_t longest = 0;
        for(uint32_t after = 0; after < 1500; after += 7) {
            UHFWorker* worker = worker_for_unplugging(state, after);
            module_gone_at = furi_get_tick() + after;
            sim_watch = unplug_module;
            UHFWorkerEvent event = sim_run(worker, state, 60000);
            sim_watch = NULL;
            if(!sim.missing) { // it was done before that
                sim_worker_free(worker);
                continue;
            }
            // Success and refusals are from before. It never blames the tag.
            CHECK(event != UHFWorkerEventAborted && event != UHFWorkerEventNoAnswer);
            if(event == UHFWorkerEventNoModule) {
                lost++;
                CHECK(!worker->ready);
                uint32_t took = sim_run_time() - after;
                if(took > longest) longest = took;
            }
            // starting again looks for it, and says so
            CHECK(sim_run(worker, state, 60000) == UHFWorkerEventNoModule);
            CHECK(sim_run_time() < 5000);
            sim_worker_free(worker);
        }
        CHECK(lost > 0);
        // it also tries for a while to put back what the check has changed
        CHECK(longest < (state == UHFWorkerStateCheckWritable ? 6000 : 4000));
        if(getenv("VERBOSE"))
            printf("  state %d: %zu lost, at most %u ms\n", state, lost, longest);
    }
}

// Back works while the module is gone, too, and before that was noticed
static void test_unplugged_back(void) {
    for(size_t i = 0; i < COUNT_OF(states_to_unplug); i++) {
        for(uint32_t back = 100; back < 2500; back += 100) {
            UHFWorker* worker = worker_for_unplugging(states_to_unplug[i], back);
            module_gone_at = furi_get_tick() + 50;
            sim_watch = unplug_module;
            sim_run(worker, states_to_unplug[i], back);
            sim_watch = NULL;
            CHECK(sim_run_time() < back + 1500);
            if(getenv("VERBOSE") && sim_run_time() > back + 1000)
                printf("  state %d: %u ms\n", states_to_unplug[i], sim_run_time() - back);
            sim_worker_free(worker);
        }
    }
}

// Plugged in again it goes on as before, whether it lost its power or just a wire
static void test_plugged_in_again(void) {
    for(size_t i = 0; i < 300; i++) {
        const bool lost_power = i % 2;
        const bool fast = i % 3 == 0;
        UHFWorker* worker = worker_for_unplugging(UHFWorkerStateDetectSingle, i);
        sim.tags[0].min_power = 15; // so that it tries other levels
        sim.tags[0].max_power = 20;
        sim.tags[0].garbled = 50;
        worker->settings.fast_baud = fast;
        CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
        module_gone_at = furi_get_tick() + 5 * i;
        sim_watch = unplug_module;
        UHFWorkerEvent event = sim_run(worker, UHFWorkerStateDetectSingle, 60000);
        sim_watch = NULL;
        sim.missing = false;
        if(lost_power) {
            sim.baudrate = 115200;
            sim.power = 26;
            sim.query_q = 4;
            sim.hopping = true;
            sim.by_flag = sim.only_flagged = false;
        }
        CHECK(event == UHFWorkerEventNoModule || event == UHFWorkerEventSuccess);
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(worker->ready);
        CHECK(worker->module->uart->baudrate == (fast ? 384000U : 115200U));
        CHECK(HAS_EPC(worker->uhf_tag_wrapper->uhf_tag, EPC_A));
        check_module_restored(worker, 26);
        sim_worker_free(worker);
    }
}

// What a multi-read got can still be looked at
static void test_unplugged_list(void) {
    UHFWorker* worker = worker_for_unplugging(UHFWorkerStateDetectMultiple, 1);
    module_gone_at = furi_get_tick() + 5000;
    sim_watch = unplug_module;
    CHECK(sim_run(worker, UHFWorkerStateDetectMultiple, 60000) == UHFWorkerEventNoModule);
    sim_watch = NULL;
    CHECK(uhf_tag_list_get_count(worker->tag_list) == 1);
    UHFTagListEntry entry;
    CHECK(uhf_tag_list_get(worker->tag_list, 0, &entry));
    uhf_worker_set_target(worker, &entry.epc, true);
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 60000) == UHFWorkerEventSuccess);
    CHECK(sim_run_time() < 100);
    CHECK(HAS_TID(worker->uhf_tag_wrapper->uhf_tag, TID_A));
    // Retry there reads the tag itself, which does take one
    CHECK(sim_run(worker, UHFWorkerStateReadSelected, 60000) == UHFWorkerEventNoModule);
    sim_worker_free(worker);
}

// A module that isn't gone, but slow or on a bad line, isn't given up
static void test_not_unplugged(void) {
    for(size_t i = 0; i < 100; i++) {
        UHFWorker* worker = worker_for_unplugging(UHFWorkerStateDetectSingle, i);
        sim.lost = 50;
        sim.damaged = 20;
        CHECK(sim_run(worker, UHFWorkerStateDetectSingle, 300000) == UHFWorkerEventSuccess);
        sim_worker_free(worker);
    }
}

#define HIGGS3_TID "E200 3412 013A F800 0C32 6267"
#define USER_32                                                                        \
    "0000 1111 2222 3333 4444 5555 6666 7777 8888 9999 AAAA BBBB CCCC DDDD EEEE FFFF " \
    "0001 0203 0405 0607 0809 0A0B 0C0D 0E0F 1011 1213 1415 1617 1819 1A1B 1C1D 1E1F"

static SimTag* add_higgs3(const char* epc) {
    SimTag* tag = sim_add_tag(epc, HIGGS3_TID, USER_32, "0000 0000 0000 0000");
    tag->umi_word = 0x1F00;
    tag->umi_silent = tag->checks_crc = tag->epc_takes_user = true;
    tag->max_write_words = 16;
    sim_set_pc(tag, tag->tag.epc.size / 2 << 11);
    return tag;
}

// The first User word changes the PC and with that the CRC, before the EPC gets written
static void test_write_higgs3(void) {
    for(size_t i = 0; i < 40; i++) {
        sim_start(i);
        SimTag* tag = add_higgs3(EPC_A);
        tag->unheard = i % 2 ? 50 : 0;
        UHFWorker* worker = writing_worker(EPC_B);
        UHFTag* data = worker->uhf_tag_wrapper->uhf_tag;
        set_bank(&data->user, USER_32);
        data->user.data[0] = 0x5A;
        m100_enable_write_mask(worker->module, WRITE_USER);
        const uint32_t start = furi_get_tick();
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        if(!tag->unheard) CHECK(furi_get_tick() - start < 4000);
        CHECK(HAS_EPC(&tag->tag, EPC_B) && !worker->user_cut);
        CHECK(!memcmp(tag->tag.user.data, data->user.data, 64));
        CHECK(worker->written == (WRITE_EPC | WRITE_USER) && !worker->refused);
        sim_worker_free(worker);
    }
}

// An EPC of more than 96 bits overwrites the end of its User bank
static void test_write_long_epc(void) {
    static const char* const epc = EPC_B " 0102 0304 0506";
    for(size_t i = 0; i < 20; i++) {
        sim_start(i);
        SimTag* tag = add_higgs3(EPC_A);
        UHFWorker* worker = writing_worker(epc);
        UHFTag* data = worker->uhf_tag_wrapper->uhf_tag;
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, epc) && worker->user_cut && !worker->refused);
        // the same with User data: there is no room for all of that
        uhf_tag_set_epc_id(&tag->tag, &(UHFEpc){.size = 12, .data = {0x77}});
        sim_set_pc(tag, 0x3000);
        set_bank(&data->user, USER_32);
        m100_enable_write_mask(worker->module, WRITE_USER);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventFail);
        CHECK(HAS_EPC(&tag->tag, epc) && worker->user_cut);
        CHECK(worker->refused == WRITE_USER && worker->too_big == WRITE_USER);
        // but for a few words there is, whatever is behind them
        uhf_tag_set_epc_id(&tag->tag, &(UHFEpc){.size = 12, .data = {0x78}});
        sim_set_pc(tag, 0x3000);
        set_bank(&data->user, "0000 1234");
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(worker->user_cut);
        // a short EPC makes room again
        uhf_tag_set_epc_id(data, &(UHFEpc){.pc = 0x1000, .size = 4, .data = {1, 2, 3, 4}});
        set_bank(&data->user, USER_32);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 60000) == UHFWorkerEventSuccess);
        CHECK(tag->tag.epc.size == 4 && !memcmp(tag->tag.user.data, data->user.data, 64));
        CHECK(!worker->user_cut && !worker->refused);
        sim_worker_free(worker);
    }
}

// The tag loses power in the middle of the EPC, and then takes nothing more
static void test_write_epc_part(void) {
    SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->dies_after = 2;
    tag->dies_always = true;
    UHFWorker* worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventFail);
    CHECK(worker->written == WRITE_EPC && worker->refused == WRITE_EPC);
    CHECK(worker->unheard == WRITE_EPC && !worker->written_pc);
    sim_worker_free(worker);
    // one that took nothing
    sim_reset();
    tag = sim_add_tag(EPC_A, TID_A, "", RFU);
    tag->deaf = true;
    worker = writing_worker(EPC_B);
    CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 120000) == UHFWorkerEventFail);
    CHECK(!worker->written && worker->unheard == WRITE_EPC);
    sim_worker_free(worker);
}

// The module comes back at the default baud rate, between two runs or in the middle of one
static void test_power_dip_fast(void) {
    for(size_t i = 0; i < 60; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "", RFU);
        UHFWorker* worker = writing_worker(EPC_B);
        worker->settings = (UHFSettings){.fast_baud = true, .region = WR_US, .power = 20};
        CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
        CHECK(sim.baudrate == 384000 && sim.region == WR_US);
        sim.resets_at = furi_get_tick() + (i % 2 ? i * 15 : 0);
        CHECK(sim_run(worker, UHFWorkerStateWriteSingle, 20000) == UHFWorkerEventSuccess);
        CHECK(HAS_EPC(&tag->tag, EPC_B));
        if(sim.was_reset) CHECK(sim.baudrate == 384000 && sim.region == WR_US);
        sim_worker_free(worker);
    }
}

// Nobody asks the module anything while it polls
static void test_power_dip_list(void) {
    for(size_t i = 0; i < 20; i++) {
        sim_start(i);
        sim_add_tag(EPC_A, TID_A, "", RFU);
        UHFWorker* worker = writing_worker(EPC_B);
        worker->settings.region = WR_US;
        CHECK(sim_run(worker, UHFWorkerStateVerify, 10000) == UHFWorkerEventSuccess);
        sim.resets_at = furi_get_tick() + 200 + i * 37;
        sim_run(worker, UHFWorkerStateDetectMultiple, 4000);
        CHECK(sim.was_reset);
        sim_run(worker, UHFWorkerStateDetectSingle, 10000);
        CHECK(sim.region == WR_US);
        sim_worker_free(worker);
    }
}

// A tag that hears one write in 25 can be written
static void test_check_writable_weak(void) {
    size_t unheard = 0;
    for(size_t i = 0; i < 40; i++) {
        sim_start(i);
        SimTag* tag = sim_add_tag(EPC_A, TID_A, "0000 5678", "0102 0304 1122 3344");
        tag->unheard = 96;
        UHFWorker* worker = reading_worker(tag);
        CHECK(sim_run(worker, UHFWorkerStateCheckWritable, 200000) == UHFWorkerEventSuccess);
        unheard += worker->writable[0] == UHFWritableUnheard;
        sim_worker_free(worker);
    }
    CHECK(unheard <= 4); // 11 with two checks
}

int main(void) {
    const struct {
        const char* name;
        void (*run)(void);
    } tests[] = {
        TEST(detect),
        TEST(detect_slow_boot),
        TEST(detect_missing),
        TEST(detect_other_baudrate),
        TEST(fast_baudrate),
        TEST(fast_baudrate_refused),
        TEST(late_read_reply),
        TEST(detect_can_be_left),
        TEST(settings_restored),
        TEST(read_tag),
        TEST(read_garbled),
        TEST(read_needs_other_power),
        TEST(read_right_tag),
        TEST(read_closest),
        TEST(read_stray_answers),
        TEST(read_tag_removed),
        TEST(read_short_reply),
        TEST(read_noisy_line),
        TEST(inventory),
        TEST(inventory_epc_only),
        TEST(inventory_new_tags_first),
        TEST(inventory_difficult_tags),
        TEST(inventory_comes_closer),
        TEST(few_channels),
        TEST(hopping_off),
        TEST(region_unknown),
        TEST(inventory_passing_by),
        TEST(inventory_slots),
        TEST(inventory_moving_tags),
        TEST(inventory_full_list),
        TEST(write_epc),
        TEST(write_lost_reply),
        TEST(write_all_banks),
        TEST(write_refused),
        TEST(write_replaces_all),
        TEST(write_unread_user),
        TEST(write_keeps_calibration),
        TEST(write_tells_refused),
        TEST(write_unreadable_passwords),
        TEST(write_many_tags),
        TEST(write_closest),
        TEST(write_not_the_closest),
        TEST(write_ignored_near_original),
        TEST(write_epc_last),
        TEST(write_ignored),
        TEST(write_only_what_is_known),
        TEST(write_short_rfu),
        TEST(write_edited),
        TEST(write_updates_list),
        TEST(write_look_again),
        TEST(write_long_user_bank),
        TEST(write_needs_other_power),
        TEST(write_weak_tag),
        TEST(write_half_epc),
        TEST(access_password),
        TEST(wrong_password),
        TEST(not_locked),
        TEST(unlock),
        TEST(locked_and_weak),
        TEST(password_changed_before),
        TEST(write_not_the_next_tag),
        TEST(write_mix_calls_another),
        TEST(write_can_be_left),
        TEST(write_again_beside_original),
        TEST(half_password),
        TEST(password_too_long),
        TEST(first_password_closes_epc),
        TEST(first_part_written),
        TEST(weak_sensor),
        TEST(lock_unknown_tid),
        TEST(kill),
        TEST(kill_not_a_copy),
        TEST(kill_reply_lost),
        TEST(lock_commands),
        TEST(lock_weak_signal),
        TEST(lock_needs_password),
        TEST(lock_unheard),
        TEST(lock_like_higgs3),
        TEST(lock_refused),
        TEST(late_lock_reply),
        TEST(lock_stopped),
        TEST(lock_only_the_right_tag),
        TEST(write_near_alike),
        TEST(changing_tid),
        TEST(write_edited_several),
        TEST(check_writable_next_tid),
        TEST(write_near_alike_no_serial),
        TEST(check_writable),
        TEST(check_writable_stopped),
        TEST(led),
        TEST(temperature),
        TEST(editor),
        TEST(editor_fields),
        TEST(editor_empty_bank),
        TEST(editor_blank),
        TEST(editor_tid),
        TEST(tid_standard),
        TEST(chips),
        TEST(restart),
        TEST(umi),
        TEST(pc_difference),
        TEST(switch_pc),
        TEST(list_new_pc),
        TEST(switch_pc_off),
        TEST(switch_pc_stopped),
        TEST(switch_pc_stopped_anytime),
        TEST(switch_pc_puts_back_locked),
        TEST(late_pc),
        TEST(write_silent_umi),
        TEST(user_changes_pc),
        TEST(switch_pc_written),
        TEST(lock_never_taken),
        TEST(switch_pc_stopped_unheard),
        TEST(lock_tag_gone),
        TEST(switch_pc_written_unknown),
        TEST(switch_pc_starts_fresh),
        TEST(lock_needs_channel),
        TEST(switch_pc_updates_list),
        TEST(switch_pc_shows_late),
        TEST(switch_pc_locked),
        TEST(inventory_same_epc),
        TEST(pc_of_original),
        TEST(second_part),
        TEST(unanswered_unreadable),
        TEST(weak_password),
        TEST(weak_target),
        TEST(late_other),
        TEST(stray_errors),
        TEST(stray_inventory),
        TEST(unreadable_neighbors),
        TEST(higgs3_is_known),
        TEST(write_unheard),
        TEST(write_rarely_heard),
        TEST(power_dip),
        TEST(stray_denials),
        TEST(kill_fail),
        TEST(temperature_weak),
        TEST(unplugged),
        TEST(unplugged_back),
        TEST(plugged_in_again),
        TEST(unplugged_list),
        TEST(not_unplugged),
        TEST(file_save_and_load),
        TEST(file_update),
        TEST(file_save_list),
        TEST(file_unread_user),
        TEST(file_save_again),
        TEST(file_save_one_then_all),
        TEST(file_many_saves),
        TEST(file_settings),
        TEST(file_wrong),
        TEST(write_higgs3),
        TEST(write_long_epc),
        TEST(write_epc_part),
        TEST(power_dip_fast),
        TEST(power_dip_list),
        TEST(check_writable_weak),
    };
    for(size_t i = 0; i < COUNT_OF(tests); i++) {
        test_name = tests[i].name;
        sim_reset();
        int before = failures;
        tests[i].run();
        printf("%-28s %s\n", test_name, failures == before ? "ok" : "FAILED");
    }
    printf("%d tests, %d checks, %d failed\n", (int)COUNT_OF(tests), checks, failures);
    return failures != 0;
}
