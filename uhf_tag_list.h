#pragma once

#include <furi.h>
#include "uhf_tag.h"

// Tags found by a multi-read (inventory), unique by EPC.
// Filled by the worker thread and read by the UI, so every access takes the mutex.
#define UHF_TAG_LIST_MAX      32
// A tag not heard from for this long is treated as out of range
#define UHF_TAG_LIST_STALE_MS 1500

// Banks read besides the EPC: TID, User and RFU
#define UHF_TAG_LIST_BANKS 3

// Channel and transmit power. Close to the antenna, a tag gets every command with the right
// ones and none at all with others.
typedef struct {
    uint8_t channel;
    uint8_t power_step; // see uhf_worker_power_steps
} UHFLink;

// How far reading a tag's other banks has got.
typedef struct {
    uint8_t banks_done; // UHF_TAG_LIST_BANKS once there is nothing left to read
    uint8_t low; // the current bank's length in words is still (0: not started)
    uint8_t high; //   between low - 1 and high
    uint8_t fails; // times in a row the tag didn't answer at the current length
    uint8_t rounds; // searches that ended without the tag confirming the bank's end
    bool unsure; // high was lowered only because the tag didn't answer
    bool incomplete; // some bank may have more than was read
    UHFLink link; // where it last answered
} UHFTagListReadState;

typedef struct {
    UHFEpc epc;
    int8_t rssi; // dBm, smoothed over recent reads
    uint16_t count; // times seen, saturating
    uint32_t last_seen; // furi tick of the most recent read
} UHFTagListEntry;

typedef enum {
    UHFTagListAdded,
    UHFTagListUpdated,
    UHFTagListFull,
} UHFTagListResult;

typedef struct UHFTagList UHFTagList;

UHFTagList* uhf_tag_list_alloc();
void uhf_tag_list_free(UHFTagList* list);
void uhf_tag_list_reset(UHFTagList* list);

/** Add a tag, or bump its count and update its RSSI when its EPC is already listed. */
UHFTagListResult uhf_tag_list_add(UHFTagList* list, const UHFEpc* epc, int8_t rssi);

size_t uhf_tag_list_get_count(UHFTagList* list);

/** Copy an entry out; returns false when index is out of range. */
bool uhf_tag_list_get(UHFTagList* list, size_t index, UHFTagListEntry* out);

/** Copy out the entry for this EPC; returns false if it isn't listed. */
bool uhf_tag_list_find(UHFTagList* list, const UHFEpc* epc, UHFTagListEntry* out);

/** True if the entry was read within the last UHF_TAG_LIST_STALE_MS. */
bool uhf_tag_list_entry_is_live(const UHFTagListEntry* entry);
