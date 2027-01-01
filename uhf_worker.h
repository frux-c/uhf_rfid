#pragma once

#include <furi.h>
#include <furi_hal.h>
#include "uhf_module.h"
#include "uhf_tag_list.h"

#define UHF_WORKER_STACK_SIZE 3 * 1024

typedef enum {
    // Init states
    UHFWorkerStateNone,
    UHFWorkerStateVerify,
    // Main worker states
    UHFWorkerStateDetectSingle,
    UHFWorkerStateDetectMultiple, // inventory into tag_list until stopped
    UHFWorkerStateReadSelected, // full read of the tag set with uhf_worker_set_target
    UHFWorkerStateWriteSingle,
    // extra functions of some chips, on the tag in uhf_tag_wrapper
    UHFWorkerStateFlashLed,
    UHFWorkerStateReadTemperature,
    UHFWorkerStateKillTag, // with kill_pwd
    UHFWorkerStateLockTag, // lock_banks, as lock_action says
    UHFWorkerStateCheckWritable, // which banks can be written, into writable
    UHFWorkerStateSwitchPc, // of the tag just written, to a PC with wanted_umi
    // Transition
    UHFWorkerStateStop,
} UHFWorkerState;

typedef enum {
    UHFWorkerEventSuccess,
    UHFWorkerEventFail, // after a write, see refused and written
    UHFWorkerEventNoTagDetected,
    UHFWorkerEventAborted,
    UHFWorkerEventCardDetected, // a new tag was added to tag_list
    UHFWorkerEventManyTags, // nothing was written, because it isn't clear to which tag
    UHFWorkerEventNoAnswer, // the tag was there, but stopped answering
    UHFWorkerEventLocked, // the tag wants an access password, or another one
    UHFWorkerEventNoPassword, // the tag has none, so locking it would protect nothing
    UHFWorkerEventSamePc, // the tag just written has the PC already, or this is the original
    UHFWorkerEventWrongTag, // not the current one, or a copy of it. Nothing was changed.
    UHFWorkerEventNoModule, // it isn't connected, or not any more
} UHFWorkerEvent;

// Whether a tag lets a bank be written
typedef enum {
    UHFWritableYes,
    UHFWritableWithPassword,
    UHFWritableUnknown, // locked, and we don't have the right password
    UHFWritableNo, // not even with the password
    UHFWritableNoBank,
    UHFWritableUnheard, // no answer to any write
} UHFWritable;

// Why a tag that still answers wasn't killed
typedef enum {
    UHFKillUnsure, // wrong password, or too little power
    UHFKillTooWeak, // the password is right
    UHFKillWrongPassword,
    UHFKillNoPassword, // so it can't be killed
    UHFKillRefused,
} UHFKillFail;

#define UHF_CHECK_BANKS 4 // EPC, TID, User, RFU
#define UHF_CHECK_STEPS 4 // for each of them

typedef void (*UHFWorkerCallback)(UHFWorkerEvent event, void* ctx);

#define UHF_WORKER_NEAR_TAGS_MAX 16
#define UHF_WORKER_CHIP_ID_BYTES 4

// How well a tag is heard
typedef struct {
    int32_t rssi_sum;
    uint16_t heard; // times
} UHFSignal;

// A tag heard while looking which one to read or write
typedef struct {
    UHFEpc epc;
    UHFSignal signal;
    UHFLink link; // where it last answered
} UHFNearTag;

typedef struct UHFWorker {
    FuriThread* thread;
    M100Module* module;
    UHFWorkerCallback callback;
    volatile UHFWorkerState state;
    volatile bool ready; // the module was found, and hasn't been lost since
    bool was_lost; // it may still have the settings for talking to a tag
    bool changes_tag; // the last run got as far as sending a write or kill
    UHFTagWrapper* uhf_tag_wrapper;
    UHFTagList* tag_list;
    UHFNearTag near[UHF_WORKER_NEAR_TAGS_MAX]; // the one being written comes first
    size_t near_count;
    UHFEpc target;
    bool target_from_list; // use the banks a multi-read already got, if it got them all
    UHFSettings settings;
    uint16_t power; // transmit power that the user set, in dBm
    UHFLink link; // what it uses for talking to a tag, see next_link
    uint32_t link_since; // when it went to that channel
    bool link_good; // the tag answered there
    UHFLink write_link; // the same for writing, see next_write_link
    UHFLink write_home; // where a tag last took a write
    bool has_write_home;
    uint8_t write_retries; // left at write_link before looking elsewhere
    uint8_t write_channel; // how far the search has got
    uint8_t write_tries;
    bool hop_down; // which way to go to the next channel
    uint8_t bank_hints[UHF_TAG_LIST_BANKS]; // length in words of the last bank of each kind
    // The same for the User bank by chip, which is what the TID starts with
    struct {
        uint8_t id[UHF_WORKER_CHIP_ID_BYTES];
        uint8_t words;
    } user_hints[4];
    uint32_t access_pwd; // tried on every tag, 0 for none
    uint8_t denials; // times in a row the current tag denied it
    uint8_t pwd_checks; // times that it took the password after all
    uint8_t tried_pwds; // those that the tag may have after a write that was cut off, too
    bool tag_locked; // the last read needed a password that it didn't have
    // WriteMasks of the last write
    uint8_t written; // banks that now hold the new data
    uint8_t refused; // banks that the tag didn't take
    uint8_t too_big; // those of them that it has no room for
    uint8_t unheard; // those of them where it gave no answer to any write
    uint16_t written_pc; // what the tag shows after a write, 0 if that isn't known
    UHFEpc written_epc; // its EPC, with the PC that it should have
    bool needs_pwd; // another password may get the refused ones written
    bool user_cut; // the longer EPC took room from the User bank
    bool has_unheard; // the current tag gave no answer to any write to a bank
    uint32_t kill_pwd;
    UHFKillFail kill_fail;
    M100LockAction lock_action;
    uint8_t lock_banks; // WriteMasks
    uint8_t lock_tried; // WriteMasks of banks that may have another lock now, until the user knows
    bool lock_unsure; // open now, but no word from the tag that this is for good
    uint32_t lock_pwd; // the access password of the tag that was locked, 0 for none
    UHFWritable writable[UHF_CHECK_BANKS];
    // How far the writable check is: 0 while looking for the tag, then UHF_CHECK_STEPS for each
    // bank up to the current one, plus what has been done with that one
    volatile uint8_t check_step;
    bool not_put_back; // stopped while trying something out, and this word is still changed
    BankType changed_bank;
    uint16_t changed_address, changed_from;
    uint16_t wanted_umi; // UHF_PC_UMI or 0
    UHFBank written_tid; // what the tag that was just written has now
    bool maybe_switched; // the tag may show another PC now. The scene turns it off once told.
    uint16_t old_user_word, new_user_word; // the first one, if switching the PC changed it
    int16_t temperature; // in tenths of a degree C, from UHFWorkerStateReadTemperature
    void* ctx;
} UHFWorker;

int32_t uhf_worker_task(void* ctx);
UHFWorker* uhf_worker_alloc();
void uhf_worker_change_state(UHFWorker* worker, UHFWorkerState state);
/** Set the tag to read. With from_list, the next read is instant if a multi-read already
 *  read all of it. */
void uhf_worker_set_target(UHFWorker* worker, const UHFEpc* epc, bool from_list);
/** The PC bits that differ after a write from the original, or from before if the EPC wasn't
 *  written, because the tag sets them itself. */
uint16_t uhf_worker_get_pc_difference(const UHFWorker* worker);
void uhf_worker_start(
    UHFWorker* uhf_worker,
    UHFWorkerState state,
    UHFWorkerCallback callback,
    void* ctx);
void uhf_worker_stop(UHFWorker* uhf_worker);
void uhf_worker_free(UHFWorker* uhf_worker);
