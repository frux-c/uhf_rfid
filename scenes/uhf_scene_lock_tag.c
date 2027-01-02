#include "../uhf_app_i.h"

// Locks or unlocks the current tag, as chosen in the lock scene

static bool uhf_scene_lock_tag_unlocks(const UHFWorker* worker) {
    return worker->lock_action == M100LockOpen || worker->lock_action == M100LockOpenForever;
}

static void uhf_scene_lock_tag_start(UHFApp* uhf_app) {
    uhf_worker_start(uhf_app->worker, UHFWorkerStateLockTag, uhf_worker_event_callback, uhf_app);
    uhf_blink_start(uhf_app);
}

void uhf_scene_lock_tag_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    if(scene_manager_get_scene_state(uhf_app->scene_manager, UHFSceneLockTag) ==
       UHFWriteStepPasswordAsked) {
        // back from the keyboard without a password
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventViewExit);
        return;
    }
    Popup* popup = uhf_app->popup;
    popup_set_header(
        popup,
        uhf_scene_lock_tag_unlocks(uhf_app->worker) ? "Unlocking\n[UHF] RFID\nTag" :
                                                      "Locking\n[UHF] RFID\nTag",
        68,
        30,
        AlignLeft,
        AlignTop);
    popup_set_icon(popup, 0, 3, &I_RFIDDolphinSend_97x61);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
    uhf_app->worker->lock_tried = 0;
    uhf_scene_lock_tag_start(uhf_app);
}

static void uhf_scene_lock_tag_show_done(UHFApp* uhf_app) {
    const UHFWorker* worker = uhf_app->worker;
    char text[24] = "";
    if(worker->lock_action == M100LockWithPassword) {
        // it may not be there to read any more
        snprintf(text, sizeof(text), "Password\n%08lX", worker->lock_pwd);
    } else if(worker->lock_unsure) {
        snprintf(text, sizeof(text), "Can't check\nif forever");
    }
    uhf_show_message(
        uhf_app,
        &I_DolphinHappyFlip_59x63,
        uhf_scene_lock_tag_unlocks(worker) ? "Unlocked" : "Locked",
        text,
        NULL);
}

// Banks may be locked though not all went well, and then the tag may not show its password any more
static void uhf_scene_lock_tag_show_password(UHFApp* uhf_app) {
    const UHFWorker* worker = uhf_app->worker;
    if(worker->lock_action != M100LockWithPassword || !worker->lock_pwd) return;
    char text[24];
    snprintf(text, sizeof(text), "To unlock it:\n%08lX", worker->lock_pwd);
    uhf_show_message(uhf_app, &I_WarningDolphinFlip_45x42, "Password", text, NULL);
}

static void uhf_scene_lock_tag_show_error(UHFApp* uhf_app, uint32_t event) {
    if(event == UHFCustomEventWorkerNoPassword) {
        uhf_show_message(
            uhf_app,
            &I_WarningDolphinFlip_45x42,
            "No Password",
            "Set one in Edit,\nthen write it",
            NULL);
    } else if(!uhf_show_worker_error(uhf_app, event)) {
        FuriString* text = furi_string_alloc_set("Tag refused:\n");
        uhf_format_banks(text, uhf_app->worker->refused, 2);
        uhf_show_message(
            uhf_app,
            &I_DolphinCry_49x54,
            uhf_app->worker->written ? "Partly Done" : "Not Changed",
            furi_string_get_cstr(text),
            NULL);
        furi_string_free(text);
        if(uhf_app->worker->written) uhf_scene_lock_tag_show_password(uhf_app);
    }
}

bool uhf_scene_lock_tag_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom) return false;
    switch(event.event) {
    case UHFCustomEventViewExit:
        break;
    case UHFCustomEventWorkerExit:
        uhf_app->worker->lock_tried = 0;
        notification_message(uhf_app->notifications, &sequence_success);
        uhf_scene_lock_tag_show_done(uhf_app);
        break;
    case UHFCustomEventWorkerLocked: {
        notification_message(uhf_app->notifications, &sequence_error);
        bool had_one = uhf_app->worker->lock_pwd;
        if(!(had_one ? uhf_ask_retry(uhf_app, &I_DolphinMad_66x47, "Wrong\nPassword", NULL) :
                       uhf_show_message(
                           uhf_app,
                           &I_DolphinSulk_57x47,
                           "Tag Is Locked",
                           "It wants its\npassword",
                           "Unlock"))) {
            break;
        }
        uhf_app->worker->lock_tried = 0; // it goes on with the new password
        scene_manager_set_scene_state(
            uhf_app->scene_manager, UHFSceneLockTag, UHFWriteStepPasswordAsked);
        uhf_app->editor.target = UHFEditUsedPwd;
        scene_manager_next_scene(uhf_app->scene_manager, UHFSceneEditBytes);
        return true;
    }
    case UHFCustomEventWorkerManyTags:
        uhf_blink_stop(uhf_app);
        notification_message(uhf_app->notifications, &sequence_error);
        if(!uhf_ask_retry_many(uhf_app)) break;
        uhf_worker_stop(uhf_app->worker);
        uhf_scene_lock_tag_start(uhf_app);
        return true;
    case UHFCustomEventWorkerNoModule:
        // what it tried is told on leaving
        uhf_blink_stop(uhf_app);
        notification_message(uhf_app->notifications, &sequence_error);
        // a word that is still changed would be locked by another try
        if(uhf_app->worker->not_put_back || !uhf_ask_retry_module(uhf_app, NULL)) break;
        uhf_worker_stop(uhf_app->worker);
        uhf_scene_lock_tag_start(uhf_app);
        return true;
    case UHFCustomEventWorkerFail:
    case UHFCustomEventWorkerNoPassword:
        uhf_app->worker->lock_tried = 0; // the user hears about it now
        // fall through
    case UHFCustomEventWorkerNoAnswer:
    case UHFCustomEventWorkerWrongTag: // it may have gone on after a lost module
        notification_message(uhf_app->notifications, &sequence_error);
        uhf_scene_lock_tag_show_error(uhf_app, event.event);
        break;
    default:
        return false;
    }
    return scene_manager_previous_scene(uhf_app->scene_manager);
}

void uhf_scene_lock_tag_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    UHFWorker* worker = uhf_app->worker;
    uhf_worker_stop(worker);
    uhf_blink_stop(uhf_app);
    uhf_warn_not_put_back(uhf_app);
    if(worker->lock_tried) {
        // the user left in the middle
        FuriString* text = furi_string_alloc_set(
            uhf_scene_lock_tag_unlocks(worker) ? "May be open:\n" : "May be locked:\n");
        uhf_format_banks(text, worker->lock_tried, 2);
        worker->lock_tried = 0;
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "Stopped", furi_string_get_cstr(text), NULL);
        furi_string_free(text);
        uhf_scene_lock_tag_show_password(uhf_app);
    }
    popup_reset(uhf_app->popup);
}
