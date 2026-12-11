#include "uhf_tag_list.h"

struct UHFTagList {
    FuriMutex* mutex;
    size_t count;
    UHFTagListEntry entries[UHF_TAG_LIST_MAX];
};

UHFTagList* uhf_tag_list_alloc() {
    UHFTagList* list = malloc(sizeof(UHFTagList));
    list->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    list->count = 0;
    return list;
}

void uhf_tag_list_free(UHFTagList* list) {
    furi_mutex_free(list->mutex);
    free(list);
}

void uhf_tag_list_reset(UHFTagList* list) {
    furi_check(furi_mutex_acquire(list->mutex, FuriWaitForever) == FuriStatusOk);
    list->count = 0;
    furi_mutex_release(list->mutex);
}

UHFTagListResult uhf_tag_list_add(UHFTagList* list, const UHFEpc* epc, int8_t rssi) {
    UHFTagListResult result = UHFTagListFull;
    furi_check(furi_mutex_acquire(list->mutex, FuriWaitForever) == FuriStatusOk);
    for(size_t i = 0; i < list->count; i++) {
        UHFTagListEntry* entry = &list->entries[i];
        if(uhf_epc_equal(&entry->epc, epc)) {
            entry->rssi = rssi;
            if(entry->count < UINT16_MAX) entry->count++;
            result = UHFTagListUpdated;
            break;
        }
    }
    if(result == UHFTagListFull && list->count < UHF_TAG_LIST_MAX) {
        UHFTagListEntry* entry = &list->entries[list->count++];
        entry->epc = *epc;
        entry->rssi = rssi;
        entry->count = 1;
        result = UHFTagListAdded;
    }
    furi_mutex_release(list->mutex);
    return result;
}

size_t uhf_tag_list_get_count(UHFTagList* list) {
    furi_check(furi_mutex_acquire(list->mutex, FuriWaitForever) == FuriStatusOk);
    size_t count = list->count;
    furi_mutex_release(list->mutex);
    return count;
}

bool uhf_tag_list_get(UHFTagList* list, size_t index, UHFTagListEntry* out) {
    furi_check(furi_mutex_acquire(list->mutex, FuriWaitForever) == FuriStatusOk);
    bool found = index < list->count;
    if(found) *out = list->entries[index];
    furi_mutex_release(list->mutex);
    return found;
}
