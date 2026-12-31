#pragma once

#include <furi.h>
#include <furi_hal.h>
#include "uhf_module.h"
#include "uhf_tag_list.h"

#define UHF_WORKER_STACK_SIZE 2 * 1024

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
    UHFWorkerStateSwitchPc, // to a PC with wanted_umi, see switch_written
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
} UHFWorkerEvent;

// Whether a tag lets a bank be written
typedef enum {
    UHFWritableYes,
    UHFWritableWithPassword,
    UHFWritableUnknown, // locked, and we don't have the right password
    UHFWritableNo, // not even with the password
    UHFWritableNoBank,
} UHFWritable;

typedef void (*UHFWorkerCallback)(UHFWorkerEvent event, void* ctx);

#define UHF_WORKER_NEAR_TAGS_MAX 16

// A tag heard while looking which one to read or write
typedef struct {
    UHFEpc epc;
    int32_t rssi_sum;
    uint16_t heard;
    UHFLink link; // where it last answered
} UHFNearTag;

typedef struct UHFWorker {
    FuriThread* thread;
    M100Module* module;
    UHFWorkerCallback callback;
    volatile UHFWorkerState state;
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
    uint32_t access_pwd; // tried on every tag, 0 for none
    uint8_t denials; // times in a row the current tag denied it
    bool tried_new_pwd; // the access password that is being written was tried, too
    bool tag_locked; // the last read needed a password that it didn't have
    // WriteMasks of the last write
    uint8_t written; // banks that now hold the new data
    uint8_t refused; // banks that the tag didn't take
    uint8_t too_big; // those of them that it has no room for
    uint16_t written_pc; // what the tag shows after its EPC was written, 0 if that isn't known
    bool needs_pwd; // another password may get the refused ones written
    uint32_t kill_pwd;
    M100LockAction lock_action;
    uint8_t lock_banks; // WriteMasks
    uint32_t lock_pwd; // the access password of the tag that was locked, 0 for none
    UHFWritable writable[4]; // EPC, TID, User, RFU
    bool not_put_back; // stopped while trying something out, and the tag is still changed
    uint16_t wanted_umi; // UHF_PC_UMI or 0
    bool wrong_tag; // it was another one, or a copy of it
    bool switch_written; // switch the tag that was just written instead of the current one
    UHFBank written_tid; // what that one has now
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
/** The PC bits that differ from the original after a write, because the tag sets them itself. */
uint16_t uhf_worker_get_pc_difference(const UHFWorker* worker);
void uhf_worker_start(
    UHFWorker* uhf_worker,
    UHFWorkerState state,
    UHFWorkerCallback callback,
    void* ctx);
void uhf_worker_stop(UHFWorker* uhf_worker);
void uhf_worker_free(UHFWorker* uhf_worker);
