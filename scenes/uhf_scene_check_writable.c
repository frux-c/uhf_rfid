#include "../uhf_app_i.h"

// Shows which banks of the current tag can be written. That changes a bit, and puts it back.

static void uhf_scene_check_writable_start(UHFApp* uhf_app) {
    uhf_worker_start(
        uhf_app->worker, UHFWorkerStateCheckWritable, uhf_worker_event_callback, uhf_app);
    uhf_check_view_refresh(uhf_app->check_view, uhf_app->worker);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewCheck);
    uhf_blink_start(uhf_app);
}

void uhf_scene_check_writable_on_enter(void* ctx) {
    uhf_scene_check_writable_start(ctx);
}

static void uhf_scene_check_writable_show(UHFApp* uhf_app) {
    static const char* const banks[] = {"EPC", "TID", "User", "RFU"};
    static const char* const texts[] = {
        [UHFWritableYes] = "Yes",
        [UHFWritableWithPassword] = "Yes, with pwd",
        [UHFWritableUnknown] = "Needs password",
        [UHFWritableNo] = "Never",
        [UHFWritableNoBank] = "No such bank",
        [UHFWritableUnheard] = "No answer",
    };
    Widget* widget = uhf_app->widget;
    widget_reset(widget);
    widget_add_string_element(widget, 2, 1, AlignLeft, AlignTop, FontPrimary, "Can Write");
    bool happy = true; // about everything but the TID, which most tags have locked
    for(size_t i = 0; i < COUNT_OF(banks); i++) {
        const UHFWritable writable = uhf_app->worker->writable[i];
        // next to the dolphin there is only room for these
        if(writable != UHFWritableYes && !(i == 1 && writable == UHFWritableNo)) happy = false;
        uhf_widget_add_field(widget, 2, 30, 15 + 12 * i, banks[i], texts[writable]);
    }
    if(happy) widget_add_icon_element(widget, 69, 1, &I_DolphinHappyFlip_59x63);
    widget_add_line_element(widget, 0, 12, happy ? 66 : 127, 12);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewWidget);
}

bool uhf_scene_check_writable_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type == SceneManagerEventTypeTick) {
        uhf_check_view_refresh(uhf_app->check_view, uhf_app->worker);
        return true;
    }
    if(event.type != SceneManagerEventTypeCustom) return false;
    uhf_blink_stop(uhf_app);
    if(event.event == UHFCustomEventWorkerExit) {
        notification_message(uhf_app->notifications, &sequence_success);
        uhf_scene_check_writable_show(uhf_app);
        return true;
    }
    notification_message(uhf_app->notifications, &sequence_error);
    // if a word of the tag is still changed, that is told on leaving
    const bool lost = event.event == UHFCustomEventWorkerNoModule &&
                      !uhf_app->worker->not_put_back;
    const bool many = event.event == UHFCustomEventWorkerManyTags;
    if((many && uhf_ask_retry_many(uhf_app)) || (lost && uhf_ask_retry_module(uhf_app, NULL))) {
        uhf_worker_stop(uhf_app->worker);
        uhf_scene_check_writable_start(uhf_app);
        return true;
    }
    if(!many && !lost) uhf_show_worker_error(uhf_app, event.event);
    return scene_manager_previous_scene(uhf_app->scene_manager);
}

void uhf_scene_check_writable_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    uhf_worker_stop(uhf_app->worker);
    uhf_blink_stop(uhf_app);
    uhf_warn_not_put_back(uhf_app);
    widget_reset(uhf_app->widget);
}
