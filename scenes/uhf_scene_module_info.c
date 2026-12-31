#include "../uhf_app_i.h"

void uhf_scene_module_info_callback_event(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventSuccess) uhf_app->device_verified = true;

    view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventVerifyDone);
}

void uhf_scene_module_info_widget_callback(GuiButtonType result, InputType type, void* ctx) {
    furi_assert(ctx);
    UHFApp* uhf_app = ctx;

    if(type == InputTypeShort) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, result);
    }
}

static bool uhf_scene_module_info_is_start(UHFApp* uhf_app) {
    return scene_manager_get_scene_state(uhf_app->scene_manager, UHFSceneModuleInfo) ==
           UHFModuleInfoStart;
}

// From the settings, the Back key is enough
static void uhf_scene_module_info_add_skip(UHFApp* uhf_app) {
    if(!uhf_scene_module_info_is_start(uhf_app)) return;
    widget_add_button_element(
        uhf_app->widget,
        GuiButtonTypeRight,
        "Skip",
        uhf_scene_module_info_widget_callback,
        uhf_app);
}

static void uhf_scene_module_info_show_detecting(UHFApp* uhf_app) {
    Widget* widget = uhf_app->widget;
    widget_reset(widget);
    widget_add_icon_element(widget, 0, 10, &I_DolphinWait_59x54);
    widget_add_string_multiline_element(
        widget, 68, 30, AlignLeft, AlignCenter, FontPrimary, "Detecting\nModule");
    uhf_scene_module_info_add_skip(uhf_app);
}

static void uhf_scene_module_info_start_verify(UHFApp* uhf_app) {
    uhf_app->device_verified = false;
    uhf_scene_module_info_show_detecting(uhf_app);
    uhf_worker_start(
        uhf_app->worker, UHFWorkerStateVerify, uhf_scene_module_info_callback_event, uhf_app);
}

static void uhf_scene_module_info_show_found(UHFApp* uhf_app) {
    Widget* widget = uhf_app->widget;
    M100ModuleInfo* info = uhf_app->worker->module->info;
    FuriString* text = furi_string_alloc();

    widget_reset(widget);
    widget_add_string_element(widget, 64, 1, AlignCenter, AlignTop, FontPrimary, "UHF Module");
    widget_add_line_element(widget, 0, 12, 127, 12);
    furi_string_printf(
        text, "HW: %s\nSW: %s\nMfr: %s", info->hw_version, info->sw_version, info->manufacturer);
    widget_add_text_scroll_element(widget, 2, 15, 118, 34, furi_string_get_cstr(text));
    furi_string_free(text);
}

static void uhf_scene_module_info_popup_callback(void* ctx) {
    UHFApp* uhf_app = ctx;
    view_dispatcher_send_custom_event(uhf_app->view_dispatcher, UHFCustomEventViewExit);
}

// At the start: the same screen with other text, then on to the main menu. Any key does that
// sooner.
static void uhf_scene_module_info_show_name(UHFApp* uhf_app) {
    char name[16];
    if(!uhf_get_module_name(uhf_app, name, sizeof(name))) name[0] = '\0';
    snprintf(
        uhf_app->text_store,
        sizeof(uhf_app->text_store),
        "%s%sModule\nFound!",
        name,
        name[0] ? "\n" : "");
    Popup* popup = uhf_app->popup;
    popup_set_icon(popup, 0, 10, &I_DolphinWait_59x54);
    popup_set_header(popup, uhf_app->text_store, 68, 30, AlignLeft, AlignCenter);
    popup_set_timeout(popup, 1000);
    popup_set_context(popup, uhf_app);
    popup_set_callback(popup, uhf_scene_module_info_popup_callback);
    popup_enable_timeout(popup);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewPopup);
}

static void uhf_scene_module_info_show_missing(UHFApp* uhf_app) {
    Widget* widget = uhf_app->widget;

    widget_reset(widget);
    widget_add_string_element(widget, 3, 3, AlignLeft, AlignTop, FontPrimary, "No Module");
    widget_add_string_multiline_element(
        widget, 3, 18, AlignLeft, AlignTop, FontSecondary, "Check wiring\nand 5V");
    widget_add_icon_element(widget, 79, 0, &I_DolphinCry_49x54);
    uhf_scene_module_info_add_skip(uhf_app);
    widget_add_button_element(
        widget, GuiButtonTypeLeft, "Retry", uhf_scene_module_info_widget_callback, uhf_app);
}

void uhf_scene_module_info_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    if(uhf_app->device_verified) {
        uhf_scene_module_info_show_found(uhf_app);
    } else {
        uhf_scene_module_info_start_verify(uhf_app);
    }
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewWidget);
}

// To the main menu, or back to the settings
static bool uhf_scene_module_info_leave(UHFApp* uhf_app) {
    return uhf_scene_module_info_is_start(uhf_app) ?
               scene_manager_search_and_switch_to_another_scene(
                   uhf_app->scene_manager, UHFSceneStart) :
               scene_manager_previous_scene(uhf_app->scene_manager);
}

bool uhf_scene_module_info_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type == SceneManagerEventTypeBack) {
        // not consumed: the app exits if this is the first scene
        uhf_worker_change_state(uhf_app->worker, UHFWorkerStateStop);
        return false;
    }
    if(event.type != SceneManagerEventTypeCustom) return false;
    if(event.event == GuiButtonTypeRight || event.event == UHFCustomEventViewExit) {
        return uhf_scene_module_info_leave(uhf_app);
    }
    if(event.event == GuiButtonTypeLeft) {
        uhf_worker_stop(uhf_app->worker);
        uhf_scene_module_info_start_verify(uhf_app);
        return true;
    }
    if(event.event != UHFCustomEventVerifyDone) return false;
    if(!uhf_app->device_verified) {
        uhf_scene_module_info_show_missing(uhf_app);
    } else if(uhf_scene_module_info_is_start(uhf_app)) {
        uhf_scene_module_info_show_name(uhf_app);
    } else {
        uhf_scene_module_info_show_found(uhf_app);
    }
    return true;
}

void uhf_scene_module_info_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    // Stop worker
    uhf_worker_stop(uhf_app->worker);
    // Clear views
    widget_reset(uhf_app->widget);
    popup_reset(uhf_app->popup);
}
