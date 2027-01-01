#include "sim.h"

#define INVENTORY_REPLY_MS   23 // with a tag or two; 6 of them answered every 10 ms
#define INVENTORY_REPLIES_MS 10
#define ANSWER_MS            28
// How long the module looks for a tag that doesn't answer
#define NO_ANSWER_MS(q)      ((q) >= 4 ? 90 : 25 + 8 * (q))

#define NEVER 0xFFFFFFFFU

Sim sim;
bool (*sim_watch)(UHFWorker* worker);
static uint32_t now;
static uint32_t stop_at = NEVER;
static uint32_t run_time;
static uint32_t random_state;
static UHFWorker* running;
static UHFWorkerEvent last_event;

struct FuriStreamBuffer {
    uint8_t data[1024];
    size_t head, tail;
    uint32_t ready_at;
};
static FuriStreamBuffer stream;

uint32_t sim_random(uint32_t below) {
    random_state = random_state * 1664525u + 1013904223u;
    return (random_state >> 8) % below;
}

// Time and threads

// The module loses its power for a moment, and with that all that it was told
static void reset_module(void) {
    sim.resets_at = 0;
    sim.was_reset = true;
    sim.boots_at = now + 100;
    sim.baudrate = 115200;
    sim.region = WR_CHINA_900;
    sim.power = 26;
    sim.query_q = 4;
    sim.hopping = true;
    sim.mask_bits = 0;
    sim.mask_tid = sim.by_flag = sim.only_flagged = sim.polling = false;
    furi_stream_buffer_reset(&stream);
}

static void pass_time(uint32_t ms) {
    now += ms;
    if(sim.resets_at && now >= sim.resets_at) reset_module();
    if(running && (now >= stop_at || (sim_watch && sim_watch(running)))) {
        uhf_worker_change_state(running, UHFWorkerStateStop);
    }
}

uint32_t furi_get_tick(void) {
    return now;
}

FuriMutex* furi_mutex_alloc(FuriMutexType type) {
    UNUSED(type);
    return calloc(1, sizeof(FuriMutex));
}
void furi_mutex_free(FuriMutex* mutex) {
    assert(!mutex->locked);
    free(mutex);
}
FuriStatus furi_mutex_acquire(FuriMutex* mutex, uint32_t timeout) {
    UNUSED(timeout);
    assert(!mutex->locked);
    mutex->locked = true;
    return FuriStatusOk;
}
FuriStatus furi_mutex_release(FuriMutex* mutex) {
    assert(mutex->locked);
    mutex->locked = false;
    return FuriStatusOk;
}

FuriThread*
    furi_thread_alloc_ex(const char* name, uint32_t stack, FuriThreadCallback cb, void* ctx) {
    UNUSED(name);
    UNUSED(stack);
    FuriThread* thread = malloc(sizeof(FuriThread));
    *thread = (FuriThread){cb, ctx};
    return thread;
}
void furi_thread_free(FuriThread* thread) {
    free(thread);
}
void furi_thread_start(FuriThread* thread) {
    thread->callback(thread->ctx);
}
void furi_thread_join(FuriThread* thread) {
    UNUSED(thread);
}
FuriThreadState furi_thread_get_state(FuriThread* thread) {
    UNUSED(thread);
    return FuriThreadStateStopped;
}

// Replies

static uint8_t held[256];
static size_t held_size;

static void
    reply(uint8_t type, uint8_t command, const uint8_t* payload, size_t size, uint32_t ms) {
    if(sim_random(100) < sim.lost) return;
    if(stream.head == stream.tail) {
        stream.head = stream.tail = 0;
        stream.ready_at = now + ms;
    }
    uint8_t frame[256] = {0xBB, type, command, size >> 8, size & 0xFF};
    memcpy(frame + 5, payload, size);
    frame[5 + size] = checksum(frame + 1, 4 + size);
    frame[6 + size] = 0x7E;
    if(sim_random(100) < sim.damaged) frame[sim_random(size + 7)] ^= 1 << sim_random(8);
    if(sim.hold_read && (command == 0x39 || command == 0x82)) {
        sim.hold_read = false;
        memcpy(held, frame, held_size = size + 7);
        return;
    }
    assert(stream.tail + size + 7 <= sizeof(stream.data));
    memcpy(stream.data + stream.tail, frame, size + 7);
    stream.tail += size + 7;
}

static void reply_ok(uint8_t command) {
    uint8_t status = 0;
    reply(1, command, &status, 1, 4);
}

// Errors come with the tag's PC and EPC if one was involved
static void reply_error(uint8_t code, const SimTag* tag, uint32_t ms) {
    uint8_t payload[4 + UHF_EPC_MAX_BYTES] = {code};
    size_t size = 1;
    if(tag) {
        const UHFEpc* epc = &tag->tag.epc;
        payload[1] = 2 + epc->size;
        payload[2] = epc->pc >> 8;
        payload[3] = epc->pc & 0xFF;
        memcpy(payload + 4, epc->data, epc->size);
        size = 4 + epc->size;
    }
    reply(1, 0xFF, payload, size, ms);
}

void furi_stream_buffer_reset(FuriStreamBuffer* s) {
    s->head = s->tail = 0;
}

// Where a moving tag is on its way past the antenna, from 0 to 99
static uint32_t position(const SimTag* tag) {
    return (now + (tag - sim.tags) * 377) % tag->moving * 100 / tag->moving;
}

static bool in_range(const SimTag* tag) {
    if(tag->absent || now < tag->arrives_at) return false;
    return !tag->moving || position(tag) < 70;
}

// Whether the module is on a channel that the tag answers on
static bool tuned(const SimTag* tag) {
    static const uint8_t channels[] = {0, 20, 50, 15, 20, 0, 32};
    uint8_t channel = sim.hopping ? sim_random(channels[sim.region]) : sim.channel;
    assert(channel < channels[sim.region]);
    return !tag->last_channel || (channel >= tag->first_channel && channel <= tag->last_channel);
}

// Whether a command gets through at the current power. For a moving tag the window of
// 5 dB slides from 26 dBm down to 14 and back up while it passes.
static bool powered(const SimTag* tag) {
    if(!tuned(tag)) return false;
    if(!tag->moving) return sim.power >= tag->min_power && sim.power <= tag->max_power;
    int offset = (int)position(tag) - 35;
    int middle = 14 + (offset < 0 ? -offset : offset) * 12 / 35;
    return sim.power + 2 >= middle && sim.power <= middle + 2;
}

static bool is_flagged(const SimTag* tag) {
    const uint8_t* data = sim.mask_tid ? tag->tag.tid.data : tag->tag.epc.data;
    const size_t size = sim.mask_tid ? tag->tag.tid.size : tag->tag.epc.size;
    if(size * 8 < sim.mask_bits || memcmp(data, sim.mask, sim.mask_bits / 8)) return false;
    const size_t rest = sim.mask_bits % 8;
    return !rest || !((data[sim.mask_bits / 8] ^ sim.mask[sim.mask_bits / 8]) >> (8 - rest));
}

static bool answers_poll(const SimTag* tag) {
    return in_range(tag) && (!sim.only_flagged || is_flagged(tag));
}

// Tags answer in turn, which is about what the slots of an inventory round come down to
static uint32_t rounds_left;
static size_t turn;
static void poll_once(uint8_t type) {
    size_t present = 0;
    for(size_t i = 0; i < sim.tag_count; i++) {
        if(answers_poll(&sim.tags[i])) present++;
    }
    if(!present) {
        reply_error(0x15, NULL, INVENTORY_REPLY_MS);
        return;
    }
    size_t pick = turn++ % present;
    for(size_t i = 0; i < sim.tag_count; i++) {
        if(!answers_poll(&sim.tags[i]) || pick--) continue;
        if(sim_random(100) < sim.tags[i].quiet || !tuned(&sim.tags[i])) break;
        const UHFEpc* epc = &sim.tags[i].tag.epc;
        uint8_t payload[5 + UHF_EPC_MAX_BYTES] = {0, epc->pc >> 8, epc->pc & 0xFF};
        // it varies from one answer to the next
        payload[0] = (sim.tags[i].rssi ? sim.tags[i].rssi : -55) + (int)sim_random(7) - 3;
        memcpy(payload + 3, epc->data, epc->size);
        payload[3 + epc->size] = epc->crc >> 8;
        payload[4 + epc->size] = epc->crc & 0xFF;
        reply(
            type,
            0x22,
            payload,
            5 + epc->size,
            present < 5 ? INVENTORY_REPLY_MS : INVENTORY_REPLIES_MS);
        return;
    }
    reply_error(0x15, NULL, INVENTORY_REPLY_MS);
}

size_t furi_stream_buffer_receive(FuriStreamBuffer* s, void* data, size_t size, uint32_t timeout) {
    if(s->head == s->tail && sim.polling) {
        poll_once(2);
        if(!--rounds_left) sim.polling = false;
    }
    if(s->head == s->tail || s->ready_at > now + timeout) {
        pass_time(timeout);
        return 0;
    }
    if(s->ready_at > now) pass_time(s->ready_at - now);
    size = MIN(size, s->tail - s->head);
    memcpy(data, s->data + s->head, size);
    s->head += size;
    return size;
}

// The module

static SimTag* selected_tag(void) {
    size_t skip = sim.tag_count > 1 ? sim_random(sim.tag_count) : 0; // any of those that match
    SimTag* last = NULL;
    for(size_t i = 0; i < sim.tag_count; i++) {
        SimTag* tag = &sim.tags[i];
        if(answers_poll(tag)) {
            last = tag;
            if(!skip--) break;
        }
    }
    return last;
}

// The tag that a command gets through to, or NULL after replying with an error
static SimTag* reach_tag(uint8_t error) {
    assert((sim.by_flag && sim.only_flagged) || sim.was_reset); // any tag could answer otherwise
    SimTag* tag = selected_tag();
    if(!tag || !powered(tag)) {
        reply_error(error, NULL, NO_ANSWER_MS(sim.query_q));
        return NULL;
    }
    if(sim_random(100) < tag->garbled) {
        if(!sim_random(3))
            reply_error(error == 0x09 ? 0xAB : 0xBB, tag, ANSWER_MS); // low power
        else
            reply_error(error, sim_random(2) ? tag : NULL, NO_ANSWER_MS(sim.query_q));
        return NULL;
    }
    return tag;
}

// The lock bits of the part of the memory that an address is in: 2 for with password only,
// 1 for never changing again
static uint8_t get_lock(const SimTag* tag, uint8_t bank, size_t address) {
    uint8_t shift = bank == RFUBank ? (address < 4 ? 8 : 6) :
                    bank == EPCBank ? 4 :
                    bank == TIDBank ? 2 :
                                      0;
    return tag->locks >> shift & 3;
}

// Whether the password in the command opens the tag. Replies with an error if it is wrong.
static bool check_password(SimTag* tag, const uint8_t* cmd, bool* open) {
    static const uint8_t none[4];
    const uint8_t* pwd = uhf_tag_get_access_pwd(&tag->tag);
    if(!pwd) pwd = none;
    // without a password, a tag is open to everyone
    *open = !memcmp(cmd + 5, pwd, 4);
    if(!memcmp(cmd + 5, none, 4)) return true;
    const uint8_t denials =
        tag->garbled / 4 + tag->stray_denials + (cmd[2] == 0x49 ? tag->write_denials : 0);
    if(!memcmp(cmd + 5, pwd, 4) && (!denials || sim_random(100) >= denials)) return true;
    reply_error(0x16, tag, ANSWER_MS);
    return false;
}

static size_t get_bank(SimTag* tag, uint8_t bank, uint8_t* out) {
    const UHFEpc* epc = &tag->tag.epc;
    const UHFBank* data = bank == TIDBank  ? &tag->tag.tid :
                          bank == UserBank ? &tag->tag.user :
                                             &tag->tag.rfu;
    memset(out, 0, 4 + UHF_BANK_MAX_BYTES);
    if(bank != EPCBank) {
        memcpy(out, data->data, data->size);
        if(bank == UserBank && tag->epc_takes_user && epc->size > 12) {
            return 64 - (epc->size - 12 + 7) / 8 * 8;
        }
        return data->size;
    }
    out[0] = epc->crc >> 8;
    out[1] = epc->crc & 0xFF;
    out[2] = epc->pc >> 8;
    out[3] = epc->pc & 0xFF;
    memcpy(out + 4, epc->data, epc->size);
    return 4 + epc->size;
}

static void read_memory(const uint8_t* cmd) {
    uint8_t bank = cmd[9];
    size_t address = (cmd[10] << 8 | cmd[11]) * 2, size = (cmd[12] << 8 | cmd[13]) * 2;
    SimTag* tag = reach_tag(0x09);
    if(tag && sim_random(100) < sim.strays) tag = &sim.tags[sim_random(sim.tag_count)];
    if(!tag) return;
    if(!tag->reads++) tag->first_read_at = now;
    if(bank == EPCBank && tag->pending && !--tag->pending) sim_set_pc(tag, tag->pending_pc);
    bool open;
    if(!check_password(tag, cmd, &open)) return;
    uint8_t memory[4 + UHF_BANK_MAX_BYTES];
    size_t memory_size = get_bank(tag, bank, memory);
    if(bank == TIDBank && tag->tid_changes)
        memory[14] = sim_random(256), memory[15] = sim_random(256);
    if(bank == RFUBank && address == 8) tag->led_reads++;
    if(bank == RFUBank && address == 16 && size == 2 && tag->sensor_code) {
        memory[16] = 0x30 | tag->sensor_code >> 8; // the top 4 bits aren't part of it
        memory[17] = tag->sensor_code & 0xFF;
        memory_size = 18;
    }
    uint8_t lock = get_lock(tag, bank, address);
    if(bank == RFUBank && size > 4 && address < 4) lock |= get_lock(tag, bank, 4);
    if(bank == RFUBank &&
       (tag->rfu_unreadable || lock == 3 || ((tag->locked || lock & 2) && !open))) {
        reply_error(0xA4, tag, ANSWER_MS);
        return;
    }
    if(!size || address + size > memory_size) {
        reply_error(bank == RFUBank && tag->rfu_end_locked ? 0xA4 : 0xA3, tag, ANSWER_MS);
        return;
    }
    if(tag->short_reads && size > 4) size = 4;
    const UHFEpc* epc = &tag->tag.epc;
    uint8_t payload[3 + UHF_EPC_MAX_BYTES + UHF_BANK_MAX_BYTES] = {
        2 + epc->size, epc->pc >> 8, epc->pc & 0xFF};
    memcpy(payload + 3, epc->data, epc->size);
    memcpy(payload + 3 + epc->size, memory + address, size);
    reply(1, 0x39, payload, 3 + epc->size + size, ANSWER_MS);
}

static void reply_write(const SimTag* tag) {
    const UHFEpc* epc = &tag->tag.epc;
    uint8_t payload[4 + UHF_EPC_MAX_BYTES] = {2 + epc->size, epc->pc >> 8, epc->pc & 0xFF};
    memcpy(payload + 3, epc->data, epc->size);
    reply(1, 0x49, payload, 4 + epc->size, ANSWER_MS);
}

// The UMI bit that a tag shows when this PC is written
static uint16_t get_umi(const SimTag* tag, uint16_t pc) {
    const UHFBank* user = &tag->tag.user;
    if(tag->keeps_umi) return pc & UHF_PC_UMI;
    if(tag->fixed_umi) return tag->tag.epc.pc & UHF_PC_UMI;
    if(!tag->umi_word) return user->size ? UHF_PC_UMI : 0;
    const uint16_t word = user->data[0] << 8 | user->data[1];
    return user->size && word & tag->umi_word ? UHF_PC_UMI : 0;
}

void sim_set_pc(SimTag* tag, uint16_t pc) {
    UHFEpc* epc = &tag->tag.epc;
    epc->pc = pc;
    uint8_t data[2 + UHF_EPC_MAX_BYTES] = {epc->pc >> 8, epc->pc & 0xFF};
    memcpy(data + 2, epc->data, epc->size);
    epc->crc = crc16_genibus(data, 2 + epc->size);
}

static void write_pc(SimTag* tag, uint16_t pc) {
    const uint16_t shown = (pc & ~UHF_PC_UMI) | get_umi(tag, pc);
    if(tag->late_umi && shown != tag->tag.epc.pc) {
        tag->pending = tag->late_umi;
        tag->pending_pc = shown;
    } else {
        sim_set_pc(tag, shown);
    }
}

static void write_memory(const uint8_t* cmd) {
    uint8_t bank = cmd[9];
    size_t address = (cmd[10] << 8 | cmd[11]) * 2, size = (cmd[12] << 8 | cmd[13]) * 2;
    assert(size <= 64 + (bank == EPCBank ? 4 : 0)); // 32 words, as the manual says
    SimTag* tag = reach_tag(0x10);
    if(!tag) return;
    if(tag->deaf || (tag->unheard && sim_random(100) < tag->unheard)) {
        reply_error(0x10, NULL, ANSWER_MS);
        return;
    }
    uint8_t memory[4 + UHF_BANK_MAX_BYTES];
    size_t memory_size = get_bank(tag, bank, memory);
    // these tags have room for 96 bits
    if(bank == EPCBank) memory_size = 4 + (tag->epc_takes_user ? 60 : 12);
    if(tag->max_write_words && size > tag->max_write_words * 2u) {
        reply_error(0x10, NULL, ANSWER_MS); // not enough power for that long
        return;
    }
    if(bank == EPCBank && !address && tag->checks_crc && memcmp(memory, cmd + 14, 2)) {
        reply_error(sim_random(3) ? 0x10 : 0xB3, tag, ANSWER_MS);
        return;
    }
    bool open;
    if(!check_password(tag, cmd, &open)) return;
    if(sim.power < tag->weak_below || sim.channel < tag->first_write_channel) {
        reply_error(0xBB, tag, ANSWER_MS);
        return;
    }
    if(sim.power < tag->min_write_power) {
        reply_error(0xB3, tag, ANSWER_MS);
        return;
    }
    const bool same = address + size <= memory_size && !memcmp(memory + address, cmd + 14, size);
    if(tag->accepts_same && same) {
        reply_write(tag);
        return;
    }
    uint8_t lock = get_lock(tag, bank, address);
    if(bank == RFUBank && size > 4 && address < 4) lock |= get_lock(tag, bank, 4);
    if((bank == TIDBank && tag->tid_locked) || lock == 3 || ((tag->locked || lock & 2) && !open)) {
        const bool heard = !tag->shy || sim_random(100) >= tag->shy;
        reply_error(heard ? 0xB4 : 0x10, tag, ANSWER_MS);
        return;
    }
    if(!size || address + size > memory_size) {
        reply_error(bank == RFUBank && tag->rfu_end_locked ? 0xB4 : 0xB3, tag, ANSWER_MS);
        return;
    }
    if(bank == EPCBank && tag->umi_silent) {
        const uint8_t* pc = cmd + (address ? 14 : 16);
        if((pc[0] << 8 & UHF_PC_UMI) != get_umi(tag, 0)) {
            reply_error(0x10, tag, ANSWER_MS);
            return;
        }
    }
    tag->writes++;
    if(memcmp(memory + address, cmd + 14, size)) tag->changes++;
    if(bank == EPCBank && address && size == 2 && tag->tag.epc.size &&
       cmd[14] >> 3 == tag->tag.epc.size / 2) {
        // the PC, only for a check
        write_pc(tag, cmd[14] << 8 | cmd[15]);
        assert(tag->tag.epc.pc >> 11 == tag->tag.epc.size / 2);
    } else if(bank == EPCBank && !tag->epc_ignores_writes) {
        assert(address <= 2);
        const uint8_t* new = cmd + 16 - address; // the PC and the EPC
        size += address;
        UHFEpc* epc = &tag->tag.epc;
        if(tag->dies_after) {
            // PC first, then the EPC
            epc->pc = new[0] << 8 | new[1];
            epc->size = (epc->pc >> 11) * 2;
            memcpy(epc->data, new + 2, MIN((size_t)tag->dies_after * 2, size - 4));
            memory[2] = new[0];
            memory[3] = new[1];
            memcpy(memory + 4, epc->data, epc->size);
            epc->crc = crc16_genibus(memory + 2, 2 + epc->size);
            if(tag->dies_always) tag->deaf = true;
            tag->dies_after = 0;
            reply_error(0x10, NULL, ANSWER_MS);
            return;
        }
        epc->size = (new[0] >> 3) * 2;
        memcpy(epc->data, new + 2, size - 4);
        write_pc(tag, new[0] << 8 | new[1]);
        // what it has no room for goes to the end of the User bank
        for(size_t i = 12; tag->epc_takes_user && i < epc->size; i++) {
            tag->tag.user.data[63 - (i - 12)] = epc->data[i];
        }
    } else if(bank == UserBank && tag->user_ends_early && address >= 64) {
    } else if(bank != EPCBank && !(bank == TIDBank && tag->tid_ignores_writes)) {
        UHFBank* data = bank == TIDBank  ? &tag->tag.tid :
                        bank == UserBank ? &tag->tag.user :
                                           &tag->tag.rfu;
        if(bank == RFUBank && tag->dies_in_rfu) {
            memcpy(data->data + address, cmd + 14, MIN((size_t)tag->dies_in_rfu * 2, size));
            tag->dies_in_rfu = 0;
            reply_error(0x10, NULL, NO_ANSWER_MS(sim.query_q));
            return;
        }
        memcpy(data->data + address, cmd + 14, size);
        if(bank == UserBank && tag->umi_word) write_pc(tag, tag->tag.epc.pc);
    }
    if(tag->lost_write_replies) {
        tag->lost_write_replies--;
        reply_error(0x10, NULL, NO_ANSWER_MS(sim.query_q));
        return;
    }
    reply_write(tag);
}

static void kill_tag(const uint8_t* cmd) {
    static const uint8_t none[4];
    SimTag* tag = reach_tag(0x12);
    if(!tag) return;
    tag->kill_tries++;
    if(tag->unheard && sim_random(100) < tag->unheard) {
        reply_error(0x12, NULL, ANSWER_MS);
        return;
    }
    const uint8_t* pwd = uhf_tag_get_kill_pwd(&tag->tag);
    if(!pwd || !memcmp(pwd, none, 4)) {
        reply_error(0xD0, tag, ANSWER_MS); // can't be killed
    } else if(memcmp(cmd + 5, pwd, 4)) {
        reply_error(0x12, NULL, NO_ANSWER_MS(sim.query_q)); // it goes silent
    } else {
        tag->absent = true;
        if(tag->kill_reply_lost)
            reply_error(0x12, NULL, ANSWER_MS);
        else
            reply_ok(0x65);
    }
}

static void lock_memory(const uint8_t* cmd) {
    SimTag* tag = reach_tag(0x13);
    if(!tag) return;
    tag->lock_tries++;
    if(tag->unheard && sim_random(100) < tag->unheard) {
        reply_error(0x13, NULL, ANSWER_MS);
        return;
    }
    bool open;
    if(!check_password(tag, cmd, &open)) return;
    if(sim.power < tag->weak_below || sim.channel < tag->first_write_channel) {
        reply_error(0xCB, tag, ANSWER_MS);
        return;
    }
    uint32_t payload = cmd[9] << 16 | cmd[10] << 8 | cmd[11];
    uint16_t mask = payload >> 10, action = payload & 0x3FF;
    assert(mask && !(mask >> 10) && !(action & ~mask));
    uint16_t forever = tag->locks & 0x155; // those bits never go away, nor does what they keep
    if(tag->tid_locked) forever |= 1 << 2;
    uint16_t kept = forever | forever << 1;
    uint16_t locks = tag->tid_locked ? tag->locks | 3 << 2 : tag->locks;
    if(!open || ((locks ^ action) & mask & kept)) {
        reply_error(tag->lock_silent ? 0x13 : 0xC4, tag, ANSWER_MS);
        return;
    }
    tag->locks = (tag->locks & ~mask) | action;
    if(tag->lock_silent) {
        reply_error(0x13, tag, ANSWER_MS);
        return;
    }
    if(tag->lost_write_replies) {
        tag->lost_write_replies--;
        reply_error(0x13, NULL, NO_ANSWER_MS(sim.query_q));
        return;
    }
    const UHFEpc* epc = &tag->tag.epc;
    uint8_t payload_out[4 + UHF_EPC_MAX_BYTES] = {2 + epc->size, epc->pc >> 8, epc->pc & 0xFF};
    memcpy(payload_out + 3, epc->data, epc->size);
    reply(1, 0x82, payload_out, 4 + epc->size, ANSWER_MS);
}

static void reply_info(uint8_t which) {
    static const char* const texts[] = {"M100 26dBm V1.0", "V2.3.5", "MagicRf"};
    uint8_t payload[32] = {which};
    memcpy(payload + 1, texts[which], strlen(texts[which]));
    reply(1, 0x03, payload, 1 + strlen(texts[which]), 4);
}

static void handle(const uint8_t* cmd) {
    uint8_t payload[2] = {0};
    if(held_size) {
        memcpy(stream.data, held, held_size);
        stream.tail = held_size;
        stream.ready_at = now + 1;
        held_size = 0;
    }
    sim.commands++;
    switch(cmd[2]) {
    case 0x03:
        reply_info(cmd[5]);
        break;
    case 0x07:
        sim.region = cmd[5];
        reply_ok(0x07);
        break;
    case 0x08:
        if(!sim.hides_region) reply(1, 0x08, &sim.region, 1, 4);
        break;
    case 0x0C:
        assert(cmd[5] == 0x81 || cmd[5] == 0x82);
        sim.mask_tid = cmd[5] == 0x82;
        assert(cmd[9] == (sim.mask_tid ? 0 : 0x20));
        sim.by_flag = true;
        sim.mask_bits = cmd[10];
        memcpy(sim.mask, cmd + 12, (sim.mask_bits + 7) / 8);
        reply_ok(0x0C);
        break;
    case 0x0E:
        // the rest of the query settings never change
        assert(cmd[5] == 0x10 || cmd[5] == 0x1C);
        sim.only_flagged = cmd[5] == 0x1C;
        sim.query_q = cmd[6] >> 3;
        assert(sim.only_flagged == (sim.query_q == 1));
        reply_ok(0x0E);
        break;
    case 0x11: {
        uint32_t baudrate = (cmd[5] << 8 | cmd[6]) * 100;
        if(baudrate <= sim.max_baudrate) sim.baudrate = baudrate;
        break;
    }
    case 0x22:
    case 0x27:
        sim.polled_at_power = sim.power;
        sim.polled_at_q = sim.query_q;
        // an inventory has to find everything, a single poll is for the closest
        if(cmd[2] == 0x27 ? sim.query_q < 3 : sim.query_q != (sim.only_flagged ? 1 : 4))
            sim.bad_polls++;
        if(sim.power > sim.expected_power) sim.bad_polls++;
        sim.polling = cmd[2] == 0x27;
        if(!sim.polling)
            poll_once(1);
        else
            rounds_left = cmd[6] << 8 | cmd[7];
        break;
    case 0x28:
        sim.polling = false;
        reply_ok(0x28);
        break;
    case 0x39:
        read_memory(cmd);
        break;
    case 0x49:
        write_memory(cmd);
        break;
    case 0x65:
        kill_tag(cmd);
        break;
    case 0x82:
        lock_memory(cmd);
        break;
    case 0xAB:
        sim.channel = cmd[5];
        reply(1, 0xAB, payload, 1, 19);
        break;
    case 0xAD:
        sim.hopping = cmd[5];
        reply_ok(0xAD);
        break;
    case 0xB6:
        sim.power = (cmd[5] << 8 | cmd[6]) / 100;
        reply_ok(0xB6);
        break;
    case 0xB7:
        payload[0] = sim.power * 100 >> 8;
        payload[1] = sim.power * 100 & 0xFF;
        reply(1, 0xB7, payload, 2, 4);
        break;
    default:
        assert(!"command unknown to the simulated module");
    }
}

// The serial port

UHFUart* uhf_uart_alloc() {
    UHFUart* uart = calloc(1, sizeof(UHFUart));
    uart->rx_stream = &stream;
    uart->buffer = uhf_buffer_alloc(UHF_UART_RX_BUFFER_SIZE);
    uart->baudrate = UHF_UART_DEFAULT_BAUDRATE;
    return uart;
}
void uhf_uart_free(UHFUart* uart) {
    uhf_buffer_free(uart->buffer);
    free(uart);
}
void uhf_uart_set_baudrate(UHFUart* uart, uint32_t baudrate) {
    uart->baudrate = baudrate;
}
void uhf_uart_send_wait(UHFUart* uart, const uint8_t* cmd, size_t size) {
    // every command has to be a well-formed frame
    assert(size >= 7 && cmd[0] == 0xBB && cmd[size - 1] == 0x7E);
    assert((size_t)(cmd[3] << 8 | cmd[4]) == size - 7);
    assert(checksum(cmd + 1, size - 3) == cmd[size - 2]);
    pass_time(1);
    if(sim.missing || now < sim.boots_at || uart->baudrate != sim.baudrate) return;
    assert(!sim.polling || cmd[2] == 0x28); // only a stop is allowed during an inventory
    handle(cmd);
}

// Tests

void sim_reset(void) {
    memset(&sim, 0, sizeof(sim));
    sim.baudrate = 115200;
    sim.max_baudrate = 384000;
    held_size = 0;
    sim.region = WR_CHINA_900;
    sim.power = 26;
    sim.expected_power = 26;
    sim.query_q = 4;
    sim.hopping = true;
    random_state = 1;
    turn = 0;
    now = 1000;
    stop_at = NEVER;
    sim_watch = NULL;
    furi_stream_buffer_reset(&stream);
}

size_t sim_hex(const char* hex, uint8_t* out) {
    size_t size = 0;
    for(unsigned byte; sscanf(hex, " %2x", &byte) == 1; size++) {
        out[size] = byte;
        while(*hex == ' ')
            hex++;
        hex += 2;
    }
    return size;
}

SimTag* sim_add_tag(const char* epc, const char* tid, const char* user, const char* rfu) {
    assert(sim.tag_count < SIM_MAX_TAGS);
    SimTag* tag = &sim.tags[sim.tag_count++];
    memset(tag, 0, sizeof(SimTag));
    uint8_t data[2 + UHF_BANK_MAX_BYTES];
    size_t size = sim_hex(epc, data + 2);
    uint16_t pc = (size / 2) << 11;
    data[0] = pc >> 8;
    data[1] = pc & 0xFF;
    uhf_tag_set_epc(&tag->tag, data + 2, size);
    uhf_tag_set_epc_pc(&tag->tag, pc);
    uhf_tag_set_epc_crc(&tag->tag, crc16_genibus(data, 2 + size));
    size = sim_hex(tid, data);
    uhf_tag_set_tid(&tag->tag, data, size);
    size = sim_hex(user, data);
    uhf_tag_set_user(&tag->tag, data, size);
    size = sim_hex(rfu, data);
    uhf_tag_set_rfu(&tag->tag, data, size);
    tag->max_power = 30;
    return tag;
}

UHFWorker* sim_worker(void) {
    UHFWorker* worker = uhf_worker_alloc();
    worker->uhf_tag_wrapper = uhf_tag_wrapper_alloc();
    worker->settings.read_banks = true;
    worker->ready = true; // it was found when the app started
    return worker;
}

void sim_worker_free(UHFWorker* worker) {
    uhf_tag_wrapper_free(worker->uhf_tag_wrapper);
    uhf_worker_free(worker);
}

static void on_event(UHFWorkerEvent event, void* ctx) {
    UNUSED(ctx);
    last_event = event;
}

UHFWorkerEvent sim_run(UHFWorker* worker, UHFWorkerState state, uint32_t ms) {
    uint32_t start = now;
    running = worker;
    stop_at = now + ms;
    last_event = UHFWorkerEventNoTagDetected;
    uhf_worker_start(worker, state, on_event, NULL);
    running = NULL;
    stop_at = NEVER;
    run_time = now - start;
    assert(!sim.polling); // never leave the module transmitting
    return last_event;
}

uint32_t sim_run_time(void) {
    return run_time;
}
