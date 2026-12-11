#pragma once

#include <furi.h>
#include "uhf_tag.h"

// Tags found by a multi-read (inventory), unique by EPC.
// Filled by the worker thread and read by the UI, so every access takes the mutex.
#define UHF_TAG_LIST_MAX 32

typedef struct {
    UHFEpc epc;
    int8_t rssi; // dBm of the most recent read
    uint16_t count; // times seen, saturating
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

/** Add a tag, or bump its count and RSSI when its EPC is already listed. */
UHFTagListResult uhf_tag_list_add(UHFTagList* list, const UHFEpc* epc, int8_t rssi);

size_t uhf_tag_list_get_count(UHFTagList* list);

/** Copy an entry out; returns false when index is out of range. */
bool uhf_tag_list_get(UHFTagList* list, size_t index, UHFTagListEntry* out);
