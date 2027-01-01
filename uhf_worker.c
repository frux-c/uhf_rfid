#include "uhf_worker.h"
#include "uhf_tag.h"
#include "uhf_tag_chip.h"

#define UHF_WORKER_MAX_BANK_WORDS     64
// RFU bank words holding the kill and access passwords
#define UHF_WORKER_RFU_PASSWORD_WORDS (2 * UHF_PASSWORD_BYTES / 2)
// Inventory: rounds per command, more than there is time for
#define UHF_WORKER_INVENTORY_ROUNDS   10000
#define UHF_WORKER_INVENTORY_FRAME_MS 30
// How long to stay on one channel, longer if new tags turn up. Every change costs a round, so
// staying where tags answer gave 102 answers a second instead of 69 with 6 tags around.
#define UHF_WORKER_INVENTORY_VISIT_MS 230
#define UHF_WORKER_INVENTORY_QUIET_MS 80 // if nothing answers there

// The app powers the module up just before looking for it, and the module stays silent
// until it has booted. Keep asking for this long before giving up.
#define UHF_WORKER_VERIFY_TIMEOUT_MS 3000
#define UHF_WORKER_VERIFY_TRIES      3
#define UHF_WORKER_POWER_TRIES       3
#define UHF_WORKER_QUERY_TRIES       5

// Reading the other banks means pausing the inventory, and finding new tags matters
// more. So wait until no new tag has shown up for a while (unless the list is full),
// read in short windows, and always scan in between.
#define UHF_WORKER_BANKS_QUIET_MS     500
#define UHF_WORKER_BANKS_WINDOW_MS    250 // a tag passing by quickly must not be missed
// The more tags there are, the longer it takes to hear from all of them
#define UHF_WORKER_BANKS_SCAN_MS      50
#define UHF_WORKER_BANKS_SCAN_TAG_MS  10
#define UHF_WORKER_BANKS_SCAN_MAX_MS  500
// Less if there is no room for new ones, or none turned up for longer than this
#define UHF_WORKER_BANKS_SCAN_FULL_MS 100
#define UHF_WORKER_BANKS_SCAN_IDLE_MS 250
#define UHF_WORKER_BANKS_IDLE_MS      3000
// Tries in a row, each at another transmit power, before a tag is left alone for a while,
// for longer each time
#define UHF_WORKER_BANKS_VISIT_TRIES  4
#define UHF_WORKER_BANKS_BACKOFF_MS   125
#define UHF_WORKER_BANKS_BACKOFF_MAX  2 // doublings: 0.5 s
// Not answering at some length: try shorter reads, which get through more easily. That
// can also just be a weak signal, so search again a few times before settling for less.
#define UHF_WORKER_BANKS_MAX_FAILS    (3 * COUNT_OF(uhf_worker_power_steps))
#define UHF_WORKER_BANKS_MAX_ROUNDS   2

// How far below the set transmit power to go, in dB. A tag next to the antenna gets every
// command on some channels at a certain power, and none on the others. Which ones depends on
// its position. So go through these and the region's channels until the tag answers, and
// stay there.
static const uint8_t uhf_worker_power_steps[] = {0, 2, 8, 4};
// Don't stay on a channel for longer than the rules for frequency hopping allow. One next to
// it works mostly just as well.
#define UHF_WORKER_CHANNEL_MS    400
#define UHF_WORKER_CHANNEL_TRIES 3

// Give up on a bank after the tag said no this often. A tag can also say no because its
// power is too low for writing, so try each level.
#define UHF_WORKER_WRITE_MAX_REFUSALS (2 * COUNT_OF(uhf_worker_power_steps))
#define UHF_WORKER_LOCKED_ANSWERS     2 // these are clearer
// Look whether the write arrived after this many tries without an answer
#define UHF_WORKER_WRITE_CHECK_MISSES 16
#define UHF_WORKER_MAX_UNHEARD        2 // of those checks that find the tag, but not the new word
// The same for the first bank, as that is worth more tries. And one more for so many channels: of 50,
// it can take a while to find one of the few where a tag close by takes a write.
#define UHF_WORKER_WRITE_MAX_UNHEARD  6
#define UHF_WORKER_UNHEARD_CHANNELS   4
// The same for a lock, and how often it may turn out not to have worked
#define UHF_WORKER_LOCK_CHECK_MISSES  2
#define UHF_WORKER_LOCK_MAX_CHECKS    4
// Tries at the same channel and power after a write worked there
#define UHF_WORKER_WRITE_RETRIES      2
// How long to look for other tags before writing, and how long to go on if it isn't clear
// which one is meant. Longer if there must not be any others. Reading the wrong one does no
// harm, so that doesn't take as long.
#define UHF_WORKER_WRITE_LOOK_MS      300
#define UHF_WORKER_WRITE_LOOK_MAX_MS  4000
#define UHF_WORKER_READ_LOOK_MAX_MS   1000
#define UHF_WORKER_ALONE_LOOK_MS      2000
#define UHF_WORKER_WRITE_LOOK_ANSWERS 3 // on one channel
// With several around, the closest one is written. It has to be heard this often, and stand
// out this much. A dB that it is stronger on average counts one, and each time as often that
// it is heard counts two. A tag right on the antenna was about 7 dB above others 15 cm away,
// and heard 3 times as often.
#define UHF_WORKER_WRITE_MIN_HEARD    8 // half of that for reading, or if time runs out
#define UHF_WORKER_WRITE_LEAD_MIN     2
#define UHF_WORKER_WRITE_SCORE        8
// Tries to read back what was written
#define UHF_WORKER_CHECK_TRIES        12

#define UHF_WORKER_KILL_TRIES       40
#define UHF_WORKER_KILL_ROUNDS      4 // of those, if the password is right
#define UHF_WORKER_SAME_TID_READS   8
// When tags have the same EPC: how many to tell apart by the TID, times to listen to each, and how
// often to ask before giving up
#define UHF_WORKER_TWINS_MAX        4
#define UHF_WORKER_TWIN_POLLS       24
#define UHF_WORKER_LOOK_TWIN_READS  12 // to see if there are any
#define UHF_WORKER_TWIN_READS       24 // to find them all
#define UHF_WORKER_TID_TRIES        100
#define UHF_WORKER_CHIP_BYTES       4 // of the TID, tell the maker and the model
#define UHF_WORKER_HIGGS3_EPC_BYTES 12 // a longer one takes room from the User bank
// How long to go on after a stop, when a word of the tag has to be put back
#define UHF_WORKER_PUT_BACK_MS      3000

// Tags work out the UMI bit of their PC from these bits of the first User word (Gen2), or from
// all of it. One bit is enough for both.
#define UHF_WORKER_UMI_WORD_BITS 0x1F00
#define UHF_WORKER_UMI_WORD_MARK 0x0100
#define UHF_WORKER_SAME_PC_READS 8
// Times to look whether the PC changed. Some tags only work it out when they power up.
#define UHF_WORKER_NEW_PC_READS  6

#define UHF_WORKER_ACCESS_PWD_WORD UHF_PASSWORD_BYTES / 2 // in the RFU bank
// Believe a tag that says it won't show a word after this many times
#define UHF_WORKER_READ_REFUSALS   3

// Stop using the access password on a tag that denied it this often
#define UHF_WORKER_MAX_DENIALS    4
#define UHF_WORKER_MAX_PWD_CHECKS 16 // before that, for a tag that did take it

// Kiloway LED tags
#define UHF_WORKER_LED_WORD       4
#define UHF_WORKER_LED_MAX_MISSES UHF_WORKER_BANKS_MAX_FAILS // each power level

// NMV2D temperature sensor
#define UHF_WORKER_SENSOR_CALIBRATION 0x1D // three words in the User bank
#define UHF_WORKER_SENSOR_WORD        8 // in the RFU bank
#define UHF_WORKER_SENSOR_CODE_MASK   0x0FFF
#define UHF_WORKER_SENSOR_WRITES      8
#define UHF_WORKER_SENSOR_WRITE_TRIES 4 // for each of them, like the maker's sample code
#define UHF_WORKER_SENSOR_MAX_WRITES  250 // in all
#define UHF_WORKER_SENSOR_READINGS    10
#define UHF_WORKER_SENSOR_TRIES       30

// TID first: it identifies the chip and is usually unique
static const BankType uhf_worker_banks[UHF_TAG_LIST_BANKS] = {TIDBank, UserBank, RFUBank};

// Also once the module is lost, for nothing would get done any more
static bool uhf_worker_stopping(UHFWorker* uhf_worker) {
    return uhf_worker->state == UHFWorkerStateStop ||
           (uhf_worker->ready && m100_is_lost(uhf_worker->module));
}

// Wait for the module to answer; hw_version is its first reply.
static char* wait_for_module(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    // one that lost its power is back at the default
    const uint32_t baudrate = module->uart->baudrate == UHF_FAST_BAUDRATE ?
                                  UHF_UART_DEFAULT_BAUDRATE :
                                  module->uart->baudrate;
    uint32_t start = furi_get_tick();
    for(size_t i = 1; furi_get_tick() - start < furi_ms_to_ticks(UHF_WORKER_VERIFY_TIMEOUT_MS);
        i++) {
        if(uhf_worker_stopping(uhf_worker)) return NULL;
        char* hw_version = m100_get_hardware_version(module);
        if(hw_version) return hw_version;
        // it may still use this one, see below
        if(uhf_worker->settings.fast_baud) {
            uhf_uart_set_baudrate(module->uart, i % 2 ? UHF_FAST_BAUDRATE : baudrate);
        }
    }
    // A module that kept its power since the last time the app ran still uses the baud
    // rate chosen in the settings back then
    for(size_t i = 0; i < BAUD_RATES_COUNT; i++) {
        if(uhf_worker_stopping(uhf_worker)) break;
        if(BAUD_RATES[i] == baudrate) continue;
        uhf_uart_set_baudrate(module->uart, BAUD_RATES[i]);
        char* hw_version = m100_get_hardware_version(module);
        if(hw_version) return hw_version;
    }
    uhf_uart_set_baudrate(module->uart, baudrate);
    return NULL;
}

// Give the module the power and region it had last time. They are sent even if it seems to
// have them, because asking for the current ones may have failed.
static void apply_settings(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    const UHFSettings* settings = &uhf_worker->settings;
    bool region_done = !settings->region, power_done = !settings->power;
    for(size_t i = 0; i < UHF_WORKER_POWER_TRIES; i++) {
        if(!region_done) region_done = m100_set_working_region(module, settings->region);
        if(!power_done) power_done = m100_set_transmitting_power(module, settings->power);
    }
}

// yrm100 module commands
UHFWorkerEvent verify_module_connected(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    const UHFSettings* settings = &uhf_worker->settings;
    uhf_worker->ready = false;
    char* hw_version = wait_for_module(uhf_worker);
    char* sw_version = NULL;
    char* manufacturer = NULL;
    for(size_t i = 0; hw_version && i < UHF_WORKER_VERIFY_TRIES; i++) {
        if(!sw_version) sw_version = m100_get_software_version(module);
        if(!manufacturer) manufacturer = m100_get_manufacturers(module);
        if(sw_version && manufacturer) break;
    }
    // verify all data exists
    if(hw_version == NULL || sw_version == NULL || manufacturer == NULL) return UHFWorkerEventFail;
    if(settings->fast_baud && module->uart->baudrate != UHF_FAST_BAUDRATE) {
        m100_set_baudrate(module, UHF_FAST_BAUDRATE);
    }
    // sync settings with the module; keep defaults if it doesn't answer
    for(size_t i = 0; i < UHF_WORKER_POWER_TRIES && !m100_get_transmitting_power(module); i++)
        ;
    for(size_t i = 0; i < UHF_WORKER_POWER_TRIES && !m100_get_working_region(module); i++)
        ;
    apply_settings(uhf_worker);
    // left over if the app was cut off in the middle of a read
    m100_set_query_q(module, M100_QUERY_Q_INVENTORY);
    // the worker goes back to this power whenever it is done. A module that was lost may tell
    // the one that was tried on a tag.
    if(!uhf_worker->was_lost) {
        uhf_worker->power = module->transmitting_power ? module->transmitting_power :
                            settings->power            ? settings->power :
                                                         DEFAULT_TRANSMITTING_POWER;
    }
    uhf_worker->was_lost = false;
    uhf_worker->ready = true;
    m100_expect_answer(module);
    return UHFWorkerEventSuccess;
}

// Set how far below the chosen transmit power to go; 0 goes back to it.
static void set_power_step(UHFWorker* uhf_worker, uint8_t step) {
    M100Module* module = uhf_worker->module;
    uint16_t lowest = MIN(uhf_worker->power, POWER_DBM[0]);
    uint16_t power = MAX(uhf_worker->power - uhf_worker_power_steps[step], lowest);
    for(size_t i = 0; module->transmitting_power != power && i < UHF_WORKER_POWER_TRIES; i++) {
        m100_set_transmitting_power(module, power);
    }
}

// Go to the channel and power in link. If the user turned hopping off, the channel stays.
static void set_link(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    const UHFLink* link = &uhf_worker->link;
    set_power_step(uhf_worker, link->power_step);
    if(!module->freq_hopping || link->channel >= m100_channel_count(module)) return;
    for(size_t i = 0; module->channel != link->channel && i < UHF_WORKER_CHANNEL_TRIES; i++) {
        uhf_worker->link_since = furi_get_tick();
        m100_set_channel(module, link->channel);
    }
}

// A channel from another part of the band. Going on like this gets to all of them, for each power
// in change_link, too.
static uint8_t far_channel(const UHFWorker* uhf_worker, uint8_t channel) {
    const uint8_t channels = m100_channel_count(uhf_worker->module);
    return channels ? (channel + ((channels + 4) / 3 | 1)) % channels : 0;
}

// Move a link to the next channel if it is time to hop. Returns whether it was.
static bool hop_in_time(UHFWorker* uhf_worker, UHFLink* link) {
    const uint8_t channels = m100_channel_count(uhf_worker->module);
    if(channels < 2 || link->channel != uhf_worker->module->channel ||
       furi_get_tick() - uhf_worker->link_since < furi_ms_to_ticks(UHF_WORKER_CHANNEL_MS)) {
        return false;
    }
    if(link->channel == 0) uhf_worker->hop_down = false;
    if(link->channel + 1 >= channels) uhf_worker->hop_down = true;
    link->channel += uhf_worker->hop_down ? -1 : 1;
    return true;
}

// Choose another channel and power. Each power gets to see channels from all over the band.
static void advance_link(UHFWorker* uhf_worker) {
    UHFLink* link = &uhf_worker->link;
    link->power_step = (link->power_step + 1) % COUNT_OF(uhf_worker_power_steps);
    link->channel = far_channel(uhf_worker, link->channel);
    const uint8_t channels = m100_channel_count(uhf_worker->module);
    if(!link->power_step && channels) link->channel = (link->channel + 1) % channels;
    uhf_worker->link_good = false;
}

// Go to another channel and power
static void change_link(UHFWorker* uhf_worker) {
    advance_link(uhf_worker);
    set_link(uhf_worker);
}

// What to do when the tag didn't answer. Where it just did, that can happen once.
static void next_link(UHFWorker* uhf_worker) {
    if(uhf_worker->link_good) {
        uhf_worker->link_good = false;
    } else {
        change_link(uhf_worker);
    }
}

// The tag answered, so stay here, or on the next channel once it is time to hop.
static void keep_link(UHFWorker* uhf_worker) {
    uhf_worker->link_good = true;
    hop_in_time(uhf_worker, &uhf_worker->link);
    set_link(uhf_worker);
}

// Go where the tag may take a write
static void set_write_link(UHFWorker* uhf_worker) {
    if(hop_in_time(uhf_worker, &uhf_worker->write_link)) uhf_worker->write_retries = 0;
    uhf_worker->link = uhf_worker->write_link;
    uhf_worker->link_good = false;
    set_link(uhf_worker);
}

// Changing memory takes a lot more power than reading it. Close to the antenna, that leaves
// just a few channels, mostly at full power. So try that on all of them. Every third try goes
// to where the last write worked, or to a lower power for tags that need it.
static void change_write_link(UHFWorker* uhf_worker) {
    UHFLink* link = &uhf_worker->write_link;
    const uint8_t tries = ++uhf_worker->write_tries;
    uhf_worker->write_retries = 0;
    if(tries % 3) {
        uhf_worker->write_channel = far_channel(uhf_worker, uhf_worker->write_channel);
    } else if(tries % 2 && uhf_worker->has_write_home) {
        *link = uhf_worker->write_home;
        return;
    }
    const size_t lower = COUNT_OF(uhf_worker_power_steps) - 1;
    link->power_step = tries % 3 ? 0 : 1 + tries / 3 % lower;
    link->channel = uhf_worker->write_channel;
}

// What to do when the tag didn't take a write
static void next_write_link(UHFWorker* uhf_worker) {
    if(uhf_worker->write_retries) {
        uhf_worker->write_retries--;
    } else {
        change_write_link(uhf_worker);
    }
}

// The tag took a write here. The next one may still take more than one try.
static void keep_write_link(UHFWorker* uhf_worker) {
    uhf_worker->write_home = uhf_worker->write_link;
    uhf_worker->has_write_home = uhf_worker->link_good = true;
    uhf_worker->write_retries = UHF_WORKER_WRITE_RETRIES;
}

// Have only the selected tag answer. Without that any tag would, so this doesn't give up;
// it returns false when stopped.
static bool query_selected(UHFWorker* uhf_worker) {
    while(!uhf_worker_stopping(uhf_worker)) {
        if(m100_set_query_q(uhf_worker->module, M100_QUERY_Q_SELECTED)) return true;
    }
    return false;
}

// Get ready for talking to one selected tag. Undone by end_access.
static bool begin_access(UHFWorker* uhf_worker) {
    uhf_worker->module->access_pwd = uhf_worker->access_pwd;
    uhf_worker->denials = 0;
    uhf_worker->pwd_checks = 0;
    uhf_worker->tried_pwds = 0;
    return query_selected(uhf_worker);
}

// Go back to the settings for finding tags.
static void end_access(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    for(size_t i = 0; module->query_q != M100_QUERY_Q_INVENTORY && i < UHF_WORKER_QUERY_TRIES;
        i++) {
        m100_set_query_q(module, M100_QUERY_Q_INVENTORY);
    }
    for(size_t i = 0; module->channel != M100_CHANNEL_HOPPING && i < UHF_WORKER_QUERY_TRIES; i++) {
        m100_set_channel(module, M100_CHANNEL_HOPPING);
    }
    set_power_step(uhf_worker, 0);
}

// The tag got the command and said no, as opposed to not getting through to it.
static bool tag_refused(M100ResponseType status) {
    return status == M100MemoryOverrun || status == M100MemoryLocked;
}

// Whether the tag denied the password. A wrong one closes even the banks that are open to
// everyone, so go on without it. A weak signal can look the same, hence the count.
static bool password_denied(UHFWorker* uhf_worker, M100ResponseType status, uint8_t* denials) {
    uint32_t* access_pwd = &uhf_worker->module->access_pwd;
    // a refusal comes only after it took the password
    if((status == M100SuccessResponse || tag_refused(status)) && *access_pwd) *denials = 0;
    if(status != M100AccessDenied) return false;
    if(++*denials >= UHF_WORKER_MAX_DENIALS) *access_pwd = 0;
    return true;
}

// Find out if the tag really doesn't take the password, by reading what is open to everyone.
static bool takes_password(UHFWorker* uhf_worker, UHFTag* uhf_tag) {
    size_t denials = 0;
    for(size_t i = 0; i < UHF_WORKER_CHECK_TRIES && !uhf_worker_stopping(uhf_worker); i++) {
        const uint8_t* data;
        size_t size;
        const M100ResponseType status =
            m100_read_words(uhf_worker->module, uhf_tag, EPCBank, 1, 1, &data, &size);
        if(status == M100SuccessResponse) return true;
        if(status != M100AccessDenied) {
            change_link(uhf_worker);
        } else if(++denials >= UHF_WORKER_MAX_DENIALS) {
            return false;
        }
    }
    return true; // no telling, so go on with it
}

// The same as password_denied for a write. Those get through a lot less often than reads, so a weak
// signal adds up to more denials before one works.
static bool write_denied(
    UHFWorker* uhf_worker,
    UHFTag* uhf_tag,
    M100ResponseType status,
    uint8_t* denials) {
    if(status == M100AccessDenied && uhf_worker->module->access_pwd &&
       *denials + 1 >= UHF_WORKER_MAX_DENIALS &&
       uhf_worker->pwd_checks < UHF_WORKER_MAX_PWD_CHECKS && takes_password(uhf_worker, uhf_tag)) {
        uhf_worker->pwd_checks++;
        *denials = 0;
    }
    return password_denied(uhf_worker, status, denials);
}

// Get ready to read the tag's next bank, from where an earlier try left off.
static void start_bank(UHFTag* uhf_tag, UHFTagListReadState* read) {
    BankType bank = uhf_worker_banks[read->banks_done];
    read->low = uhf_tag_get_bank(uhf_tag, bank)->size / 2 + 1;
    read->high = UHF_WORKER_MAX_BANK_WORDS;
    read->fails = 0;
    read->unsure = false;
}

// Bank length to try next. Tags scanned together tend to be alike, so go straight for
// the length the last tag had, check that the bank ends there, and only then search.
static uint8_t next_bank_length(const UHFTagListReadState* read, uint8_t hint) {
    if(hint >= read->low && hint <= read->high) return hint;
    if(read->low == hint + 1) return read->low;
    // a read that is too long tells less than one that works, so don't go far past the last one
    const uint8_t middle = (read->low + read->high) / 2;
    return read->low > 1 ? MIN(middle, 2 * (read->low - 1)) : middle;
}

// Where to keep the length of the User bank. It depends on the chip, and Read Multiple can have
// several kinds in front of it.
static uint8_t* user_length_hint(UHFWorker* uhf_worker, const UHFTag* uhf_tag) {
    const uint8_t* id = uhf_tag->tid.data;
    if(uhf_tag->tid.size < UHF_WORKER_CHIP_ID_BYTES) return &uhf_worker->bank_hints[1];
    const size_t slot = (id[2] ^ id[3]) % COUNT_OF(uhf_worker->user_hints);
    if(memcmp(uhf_worker->user_hints[slot].id, id, UHF_WORKER_CHIP_ID_BYTES)) {
        memcpy(uhf_worker->user_hints[slot].id, id, UHF_WORKER_CHIP_ID_BYTES);
        uhf_worker->user_hints[slot].words = 0;
    }
    return &uhf_worker->user_hints[slot].words;
}

// Send one read command to the selected tag and update how far reading it has got.
// Successful reads only get longer, so the last one leaves the most data in the tag.
// Returns whether the tag answered.
static bool read_bank_step(UHFWorker* uhf_worker, UHFTag* uhf_tag, UHFTagListReadState* read) {
    if(!read->low) start_bank(uhf_tag, read);
    uint8_t* hint = uhf_worker_banks[read->banks_done] == UserBank ?
                        user_length_hint(uhf_worker, uhf_tag) :
                        &uhf_worker->bank_hints[read->banks_done];
    uint8_t length = next_bank_length(read, *hint);
    uhf_worker->link = read->link;
    set_link(uhf_worker);
    M100Module* module = uhf_worker->module;
    module->access_pwd = read->denials < UHF_WORKER_MAX_DENIALS ? uhf_worker->access_pwd : 0;
    M100ResponseType status =
        m100_read_label_data_storage(module, uhf_tag, uhf_worker_banks[read->banks_done], length);
    if(password_denied(uhf_worker, status, &read->denials)) return true;
    // some chips also say locked where the bank just ends, so only if nothing can be read
    if(status == M100MemoryLocked && length == 1 && !module->access_pwd) read->locked = true;
    bool answered = status == M100SuccessResponse || tag_refused(status);
    if(answered) {
        read->fails = 0;
        read->backoff = 0;
        keep_link(uhf_worker);
        read->link = uhf_worker->link;
        if(status == M100SuccessResponse) {
            read->low = length + 1;
            read->rounds = 0; // it does get through, so the rest is worth more tries
        } else {
            read->high = length - 1;
            read->unsure = false;
        }
    } else {
        read->fails++;
        // the next tag may want another link, so don't go to this one before it is needed
        if(!uhf_worker->link_good) advance_link(uhf_worker);
        uhf_worker->link_good = false;
        read->link = uhf_worker->link;
        if(read->fails % UHF_WORKER_BANKS_VISIT_TRIES == 0) {
            if(read->backoff < UHF_WORKER_BANKS_BACKOFF_MAX) read->backoff++;
            read->retry_at =
                furi_get_tick() + furi_ms_to_ticks(UHF_WORKER_BANKS_BACKOFF_MS << read->backoff);
        }
        if(read->fails >= UHF_WORKER_BANKS_MAX_FAILS) {
            read->high = length - 1;
            read->unsure = true;
            read->fails = 0;
        }
    }
    if(read->low <= read->high) return answered;

    if(read->unsure && ++read->rounds < UHF_WORKER_BANKS_MAX_ROUNDS) {
        start_bank(uhf_tag, read); // keep what was read and look for more
        return answered;
    }
    // A tag that just went silent is probably still silent for the next bank
    read->rounds = read->unsure && read->low == 1 ? UHF_WORKER_BANKS_MAX_ROUNDS - 1 : 0;
    if(read->unsure) {
        read->incomplete = true;
    } else {
        *hint = read->high;
    }
    if(++read->banks_done < UHF_TAG_LIST_BANKS) start_bank(uhf_tag, read);
    return answered;
}

// Select a tag, for as long as it takes. Returns false when stopped.
static bool select_tag(UHFWorker* uhf_worker, UHFTag* uhf_tag) {
    while(!uhf_worker_stopping(uhf_worker)) {
        if(m100_set_select(uhf_worker->module, uhf_tag) == M100SuccessResponse) return true;
    }
    return false;
}

// Select the tag already identified in uhf_tag, then read its other banks. A locked bank
// stays empty unless the access password opens it. all_read tells
// whether that was everything, as opposed to what got through on a weak signal.
static UHFWorkerEvent read_selected_banks(UHFWorker* uhf_worker, UHFTag* uhf_tag, bool* all_read) {
    if(!begin_access(uhf_worker) || !select_tag(uhf_worker, uhf_tag)) {
        return UHFWorkerEventAborted;
    }
    UHFTagListReadState read = {.link = uhf_worker->link};
    while(read.banks_done < UHF_TAG_LIST_BANKS && !uhf_worker_stopping(uhf_worker)) {
        read_bank_step(uhf_worker, uhf_tag, &read);
    }
    *all_read = !read.incomplete;
    uhf_tag->user_unread = read.incomplete;
    uhf_worker->tag_locked = read.locked;
    return read.banks_done < UHF_TAG_LIST_BANKS ? UHFWorkerEventAborted : UHFWorkerEventSuccess;
}

static UHFWorkerEvent read_target_card(UHFWorker* uhf_worker) {
    UHFTag* uhf_tag = uhf_tag_alloc();
    uhf_tag_set_epc_id(uhf_tag, &uhf_worker->target);
    uhf_tag_wrapper_set_tag(uhf_worker->uhf_tag_wrapper, uhf_tag);
    // only once, so that Retry really reads the tag again
    bool from_list = uhf_worker->target_from_list;
    uhf_worker->target_from_list = false;
    UHFTagListEntry entry;
    if(from_list && uhf_tag_list_find(uhf_worker->tag_list, &uhf_worker->target, &entry) &&
       uhf_tag_list_find_read_tag(uhf_worker->tag_list, &uhf_worker->target, uhf_tag)) {
        uhf_worker->tag_locked = entry.read.locked;
        return UHFWorkerEventSuccess;
    }
    bool all_read;
    UHFWorkerEvent event = read_selected_banks(uhf_worker, uhf_tag, &all_read);
    // no need for the multi-read to do it all over
    if(event == UHFWorkerEventSuccess && all_read) {
        uhf_tag_list_set_read_tag(uhf_worker->tag_list, uhf_tag, uhf_worker->tag_locked);
    }
    return event;
}

// Read other banks of listed tags for a short while. The inventory must be stopped.
static void read_banks_window(UHFWorker* uhf_worker) {
    UHFTagList* list = uhf_worker->tag_list;
    UHFTag* uhf_tag = uhf_tag_alloc();
    UHFTagListEntry entry;
    size_t selected = UHF_TAG_LIST_MAX;
    size_t index;
    uint32_t start = furi_get_tick();
    begin_access(uhf_worker);
    while(!uhf_worker_stopping(uhf_worker) &&
          furi_get_tick() - start < furi_ms_to_ticks(UHF_WORKER_BANKS_WINDOW_MS) &&
          uhf_tag_list_next_to_read(list, &index)) {
        if(index != selected) {
            uhf_tag_list_get_tag(list, index, uhf_tag);
            if(m100_set_select(uhf_worker->module, uhf_tag) != M100SuccessResponse) break;
            selected = index;
        }
        uhf_tag_list_get(list, index, &entry);
        bool answered = read_bank_step(uhf_worker, uhf_tag, &entry.read);
        if(entry.read.banks_done >= UHF_TAG_LIST_BANKS && entry.read.incomplete) {
            // The signal was too weak for all of it. Tags move, so go on trying, at the
            // pace that the backoff has reached.
            entry.read = (UHFTagListReadState){
                .link = entry.read.link,
                .backoff = entry.read.backoff,
                .retry_at = entry.read.retry_at,
            };
        }
        uhf_tag_list_set_banks(list, index, uhf_tag, &entry.read, answered);
    }
    uhf_tag_free(uhf_tag);
}

// Whether to pause the inventory now. The ticks are when the last new tag was found
// and when the inventory was last (re)started.
static bool should_read_banks(UHFWorker* uhf_worker, uint32_t last_new, uint32_t scan_start) {
    if(!uhf_worker->settings.read_banks) return false;
    uint32_t now = furi_get_tick();
    size_t count = uhf_tag_list_get_count(uhf_worker->tag_list);
    size_t scan_ms = UHF_WORKER_BANKS_SCAN_MS + UHF_WORKER_BANKS_SCAN_TAG_MS * count;
    scan_ms = MIN(scan_ms, (size_t)UHF_WORKER_BANKS_SCAN_MAX_MS);
    if(count == UHF_TAG_LIST_MAX) {
        scan_ms = UHF_WORKER_BANKS_SCAN_FULL_MS;
    } else if(now - last_new >= furi_ms_to_ticks(UHF_WORKER_BANKS_IDLE_MS)) {
        scan_ms = MIN(scan_ms, (size_t)UHF_WORKER_BANKS_SCAN_IDLE_MS);
    }
    if(now - scan_start < furi_ms_to_ticks(scan_ms)) return false;
    if(now - last_new < furi_ms_to_ticks(UHF_WORKER_BANKS_QUIET_MS) && count < UHF_TAG_LIST_MAX) {
        return false;
    }
    size_t index;
    return uhf_tag_list_next_to_read(uhf_worker->tag_list, &index);
}

// Slots for this many tags to answer in. Most rounds should have about one tag for each, but an
// empty slot costs less than one with two tags in it.
static uint8_t inventory_q(size_t tags) {
    if(!tags) return M100_QUERY_Q_INVENTORY; // no idea yet
    return tags <= 8 ? 3 : tags <= 20 ? 4 : tags <= 40 ? 5 : 6;
}

// Continuous polling until stopped; each new EPC is added to the tag list.
// While no new tags turn up, the other banks of the listed ones are read.
static UHFWorkerEvent inventory(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    uint32_t last_new = furi_get_tick();
    uint32_t scan_start = last_new;
    UHFLink link = uhf_worker->link;
    for(size_t visits = 0; !uhf_worker_stopping(uhf_worker); visits++) {
        if(should_read_banks(uhf_worker, last_new, scan_start)) {
            read_banks_window(uhf_worker);
            if(uhf_worker_stopping(uhf_worker)) break;
            scan_start = furi_get_tick();
        }
        // Tags close by are heard more often below full power, those far away only at that
        link.power_step = visits % 2 ? 2 + visits / 2 % 2 : 0;
        link.channel = far_channel(uhf_worker, link.channel);
        uhf_worker->link = link;
        set_link(uhf_worker);
        const uint8_t q = inventory_q(uhf_tag_list_get_live_count(uhf_worker->tag_list));
        if(module->query_q != q && !m100_set_query_q(module, q)) {
            // it may still only listen to the tag that was read last
            scan_start = furi_get_tick();
            continue;
        }
        m100_multi_poll_start(module, UHF_WORKER_INVENTORY_ROUNDS);
        const uint32_t start = furi_get_tick();
        uint32_t now = start;
        uint32_t stay_from = start; // or from when the last new tag turned up
        uint32_t stay_ms = UHF_WORKER_INVENTORY_QUIET_MS;
        M100ResponseType status = M100SuccessResponse;
        while(!uhf_worker_stopping(uhf_worker) && now - stay_from < furi_ms_to_ticks(stay_ms) &&
              now - start < furi_ms_to_ticks(UHF_WORKER_CHANNEL_MS)) {
            UHFEpc epc;
            int8_t rssi = 0;
            status = m100_multi_poll_next(module, &epc, &rssi, UHF_WORKER_INVENTORY_FRAME_MS);
            now = furi_get_tick();
            if(status == M100SuccessResponse) {
                stay_ms = UHF_WORKER_INVENTORY_VISIT_MS;
                if(uhf_tag_list_add(uhf_worker->tag_list, &epc, rssi, &link) == UHFTagListAdded) {
                    last_new = stay_from = now;
                    uhf_worker->callback(UHFWorkerEventCardDetected, uhf_worker->ctx);
                }
            }
            // no longer than it takes to hear from all tags, if there is something to read
            if(should_read_banks(uhf_worker, last_new, scan_start)) break;
        }
        // it also tells when there is no tag
        if(status == M100EmptyResponse) module->may_have_reset = true;
        m100_multi_poll_stop(module);
    }
    end_access(uhf_worker);
    return UHFWorkerEventAborted;
}

typedef enum {
    WriteCheckSame, // the tag holds what was written
    WriteCheckDifferent,
    WriteCheckLocked, // it can't be read, so there is only the tag's word for it
    WriteCheckNoAnswer,
} WriteCheck;

// Compare memory of the tag that answers to the EPC in uhf_tag. The PC has bits that the
// tag sets itself (UMI and XI).
static WriteCheck check_words(
    UHFWorker* uhf_worker,
    UHFTag* uhf_tag,
    BankType bank,
    uint16_t address,
    const uint8_t* expected,
    size_t size) {
    for(size_t i = 0; i < UHF_WORKER_CHECK_TRIES && !uhf_worker_stopping(uhf_worker); i++) {
        const uint8_t* data;
        size_t data_size;
        M100ResponseType status = m100_read_words(
            uhf_worker->module, uhf_tag, bank, address, size / 2, &data, &data_size);
        if(status == M100SuccessResponse) {
            keep_link(uhf_worker);
            uint8_t ignored = bank == EPCBank ? (UHF_PC_UMI | UHF_PC_XI) >> 8 : 0;
            bool same = ((data[0] ^ expected[0]) & ~ignored) == 0 &&
                        memcmp(data + 1, expected + 1, size - 1) == 0;
            if(same && bank == EPCBank) uhf_worker->written_pc = data[0] << 8 | data[1];
            return same ? WriteCheckSame : WriteCheckDifferent;
        }
        if(status == M100MemoryOverrun) return WriteCheckDifferent;
        if(status == M100MemoryLocked) return WriteCheckLocked;
        next_link(uhf_worker);
    }
    return WriteCheckNoAnswer;
}

// Whether a tag around the one being written has this EPC.
static bool other_has_epc(const UHFWorker* uhf_worker, const UHFEpc* epc) {
    for(size_t i = 1; i < uhf_worker->near_count; i++) {
        if(uhf_epc_equal(&uhf_worker->near[i].epc, epc)) return true;
    }
    return false;
}

// Whether calling the tag with this EPC would call one of those around it, too.
static bool calls_other(const UHFWorker* uhf_worker, const UHFEpc* epc) {
    for(size_t i = 1; i < uhf_worker->near_count; i++) {
        if(m100_select_matches(epc, &uhf_worker->near[i].epc)) return true;
    }
    return false;
}

// Whether a tag has all of its new EPC. The PC has bits that the tag sets itself (UMI, XI).
static bool has_new_epc(const UHFEpc* epc, const UHFEpc* new) {
    return uhf_epc_equal(epc, new) && !((epc->pc ^ new->pc) & ~(UHF_PC_UMI | UHF_PC_XI));
}

// Whether epc is what a tag has after only the first words of a new EPC got written.
static bool is_half_written(const UHFEpc* epc, const UHFEpc* old, const UHFEpc* new) {
    if(epc->size != old->size && epc->size != new->size) return false; // the PC goes first
    size_t i = 0;
    while(i < epc->size && i < new->size && !memcmp(epc->data + i, new->data + i, 2))
        i += 2;
    // what comes after the end of the old EPC could be anything
    size_t rest = MIN(epc->size, old->size);
    return i >= rest || !memcmp(epc->data + i, old->data + i, rest - i);
}

// A tag takes its new EPC word by word. If it loses power on the way it is left with a mix
// of both, and answers to neither. Look for a tag with such a mix that wasn't there before,
// and go on with that. One that still has its old EPC counts, too, and if there is nothing
// else, one that has all of the new EPC.
static bool find_half_written(UHFWorker* uhf_worker, UHFTag* uhf_tag_from, UHFTag* uhf_tag_des) {
    M100Module* module = uhf_worker->module;
    UHFEpc epc;
    bool found = false;
    bool finished = false;
    end_access(uhf_worker);
    size_t tries = UHF_WORKER_CHECK_TRIES * uhf_worker->near_count; // any of them may answer
    for(size_t i = 0; !found && i < tries && !uhf_worker_stopping(uhf_worker); i++) {
        change_link(uhf_worker);
        if(m100_single_poll(module, &epc, NULL) != M100SuccessResponse) continue;
        if(has_new_epc(&epc, &uhf_tag_from->epc)) {
            finished = true;
            uhf_worker->written_pc = epc.pc;
        } else {
            found = !calls_other(uhf_worker, &epc) &&
                    is_half_written(&epc, &uhf_tag_des->epc, &uhf_tag_from->epc);
        }
    }
    if(found) {
        uhf_tag_set_epc_id(uhf_tag_des, &epc);
    } else if(finished) {
        uhf_tag_set_epc_id(uhf_tag_des, &uhf_tag_from->epc);
        found = true;
    }
    if(query_selected(uhf_worker)) select_tag(uhf_worker, uhf_tag_des);
    return found;
}

// The new EPC only shows by calling the tag by it.
static WriteCheck
    check_epc(UHFWorker* uhf_worker, UHFTag* uhf_tag_from, UHFTag* uhf_tag_des, bool said_yes) {
    const UHFEpc* epc = uhf_tag_get_epc_id(uhf_tag_from);
    uint8_t expected[2 + UHF_EPC_MAX_BYTES] = {epc->pc >> 8, epc->pc & 0xFF};
    memcpy(expected + 2, epc->data, epc->size);
    if(uhf_worker->module->tid_bits) { // then it answers whatever EPC it has
        return check_words(uhf_worker, uhf_tag_des, EPCBank, 1, expected, 2 + epc->size);
    }
    // Most likely it still has the old one. That can be told right away, unless calling it by
    // that would call it with the new one, too.
    if(!said_yes && !m100_select_matches(&uhf_tag_des->epc, epc) &&
       check_words(uhf_worker, uhf_tag_des, EPCBank, 1, expected, 2) != WriteCheckNoAnswer) {
        return WriteCheckDifferent;
    }
    if(!select_tag(uhf_worker, uhf_tag_from)) return WriteCheckNoAnswer;
    WriteCheck check = check_words(uhf_worker, uhf_tag_from, EPCBank, 1, expected, 2 + epc->size);
    if(check == WriteCheckSame && (!said_yes || other_has_epc(uhf_worker, epc))) {
        // That may have been another tag, like the one that this will be a copy of. Without
        // the tag's word for it, that could also be one that wasn't heard before.
        if(find_half_written(uhf_worker, uhf_tag_from, uhf_tag_des) &&
           !has_new_epc(&uhf_tag_des->epc, epc)) {
            return WriteCheckDifferent;
        }
        return uhf_worker_stopping(uhf_worker) ? WriteCheckNoAnswer : WriteCheckSame;
    }
    if(check == WriteCheckSame || !select_tag(uhf_worker, uhf_tag_des)) return check;
    // does it still answer to the old one?
    if(check == WriteCheckNoAnswer &&
       check_words(uhf_worker, uhf_tag_des, EPCBank, 1, expected, 2) != WriteCheckNoAnswer) {
        check = WriteCheckDifferent;
    }
    return check;
}

// Whether a write includes this bank: if it is on in the settings, or was edited.
static bool writes_bank(UHFWorker* uhf_worker, const UHFTag* uhf_tag, WriteMask mask) {
    return m100_is_write_mask_enabled(uhf_worker->module, mask) || uhf_tag->edited & mask;
}

// Read what a bank of the tag holds now. Returns whether that was all of it.
static bool read_old_bank(UHFWorker* uhf_worker, UHFTag* uhf_tag, BankType bank) {
    uint32_t* access_pwd = &uhf_worker->module->access_pwd;
    const uint32_t used_pwd = *access_pwd;
    size_t index = 0;
    while(uhf_worker_banks[index] != bank)
        index++;
    UHFTagListReadState read = {0};
    do {
        read = (UHFTagListReadState){
            .banks_done = index, .link = uhf_worker->link, .denials = read.denials};
        while(read.banks_done == index && !uhf_worker_stopping(uhf_worker)) {
            read_bank_step(uhf_worker, uhf_tag, &read);
        }
        // What stays in the User bank must be known, and what chip it is. Reading protected
        // passwords doesn't have to work.
    } while(read.incomplete && !uhf_worker_stopping(uhf_worker) &&
            (bank == UserBank || (bank == TIDBank && uhf_tag->tid.size < UHF_WORKER_CHIP_BYTES)));
    *access_pwd = used_pwd;
    return !read.incomplete;
}

// Make a bank's new data fit what the tag has now. Returns false if it doesn't.
static bool fit_bank(UHFBank* data, const UHFBank* old, BankType bank, bool clear_rest) {
    // nothing of the old data stays behind the new
    while(clear_rest && data->size < old->size)
        data->data[data->size++] = 0;
    // no room for these words, but there is nothing in them (a UCODE 9 has no access password)
    // but not of half a password
    const size_t unit = bank == RFUBank ? UHF_PASSWORD_BYTES : 2;
    while(data->size >= old->size + unit) {
        for(size_t i = 1; i <= unit; i++)
            if(data->data[data->size - i]) return bank == RFUBank;
        data->size -= unit;
    }
    // The access password can have a lock of its own, so for RFU ask the tag
    return data->size <= old->size || bank == RFUBank;
}

// The tag denied the password for good. An earlier write may have got as far as changing it, or
// just its first word if the tag lost power then.
static void try_changed_pwd(UHFWorker* uhf_worker, UHFTag* data) {
    uint32_t* access_pwd = &uhf_worker->module->access_pwd;
    const uint8_t* new_pwd = uhf_tag_get_access_pwd(data);
    const uint8_t tries = writes_bank(uhf_worker, data, WRITE_RFU) ? 2 : 1;
    if(*access_pwd || !new_pwd || uhf_worker->tried_pwds >= tries) return;
    *access_pwd = uhf_pwd_to_number(new_pwd);
    if(uhf_worker->tried_pwds++) {
        *access_pwd = (*access_pwd & 0xFFFF0000) | (uhf_worker->access_pwd & 0xFFFF);
    }
    uhf_worker->denials = 0;
}

// The UMI bit to flip in a new PC so that the tag takes it, as far as that is known. A Higgs 3 wants
// the one that it shows itself.
static uint16_t get_pc_flip(UHFWorker* uhf_worker, const UHFEpc* epc, UHFTag* uhf_tag) {
    if(!uhf_tag_chip_is_higgs3(&uhf_tag->tid)) return 0;
    for(size_t i = 0; i < UHF_WORKER_CHECK_TRIES && !uhf_worker_stopping(uhf_worker); i++) {
        const uint8_t* data;
        size_t size;
        if(m100_read_words(uhf_worker->module, uhf_tag, EPCBank, 1, 1, &data, &size) ==
           M100SuccessResponse) {
            keep_link(uhf_worker);
            return ((data[0] << 8 | data[1]) ^ epc->pc) & UHF_PC_UMI;
        }
        next_link(uhf_worker);
    }
    return 0;
}

// Whether a write that the tag didn't finish changed something anyway. uhf_tag has the old data.
static bool is_bank_changed(
    UHFWorker* uhf_worker,
    BankType bank,
    UHFTag* uhf_tag,
    size_t start,
    size_t size) {
    uint8_t old[2 + UHF_EPC_MAX_BYTES];
    if(bank == EPCBank) {
        const UHFEpc* epc = &uhf_tag->epc;
        if(!uhf_worker->module->tid_bits) return false; // it still answers to that
        old[0] = epc->pc >> 8;
        old[1] = epc->pc & 0xFF;
        memcpy(old + 2, epc->data, epc->size);
        return check_words(uhf_worker, uhf_tag, bank, 1, old, 2 + epc->size) ==
               WriteCheckDifferent;
    }
    const UHFBank* data = uhf_tag_get_bank(uhf_tag, bank);
    if(start + size > data->size) return false; // not known
    return check_words(uhf_worker, uhf_tag, bank, start / 2, data->data + start, size) ==
           WriteCheckDifferent;
}

// Write a bank and make sure that it arrived. Returns early when stopped, or when the tag won't
// take it (then it is marked as refused).
static void write_bank(
    UHFWorker* uhf_worker,
    WriteMask mask,
    BankType bank,
    UHFTag* uhf_tag_from,
    UHFTag* uhf_tag_des) {
    const UHFBank* data = uhf_tag_get_bank(uhf_tag_from, bank);
    const uint8_t* new_pwd = uhf_tag_get_access_pwd(uhf_tag_from);
    size_t size = bank == EPCBank ? 2 : data->size; // the EPC goes in one piece
    uint16_t word_limit = 0;
    size_t refusals = 0, locked = 0;
    size_t misses = 0;
    size_t silent = 0; // misses in a row without a word from the tag
    size_t unheard = 0; // checks that found the old data after those
    // if it didn't hear another bank either, this is mostly about the other UMI bit
    const size_t max_unheard = uhf_worker->unheard ? UHF_WORKER_MAX_UNHEARD :
                                                     UHF_WORKER_WRITE_MAX_UNHEARD +
                                                         m100_channel_count(uhf_worker->module) /
                                                             UHF_WORKER_UNHEARD_CHANNELS;
    uint16_t pc_flip = bank == EPCBank ? get_pc_flip(uhf_worker, &uhf_tag_from->epc, uhf_tag_des) :
                                         0;
    bool said_locked = false; // at low power it may give another reason
    if(bank == RFUBank && size < 2 * UHF_PASSWORD_BYTES) {
        // cut off by a weak signal: half a password is worse than none
        size -= size % UHF_PASSWORD_BYTES;
        word_limit = size / 2;
    }
    const UHFLink read_link = uhf_worker->link;
    for(size_t start = 0; start < size;) {
        if(uhf_worker_stopping(uhf_worker)) return;
        size_t part = MIN(size - start, (size_t)M100_WRITE_MAX_WORDS * 2);
        set_write_link(uhf_worker);
        uhf_worker->changes_tag = true;
        M100ResponseType status = m100_write_label_data_storage(
            uhf_worker->module, uhf_tag_from, uhf_tag_des, bank, start / 2, word_limit, pc_flip);
        // Our password is suddenly wrong: a try before may have changed it
        bool pwd_changed = bank == RFUBank && status == M100AccessDenied && misses;
        if(!pwd_changed && write_denied(uhf_worker, uhf_tag_des, status, &uhf_worker->denials)) {
            try_changed_pwd(uhf_worker, uhf_tag_from);
            change_write_link(uhf_worker);
            continue;
        }
        said_locked |= status == M100MemoryLocked;
        bool said_no = tag_refused(status);
        bool said_yes = status == M100SuccessResponse;
        if(!said_no && !said_yes && !pwd_changed) {
            next_write_link(uhf_worker);
            // The write may have worked and just the answer got lost. Not if the tag still
            // answers, and says that it needs more power.
            silent = status == M100LowPower ? 0 : silent + 1;
            misses++;
            if(silent < UHF_WORKER_WRITE_CHECK_MISSES) continue;
            silent = 0;
            uhf_worker->link = read_link;
            set_link(uhf_worker);
        }
        if(said_yes) {
            keep_write_link(uhf_worker);
        }
        if(!said_no) {
            // a tag that is locked with a password now only listens to the new one
            uint32_t* access_pwd = &uhf_worker->module->access_pwd;
            const uint32_t old_pwd = *access_pwd;
            if(bank == RFUBank && old_pwd && new_pwd) *access_pwd = uhf_pwd_to_number(new_pwd);
            WriteCheck check =
                bank == EPCBank ?
                    check_epc(uhf_worker, uhf_tag_from, uhf_tag_des, said_yes) :
                    check_words(
                        uhf_worker, uhf_tag_des, bank, start / 2, data->data + start, part);
            if(check == WriteCheckSame || (check == WriteCheckLocked && said_yes)) {
                unheard = 0;
                start += part;
                continue;
            }
            *access_pwd = old_pwd;
            // It answers, just not to this. A Higgs 3 wants the UMI bit that it shows itself.
            if(bank == EPCBank && check == WriteCheckDifferent && !said_yes) pc_flip ^= UHF_PC_UMI;
            if(check == WriteCheckNoAnswer) {
                misses += said_yes; // it may have been written, too
                if(bank == EPCBank && !uhf_worker->module->tid_bits &&
                   !uhf_worker_stopping(uhf_worker) &&
                   find_half_written(uhf_worker, uhf_tag_from, uhf_tag_des) &&
                   has_new_epc(&uhf_tag_des->epc, &uhf_tag_from->epc)) {
                    // Done. Writing it again could reach another tag that this EPC calls, too.
                    start += part;
                    continue;
                }
            }
            if(write_denied(uhf_worker, uhf_tag_des, status, &uhf_worker->denials)) {
                try_changed_pwd(uhf_worker, uhf_tag_from);
                continue;
            }
            // some tags claim success for a locked bank, and change nothing
            said_no = said_no || (check == WriteCheckDifferent && said_yes);
            // The tag is there, but too far away to write, or it doesn't say that it won't
            if(!said_yes && check != WriteCheckNoAnswer && ++unheard >= max_unheard) {
                uhf_worker->refused |= mask;
                if(start || is_bank_changed(uhf_worker, bank, uhf_tag_des, start, part)) {
                    uhf_worker->written |= mask;
                }
                if(!said_locked && check != WriteCheckLocked) {
                    uhf_worker->unheard |= mask;
                } else if(bank != TIDBank && !uhf_worker->module->access_pwd) {
                    uhf_worker->needs_pwd = true;
                }
                return;
            }
        }
        // locked, read-only or too short: trying forever won't change that
        if(!said_no) continue;
        const bool sure = status == M100MemoryLocked && ++locked >= UHF_WORKER_LOCKED_ANSWERS;
        if(status != M100MemoryLocked) change_write_link(uhf_worker);
        if(!sure && ++refusals < UHF_WORKER_WRITE_MAX_REFUSALS) continue;
        if(bank == RFUBank && size > 2 * UHF_PASSWORD_BYTES) {
            // The target's RFU bank is shorter than the source's: keep just the passwords.
            // Some chips say that it is locked there; if it really is, they refuse these, too.
            word_limit = UHF_WORKER_RFU_PASSWORD_WORDS;
            size = 2 * UHF_PASSWORD_BYTES;
            refusals = locked = 0;
            continue;
        }
        uhf_worker->refused |= mask;
        if(start || (misses && is_bank_changed(uhf_worker, bank, uhf_tag_des, start, part))) {
            uhf_worker->written |= mask; // the first part
        }
        if(!said_locked && status == M100MemoryOverrun) uhf_worker->too_big |= mask;
        // makers lock the TID for good, so there is no point in asking for a password
        if(said_locked && bank != TIDBank && !uhf_worker->module->access_pwd) {
            uhf_worker->needs_pwd = true;
        }
        return;
    }
    if(size) uhf_worker->written |= mask;
    // from now on the tag may ask for the password that it just got
    if(bank == RFUBank && new_pwd && size >= 2 * UHF_PASSWORD_BYTES) {
        uhf_worker->module->access_pwd = uhf_pwd_to_number(new_pwd);
    }
}

// Make a bank of the tag the same as in data, which gets changed to fit the tag.
static void copy_bank(
    UHFWorker* uhf_worker,
    WriteMask mask,
    BankType bank,
    UHFTag* data,
    UHFTag* uhf_tag_des) {
    if(!writes_bank(uhf_worker, data, mask)) return;
    if(bank != EPCBank) {
        UHFBank* new = uhf_tag_get_bank(data, bank);
        const UHFBank* old = uhf_tag_get_bank(uhf_tag_des, bank);
        // An empty User bank is one without data, but passwords and TIDs that aren't there
        // were never read or entered
        bool clear_rest = bank == UserBank && !data->user_unread;
        if(!new->size && !clear_rest) return;
        UHFTagChip chip;
        if(clear_rest && uhf_tag_get_chip(uhf_tag_des, &chip) &&
           uhf_tag_chip_has_temperature(&chip)) {
            clear_rest = false; // that would erase the sensor's calibration
        }
        bool all_read = read_old_bank(uhf_worker, uhf_tag_des, bank);
        if(uhf_worker_stopping(uhf_worker)) return;
        // passwords that can't be read look like an empty bank
        if(all_read && (old->size || bank != RFUBank)) {
            if(!fit_bank(new, old, bank, clear_rest)) {
                uhf_worker->refused |= mask;
                uhf_worker->too_big |= mask;
                return;
            }
            if(new->size <= old->size && !memcmp(new->data, old->data, new->size)) {
                if(new->size) uhf_worker->written |= mask;
                return;
            }
        }
    }
    write_bank(uhf_worker, mask, bank, data, uhf_tag_des);
}

// Note a tag that answered. Returns NULL if there are too many.
static UHFNearTag* add_near_tag(UHFWorker* uhf_worker, const UHFEpc* epc) {
    for(size_t i = 0; i < uhf_worker->near_count; i++) {
        // a copy may only differ in the PC
        if(uhf_epc_equal(&uhf_worker->near[i].epc, epc) && uhf_worker->near[i].epc.pc == epc->pc) {
            return &uhf_worker->near[i];
        }
    }
    if(uhf_worker->near_count == UHF_WORKER_NEAR_TAGS_MAX) return NULL;
    UHFNearTag* tag = &uhf_worker->near[uhf_worker->near_count++];
    *tag = (UHFNearTag){.epc = *epc};
    return tag;
}

static bool is_closer(const UHFSignal* tag, const UHFSignal* other) {
    const float lead =
        (float)tag->rssi_sum / tag->heard - (float)other->rssi_sum / other->heard; // dB
    const float times = (float)tag->heard / other->heard;
    return lead >= UHF_WORKER_WRITE_LEAD_MIN && lead + 2 * times >= UHF_WORKER_WRITE_SCORE;
}

static void put_first(UHFWorker* uhf_worker, size_t tag) {
    const UHFNearTag first = uhf_worker->near[tag];
    uhf_worker->near[tag] = uhf_worker->near[0];
    uhf_worker->near[0] = first;
}

// Put the tag first that is probably the closest: strong, and heard often.
static void pick_likely_tag(UHFWorker* uhf_worker) {
    size_t best = 0;
    int32_t best_score = INT32_MIN;
    for(size_t i = 0; i < uhf_worker->near_count; i++) {
        const UHFNearTag* tag = &uhf_worker->near[i];
        const int32_t score = tag->signal.rssi_sum / tag->signal.heard + tag->signal.heard;
        if(score <= best_score) continue;
        best = i;
        best_score = score;
    }
    put_first(uhf_worker, best);
}

// Put the strongest tag first. Returns whether it is clearly the closest, so that it must be
// the one that the user means.
static bool pick_closest_tag(UHFWorker* uhf_worker, uint32_t min_heard) {
    UHFNearTag* near = uhf_worker->near;
    size_t best = 0;
    for(size_t i = 1; i < uhf_worker->near_count; i++) {
        if(!near[i].signal.heard) continue;
        if(!near[best].signal.heard || near[i].signal.rssi_sum * near[best].signal.heard >
                                           near[best].signal.rssi_sum * near[i].signal.heard) {
            best = i;
        }
    }
    put_first(uhf_worker, best);
    const UHFNearTag closest = near[0];
    if(closest.signal.heard < min_heard) return false;
    for(size_t i = 1; i < uhf_worker->near_count; i++) {
        // Calling the closest one would call this one, too. For writing there is pick_by_tid.
        if(uhf_worker->state != UHFWorkerStateWriteSingle &&
           m100_select_matches(&closest.epc, &near[i].epc))
            return false;
        if(near[i].signal.heard && !is_closer(&closest.signal, &near[i].signal)) return false;
    }
    return true;
}

// Wait for a tag, and find out which one to write to: the only one, or unless it has to be
// alone, one that is much closer than the others. For reading, a good guess will do.
static UHFWorkerEvent find_near_tag(UHFWorker* uhf_worker, bool alone, UHFTag** uhf_tag) {
    const uint32_t look_ms = alone ? UHF_WORKER_ALONE_LOOK_MS : UHF_WORKER_WRITE_LOOK_MS;
    const bool reading = uhf_worker->state == UHFWorkerStateDetectSingle;
    const uint32_t look_max_ms = reading ? UHF_WORKER_READ_LOOK_MAX_MS :
                                           UHF_WORKER_WRITE_LOOK_MAX_MS;
    *uhf_tag = uhf_tag_alloc();
    uhf_worker->near_count = 0;
    uint32_t start = furi_get_tick();
    size_t answers = 0; // in a row
    bool too_many = false;
    bool found = false;
    set_link(uhf_worker);
    while(!found && !too_many && !uhf_worker_stopping(uhf_worker)) {
        UHFEpc epc;
        int8_t rssi;
        if(m100_single_poll(uhf_worker->module, &epc, &rssi) == M100SuccessResponse) {
            if(!uhf_worker->near_count) start = furi_get_tick();
            UHFNearTag* tag = add_near_tag(uhf_worker, &epc);
            if(tag) {
                tag->signal.rssi_sum += rssi;
                tag->signal.heard++;
                tag->link = uhf_worker->link;
            }
            too_many = (!tag && !reading) || (alone && uhf_worker->near_count > 1);
            answers++;
        } else {
            answers = 0;
        }
        // Each tag answers best on other channels, so don't stay for long
        if(answers % UHF_WORKER_WRITE_LOOK_ANSWERS == 0) change_link(uhf_worker);
        const uint32_t looked = furi_get_tick() - start;
        if(too_many || !uhf_worker->near_count || looked < furi_ms_to_ticks(look_ms)) continue;
        const bool last = looked >= furi_ms_to_ticks(look_max_ms);
        found =
            pick_closest_tag(uhf_worker, UHF_WORKER_WRITE_MIN_HEARD / (last || reading ? 2 : 1));
        if(found || !last) continue;
        // a weak signal, but there is nothing else around
        found = reading || uhf_worker->near_count == 1;
        if(reading) pick_likely_tag(uhf_worker);
        too_many = !found;
    }
    if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
    if(!found) return UHFWorkerEventManyTags;
    uhf_tag_set_epc_id(*uhf_tag, &uhf_worker->near[0].epc);
    uhf_worker->link = uhf_worker->near[0].link;
    return UHFWorkerEventSuccess;
}

UHFWorkerEvent read_single_card(UHFWorker* uhf_worker) {
    UHFTag* uhf_tag;
    UHFWorkerEvent event = find_near_tag(uhf_worker, false, &uhf_tag);
    if(event != UHFWorkerEventSuccess) {
        uhf_tag_free(uhf_tag);
        return event;
    }
    uhf_tag_wrapper_set_tag(uhf_worker->uhf_tag_wrapper, uhf_tag);
    bool all_read;
    return read_selected_banks(uhf_worker, uhf_tag, &all_read);
}

// Whether tags with different TIDs answer to the EPC in uhf_tag, like the original and its copy.
static bool has_twin(UHFWorker* uhf_worker, UHFTag* uhf_tag) {
    const uint32_t used_pwd = uhf_worker->module->access_pwd;
    uhf_worker->module->access_pwd = 0; // a wrong one closes the TID
    const UHFBank* tid = &uhf_tag->tid;
    const size_t tid_size = MIN(tid->size, (size_t)M100_TID_BYTES);
    bool twin = false;
    for(size_t i = 0; tid_size && !twin && i < UHF_WORKER_SAME_TID_READS; i++) {
        if(uhf_worker_stopping(uhf_worker)) break;
        const uint8_t* data;
        size_t size;
        if(m100_read_words(uhf_worker->module, uhf_tag, TIDBank, 0, tid_size / 2, &data, &size) ==
           M100SuccessResponse) {
            twin = memcmp(data, tid->data, size);
            keep_link(uhf_worker);
        } else {
            next_link(uhf_worker);
        }
    }
    uhf_worker->module->access_pwd = used_pwd;
    return twin;
}

// Ask a tag for the part of its TID with the serial number. Returns false if there is no answer.
static bool read_serial(UHFWorker* uhf_worker, UHFTag* uhf_tag, uint8_t* tid, UHFEpc* epc) {
    const uint8_t* data;
    size_t size;
    if(m100_read_words(uhf_worker->module, uhf_tag, TIDBank, 0, M100_TID_BYTES / 2, &data, &size) !=
       M100SuccessResponse) {
        next_link(uhf_worker);
        return false;
    }
    memcpy(tid, data, M100_TID_BYTES);
    m100_get_answered_epc(uhf_worker->module, epc);
    keep_link(uhf_worker);
    return true;
}

// Select a tag by its TID instead of the EPC, which others can share, and which this app changes.
// Makes sure by this many reads that no other one answers. That also has the others hear often enough that they
// aren't selected any more. Leaves its EPC in epc. Returns NoAnswer if there is no such tag, and
// ManyTags if several have this TID.
static UHFWorkerEvent select_by_tid(
    UHFWorker* uhf_worker,
    UHFTag* uhf_tag,
    const uint8_t* tid,
    size_t reads,
    UHFEpc* epc) {
    M100Module* module = uhf_worker->module;
    const uint32_t used_pwd = module->access_pwd;
    module->access_pwd = 0; // a wrong one closes the TID
    memmove(module->tid, tid, M100_TID_BYTES);
    module->tid_bits = M100_TID_BYTES * 8;
    UHFWorkerEvent event = UHFWorkerEventNoAnswer;
    size_t same = 0;
    if(!select_tag(uhf_worker, uhf_tag)) event = UHFWorkerEventAborted;
    for(size_t i = 0; event == UHFWorkerEventNoAnswer && i < UHF_WORKER_TID_TRIES; i++) {
        uint8_t answer[M100_TID_BYTES];
        UHFEpc now;
        if(uhf_worker_stopping(uhf_worker)) {
            event = UHFWorkerEventAborted;
        } else if(!read_serial(uhf_worker, uhf_tag, answer, &now)) {
            continue;
        } else if(memcmp(answer, module->tid, M100_TID_BYTES)) {
            same = 0; // it missed that it isn't selected any more
        } else if(
            same && (!uhf_epc_equal(epc, &now) ||
                     (uhf_worker->state == UHFWorkerStateSwitchPc && epc->pc != now.pc))) {
            // a full copy has the same TID, too, but not the PC, or there would be nothing to fix
            event = UHFWorkerEventManyTags;
        } else {
            *epc = now;
            if(++same == reads) event = UHFWorkerEventSuccess;
        }
    }
    module->access_pwd = used_pwd;
    return event;
}

// Go by the TID of the tag to write from here on. If several have the EPC in uhf_tag, that is the
// closest. Returns NoAnswer if it can't be selected like that, and ManyTags if there is no telling.
static UHFWorkerEvent pick_by_tid(UHFWorker* uhf_worker, UHFTag* uhf_tag) {
    M100Module* module = uhf_worker->module;
    struct {
        uint8_t tid[M100_TID_BYTES];
        UHFSignal signal;
    } tags[UHF_WORKER_TWINS_MAX] = {0};
    size_t count = 0;
    UHFEpc epc;
    const uint32_t used_pwd = module->access_pwd;
    module->access_pwd = 0; // a wrong one closes the TID
    const bool alone = uhf_worker->near_count == 1; // no other EPC was heard
    size_t reads = 0;
    for(size_t i = 0; i < UHF_WORKER_TID_TRIES; i++) {
        if(reads == (count > 1 ? UHF_WORKER_TWIN_READS : UHF_WORKER_LOOK_TWIN_READS)) break;
        // a weak tag would take long
        if(alone && count == 1 && i >= UHF_WORKER_LOOK_TWIN_READS) break;
        uint8_t tid[M100_TID_BYTES];
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        if(!read_serial(uhf_worker, uhf_tag, tid, &epc)) continue;
        reads++;
        size_t tag = 0;
        while(tag < count && memcmp(tags[tag].tid, tid, M100_TID_BYTES))
            tag++;
        if(tag == UHF_WORKER_TWINS_MAX) return UHFWorkerEventManyTags;
        if(tag == count) memcpy(tags[count++].tid, tid, M100_TID_BYTES);
    }
    module->access_pwd = used_pwd;
    if(!count) return UHFWorkerEventNoAnswer;
    size_t best = 0;
    for(size_t tag = 0; count > 1 && tag < count; tag++) {
        UHFSignal* signal = &tags[tag].signal;
        const UHFWorkerEvent event =
            select_by_tid(uhf_worker, uhf_tag, tags[tag].tid, UHF_WORKER_SAME_TID_READS, &epc);
        if(event == UHFWorkerEventNoAnswer) continue; // too far away
        if(event != UHFWorkerEventSuccess) return event;
        for(size_t i = 0; i < UHF_WORKER_TWIN_POLLS; i++) {
            int8_t rssi;
            if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
            // only the selected tag answers
            if(m100_single_poll(module, &epc, &rssi) == M100SuccessResponse) {
                signal->rssi_sum += rssi;
                signal->heard++;
            }
            if(i % UHF_WORKER_WRITE_LOOK_ANSWERS == 0) change_link(uhf_worker);
        }
        if(signal->heard &&
           (!tags[best].signal.heard || signal->rssi_sum * tags[best].signal.heard >
                                            tags[best].signal.rssi_sum * signal->heard)) {
            best = tag;
        }
    }
    for(size_t tag = 0; count > 1 && tag < count; tag++) {
        if(!tags[best].signal.heard) return UHFWorkerEventManyTags;
        if(tag != best && tags[tag].signal.heard &&
           !is_closer(&tags[best].signal, &tags[tag].signal)) {
            return UHFWorkerEventManyTags;
        }
    }
    reads = alone && count == 1 ? 1 : UHF_WORKER_SAME_TID_READS;
    const UHFWorkerEvent event = select_by_tid(uhf_worker, uhf_tag, tags[best].tid, reads, &epc);
    if(event == UHFWorkerEventNoAnswer && count > 1) return UHFWorkerEventManyTags;
    return event;
}

// Whether a write would change the part of the TID that a tag is selected by.
static bool changes_serial(UHFWorker* uhf_worker, const UHFTag* data, const UHFTag* uhf_tag) {
    return writes_bank(uhf_worker, data, WRITE_TID) && data->tid.size &&
           memcmp(data->tid.data, uhf_tag->tid.data, MIN(data->tid.size, (size_t)M100_TID_BYTES));
}

// Get ready to write to the tag that find_near_tag found. It takes the TID to tell it apart from
// tags with the same EPC, or one that starts the same.
static UHFWorkerEvent access_near_tag(UHFWorker* uhf_worker, const UHFTag* data, UHFTag* des) {
    if(!begin_access(uhf_worker) || !select_tag(uhf_worker, des)) return UHFWorkerEventAborted;
    read_old_bank(uhf_worker, des, TIDBank); // tells the chip, too
    if(des->tid.size >= M100_TID_BYTES && !changes_serial(uhf_worker, data, des)) {
        const UHFWorkerEvent event = pick_by_tid(uhf_worker, des);
        if(event == UHFWorkerEventSuccess &&
           memcmp(des->tid.data, uhf_worker->module->tid, M100_TID_BYTES)) {
            des->tid.size = 0; // that was another one's
            read_old_bank(uhf_worker, des, TIDBank);
            if(changes_serial(uhf_worker, data, des)) return UHFWorkerEventManyTags;
        }
        if(event != UHFWorkerEventNoAnswer) return event;
        uhf_worker->module->tid_bits = 0;
        if(!select_tag(uhf_worker, des)) return UHFWorkerEventAborted;
    }
    return calls_other(uhf_worker, &des->epc) || has_twin(uhf_worker, des) ?
               UHFWorkerEventManyTags :
               UHFWorkerEventSuccess;
}

// There is no telling which tag is meant by the signal. If the data to write was edited, it is the
// tag that the data came from, if that is around.
static UHFWorkerEvent access_edited_tag(UHFWorker* uhf_worker, const UHFTag* data, UHFTag* des) {
    if(!data->edited || data->edited & WRITE_TID || data->tid.size < M100_TID_BYTES) {
        return UHFWorkerEventManyTags;
    }
    if(!begin_access(uhf_worker)) return UHFWorkerEventAborted;
    const UHFWorkerEvent event =
        select_by_tid(uhf_worker, des, data->tid.data, UHF_WORKER_SAME_TID_READS, &des->epc);
    if(event == UHFWorkerEventSuccess) read_old_bank(uhf_worker, des, TIDBank);
    return event == UHFWorkerEventNoAnswer ? UHFWorkerEventManyTags : event;
}

// See what PC the tag that was just written ends up with. It may work that out from its User bank,
// and only once its power comes back.
static uint16_t get_new_pc(UHFWorker* uhf_worker, UHFTag* uhf_tag) {
    uint16_t pc = 0;
    uhf_worker->module->access_pwd = 0;
    if(!select_tag(uhf_worker, uhf_tag)) return 0;
    for(size_t i = 0; i < UHF_WORKER_NEW_PC_READS && !uhf_worker_stopping(uhf_worker); i++) {
        const uint8_t* data;
        size_t size;
        change_link(uhf_worker); // that also turns the field off for a moment
        if(m100_read_words(uhf_worker->module, uhf_tag, EPCBank, 1, 1, &data, &size) !=
           M100SuccessResponse) {
            continue;
        }
        const uint16_t old = pc;
        pc = data[0] << 8 | data[1];
        if(pc == old) return pc;
    }
    return 0;
}

// A Higgs 3 keeps an EPC of more than 96 bits at the end of its User bank, over what is there.
static void check_user_room(UHFWorker* uhf_worker, const UHFTag* from, UHFTag* des) {
    if(!(uhf_worker->written & ~uhf_worker->refused & WRITE_EPC) ||
       !uhf_tag_chip_is_higgs3(&des->tid) ||
       from->epc.size <= MAX(des->epc.size, (size_t)UHF_WORKER_HIGGS3_EPC_BYTES)) {
        return;
    }
    uhf_worker->user_cut = true;
    if(!(uhf_worker->written & WRITE_USER)) return;
    size_t size = from->user.size;
    while(size && !from->user.data[size - 1])
        size--;
    size = (size + 1) / 2 * 2; // what comes after that is empty
    change_link(uhf_worker); // the room changes when it powers up
    for(size_t i = 0; i < size; i += UHF_WORKER_MAX_BANK_WORDS / 2) {
        const size_t part = MIN(size - i, (size_t)UHF_WORKER_MAX_BANK_WORDS / 2);
        if(check_words(uhf_worker, des, UserBank, i / 2, from->user.data + i, part) ==
           WriteCheckDifferent) {
            uhf_worker->refused |= WRITE_USER;
            uhf_worker->too_big |= WRITE_USER;
            return;
        }
    }
}

UHFWorkerEvent write_single_card(UHFWorker* uhf_worker) {
    UHFTag* from = uhf_worker->uhf_tag_wrapper->uhf_tag;
    UHFTag* des;
    if(from == NULL) return UHFWorkerEventFail;
    uhf_worker->written = uhf_worker->refused = uhf_worker->too_big = uhf_worker->unheard = 0;
    uhf_worker->needs_pwd = uhf_worker->user_cut = false;
    uhf_worker->written_pc = 0;
    UHFWorkerEvent event = find_near_tag(uhf_worker, false, &des);
    if(event == UHFWorkerEventSuccess) event = access_near_tag(uhf_worker, from, des);
    if(event == UHFWorkerEventManyTags) event = access_edited_tag(uhf_worker, from, des);
    if(event == UHFWorkerEventSuccess) {
        UHFTag* data = uhf_tag_alloc();
        *data = *from;
        if(!uhf_worker_stopping(uhf_worker)) {
            // A bank that the tag refuses is no reason not to write the rest. The EPC goes
            // last: until then the tag answers to its old one. Unless that is a long one that takes
            // room from the User bank, and the tag answers to its TID.
            const bool epc_first =
                uhf_worker->module->tid_bits && uhf_tag_chip_is_higgs3(&des->tid) &&
                des->epc.size > MAX(from->epc.size, (size_t)UHF_WORKER_HIGGS3_EPC_BYTES);
            if(epc_first) {
                copy_bank(uhf_worker, WRITE_EPC, EPCBank, data, des);
                change_link(uhf_worker); // the room changes when it powers up
            }
            copy_bank(uhf_worker, WRITE_USER, UserBank, data, des);
            copy_bank(uhf_worker, WRITE_TID, TIDBank, data, des);
            copy_bank(uhf_worker, WRITE_RFU, RFUBank, data, des);
            // also a second time, or it may go on showing the PC for its old User data
            if(!(uhf_worker->refused & WRITE_EPC)) {
                copy_bank(uhf_worker, WRITE_EPC, EPCBank, data, des);
            }
            check_user_room(uhf_worker, from, des);
        }
        event = uhf_worker_stopping(uhf_worker) ? UHFWorkerEventAborted :
                !uhf_worker->refused            ? UHFWorkerEventSuccess :
                uhf_worker->needs_pwd           ? UHFWorkerEventLocked :
                                                  UHFWorkerEventFail;
        uhf_worker->written_tid = uhf_worker->written & WRITE_TID ? data->tid : des->tid;
        uhf_tag_free(data);
        uhf_worker->written_epc = uhf_worker->written & WRITE_EPC ? from->epc : des->epc;
        if(other_has_epc(uhf_worker, &uhf_worker->written_epc)) {
            uhf_worker->written_pc = 0; // that may have been the original's
        } else if(
            uhf_worker->written & (WRITE_EPC | WRITE_USER) &&
            !(uhf_worker->written & uhf_worker->refused & WRITE_EPC)) { // not a mix of two
            const UHFEpc old_epc = des->epc;
            des->epc = uhf_worker->written_epc;
            const uint16_t new_pc = get_new_pc(uhf_worker, des);
            if(new_pc || !(uhf_worker->written & WRITE_EPC)) uhf_worker->written_pc = new_pc;
            des->epc = old_epc;
        }
        if(uhf_worker_stopping(uhf_worker)) event = UHFWorkerEventAborted;
        // a multi-read may still have the old data
        uhf_tag_list_set_unread(uhf_worker->tag_list, &des->epc);
        uhf_tag_list_set_unread(uhf_worker->tag_list, &from->epc);
    }
    if(des) uhf_tag_free(des);
    return event;
}

// The same for a tag without a serial number in its TID, which has to be the only one around.
static UHFWorkerEvent access_lone_tag(UHFWorker* uhf_worker) {
    UHFTag* current = uhf_worker->uhf_tag_wrapper->uhf_tag;
    UHFTag* uhf_tag;
    UHFWorkerEvent event = find_near_tag(uhf_worker, true, &uhf_tag);
    if(event == UHFWorkerEventSuccess) {
        if(!uhf_epc_equal(&uhf_tag->epc, &current->epc)) {
            event = UHFWorkerEventWrongTag;
        } else if(!begin_access(uhf_worker) || !select_tag(uhf_worker, current)) {
            event = UHFWorkerEventAborted;
        }
        set_link(uhf_worker);
    }
    if(uhf_tag) uhf_tag_free(uhf_tag);
    return event;
}

// Whether another tag than the current one is around.
static bool hears_other(UHFWorker* uhf_worker, UHFTag* current, const uint8_t* tid) {
    uhf_worker->module->tid_bits = 0;
    end_access(uhf_worker);
    bool other = false;
    bool same_epc = false;
    for(size_t i = 0; !other && i < UHF_WORKER_CHECK_TRIES; i++) {
        if(uhf_worker_stopping(uhf_worker)) return false;
        UHFEpc heard;
        change_link(uhf_worker);
        if(m100_single_poll(uhf_worker->module, &heard, NULL) != M100SuccessResponse) continue;
        other = !uhf_epc_equal(&heard, &current->epc);
        same_epc = true;
    }
    if(other || !same_epc) return other;
    // a copy, or is it just hard to reach?
    if(!begin_access(uhf_worker) || !select_tag(uhf_worker, current)) return false;
    uhf_worker->module->access_pwd = 0;
    for(size_t i = 0; !other && i < UHF_WORKER_CHECK_TRIES; i++) {
        uint8_t answer[M100_TID_BYTES];
        UHFEpc epc;
        if(uhf_worker_stopping(uhf_worker)) return false;
        other = read_serial(uhf_worker, current, answer, &epc) &&
                memcmp(answer, tid, M100_TID_BYTES);
    }
    return other;
}

// Wait for the current tag, and get ready to change it. Goes by the TID, so it doesn't matter
// what else is around, or if its EPC has changed.
static UHFWorkerEvent access_current_tag(UHFWorker* uhf_worker, const UHFBank* tid) {
    if(tid->size < M100_TID_BYTES) return access_lone_tag(uhf_worker);
    UHFTag* current = uhf_worker->uhf_tag_wrapper->uhf_tag;
    while(true) {
        if(!begin_access(uhf_worker)) return UHFWorkerEventAborted;
        UHFEpc epc = {0};
        const UHFWorkerEvent event =
            select_by_tid(uhf_worker, current, tid->data, UHF_WORKER_SAME_TID_READS, &epc);
        if(event != UHFWorkerEventNoAnswer || epc.pc) return event; // it did answer, but rarely
        if(hears_other(uhf_worker, current, tid->data)) return UHFWorkerEventWrongTag;
    }
}

// The same for what can't be undone, or changes who can write to it: copies of a tag look like
// one, except for the TID. Leaves the access password off.
static UHFWorkerEvent access_only_tag(UHFWorker* uhf_worker, const UHFBank* tid) {
    UHFWorkerEvent event = access_current_tag(uhf_worker, tid);
    if(event != UHFWorkerEventSuccess) return event;
    if(!tid->size) return UHFWorkerEventNoAnswer; // a weak signal cut the read short
    UHFTag* uhf_tag = uhf_worker->uhf_tag_wrapper->uhf_tag;
    uhf_worker->module->access_pwd = 0; // a wrong one closes the TID
    if(uhf_worker->module->tid_bits) return event;
    size_t silent = 0;
    for(size_t same = 0; same < UHF_WORKER_SAME_TID_READS;) {
        WriteCheck check = check_words(uhf_worker, uhf_tag, TIDBank, 0, tid->data, tid->size);
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        if(check == WriteCheckSame) {
            same++;
        } else if(check != WriteCheckNoAnswer) {
            return UHFWorkerEventWrongTag;
        } else if(++silent > UHF_WORKER_SAME_TID_READS) {
            return UHFWorkerEventNoAnswer;
        }
    }
    return UHFWorkerEventSuccess;
}

// Read words of the current tag, for as long as it takes. Returns Success, MemoryLocked or
// MemoryOverrun as the tag says, AccessDenied for a wrong password, or EmptyResponse when stopped.
static M100ResponseType
    ask_words(UHFWorker* uhf_worker, BankType bank, uint16_t address, uint8_t* out, size_t size) {
    M100Module* module = uhf_worker->module;
    size_t refusals = 0;
    uint8_t denials = 0;
    while(!uhf_worker_stopping(uhf_worker)) {
        const uint8_t* data;
        size_t data_size;
        M100ResponseType status = m100_read_words(
            module,
            uhf_worker->uhf_tag_wrapper->uhf_tag,
            bank,
            address,
            size / 2,
            &data,
            &data_size);
        if(status == M100SuccessResponse) {
            memcpy(out, data, size);
            keep_link(uhf_worker);
            return status;
        }
        if(tag_refused(status)) {
            keep_link(uhf_worker); // it does hear us
            if(++refusals >= UHF_WORKER_READ_REFUSALS) return status;
            continue;
        }
        if(password_denied(uhf_worker, status, &denials) && !module->access_pwd) return status;
        next_link(uhf_worker);
    }
    return M100EmptyResponse;
}

// Kill the current tag, if it is the only one around. A tag that gets a wrong password goes
// silent for a moment, a killed one for good. On Fail, kill_fail has the reason.
static UHFWorkerEvent kill_tag(UHFWorker* uhf_worker) {
    UHFWorkerEvent event = access_only_tag(uhf_worker, &uhf_worker->uhf_tag_wrapper->uhf_tag->tid);
    if(event != UHFWorkerEventSuccess) return event;
    UHFTag* uhf_tag = uhf_worker->uhf_tag_wrapper->uhf_tag;
    M100Module* module = uhf_worker->module;
    // Most tags show their password. Otherwise a wrong one can't be told from a weak signal.
    uint8_t data[UHF_PASSWORD_BYTES];
    const bool shown = ask_words(uhf_worker, RFUBank, 0, data, sizeof(data)) ==
                       M100SuccessResponse;
    if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
    const uint32_t pwd = shown ? uhf_pwd_to_number(data) : uhf_worker->kill_pwd;
    if(!pwd || pwd != uhf_worker->kill_pwd) {
        uhf_worker->kill_fail = pwd ? UHFKillWrongPassword : UHFKillNoPassword;
        return UHFWorkerEventFail;
    }
    uhf_worker->kill_fail = shown ? UHFKillTooWeak : UHFKillUnsure;
    for(size_t round = 0; round < (shown ? UHF_WORKER_KILL_ROUNDS : 1); round++) {
        for(size_t i = 0; i < UHF_WORKER_KILL_TRIES && !uhf_worker_stopping(uhf_worker); i++) {
            set_write_link(uhf_worker);
            uhf_worker->changes_tag = true;
            M100ResponseType status = m100_kill(module, uhf_tag, uhf_worker->kill_pwd);
            if(status == M100SuccessResponse) return UHFWorkerEventSuccess;
            if(tag_refused(status)) {
                uhf_worker->kill_fail = UHFKillRefused;
                return UHFWorkerEventFail;
            }
            next_write_link(uhf_worker);
        }
        // is it still there, or did the answer to the kill get lost?
        uint8_t pc[] = {uhf_tag->epc.pc >> 8, uhf_tag->epc.pc & 0xFF};
        const WriteCheck check = check_words(uhf_worker, uhf_tag, EPCBank, 1, pc, sizeof(pc));
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        if(check == WriteCheckNoAnswer) return UHFWorkerEventNoAnswer;
    }
    return UHFWorkerEventFail;
}

// Find out the current tag's access password. If it doesn't show it, that is the user's one.
// Returns false when stopped.
static bool get_tag_pwd(UHFWorker* uhf_worker, uint32_t* pwd, bool* hidden) {
    uint8_t data[UHF_PASSWORD_BYTES] = {0};
    uhf_worker->module->access_pwd = 0;
    M100ResponseType status =
        ask_words(uhf_worker, RFUBank, UHF_WORKER_ACCESS_PWD_WORD, data, sizeof(data));
    *hidden = status == M100MemoryLocked;
    *pwd = *hidden ? uhf_worker->access_pwd : uhf_pwd_to_number(data);
    return !uhf_worker_stopping(uhf_worker);
}

// Make sure that a word of the current tag is what it was, for as long as it takes, and for a
// moment even when stopped. If that was too short, not_put_back tells what it was. The password
// is the one that changing it took.
static void
    put_back(UHFWorker* uhf_worker, uint32_t pwd, BankType bank, uint16_t address, uint16_t word) {
    M100Module* module = uhf_worker->module;
    UHFTag* uhf_tag = uhf_worker->uhf_tag_wrapper->uhf_tag;
    uint32_t deadline = 0;
    while(true) {
        const uint32_t now = furi_get_tick();
        if(!uhf_worker_stopping(uhf_worker) || !deadline) {
            deadline = now + furi_ms_to_ticks(UHF_WORKER_PUT_BACK_MS);
        } else if(now >= deadline) {
            uhf_worker->not_put_back = true;
            uhf_worker->changed_bank = bank;
            uhf_worker->changed_address = address;
            uhf_worker->changed_from = word;
            return;
        }
        const uint8_t* data;
        size_t size;
        set_link(uhf_worker);
        module->access_pwd = 0; // a wrong one closes it
        if(m100_read_words(module, uhf_tag, bank, address, 1, &data, &size) !=
           M100SuccessResponse) {
            next_link(uhf_worker);
            continue;
        }
        keep_link(uhf_worker);
        const uint16_t own = bank == EPCBank ? UHF_PC_UMI : 0; // the tag may set that itself
        if(!(((data[0] << 8 | data[1]) ^ word) & ~own)) return;
        set_write_link(uhf_worker);
        module->access_pwd = pwd;
        if(m100_write_word(module, uhf_tag, bank, address, word) == M100SuccessResponse) {
            keep_write_link(uhf_worker);
        } else {
            next_write_link(uhf_worker);
        }
    }
}

// Write another word to the current tag, for as long as it takes. Returns what ask_words does, and
// whether the tag may have the new word now. NoTagResponse if it still can be read, and is what it
// was: then there is no telling if the tag doesn't take the word, or didn't get enough power.
static M100ResponseType change_word(
    UHFWorker* uhf_worker,
    BankType bank,
    uint16_t address,
    uint16_t word,
    bool* maybe_changed) {
    M100Module* module = uhf_worker->module;
    size_t refusals = 0, locked = 0, silent = 0, unheard = 0;
    uint8_t denials = 0;
    while(!uhf_worker_stopping(uhf_worker)) {
        set_write_link(uhf_worker);
        M100ResponseType status =
            m100_write_word(module, uhf_worker->uhf_tag_wrapper->uhf_tag, bank, address, word);
        if(status == M100SuccessResponse) {
            *maybe_changed = true;
            keep_write_link(uhf_worker);
            return status;
        }
        if(write_denied(uhf_worker, uhf_worker->uhf_tag_wrapper->uhf_tag, status, &denials)) {
            if(!module->access_pwd) return status;
            change_write_link(uhf_worker);
        } else if(status == M100MemoryLocked) {
            // That isn't about too little power, so there is no need to try others
            if(++locked >= UHF_WORKER_LOCKED_ANSWERS) return status;
            keep_write_link(uhf_worker);
        } else if(tag_refused(status)) {
            // The word is there, so whatever reason it gives, it doesn't let us
            if(++refusals >= UHF_WORKER_WRITE_MAX_REFUSALS) return M100MemoryLocked;
            change_write_link(uhf_worker);
        } else {
            *maybe_changed = true; // the answer may have got lost
            next_write_link(uhf_worker);
            silent = status == M100LowPower ? 0 : silent + 1;
            if(silent < UHF_WORKER_WRITE_CHECK_MISSES) continue;
            silent = 0;
            const uint8_t* data;
            size_t size;
            set_link(uhf_worker);
            if(m100_read_words(
                   module, uhf_worker->uhf_tag_wrapper->uhf_tag, bank, address, 1, &data, &size) !=
               M100SuccessResponse) {
                next_link(uhf_worker);
                continue;
            }
            keep_link(uhf_worker);
            // in the RFU bank it was that before, too
            if(bank != RFUBank && (data[0] << 8 | data[1]) == word) return M100SuccessResponse;
            // the others try something else then, or the same once more
            const bool go_on = uhf_worker->state == UHFWorkerStateCheckWritable && !locked &&
                               !uhf_worker->has_unheard;
            if(++unheard < (go_on ? UHF_WORKER_WRITE_MAX_UNHEARD : UHF_WORKER_MAX_UNHEARD)) {
                continue;
            }
            uhf_worker->has_unheard |= !locked;
            return locked ? M100MemoryLocked : M100NoTagResponse;
        }
    }
    return M100EmptyResponse;
}

// Find out if the current tag lets a bank be written. Some tags say yes to what is there already
// even if the bank is locked, so this changes one bit, and then puts it back. For the EPC bank it
// is the last one of the PC: a Higgs 3 doesn't take another UMI bit. The passwords can only be
// read if they can be written, so they stay as they are. Returns what change_word does.
static M100ResponseType try_write(UHFWorker* uhf_worker, BankType bank) {
    M100Module* module = uhf_worker->module;
    const uint32_t pwd = module->access_pwd;
    const size_t tid_words = uhf_worker->uhf_tag_wrapper->uhf_tag->tid.size / 2;
    const uint16_t address = bank == EPCBank ? 1 : // the PC
                                 bank == TIDBank ? (tid_words ? tid_words : 4) - 1 :
                                                   0;
    const uint16_t flip = bank == RFUBank ? 0 : 1;
    uint8_t data[2];
    M100ResponseType status = ask_words(uhf_worker, bank, address, data, sizeof(data));
    if(status != M100SuccessResponse) return status;
    const uint16_t word = data[0] << 8 | data[1];
    bool maybe_changed = false;
    uhf_worker->check_step |= 1; // stays there if this is the second time, with the password
    status = change_word(uhf_worker, bank, address, word ^ flip, &maybe_changed);
    uhf_worker->check_step |= 2;
    if(!flip || !maybe_changed) return status;
    if(status == M100SuccessResponse && bank != EPCBank) {
        // some tags say yes and change nothing
        status = ask_words(uhf_worker, bank, address, data, sizeof(data));
        if(status == M100SuccessResponse && (data[0] << 8 | data[1]) == word) {
            return M100MemoryLocked;
        }
    }
    put_back(uhf_worker, pwd, bank, address, word);
    return status;
}

// Find out which banks of the current tag can be written, and whether that takes the password.
// The check flips the last bit of a short TID. Leave that out of what the tag is selected by, or
// select by all of it again. Returns ManyTags if there is a tag around with only that bit different.
static UHFWorkerEvent select_without_last_bit(UHFWorker* uhf_worker, bool without) {
    M100Module* module = uhf_worker->module;
    UHFTag* uhf_tag = uhf_worker->uhf_tag_wrapper->uhf_tag;
    if(!module->tid_bits || uhf_tag->tid.size > M100_TID_BYTES) return UHFWorkerEventSuccess;
    module->access_pwd = 0;
    module->tid_bits = M100_TID_BYTES * 8 - without;
    if(!select_tag(uhf_worker, uhf_tag)) return UHFWorkerEventAborted;
    for(size_t same = 0; without && same < UHF_WORKER_SAME_TID_READS;) {
        uint8_t tid[M100_TID_BYTES];
        UHFEpc epc;
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        if(!read_serial(uhf_worker, uhf_tag, tid, &epc)) continue;
        if(memcmp(tid, module->tid, M100_TID_BYTES)) return UHFWorkerEventManyTags;
        same++;
    }
    return UHFWorkerEventSuccess;
}

// Find out if a bank of the current tag is now as the lock action wants it. That tries to write it,
// like the writable check. If it is open, there is no telling whether that is for good. Returns
// Success, Fail, or NoAnswer if it can't be told.
static UHFWorkerEvent check_lock(UHFWorker* uhf_worker, WriteMask mask) {
    M100Module* module = uhf_worker->module;
    const uint32_t pwd = module->access_pwd;
    const M100LockAction action = uhf_worker->lock_action;
    const BankType bank = mask == WRITE_USER ? UserBank :
                          mask == WRITE_TID  ? TIDBank :
                          mask == WRITE_EPC  ? EPCBank :
                                               RFUBank;
    M100ResponseType status = M100EmptyResponse;
    if(bank != TIDBank || select_without_last_bit(uhf_worker, true) == UHFWorkerEventSuccess) {
        module->access_pwd = action == M100LockForever ? pwd : 0;
        uint8_t data[UHF_PASSWORD_BYTES];
        // the passwords can only be read if they can be written
        status = bank == RFUBank ?
                     ask_words(uhf_worker, bank, UHF_WORKER_ACCESS_PWD_WORD, data, sizeof(data)) :
                     try_write(uhf_worker, bank);
    }
    if(bank == TIDBank) select_without_last_bit(uhf_worker, false);
    module->access_pwd = pwd;
    if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
    const bool opens = action == M100LockOpen || action == M100LockOpenForever;
    return status == (opens ? M100SuccessResponse : M100MemoryLocked) ? UHFWorkerEventSuccess :
           status == M100NoTagResponse                                ? UHFWorkerEventNoAnswer :
                                                                        UHFWorkerEventFail;
}

// Change the lock of one bank, for as long as it takes. A lost answer does no harm, as doing it
// twice is the same as once. The password has to be the right one. Returns Success also if the tag
// refused, and NoAnswer if there is no telling.
static UHFWorkerEvent lock_bank(UHFWorker* uhf_worker, WriteMask bank) {
    M100Module* module = uhf_worker->module;
    const bool opens_forever = uhf_worker->lock_action == M100LockOpenForever;
    size_t refusals = 0, silent = 0, checks = 0;
    // That it is open for good can't be checked, so make sure that the tag gets it
    size_t max_silent = UHF_WORKER_LOCK_CHECK_MISSES * (opens_forever ? 8 : 1);
    while(!uhf_worker_stopping(uhf_worker)) {
        set_write_link(uhf_worker);
        uhf_worker->lock_tried |= bank;
        M100ResponseType status =
            m100_lock(module, uhf_worker->uhf_tag_wrapper->uhf_tag, bank, uhf_worker->lock_action);
        if(status == M100SuccessResponse) {
            keep_write_link(uhf_worker);
            uhf_worker->written |= bank;
            return UHFWorkerEventSuccess;
        }
        if(tag_refused(status)) {
            // it can also say no because of too little power
            if(++refusals >= UHF_WORKER_WRITE_MAX_REFUSALS) {
                uhf_worker->refused |= bank;
                uhf_worker->lock_tried &= ~bank;
                return UHFWorkerEventSuccess;
            }
            change_write_link(uhf_worker);
        } else {
            // A Higgs 3 does what it is told, but the module never hears its answer. So stay here,
            // and only look for a better channel if the lock turns out not to have worked. Then
            // try it more often, as looking takes a lot longer than that.
            silent = status == M100LowPower ? 0 : silent + 1;
            const bool denied = status ==
                                M100AccessDenied; // a bad signal, as the password is right
            if(!silent || checks || denied || opens_forever) next_write_link(uhf_worker);
            if(silent < max_silent) continue;
            silent = 0;
            max_silent *= 2;
            const UHFWorkerEvent event = check_lock(uhf_worker, bank);
            if(event == UHFWorkerEventAborted) return event;
            if(event != UHFWorkerEventSuccess) {
                if(++checks < UHF_WORKER_LOCK_MAX_CHECKS) continue;
                if(event == UHFWorkerEventNoAnswer) return event;
                uhf_worker->refused |= bank;
                uhf_worker->lock_tried &= ~bank;
                return UHFWorkerEventSuccess;
            }
            keep_write_link(uhf_worker);
            uhf_worker->written |= bank;
            uhf_worker->lock_unsure |= opens_forever;
            return event;
        }
    }
    return UHFWorkerEventAborted;
}

// Lock or unlock banks of the current tag, if it is the only one around. That takes its access
// password. A tag without one does whatever anybody says, so a lock would be of no use.
static UHFWorkerEvent lock_tag(UHFWorker* uhf_worker) {
    uhf_worker->written = uhf_worker->refused = 0;
    uhf_worker->not_put_back = uhf_worker->lock_unsure = false;
    UHFWorkerEvent event = access_only_tag(uhf_worker, &uhf_worker->uhf_tag_wrapper->uhf_tag->tid);
    if(event != UHFWorkerEventSuccess) return event;
    bool hidden;
    if(!get_tag_pwd(uhf_worker, &uhf_worker->lock_pwd, &hidden)) return UHFWorkerEventAborted;
    if(!uhf_worker->lock_pwd) {
        if(hidden) return UHFWorkerEventLocked;
        if(uhf_worker->lock_action == M100LockWithPassword) return UHFWorkerEventNoPassword;
    }
    uhf_worker->module->access_pwd = uhf_worker->lock_pwd;
    if(hidden) {
        // Is it the right one? With that, the tag shows it, or says that it is locked for good.
        uint8_t data[UHF_PASSWORD_BYTES];
        if(ask_words(uhf_worker, RFUBank, UHF_WORKER_ACCESS_PWD_WORD, data, sizeof(data)) ==
           M100AccessDenied) {
            return UHFWorkerEventLocked;
        }
        uhf_worker->module->access_pwd = uhf_worker->lock_pwd;
    }
    static const WriteMask banks[] = {WRITE_USER, WRITE_TID, WRITE_EPC, WRITE_RFU};
    for(size_t i = 0; i < COUNT_OF(banks); i++) {
        if(!(uhf_worker->lock_banks & banks[i])) continue;
        event = lock_bank(uhf_worker, banks[i]);
        if(event != UHFWorkerEventSuccess) return event;
    }
    return uhf_worker->refused ? UHFWorkerEventFail : UHFWorkerEventSuccess;
}

static UHFWorkerEvent check_writable(UHFWorker* uhf_worker) {
    uhf_worker->not_put_back = false;
    UHFWorkerEvent event = access_only_tag(uhf_worker, &uhf_worker->uhf_tag_wrapper->uhf_tag->tid);
    if(event != UHFWorkerEventSuccess) return event;
    uint32_t pwd;
    bool hidden;
    if(!get_tag_pwd(uhf_worker, &pwd, &hidden)) return UHFWorkerEventAborted;
    static const BankType banks[UHF_CHECK_BANKS] = {EPCBank, TIDBank, UserBank, RFUBank};
    for(size_t i = 0; i < COUNT_OF(banks); i++) {
        uhf_worker->check_step = (i + 1) * UHF_CHECK_STEPS;
        if(banks[i] == TIDBank) event = select_without_last_bit(uhf_worker, true);
        if(banks[i] == UserBank) event = select_without_last_bit(uhf_worker, false);
        if(event != UHFWorkerEventSuccess) return event;
        uhf_worker->module->access_pwd = 0;
        M100ResponseType status = try_write(uhf_worker, banks[i]);
        UHFWritable writable = status == M100SuccessResponse ? UHFWritableYes :
                               status == M100MemoryOverrun   ? UHFWritableNoBank :
                               status == M100NoTagResponse   ? UHFWritableUnheard :
                               hidden                        ? UHFWritableUnknown :
                                                               UHFWritableNo;
        if((status == M100MemoryLocked || status == M100NoTagResponse) && pwd) {
            uhf_worker->module->access_pwd = pwd;
            status = try_write(uhf_worker, banks[i]);
            writable = status == M100SuccessResponse ? UHFWritableWithPassword :
                       status == M100MemoryLocked    ? UHFWritableNo :
                       status == M100NoTagResponse   ? UHFWritableUnheard :
                                                       UHFWritableUnknown;
        }
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        uhf_worker->writable[i] = writable;
    }
    return UHFWorkerEventSuccess;
}

// Read the current tag's CRC and PC. Returns false when stopped.
static bool ask_pc(UHFWorker* uhf_worker, UHFEpc* epc) {
    uint8_t data[4];
    if(ask_words(uhf_worker, EPCBank, 0, data, sizeof(data)) != M100SuccessResponse) return false;
    epc->crc = data[0] << 8 | data[1];
    epc->pc = data[2] << 8 | data[3];
    return true;
}

// Whether the current tag shows the UMI bit that we want now, also after losing its power
static bool has_wanted_umi(UHFWorker* uhf_worker, UHFEpc* epc) {
    size_t same = 0;
    uhf_worker->module->access_pwd = 0;
    for(size_t i = 0; i < UHF_WORKER_NEW_PC_READS && ask_pc(uhf_worker, epc); i++) {
        same = (epc->pc & UHF_PC_UMI) == uhf_worker->wanted_umi ? same + 1 : 0;
        if(same == 2) return true;
        change_link(uhf_worker); // that also turns the field off for a moment
    }
    return false;
}

// Change a word without the password if possible, or else with it. Leaves *pwd as what it took.
static M100ResponseType change_locked_word(
    UHFWorker* uhf_worker,
    uint32_t* pwd,
    BankType bank,
    uint16_t address,
    uint16_t word,
    bool* maybe_changed) {
    uhf_worker->module->access_pwd = 0;
    M100ResponseType status = change_word(uhf_worker, bank, address, word, maybe_changed);
    if(status == M100MemoryLocked && *pwd) {
        uhf_worker->module->access_pwd = *pwd;
        return change_word(uhf_worker, bank, address, word, maybe_changed);
    }
    *pwd = 0;
    return status;
}

// Have the tag show the UMI bit that we want by changing its first User word. That is put back
// if it doesn't help.
static UHFWorkerEvent switch_umi_word(UHFWorker* uhf_worker, uint32_t pwd, UHFEpc* epc) {
    uint8_t data[2];
    uhf_worker->module->access_pwd = 0;
    M100ResponseType status = ask_words(uhf_worker, UserBank, 0, data, sizeof(data));
    if(status == M100MemoryLocked) return UHFWorkerEventLocked;
    if(status != M100SuccessResponse) return UHFWorkerEventFail; // no User bank
    const uint16_t old = data[0] << 8 | data[1];
    // Turning it off keeps as much of the word as the tag allows
    const uint16_t words[] = {
        uhf_worker->wanted_umi ? old | UHF_WORKER_UMI_WORD_MARK : old & ~UHF_WORKER_UMI_WORD_BITS,
        uhf_worker->wanted_umi ? old | UHF_WORKER_UMI_WORD_MARK : 0,
    };
    uint16_t now = old;
    bool maybe_changed = false;
    for(size_t i = 0; i < COUNT_OF(words); i++) {
        if(words[i] == now) continue;
        now = words[i];
        status = change_locked_word(uhf_worker, &pwd, UserBank, 0, now, &maybe_changed);
        if(status != M100SuccessResponse) break;
        if(has_wanted_umi(uhf_worker, epc)) {
            uhf_worker->old_user_word = old;
            uhf_worker->new_user_word = now;
            return UHFWorkerEventSuccess;
        }
    }
    if(maybe_changed) put_back(uhf_worker, pwd, UserBank, 0, old);
    return status == M100SuccessResponse || status == M100EmptyResponse ? UHFWorkerEventFail :
           status == M100NoTagResponse                                  ? UHFWorkerEventNoAnswer :
                                                                          UHFWorkerEventLocked;
}

// Have the tag that was just written show the UMI bit that we want in its PC, like a
// PC of 3400 instead of 3000. A few tags keep the bit as it is written. Most work it out from
// their User bank, and with some it never changes.
static UHFWorkerEvent switch_current_pc(UHFWorker* uhf_worker) {
    uhf_worker->not_put_back = uhf_worker->maybe_switched = false;
    uhf_worker->old_user_word = uhf_worker->new_user_word = 0;
    UHFTag* current = uhf_worker->uhf_tag_wrapper->uhf_tag;
    // the original may be around, and mostly nothing else tells them apart
    UHFWorkerEvent event = access_only_tag(uhf_worker, &uhf_worker->written_tid);
    if(event != UHFWorkerEventSuccess) return event;
    uint32_t pwd;
    bool hidden;
    UHFEpc epc = current->epc;
    if(!get_tag_pwd(uhf_worker, &pwd, &hidden)) return UHFWorkerEventAborted;
    uhf_worker->module->access_pwd = 0;
    uint16_t old_pc = 0;
    // by the TID, all of its answers had the same PC already
    const size_t reads = uhf_worker->module->tid_bits ? 1 : UHF_WORKER_SAME_PC_READS;
    for(size_t i = 0; i < reads; i++) {
        if(!ask_pc(uhf_worker, &epc)) {
            return uhf_worker_stopping(uhf_worker) ? UHFWorkerEventAborted : UHFWorkerEventFail;
        }
        // a full copy has the same TID, too, but not the PC, or there would be nothing to do
        if(i && epc.pc != old_pc) return UHFWorkerEventManyTags;
        old_pc = epc.pc;
    }
    if((epc.pc & UHF_PC_UMI) == uhf_worker->wanted_umi) {
        return UHFWorkerEventSamePc; // that may well be the original
    }
    // A Higgs 3 never takes the bit in the PC itself. Another chip could have a copy of its TID.
    const bool user_first = uhf_tag_chip_is_higgs3(&uhf_worker->written_tid);
    event = UHFWorkerEventFail;
    if(user_first) event = switch_umi_word(uhf_worker, pwd, &epc);
    bool locked = false;
    if(event == UHFWorkerEventFail && !uhf_worker_stopping(uhf_worker)) {
        uint32_t epc_pwd = pwd;
        M100ResponseType status = change_locked_word(
            uhf_worker, &epc_pwd, EPCBank, 1, old_pc ^ UHF_PC_UMI, &uhf_worker->maybe_switched);
        locked = status == M100MemoryLocked || status == M100AccessDenied;
        if(status != M100NoTagResponse && has_wanted_umi(uhf_worker, &epc)) {
            event = UHFWorkerEventSuccess;
        } else if(!user_first) {
            event = switch_umi_word(uhf_worker, pwd, &epc);
        }
    }
    if(event != UHFWorkerEventSuccess && uhf_worker_stopping(uhf_worker)) {
        return UHFWorkerEventAborted;
    }
    uhf_worker->maybe_switched = event == UHFWorkerEventSuccess;
    if(event == UHFWorkerEventFail && locked) event = UHFWorkerEventLocked;
    if(event != UHFWorkerEventSuccess) return event;
    uhf_worker->written_pc = epc.pc;
    uhf_tag_list_set_unread(uhf_worker->tag_list, &epc); // a multi-read may have the old data
    return UHFWorkerEventSuccess;
}

static UHFWorkerEvent switch_pc(UHFWorker* uhf_worker) {
    // a tag without a new EPC still answers to its own
    UHFTag* current = uhf_worker->uhf_tag_wrapper->uhf_tag;
    const UHFEpc epc = current->epc;
    current->epc = uhf_worker->written_epc;
    const UHFWorkerEvent event = switch_current_pc(uhf_worker);
    current->epc = epc;
    return event;
}

// Reading word 4 of the RFU bank lights the LED of some Kiloway tags, so keep doing that.
// The callback tells whenever the tag starts (Success) or stops (Fail) answering.
static UHFWorkerEvent flash_led(UHFWorker* uhf_worker) {
    if(!begin_access(uhf_worker) ||
       !select_tag(uhf_worker, uhf_worker->uhf_tag_wrapper->uhf_tag)) {
        return UHFWorkerEventAborted;
    }
    bool answering = false;
    size_t misses = 0;
    set_link(uhf_worker);
    while(!uhf_worker_stopping(uhf_worker)) {
        const uint8_t* data;
        size_t size;
        M100ResponseType status = m100_read_words(
            uhf_worker->module,
            uhf_worker->uhf_tag_wrapper->uhf_tag,
            RFUBank,
            UHF_WORKER_LED_WORD,
            1,
            &data,
            &size);
        password_denied(uhf_worker, status, &uhf_worker->denials);
        bool answered = status == M100SuccessResponse || tag_refused(status);
        misses = answered ? 0 : misses + 1;
        if(answered) {
            keep_link(uhf_worker);
        } else {
            next_link(uhf_worker);
        }
        if(answered != answering && (answered || misses >= UHF_WORKER_LED_MAX_MISSES)) {
            answering = answered;
            uhf_worker->callback(
                answering ? UHFWorkerEventSuccess : UHFWorkerEventFail, uhf_worker->ctx);
        }
    }
    return UHFWorkerEventAborted;
}

// Read words of the current tag, trying again a few times.
static bool read_words(
    UHFWorker* uhf_worker,
    BankType bank,
    uint16_t address,
    uint16_t* words,
    size_t count) {
    for(size_t i = 0; i < UHF_WORKER_SENSOR_TRIES && !uhf_worker_stopping(uhf_worker); i++) {
        const uint8_t* data;
        size_t size;
        M100ResponseType status = m100_read_words(
            uhf_worker->module,
            uhf_worker->uhf_tag_wrapper->uhf_tag,
            bank,
            address,
            count,
            &data,
            &size);
        password_denied(uhf_worker, status, &uhf_worker->denials);
        if(status != M100SuccessResponse || size < count * 2) {
            next_link(uhf_worker);
            continue;
        }
        keep_link(uhf_worker);
        for(size_t word = 0; word < count; word++) {
            words[word] = data[word * 2] << 8 | data[word * 2 + 1];
        }
        return true;
    }
    return false;
}

// Temperature of an NMV2D, following the maker's application note AN202101: read the
// calibration words, have the tag do some writes to set up its power supply, then average
// a number of sensor readings without the lowest and highest.
static UHFWorkerEvent read_temperature(UHFWorker* uhf_worker) {
    UHFWorkerEvent event =
        access_current_tag(uhf_worker, &uhf_worker->uhf_tag_wrapper->uhf_tag->tid);
    if(event != UHFWorkerEventSuccess) return event;
    uint16_t calibration[3];
    uint16_t first_word;
    if(!read_words(uhf_worker, UserBank, UHF_WORKER_SENSOR_CALIBRATION, calibration, 3) ||
       !read_words(uhf_worker, UserBank, 0, &first_word, 1)) {
        return UHFWorkerEventFail;
    }
    // The note writes zeros to User word 0. Writing back what it holds does the same job
    // without losing data. All writes have to work at one power, so if one of them doesn't, start
    // over somewhere else.
    size_t writes = 0, misses = 0, refusals = 0;
    for(size_t i = 0; writes < UHF_WORKER_SENSOR_WRITES && i < UHF_WORKER_SENSOR_MAX_WRITES; i++) {
        if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
        set_write_link(uhf_worker);
        uhf_worker->changes_tag = true;
        const M100ResponseType status = m100_write_word(
            uhf_worker->module, uhf_worker->uhf_tag_wrapper->uhf_tag, UserBank, 0, first_word);
        if(status == M100SuccessResponse) {
            keep_write_link(uhf_worker);
            writes++;
            misses = 0;
            continue;
        }
        write_denied(
            uhf_worker, uhf_worker->uhf_tag_wrapper->uhf_tag, status, &uhf_worker->denials);
        if(tag_refused(status) && ++refusals >= UHF_WORKER_WRITE_MAX_REFUSALS) break;
        if(writes && ++misses < UHF_WORKER_SENSOR_WRITE_TRIES) continue;
        writes = misses = 0;
        change_write_link(uhf_worker);
    }
    if(writes < UHF_WORKER_SENSOR_WRITES) return UHFWorkerEventFail;

    uint32_t sum = 0;
    uint16_t lowest = UINT16_MAX, highest = 0;
    size_t readings = 0;
    for(size_t i = 0; readings < UHF_WORKER_SENSOR_READINGS && i < UHF_WORKER_SENSOR_TRIES; i++) {
        uint16_t code;
        if(!read_words(uhf_worker, RFUBank, UHF_WORKER_SENSOR_WORD, &code, 1)) break;
        code &= UHF_WORKER_SENSOR_CODE_MASK;
        if(!code) continue; // not a reading
        sum += code;
        lowest = MIN(lowest, code);
        highest = MAX(highest, code);
        readings++;
    }
    if(uhf_worker_stopping(uhf_worker)) return UHFWorkerEventAborted;
    if(readings < UHF_WORKER_SENSOR_READINGS) return UHFWorkerEventFail;
    uhf_worker->temperature = uhf_tag_chip_temperature(
        calibration[0],
        calibration[1],
        calibration[2],
        (float)(sum - lowest - highest) / (readings - 2));
    return UHFWorkerEventSuccess;
}

// Whether the tag to show was read in full by a multi-read, so that it takes no module
static bool is_target_read(UHFWorker* uhf_worker) {
    if(uhf_worker->state != UHFWorkerStateReadSelected || !uhf_worker->target_from_list) {
        return false;
    }
    UHFTag* uhf_tag = uhf_tag_alloc();
    const bool read =
        uhf_tag_list_find_read_tag(uhf_worker->tag_list, &uhf_worker->target, uhf_tag);
    uhf_tag_free(uhf_tag);
    return read;
}

// After a failure: whether that is because the module is gone
static bool is_module_gone(UHFWorker* uhf_worker) {
    M100Module* module = uhf_worker->module;
    while(uhf_worker->ready && module->unheard && !uhf_worker_stopping(uhf_worker)) {
        m100_get_transmitting_power(module);
    }
    return uhf_worker->ready && m100_is_lost(module);
}

int32_t uhf_worker_task(void* ctx) {
    UHFWorker* uhf_worker = ctx;
    UHFWorkerEvent event;
    uhf_worker->changes_tag = uhf_worker->has_unheard = false;
    uhf_worker->module->tid_bits = 0;
    m100_expect_answer(uhf_worker->module);
    uhf_worker->module->may_have_reset = true; // nobody would have noticed
    if(uhf_worker->state != UHFWorkerStateVerify && !is_target_read(uhf_worker)) {
        // it may be connected by now
        if(!uhf_worker->ready && verify_module_connected(uhf_worker) != UHFWorkerEventSuccess) {
            uhf_worker->callback(
                uhf_worker_stopping(uhf_worker) ? UHFWorkerEventAborted : UHFWorkerEventNoModule,
                uhf_worker->ctx);
            return 0;
        }
        // left over if the module missed the command at the end of the last run
        end_access(uhf_worker);
    }
    // Two tags can have the same EPC. There the PC may tell them apart.
    uhf_worker->module->match_pc = uhf_worker->state == UHFWorkerStateDetectMultiple;
    switch(uhf_worker->state) {
    case UHFWorkerStateVerify:
        event = verify_module_connected(uhf_worker);
        break;
    case UHFWorkerStateDetectSingle:
        event = read_single_card(uhf_worker);
        break;
    case UHFWorkerStateReadSelected:
        event = read_target_card(uhf_worker);
        break;
    case UHFWorkerStateDetectMultiple:
        event = inventory(uhf_worker);
        break;
    case UHFWorkerStateWriteSingle:
        event = write_single_card(uhf_worker);
        break;
    case UHFWorkerStateFlashLed:
        event = flash_led(uhf_worker);
        break;
    case UHFWorkerStateKillTag:
        event = kill_tag(uhf_worker);
        break;
    case UHFWorkerStateLockTag:
        event = lock_tag(uhf_worker);
        break;
    case UHFWorkerStateCheckWritable:
        event = check_writable(uhf_worker);
        break;
    case UHFWorkerStateSwitchPc:
        event = switch_pc(uhf_worker);
        break;
    case UHFWorkerStateReadTemperature:
        event = read_temperature(uhf_worker);
        break;
    default:
        return 0;
    }
    if(event != UHFWorkerEventSuccess && is_module_gone(uhf_worker)) {
        uhf_worker->ready = false;
        uhf_worker->was_lost = true;
        if(uhf_worker->state != UHFWorkerStateStop) event = UHFWorkerEventNoModule;
    } else if(uhf_worker->ready) {
        end_access(uhf_worker);
    }
    uhf_worker->callback(event, uhf_worker->ctx);
    return 0;
}

UHFWorker* uhf_worker_alloc() {
    UHFWorker* uhf_worker = (UHFWorker*)malloc(sizeof(UHFWorker));
    *uhf_worker = (UHFWorker){0};
    uhf_worker->thread =
        furi_thread_alloc_ex("UHFWorker", UHF_WORKER_STACK_SIZE, uhf_worker_task, uhf_worker);
    uhf_worker->module = m100_module_alloc();
    uhf_worker->tag_list = uhf_tag_list_alloc();
    uhf_worker->state = UHFWorkerStateNone;
    uhf_worker->power = uhf_worker->module->transmitting_power;
    // usual lengths: 96-bit TID, no User memory, just the two passwords in RFU
    uhf_worker->bank_hints[0] = 6;
    uhf_worker->bank_hints[1] = 0;
    uhf_worker->bank_hints[2] = UHF_WORKER_RFU_PASSWORD_WORDS;
    return uhf_worker;
}

void uhf_worker_change_state(UHFWorker* worker, UHFWorkerState state) {
    worker->state = state;
}

void uhf_worker_set_target(UHFWorker* worker, const UHFEpc* epc, bool from_list) {
    worker->target = *epc;
    worker->target_from_list = from_list;
}

uint16_t uhf_worker_get_pc_difference(const UHFWorker* worker) {
    if(!worker->written_pc) return 0;
    return (worker->written_pc ^ worker->written_epc.pc) & (UHF_PC_UMI | UHF_PC_XI);
}

void uhf_worker_start(
    UHFWorker* uhf_worker,
    UHFWorkerState state,
    UHFWorkerCallback callback,
    void* ctx) {
    uhf_worker->state = state;
    uhf_worker->callback = callback;
    uhf_worker->ctx = ctx;
    uhf_worker->check_step = 0;
    furi_thread_start(uhf_worker->thread);
}

void uhf_worker_stop(UHFWorker* uhf_worker) {
    furi_assert(uhf_worker);
    furi_assert(uhf_worker->thread);

    if(furi_thread_get_state(uhf_worker->thread) != FuriThreadStateStopped) {
        uhf_worker_change_state(uhf_worker, UHFWorkerStateStop);
        furi_thread_join(uhf_worker->thread);
    }
}

void uhf_worker_free(UHFWorker* uhf_worker) {
    furi_assert(uhf_worker);
    furi_thread_free(uhf_worker->thread);
    m100_module_free(uhf_worker->module);
    uhf_tag_list_free(uhf_worker->tag_list);
    free(uhf_worker);
}
