#include "../uhf_app_i.h"

// Locks or unlocks the current tag, as chosen in the lock scene

static bool uhf_scene_lock_tag_unlocks(const UHFWorker* worker) {
    return worker->lock_action == M100LockOpen || worker->lock_action == M100LockOpenForever;
}

static void uhf_scene_lock_tag_worker_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventAborted) return;
    view_dispatcher_send_custom_event(
        uhf_app->view_dispatcher,
        event == UHFWorkerEventSuccess    ? UHFCustomEventWorkerExit :
        event == UHFWorkerEventManyTags   ? UHFCustomEventWorkerManyTags :
        event == UHFWorkerEventNoAnswer   ? UHFCustomEventWorkerNoAnswer :
        event == UHFWorkerEventLocked     ? UHFCustomEventWorkerLocked :
        event == UHFWorkerEventNoPassword ? UHFCustomEventWorkerNoPassword :
                                            UHFCustomEventWorkerFail);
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
    uhf_worker_start(
        uhf_app->worker, UHFWorkerStateLockTag, uhf_scene_lock_tag_worker_callback, uhf_app);
    uhf_blink_start(uhf_app);
}

static void uhf_scene_lock_tag_show_done(UHFApp* uhf_app) {
    const UHFWorker* worker = uhf_app->worker;
    char text[24] = "";
    if(worker->lock_action == M100LockWithPassword) {
        // it may not be there to read any more
        snprintf(text, sizeof(text), "Password\n%08lX", worker->lock_pwd);
    }
    uhf_show_message(
        uhf_app,
        &I_DolphinHappyFlip_59x63,
        uhf_scene_lock_tag_unlocks(worker) ? "Unlocked" : "Locked",
        text,
        NULL);
}

static void uhf_scene_lock_tag_show_error(UHFApp* uhf_app, uint32_t event) {
    if(event == UHFCustomEventWorkerNoPassword) {
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "No Password", "Set one with\nEdit first", NULL);
    } else if(event == UHFCustomEventWorkerManyTags) {
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "Several Tags", "Move the\nothers away", NULL);
    } else if(event == UHFCustomEventWorkerNoAnswer) {
        uhf_show_message(uhf_app, &I_DolphinCry_49x54, "No Answer", "Move closer", NULL);
    } else if(!uhf_app->worker->refused) {
        uhf_show_message(uhf_app, &I_DolphinMad_66x47, "Wrong Tag", "Nothing\nchanged", NULL);
    } else {
        FuriString* text = furi_string_alloc_set("Tag refused:\n");
        uhf_format_banks(text, uhf_app->worker->refused, 2);
        uhf_show_message(
            uhf_app,
            &I_DolphinCry_49x54,
            uhf_app->worker->written ? "Partly Done" : "Not Changed",
            furi_string_get_cstr(text),
            NULL);
        furi_string_free(text);
    }
}

bool uhf_scene_lock_tag_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom) return false;
    switch(event.event) {
    case UHFCustomEventViewExit:
        break;
    case UHFCustomEventWorkerExit:
        notification_message(uhf_app->notifications, &sequence_success);
        uhf_scene_lock_tag_show_done(uhf_app);
        break;
    case UHFCustomEventWorkerLocked: {
        notification_message(uhf_app->notifications, &sequence_error);
        bool had_one = uhf_app->worker->lock_pwd;
        if(!uhf_show_message(
               uhf_app,
               had_one ? &I_DolphinMad_66x47 : &I_WarningDolphinFlip_45x42,
               had_one ? "Wrong\nPassword" : "Tag Is Locked",
               had_one ? NULL : "It wants its\npassword",
               had_one ? "Retry" : "Unlock")) {
            break;
        }
        scene_manager_set_scene_state(
            uhf_app->scene_manager, UHFSceneLockTag, UHFWriteStepPasswordAsked);
        uhf_app->editor.target = UHFEditUsedPwd;
        scene_manager_next_scene(uhf_app->scene_manager, UHFSceneEditBytes);
        return true;
    }
    case UHFCustomEventWorkerFail:
    case UHFCustomEventWorkerManyTags:
    case UHFCustomEventWorkerNoAnswer:
    case UHFCustomEventWorkerNoPassword:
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
    uhf_worker_stop(uhf_app->worker);
    uhf_blink_stop(uhf_app);
    popup_reset(uhf_app->popup);
}
