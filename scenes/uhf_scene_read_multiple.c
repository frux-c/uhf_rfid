#include "../uhf_app_i.h"
#include <dolphin/dolphin.h>

/*
 *  ┌ Found 3 tags ──────────┐
 *  │ …6000 0209 1234   x41  │   one row per unique EPC: its last
 *  │ …6000 0209 5678   x12  │   3 words and how often it was seen
 *  │ …1F2E 3D4C 5B6A   x3   │
 *  └────────────────────────┘
 *  OK reads the highlighted tag in full; Back stops scanning.
 */

// EPC words shown per row; the tail is what tends to differ between tags
#define UHF_READ_MULTIPLE_LABEL_WORDS 3
// Refresh read counts every N ticks (100 ms each)
#define UHF_READ_MULTIPLE_REFRESH_TICKS 5

static size_t uhf_read_multiple_rows; // rows currently in the submenu
static uint32_t uhf_read_multiple_ticks;
static uint32_t uhf_read_multiple_selected;

static void uhf_scene_read_multiple_worker_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventCardDetected) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventTagListChanged);
    }
}

static void uhf_scene_read_multiple_submenu_callback(void* ctx, uint32_t index) {
    UHFApp* uhf_app = ctx;
    view_dispatcher_send_custom_event(uhf_app->view_dispatcher, index);
}

static void uhf_scene_read_multiple_format_label(FuriString* out, const UHFTagListEntry* entry) {
    const UHFEpc* epc = &entry->epc;
    size_t words = epc->size / 2;
    size_t first = words > UHF_READ_MULTIPLE_LABEL_WORDS ? words - UHF_READ_MULTIPLE_LABEL_WORDS :
                                                           0;
    furi_string_set(out, first ? "..." : "");
    for(size_t w = first; w < words; w++) {
        furi_string_cat_printf(
            out, w > first ? " %02X%02X" : "%02X%02X", epc->data[w * 2], epc->data[w * 2 + 1]);
    }
    if(!words) furi_string_cat_str(out, "(empty EPC)");
    furi_string_cat_printf(out, "  x%u", entry->count);
}

// Add rows for new tags, update read counts and the header.
static void uhf_scene_read_multiple_refresh(UHFApp* uhf_app) {
    UHFTagList* list = uhf_app->worker->tag_list;
    Submenu* submenu = uhf_app->submenu;
    FuriString* text = furi_string_alloc();
    UHFTagListEntry entry;

    size_t count = uhf_tag_list_get_count(list);
    for(size_t i = 0; i < count && uhf_tag_list_get(list, i, &entry); i++) {
        uhf_scene_read_multiple_format_label(text, &entry);
        if(i < uhf_read_multiple_rows) {
            submenu_change_item_label(submenu, i, furi_string_get_cstr(text));
        } else {
            submenu_add_item(
                submenu,
                furi_string_get_cstr(text),
                i,
                uhf_scene_read_multiple_submenu_callback,
                uhf_app);
            uhf_read_multiple_rows++;
        }
    }

    if(count == 0) {
        furi_string_set(text, "Scanning for tags...");
    } else {
        furi_string_printf(
            text,
            "Found %u tag%s%s",
            (unsigned)count,
            count == 1 ? "" : "s",
            count >= UHF_TAG_LIST_MAX ? " (full)" : "");
    }
    submenu_set_header(submenu, furi_string_get_cstr(text));
    furi_string_free(text);
}

void uhf_scene_read_multiple_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;

    if(scene_manager_get_scene_state(uhf_app->scene_manager, UHFSceneReadMultiple) ==
       UHFReadMultipleFresh) {
        uhf_tag_list_reset(uhf_app->worker->tag_list);
        uhf_read_multiple_selected = 0;
        scene_manager_set_scene_state(
            uhf_app->scene_manager, UHFSceneReadMultiple, UHFReadMultipleResume);
        dolphin_deed(DolphinDeedNfcRead);
    }

    uhf_read_multiple_rows = 0;
    uhf_read_multiple_ticks = 0;
    uhf_scene_read_multiple_refresh(uhf_app);
    submenu_set_selected_item(uhf_app->submenu, uhf_read_multiple_selected);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewMenu);

    uhf_worker_start(
        uhf_app->worker,
        UHFWorkerStateDetectMultiple,
        uhf_scene_read_multiple_worker_callback,
        uhf_app);
    uhf_blink_start(uhf_app);
}

bool uhf_scene_read_multiple_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    bool consumed = false;

    if(event.type == SceneManagerEventTypeTick) {
        if(++uhf_read_multiple_ticks >= UHF_READ_MULTIPLE_REFRESH_TICKS) {
            uhf_read_multiple_ticks = 0;
            uhf_scene_read_multiple_refresh(uhf_app);
        }
    } else if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == UHFCustomEventTagListChanged) {
            if(uhf_read_multiple_rows == 0) {
                notification_message(uhf_app->notifications, &sequence_single_vibro);
            }
            uhf_scene_read_multiple_refresh(uhf_app);
            consumed = true;
        } else if(event.event < UHF_TAG_LIST_MAX) {
            UHFTagListEntry entry;
            if(uhf_tag_list_get(uhf_app->worker->tag_list, event.event, &entry)) {
                uhf_read_multiple_selected = event.event;
                uhf_worker_set_target(uhf_app->worker, &entry.epc);
                scene_manager_set_scene_state(
                    uhf_app->scene_manager, UHFSceneReadTag, UHFReadModeSelected);
                scene_manager_next_scene(uhf_app->scene_manager, UHFSceneReadTag);
            }
            consumed = true;
        }
    }
    // Back is left unconsumed and returns to the main menu
    return consumed;
}

void uhf_scene_read_multiple_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    // Stop worker (it sends the stop-polling command before exiting)
    uhf_worker_stop(uhf_app->worker);
    uhf_blink_stop(uhf_app);
    submenu_reset(uhf_app->submenu);
}
