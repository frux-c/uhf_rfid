#pragma once
#include <furi_hal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "uhf_uart.h"
#include "uhf_tag.h"
#include "uhf_buffer.h"
#include "uhf_module_settings.h"

#define FRAME_START                0xBB
#define FRAME_END                  0x7E
#define DEFAULT_TRANSMITTING_POWER 20 // dBm, replaced by the module's value once read
#define DEFAULT_WORKING_REGION     WR_US

typedef struct {
    char* hw_version;
    char* sw_version;
    char* manufacturer;
} M100ModuleInfo;

typedef enum {
    M100SuccessResponse,
    M100ValidationFail,
    M100NoTagResponse,
    M100MemoryOverrun,
    M100EmptyResponse,
    M100ChecksumFail,
    M100MemoryLocked, // Gen2 error 0x04: bank is locked
    M100AccessDenied, // module error 0x16: wrong access password
    M100LowPower, // Gen2 error 0x0B: the tag needs more power for this
} M100ResponseType;

typedef enum {
    WRITE_EPC = 1 << 0,
    WRITE_TID = 1 << 1,
    WRITE_USER = 1 << 2,
    WRITE_RFU = 1 << 3, // bank 00: kill + access passwords
} WriteMask;

typedef enum {
    M100LockWithPassword, // only writable with the access password
    M100LockOpen,
    M100LockForever, // never writable again
    M100LockOpenForever, // never locked again
} M100LockAction;

// The part of a TID with the serial number. What some chips have after it (Higgs 3) differs from
// one read to the next.
#define M100_TID_BYTES 12

// The mask length is one byte, in bits
#define M100_SELECT_MASK_MAX_BYTES 31U
#define M100_SELECT_CMD_MAX        (5U + 7U + M100_SELECT_MASK_MAX_BYTES + 2U)

typedef struct {
    M100ModuleInfo* info;
    WorkingRegion region;
    bool region_known; // the module confirmed it
    uint16_t transmitting_power; // dBm
    uint16_t write_mask;
    uint8_t query_q; // see m100_set_query_q
    uint32_t access_pwd; // the one to use on the current tag, 0 for none
    uint8_t tid_bits; // select the tag by so many bits of tid, whatever its EPC is; 0: by the EPC
    uint8_t tid[M100_TID_BYTES];
    bool match_pc; // only take answers to reads from a tag with the right PC, too
    uint8_t unanswered; // a read or lock command (its code) whose answer may still come
    bool freq_hopping; // the user's choice
    uint8_t channel; // see m100_set_channel
    uint8_t unheard; // commands since the module last answered one
    uint32_t unheard_since; // when the first of those was sent
    bool may_have_reset; // it may have forgotten all that it was told, see m100_restore
    bool finds_baudrate; // right now, so a command without an answer is nothing new
    uint8_t select_cmd[M100_SELECT_CMD_MAX]; // the last one
    UHFUart* uart;
} M100Module;

M100ModuleInfo* m100_module_info_alloc();
void m100_module_info_free(M100ModuleInfo* module_info);

M100Module* m100_module_alloc();
void m100_module_free(M100Module* module);
uint16_t crc16_genibus(const uint8_t* data, size_t length);
uint8_t checksum(const uint8_t* data, size_t length);

/** Whether the module has been silent for so long that it must be disconnected. */
bool m100_is_lost(const M100Module* module);
/** Forget how long it has been silent. */
void m100_expect_answer(M100Module* module);

// module info
char* m100_get_hardware_version(M100Module* module);
char* m100_get_software_version(M100Module* module);
char* m100_get_manufacturers(M100Module* module);

// module settings
/** Change the module's baud rate and ours. Goes back to the old one if the module doesn't answer
 *  at the new one, and returns false. */
bool m100_set_baudrate(M100Module* module, uint32_t baudrate);
uint32_t m100_get_baudrate(M100Module* module);
bool m100_set_working_region(M100Module* module, WorkingRegion region);
/** Read the region from the module into module->region. */
bool m100_get_working_region(M100Module* module);
/** Set transmit power in dBm. */
bool m100_set_transmitting_power(M100Module* module, uint16_t power_dbm);
/** Read transmit power from the module into module->transmitting_power (dBm). */
bool m100_get_transmitting_power(M100Module* module);
bool m100_set_freq_hopping(M100Module* module, bool hopping);

#define M100_CHANNEL_HOPPING 0xFF
#define M100_CHANNEL_UNKNOWN 0xFE // the module may or may not have got the last change
/**
 * Stay on one channel, or go back to hopping with M100_CHANNEL_HOPPING. The module takes any
 * number, also one outside of the region's band, so it has to be below m100_channel_count.
 */
bool m100_set_channel(M100Module* module, uint8_t channel);
/** Number of channels in the module's region. 0 if the module didn't confirm that one, so that
 *  nothing is sent outside of its band. */
uint8_t m100_channel_count(const M100Module* module);

// Slot counts for m100_set_query_q: the module's own choice, good for finding many tags,
// and one for talking to a single selected tag
#define M100_QUERY_Q_INVENTORY 4
#define M100_QUERY_Q_SELECTED  1
#define M100_QUERY_Q_UNKNOWN   0xFF // the module may or may not have got the last change
// Longest write in one command, but for an EPC. The module takes 32 words, but a tag has to keep its
// power for all of them: with a Higgs 3, 8 words went through 15 times as often.
#define M100_WRITE_MAX_WORDS   8
/**
 * Set how many slots (2^q) a round has for tags to answer in. The module goes through all
 * of them before it gives up on a tag, so fewer slots make failed commands much quicker.
 * M100_QUERY_Q_SELECTED also makes only the selected tag answer, which reading and writing
 * need. Inventories need M100_QUERY_Q_INVENTORY, or whatever suits the number of tags.
 */
bool m100_set_query_q(M100Module* module, uint8_t q);

/** The EPC of the tag that answered m100_read_words. Only right after that, and if it succeeded. */
void m100_get_answered_epc(const M100Module* module, UHFEpc* epc);

// gen2 cmds
M100ResponseType m100_single_poll(M100Module* module, UHFEpc* epc, int8_t* rssi);
M100ResponseType m100_set_select(M100Module* module, UHFTag* uhf_tag);
/** Whether selecting the first tag would select the other one, too. */
bool m100_select_matches(const UHFEpc* selected, const UHFEpc* other);
/** Read back the module's select mask (EPC filter) into mask. */
M100ResponseType m100_get_select_param(M100Module* module, UHFEpc* mask);
/**
 * Read words from any address of the selected tag's memory. The data is only valid until
 * the next command.
 */
M100ResponseType m100_read_words(
    M100Module* module,
    UHFTag* uhf_tag,
    BankType bank,
    uint16_t address,
    uint16_t word_count,
    const uint8_t** out,
    size_t* out_size);
/** Write one word of the selected tag's memory. */
M100ResponseType m100_write_word(
    M100Module* module,
    UHFTag* uhf_tag,
    BankType bank,
    uint16_t address,
    uint16_t value);
M100ResponseType m100_read_label_data_storage(
    M100Module* module,
    UHFTag* uhf_tag,
    BankType bank,
    uint16_t word_count);

/**
 * Write a bank of saved_tag onto the selected tag, from word source_address on and at
 * most M100_WRITE_MAX_WORDS at a time. Of the EPC bank, the PC and the EPC are always written in
 * one go. Not the CRC: the tag works that out, and a Higgs 3 takes nothing with another one.
 * word_limit caps how many words of the RFU bank are written (0 = all of it).
 */
M100ResponseType m100_write_label_data_storage(
    M100Module* module,
    UHFTag* saved_tag,
    UHFTag* selected_tag,
    BankType bank,
    uint16_t source_address,
    uint16_t word_limit,
    uint16_t pc_flip); // bits of the PC to write the other way round

// multi-read (inventory)
/** Start continuous polling; tags then arrive via m100_multi_poll_next. */
void m100_multi_poll_start(M100Module* module, uint16_t rounds);
/**
 * Wait up to timeout_ms for the next inventory frame.
 * Success: a tag was read into epc/rssi. NoTag: an empty round.
 * EmptyResponse: nothing arrived. Anything else: a frame to skip.
 */
M100ResponseType
    m100_multi_poll_next(M100Module* module, UHFEpc* epc, int8_t* rssi, uint32_t timeout_ms);
/** Stop continuous polling and drop any frames still in flight. */
bool m100_multi_poll_stop(M100Module* module);

/** Kill the selected tag for good. Its kill password must not be 0. */
M100ResponseType m100_kill(M100Module* module, UHFTag* uhf_tag, uint32_t kill_pwd);

/** Lock or unlock one bank of the selected tag. For RFU that is both passwords, and locking
 *  them also hides them. */
M100ResponseType
    m100_lock(M100Module* module, UHFTag* uhf_tag, WriteMask bank, M100LockAction action);

void m100_enable_write_mask(M100Module* module, WriteMask mask);
void m100_disable_write_mask(M100Module* module, WriteMask mask);
bool m100_is_write_mask_enabled(M100Module* module, WriteMask mask);
