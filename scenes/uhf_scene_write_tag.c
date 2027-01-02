#include "../uhf_app_i.h"
#include <dolphin/dolphin.h>

void uhf_write_tag_worker_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventSuccess) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventWorkerExit);
    } else if(event == UHFWorkerEventFail) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventWorkerFail);
    } else if(event == UHFWorkerEventManyTags) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventWorkerManyTags);
    } else if(event == UHFWorkerEventLocked) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventWorkerLocked);
    } else if(event == UHFWorkerEventNoModule) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventWorkerNoModule);
    }
}

static void uhf_scene_write_tag_start(UHFApp* uhf_app) {
    uhf_worker_start(
        uhf_app->worker, UHFWorkerStateWriteSingle, uhf_write_tag_worker_callback, uhf_app);
    uhf_blink_start(uhf_app);
}

void uhf_scene_write_tag_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    if(scene_manager_get_scene_state(uhf_app->scene_manager, UHFSceneWriteTag) ==
       UHFWriteStepPasswordAsked) {
        // back from the keyboard without a password
        scene_manager_set_scene_state(uhf_app->scene_manager, UHFSceneWriteTag, UHFWriteStepWrite);
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventViewExit);
        return;
    }
    dolphin_deed(DolphinDeedNfcRead);

    // Setup view
    Popup* popup = uhf_app->popup;
    popup_set_header(popup, "Writing\n[UHF] RFID\nTag", 68, 30, AlignLeft, AlignTop);
    popup_set_icon(popup, 0, 3, &I_RFIDDolphinSend_97x61);

    // Start worker
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
    uhf_scene_write_tag_start(uhf_app);
}

// What was written and what wasn't is all on one screen. The PC comes before it, as that can be
// fixed.
static void uhf_scene_write_tag_show_result(UHFApp* uhf_app) {
    scene_manager_next_scene(uhf_app->scene_manager, UHFSceneWriteTagSuccess);
    if(uhf_worker_get_pc_difference(uhf_app->worker) & UHF_PC_UMI) uhf_open_switch_pc(uhf_app);
}

// The user has no password for a locked tag. It may have taken some banks anyway.
static bool uhf_scene_write_tag_leave(UHFApp* uhf_app) {
    if(!uhf_app->worker->written) return scene_manager_previous_scene(uhf_app->scene_manager);
    uhf_scene_write_tag_show_result(uhf_app);
    return true;
}

static bool uhf_scene_write_tag_ask_password(UHFApp* uhf_app) {
    const bool had_one = uhf_app->worker->access_pwd;
    FuriString* text = furi_string_alloc();
    // a header of two lines leaves room for two lines of text
    if(!had_one || __builtin_popcount(uhf_app->worker->refused) <= 2) {
        furi_string_set(text, "Not written:\n");
    }
    uhf_format_banks(text, uhf_app->worker->refused, 2);
    const char* banks = furi_string_get_cstr(text);
    bool confirmed =
        had_one ?
            uhf_ask_retry(uhf_app, &I_DolphinMad_66x47, "Wrong\nPassword", banks) :
            uhf_show_message(uhf_app, &I_DolphinSulk_57x47, "Tag Is Locked", banks, "Unlock");
    furi_string_free(text);
    return confirmed;
}

bool uhf_scene_write_tag_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom) return false;
    // Notify here, not in the result scene, so returning to it stays quiet
    switch(event.event) {
    case UHFCustomEventViewExit:
        return uhf_scene_write_tag_leave(uhf_app);
    case UHFCustomEventWorkerLocked:
        notification_message(uhf_app->notifications, &sequence_error);
        if(!uhf_scene_write_tag_ask_password(uhf_app)) return uhf_scene_write_tag_leave(uhf_app);
        scene_manager_set_scene_state(
            uhf_app->scene_manager, UHFSceneWriteTag, UHFWriteStepPasswordAsked);
        uhf_app->editor.target = UHFEditUsedPwd;
        scene_manager_next_scene(uhf_app->scene_manager, UHFSceneEditBytes);
        return true;
    case UHFCustomEventWorkerManyTags:
    case UHFCustomEventWorkerNoModule:
        uhf_blink_stop(uhf_app);
        notification_message(uhf_app->notifications, &sequence_error);
        if(!(event.event == UHFCustomEventWorkerManyTags ?
                 uhf_ask_retry_many(uhf_app) :
                 uhf_ask_retry_module(
                     uhf_app,
                     uhf_app->worker->changes_tag ? "Check wiring.\nTag may be\npartly written" :
                                                    NULL))) {
            return scene_manager_previous_scene(uhf_app->scene_manager);
        }
        uhf_worker_stop(uhf_app->worker);
        uhf_scene_write_tag_start(uhf_app);
        return true;
    case UHFCustomEventWorkerExit:
    case UHFCustomEventWorkerFail:
        if(!uhf_app->worker->written) {
            notification_message(uhf_app->notifications, &sequence_error);
        } else if(uhf_app->worker->refused) {
            notification_message(uhf_app->notifications, &sequence_semi_success);
        } else {
            dolphin_deed(DolphinDeedNfcReadSuccess);
            notification_message(uhf_app->notifications, &sequence_success);
        }
        uhf_scene_write_tag_show_result(uhf_app);
        return true;
    default:
        return false;
    }
}

void uhf_scene_write_tag_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    // Stop worker
    uhf_worker_stop(uhf_app->worker);
    // Clear view
    popup_reset(uhf_app->popup);

    uhf_blink_stop(uhf_app);
}
