#include "../uhf_app_i.h"

// Shows which banks of the current tag can be written. That changes a bit, and puts it back.

static void uhf_scene_check_writable_worker_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventAborted) return;
    view_dispatcher_send_custom_event(
        uhf_app->view_dispatcher,
        event == UHFWorkerEventSuccess  ? UHFCustomEventWorkerExit :
        event == UHFWorkerEventManyTags ? UHFCustomEventWorkerManyTags :
        event == UHFWorkerEventNoAnswer ? UHFCustomEventWorkerNoAnswer :
                                          UHFCustomEventWorkerFail);
}

void uhf_scene_check_writable_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    Popup* popup = uhf_app->popup;
    popup_set_header(popup, "Checking\n[UHF] RFID\nTag", 68, 30, AlignLeft, AlignTop);
    popup_set_icon(popup, 0, 3, &I_RFIDDolphinSend_97x61);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
    uhf_worker_start(
        uhf_app->worker,
        UHFWorkerStateCheckWritable,
        uhf_scene_check_writable_worker_callback,
        uhf_app);
    uhf_blink_start(uhf_app);
}

static void uhf_scene_check_writable_show(UHFApp* uhf_app) {
    static const char* const banks[] = {"EPC", "TID", "User", "RFU"};
    static const char* const texts[] = {
        [UHFWritableYes] = "Yes",
        [UHFWritableWithPassword] = "With password",
        [UHFWritableUnknown] = "Locked",
        [UHFWritableNo] = "No",
        [UHFWritableNoBank] = "None",
    };
    Widget* widget = uhf_app->widget;
    widget_reset(widget);
    widget_add_string_element(widget, 2, 1, AlignLeft, AlignTop, FontPrimary, "Can Write");
    bool happy = true; // about everything but the TID, which most tags have locked
    for(size_t i = 0; i < COUNT_OF(banks); i++) {
        const UHFWritable writable = uhf_app->worker->writable[i];
        // next to the dolphin there is no room for "With password"
        if(i == 1 ? writable == UHFWritableWithPassword : writable != UHFWritableYes)
            happy = false;
        uhf_widget_add_field(widget, 2, 30, 15 + 12 * i, banks[i], texts[writable]);
    }
    if(happy) widget_add_icon_element(widget, 69, 1, &I_DolphinHappyFlip_59x63);
    widget_add_line_element(widget, 0, 12, happy ? 66 : 127, 12);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewWidget);
}

bool uhf_scene_check_writable_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom) return false;
    uhf_blink_stop(uhf_app);
    if(event.event == UHFCustomEventWorkerExit) {
        notification_message(uhf_app->notifications, &sequence_success);
        uhf_scene_check_writable_show(uhf_app);
        return true;
    }
    notification_message(uhf_app->notifications, &sequence_error);
    if(event.event == UHFCustomEventWorkerManyTags) {
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "Several Tags", "Move the\nothers away", NULL);
    } else if(event.event == UHFCustomEventWorkerNoAnswer) {
        uhf_show_message(uhf_app, &I_DolphinCry_49x54, "No Answer", "Move closer", NULL);
    } else {
        uhf_show_message(uhf_app, &I_DolphinMad_66x47, "Wrong Tag", "Read it\nagain", NULL);
    }
    return scene_manager_previous_scene(uhf_app->scene_manager);
}

void uhf_scene_check_writable_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    uhf_worker_stop(uhf_app->worker);
    uhf_blink_stop(uhf_app);
    if(uhf_app->worker->not_put_back) {
        uhf_app->worker->not_put_back = false;
        notification_message(uhf_app->notifications, &sequence_error);
        uhf_show_message(
            uhf_app,
            &I_WarningDolphinFlip_45x42,
            "Tag Changed",
            "Write it back:\nWrite to Tag",
            NULL);
    }
    popup_reset(uhf_app->popup);
    widget_reset(uhf_app->widget);
}
