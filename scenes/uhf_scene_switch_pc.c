#include "../uhf_app_i.h"

// Gives the tag that was just written the UMI bit in the PC of the original, like 3400 instead of
// 3000

static uint16_t uhf_scene_switch_pc_get_new(UHFApp* uhf_app) {
    return (uhf_app->worker->written_epc.pc & ~UHF_PC_UMI) | uhf_app->worker->wanted_umi;
}

void uhf_open_switch_pc(UHFApp* uhf_app) {
    UHFWorker* worker = uhf_app->worker;
    worker->wanted_umi = worker->written_epc.pc & UHF_PC_UMI;
    char header[24];
    snprintf(
        header,
        sizeof(header),
        "PC %04X, not %04X",
        worker->written_pc,
        uhf_scene_switch_pc_get_new(uhf_app));
    // no icon, for the reason to fit. Fix works on the tag again, like Retry, so it's on the left
    DialogMessageButton button = uhf_show_step(
        uhf_app,
        NULL,
        header,
        worker->wanted_umi ?
            "Readers that check the PC\nwon't accept it. A fix may\nchange the 1st User word." :
            "Readers that check the PC\nwon't accept it. A fix may\nerase the 1st User word.",
        "Fix",
        "Skip");
    if(button == DialogMessageButtonLeft) {
        scene_manager_next_scene(uhf_app->scene_manager, UHFSceneSwitchPc);
    }
}

void uhf_scene_switch_pc_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    Popup* popup = uhf_app->popup;
    popup_set_header(popup, "Fixing PC", 68, 30, AlignLeft, AlignTop);
    popup_set_icon(popup, 0, 3, &I_RFIDDolphinSend_97x61);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
    uhf_worker_start(uhf_app->worker, UHFWorkerStateSwitchPc, uhf_worker_event_callback, uhf_app);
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
    if(event.event != UHFCustomEventWorkerNoModule) {
        uhf_app->worker->maybe_switched = false; // the user hears about it now
    }
    const bool done = event.event == UHFCustomEventWorkerExit;
    notification_message(uhf_app->notifications, done ? &sequence_success : &sequence_error);
    if(done) {
        uhf_scene_switch_pc_show_done(uhf_app);
    } else if(event.event == UHFCustomEventWorkerSamePc) {
        char header[16];
        snprintf(header, sizeof(header), "PC Is %04X", uhf_scene_switch_pc_get_new(uhf_app));
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, header, "Is this the\noriginal?", NULL);
    } else if(event.event == UHFCustomEventWorkerLocked) {
        uhf_show_message(
            uhf_app, &I_DolphinSulk_57x47, "Tag Is Locked", "Set password\nin Settings", NULL);
    } else if(!uhf_show_worker_error(uhf_app, event.event)) {
        uhf_show_message(
            uhf_app, &I_DolphinCry_49x54, "Not Changed", "This tag won't\nchange its PC", NULL);
    }
    return scene_manager_previous_scene(uhf_app->scene_manager);
}

void uhf_scene_switch_pc_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    UHFWorker* worker = uhf_app->worker;
    uhf_worker_stop(worker);
    uhf_blink_stop(uhf_app);
    uhf_warn_not_put_back(uhf_app);
    if(worker->maybe_switched) {
        // the user left before it was done, or before hearing that it is
        worker->maybe_switched = false;
        if(worker->old_user_word != worker->new_user_word) {
            uhf_scene_switch_pc_show_done(uhf_app);
        } else {
            char header[16];
            snprintf(header, sizeof(header), "PC Is %04X", uhf_scene_switch_pc_get_new(uhf_app));
            uhf_show_message(
                uhf_app, &I_WarningDolphinFlip_45x42, header, "or as before.\nRead it again", NULL);
        }
    }
    popup_reset(uhf_app->popup);
}
