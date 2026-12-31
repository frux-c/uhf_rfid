#include "../uhf_app_i.h"

// Changes the UMI bit in the PC of the current tag, or of the one just written, like from 3000 to
// 3400

static uint16_t uhf_scene_switch_pc_get_new(UHFApp* uhf_app) {
    const uint16_t pc = uhf_tag_get_epc_pc(uhf_app->uhf_device->uhf_tag_wrapper->uhf_tag);
    return (pc & ~UHF_PC_UMI) | uhf_app->worker->wanted_umi;
}

void uhf_open_switch_pc(UHFApp* uhf_app, bool written) {
    UHFWorker* worker = uhf_app->worker;
    const uint16_t umi = uhf_tag_get_epc_pc(uhf_app->uhf_device->uhf_tag_wrapper->uhf_tag) &
                         UHF_PC_UMI;
    // the tag just written is to have the one of the original
    worker->switch_written = written;
    worker->wanted_umi = written ? umi : umi ^ UHF_PC_UMI;
    char header[16];
    snprintf(header, sizeof(header), "PC to %04X?", uhf_scene_switch_pc_get_new(uhf_app));
    if(uhf_show_message(
           uhf_app,
           &I_WarningDolphinFlip_45x42,
           header,
           worker->wanted_umi ? "May change the\n1st User word" : "May erase the\n1st User word",
           "Switch")) {
        scene_manager_next_scene(uhf_app->scene_manager, UHFSceneSwitchPc);
    }
}

static void uhf_scene_switch_pc_worker_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventAborted) return;
    view_dispatcher_send_custom_event(
        uhf_app->view_dispatcher,
        event == UHFWorkerEventSuccess  ? UHFCustomEventWorkerExit :
        event == UHFWorkerEventManyTags ? UHFCustomEventWorkerManyTags :
        event == UHFWorkerEventNoAnswer ? UHFCustomEventWorkerNoAnswer :
        event == UHFWorkerEventLocked   ? UHFCustomEventWorkerLocked :
                                          UHFCustomEventWorkerFail);
}

void uhf_scene_switch_pc_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    Popup* popup = uhf_app->popup;
    popup_set_header(popup, "Switching\n[UHF] RFID\nTag", 68, 30, AlignLeft, AlignTop);
    popup_set_icon(popup, 0, 3, &I_RFIDDolphinSend_97x61);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
    uhf_worker_start(
        uhf_app->worker, UHFWorkerStateSwitchPc, uhf_scene_switch_pc_worker_callback, uhf_app);
    uhf_blink_start(uhf_app);
}

static void uhf_scene_switch_pc_show_done(UHFApp* uhf_app) {
    const UHFWorker* worker = uhf_app->worker;
    char header[16];
    char text[40] = "User is as\nit was";
    snprintf(header, sizeof(header), "PC Is %04X", uhf_scene_switch_pc_get_new(uhf_app));
    if(worker->old_user_word != worker->new_user_word) {
        snprintf(
            text,
            sizeof(text),
            "1st User word\nwas %04X\nnow %04X",
            worker->old_user_word,
            worker->new_user_word);
    }
    uhf_show_message(uhf_app, &I_DolphinHappyFlip_59x63, header, text, NULL);
}

bool uhf_scene_switch_pc_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom) return false;
    uhf_blink_stop(uhf_app);
    if(event.event == UHFCustomEventWorkerExit) {
        notification_message(uhf_app->notifications, &sequence_success);
        uhf_scene_switch_pc_show_done(uhf_app);
        return scene_manager_previous_scene(uhf_app->scene_manager);
    }
    notification_message(uhf_app->notifications, &sequence_error);
    if(event.event == UHFCustomEventWorkerManyTags) {
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "Several Tags", "Move the\nothers away", NULL);
    } else if(event.event == UHFCustomEventWorkerNoAnswer) {
        uhf_show_message(uhf_app, &I_DolphinCry_49x54, "No Answer", "Move closer", NULL);
    } else if(event.event == UHFCustomEventWorkerLocked) {
        uhf_show_message(
            uhf_app,
            &I_WarningDolphinFlip_45x42,
            "Tag Is Locked",
            "Set password\nin Settings",
            NULL);
    } else if(uhf_app->worker->wrong_tag) {
        uhf_show_message(uhf_app, &I_DolphinMad_66x47, "Wrong Tag", "Nothing\nchanged", NULL);
    } else {
        uhf_show_message(
            uhf_app, &I_DolphinCry_49x54, "Not Changed", "This tag's PC\nis fixed", NULL);
    }
    return scene_manager_previous_scene(uhf_app->scene_manager);
}

void uhf_scene_switch_pc_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    uhf_worker_stop(uhf_app->worker);
    uhf_blink_stop(uhf_app);
    uhf_warn_not_put_back(uhf_app);
    popup_reset(uhf_app->popup);
}
