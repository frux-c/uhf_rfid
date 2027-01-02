#include "uhf_app_i.h"
#include "expansion/expansion.h"

// Returns a heap-allocated, NUL-terminated string. Caller must free() it.
char* convertToHexString(uint8_t* array, size_t length) {
    if(array == NULL || length == 0) {
        char* empty = malloc(1);
        empty[0] = '\0';
        return empty;
    }
    FuriString* temp_str = furi_string_alloc();

    for(size_t i = 0; i < length; i++) {
        furi_string_cat_printf(temp_str, "%02X ", array[i]);
    }
    const char* furi_str = furi_string_get_cstr(temp_str);

    size_t str_len = strlen(furi_str);
    char* str = (char*)malloc(sizeof(char) * (str_len + 1));

    memcpy(str, furi_str, str_len + 1);
    furi_string_free(temp_str);
    return str;
}

void uhf_format_hex_words(FuriString* out, const uint8_t* data, size_t size) {
    for(size_t i = 0; i < size; i++) {
        if(i % UHF_HEX_BYTES_PER_LINE == 0) {
            if(i) furi_string_push_back(out, '\n');
            furi_string_cat_str(out, "\e*");
        } else if(i % 2 == 0) {
            furi_string_push_back(out, ' ');
        }
        furi_string_cat_printf(out, "%02X", data[i]);
    }
}

void uhf_format_banks(FuriString* out, uint8_t banks, size_t per_line) {
    const struct {
        WriteMask mask;
        const char* name;
    } names[] = {{WRITE_EPC, "EPC"}, {WRITE_TID, "TID"}, {WRITE_USER, "User"}, {WRITE_RFU, "RFU"}};
    size_t count = 0;
    for(size_t i = 0; i < COUNT_OF(names); i++) {
        if(!(banks & names[i].mask)) continue;
        if(count) furi_string_cat_str(out, count % per_line ? " + " : "\n+ ");
        furi_string_cat_str(out, names[i].name);
        count++;
    }
}

void uhf_widget_add_field(
    Widget* widget,
    uint8_t x,
    uint8_t value_x,
    uint8_t y,
    const char* label,
    const char* value) {
    widget_add_string_element(widget, x, y, AlignLeft, AlignTop, FontPrimary, label);
    widget_add_string_element(widget, value_x, y, AlignLeft, AlignTop, FontKeyboard, value);
}

void uhf_widget_add_pc_crc(Widget* widget, uint8_t y, UHFTag* uhf_tag) {
    char value[5];
    snprintf(value, sizeof(value), "%04X", uhf_tag_get_epc_pc(uhf_tag));
    uhf_widget_add_field(widget, 2, 19, y, "PC", value);
    snprintf(value, sizeof(value), "%04X", uhf_tag_get_epc_crc(uhf_tag));
    uhf_widget_add_field(widget, 54, 79, y, "CRC", value);
}

bool uhf_custom_event_callback(void* ctx, uint32_t event) {
    furi_assert(ctx);
    UHFApp* uhf_app = ctx;
    return scene_manager_handle_custom_event(uhf_app->scene_manager, event);
}

bool uhf_back_event_callback(void* ctx) {
    furi_assert(ctx);
    UHFApp* uhf_app = ctx;
    return scene_manager_handle_back_event(uhf_app->scene_manager);
}

void uhf_tick_event_callback(void* ctx) {
    furi_assert(ctx);
    UHFApp* uhf_app = ctx;
    scene_manager_handle_tick_event(uhf_app->scene_manager);
}

typedef struct {
    bool show;
    bool ready;
    char name[9]; // of the module
} UHFStatusModel;

static void uhf_status_draw_callback(Canvas* canvas, void* _model) {
    const UHFStatusModel* model = _model;
    if(!model->show) return;
    const char* text = model->ready ? model->name : "No module";
    canvas_set_font(canvas, FontSecondary);
    canvas_set_color(canvas, ColorXOR); // the menu item below may be the selected one
    canvas_draw_str_aligned(canvas, 119, 12, AlignRight, AlignBottom, text);
    if(model->ready) {
        const int32_t x = 119 - canvas_string_width(canvas, text) - 10;
        canvas_draw_line(canvas, x, 8, x + 2, 10);
        canvas_draw_line(canvas, x + 3, 9, x + 6, 6);
    }
    canvas_set_color(canvas, ColorBlack);
}

bool uhf_get_module_name(UHFApp* uhf_app, char* name, size_t size) {
    // like "M100 26dBm V1.0"; all of it is in Settings, Module Info
    const char* version = uhf_app->worker->module->info->hw_version;
    if(!uhf_app->worker->ready || !version) return false;
    strlcpy(name, version, size);
    name[strcspn(name, " ")] = '\0';
    return true;
}

void uhf_show_module_status(UHFApp* uhf_app, bool show) {
    with_view_model(
        uhf_app->status_view,
        UHFStatusModel * model,
        {
            model->show = show;
            model->ready = uhf_get_module_name(uhf_app, model->name, sizeof(model->name));
        },
        true);
}

UHFApp* uhf_alloc() {
    UHFApp* uhf_app = (UHFApp*)malloc(sizeof(UHFApp));
    uhf_app->view_dispatcher = view_dispatcher_alloc();
    uhf_app->scene_manager = scene_manager_alloc(&uhf_scene_handlers, uhf_app);
    view_dispatcher_set_event_callback_context(uhf_app->view_dispatcher, uhf_app);
    view_dispatcher_set_custom_event_callback(uhf_app->view_dispatcher, uhf_custom_event_callback);
    view_dispatcher_set_navigation_event_callback(
        uhf_app->view_dispatcher, uhf_back_event_callback);
    view_dispatcher_set_tick_event_callback(
        uhf_app->view_dispatcher, uhf_tick_event_callback, 100);

    // Open GUI record
    uhf_app->gui = furi_record_open(RECORD_GUI);
    view_dispatcher_attach_to_gui(
        uhf_app->view_dispatcher, uhf_app->gui, ViewDispatcherTypeFullscreen);

    //worker
    uhf_app->worker = uhf_worker_alloc();

    // device
    uhf_app->uhf_device = uhf_device_alloc();

    UHFTagWrapper* uhf_tag_wrapper = uhf_tag_wrapper_alloc();

    // // point tag object to worker
    uhf_app->worker->uhf_tag_wrapper = uhf_tag_wrapper;
    uhf_app->uhf_device->uhf_tag_wrapper = uhf_tag_wrapper;

    uhf_device_load_settings(&uhf_app->worker->settings);

    // Open Notification record
    uhf_app->notifications = furi_record_open(RECORD_NOTIFICATION);

    // Variable Item List
    uhf_app->variable_item_list = variable_item_list_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher,
        UHFViewVariableItemList,
        variable_item_list_get_view(uhf_app->variable_item_list));

    // Submenu
    uhf_app->submenu = submenu_alloc();
    uhf_app->status_view = view_alloc();
    view_allocate_model(uhf_app->status_view, ViewModelTypeLocking, sizeof(UHFStatusModel));
    view_set_draw_callback(uhf_app->status_view, uhf_status_draw_callback);
    uhf_app->menu_stack = view_stack_alloc();
    view_stack_add_view(uhf_app->menu_stack, submenu_get_view(uhf_app->submenu));
    view_stack_add_view(uhf_app->menu_stack, uhf_app->status_view);
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewMenu, view_stack_get_view(uhf_app->menu_stack));

    // Popup
    uhf_app->popup = popup_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewPopup, popup_get_view(uhf_app->popup));

    // Loading
    uhf_app->loading = loading_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewLoading, loading_get_view(uhf_app->loading));

    // Text Input
    uhf_app->text_input = text_input_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewTextInput, text_input_get_view(uhf_app->text_input));

    // Custom Widget
    uhf_app->widget = widget_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewWidget, widget_get_view(uhf_app->widget));

    // Byte Input
    uhf_app->byte_input = byte_input_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher, UHFViewByteInput, byte_input_get_view(uhf_app->byte_input));

    // Number Input
    uhf_app->number_input = number_input_alloc();
    view_dispatcher_add_view(
        uhf_app->view_dispatcher,
        UHFViewNumberInput,
        number_input_get_view(uhf_app->number_input));

    // Multi-read tag list
    uhf_app->tag_list_view = uhf_tag_list_view_alloc(uhf_app->worker->tag_list);
    view_dispatcher_add_view(
        uhf_app->view_dispatcher,
        UHFViewTagList,
        uhf_tag_list_view_get_view(uhf_app->tag_list_view));

    // Progress of the writable check
    uhf_app->check_view = uhf_check_view_alloc();
    view_dispatcher_add_view(uhf_app->view_dispatcher, UHFViewCheck, uhf_app->check_view);

    return uhf_app;
}

void uhf_free(UHFApp* uhf_app) {
    furi_assert(uhf_app);

    // Submenu
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewMenu);
    view_stack_remove_view(uhf_app->menu_stack, uhf_app->status_view);
    view_stack_remove_view(uhf_app->menu_stack, submenu_get_view(uhf_app->submenu));
    view_stack_free(uhf_app->menu_stack);
    view_free(uhf_app->status_view);
    submenu_free(uhf_app->submenu);

    // Popup
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewPopup);
    popup_free(uhf_app->popup);

    // Loading
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewLoading);
    loading_free(uhf_app->loading);

    // TextInput
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewTextInput);
    text_input_free(uhf_app->text_input);

    // Custom Widget
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewWidget);
    widget_free(uhf_app->widget);

    // Byte Input
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewByteInput);
    byte_input_free(uhf_app->byte_input);

    // Number Input
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewNumberInput);
    number_input_free(uhf_app->number_input);

    // Multi-read tag list (before the worker, which owns the list it shows)
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewTagList);
    uhf_tag_list_view_free(uhf_app->tag_list_view);

    // Progress of the writable check
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewCheck);
    view_free(uhf_app->check_view);

    // Variable Item List
    view_dispatcher_remove_view(uhf_app->view_dispatcher, UHFViewVariableItemList);
    variable_item_list_free(uhf_app->variable_item_list);

    // Worker (stop before freeing the tag it may still be using)
    uhf_worker_stop(uhf_app->worker);
    UHFTagWrapper* uhf_tag_wrapper = uhf_app->worker->uhf_tag_wrapper;
    uhf_worker_free(uhf_app->worker);

    // Tag
    uhf_tag_wrapper_free(uhf_tag_wrapper);

    // Device
    uhf_device_free(uhf_app->uhf_device);

    // View Dispatcher
    view_dispatcher_free(uhf_app->view_dispatcher);

    // Scene Manager
    scene_manager_free(uhf_app->scene_manager);

    // GUI
    furi_record_close(RECORD_GUI);
    uhf_app->gui = NULL;

    // Notifications
    furi_record_close(RECORD_NOTIFICATION);
    uhf_app->notifications = NULL;

    free(uhf_app);
}

static const NotificationSequence uhf_sequence_blink_start_cyan = {
    &message_blink_start_10,
    &message_blink_set_color_cyan,
    &message_do_not_reset,
    NULL,
};

static const NotificationSequence uhf_sequence_blink_stop = {
    &message_blink_stop,
    NULL,
};

void uhf_blink_start(UHFApp* uhf_app) {
    notification_message(uhf_app->notifications, &uhf_sequence_blink_start_cyan);
}

void uhf_blink_stop(UHFApp* uhf_app) {
    notification_message(uhf_app->notifications, &uhf_sequence_blink_stop);
}

void uhf_add_tag_menu_items(UHFApp* uhf_app, SubmenuItemCallback callback) {
    Submenu* submenu = uhf_app->submenu;
    UHFTagChip chip;
    submenu_add_item(submenu, "Edit", UHFTagMenuEdit, callback, uhf_app);
    if(!uhf_tag_get_chip(uhf_app->uhf_device->uhf_tag_wrapper->uhf_tag, &chip)) return;
    if(uhf_tag_chip_has_led(&chip)) {
        submenu_add_item(submenu, "Flash LED", UHFTagMenuLed, callback, uhf_app);
    }
    if(uhf_tag_chip_has_temperature(&chip)) {
        submenu_add_item(submenu, "Read Temperature", UHFTagMenuTemperature, callback, uhf_app);
    }
}

bool uhf_open_tag_menu_item(UHFApp* uhf_app, uint32_t item) {
    SceneManager* scene_manager = uhf_app->scene_manager;
    if(item == UHFTagMenuEdit) {
        uhf_editor_begin(&uhf_app->editor, uhf_app->uhf_device->uhf_tag_wrapper->uhf_tag);
        scene_manager_set_scene_state(scene_manager, UHFSceneEdit, 0);
        scene_manager_next_scene(scene_manager, UHFSceneEdit);
        return true;
    }
    if(item == UHFTagMenuLed || item == UHFTagMenuTemperature) {
        scene_manager_set_scene_state(
            scene_manager,
            UHFSceneSpecial,
            item == UHFTagMenuLed ? UHFSpecialLed : UHFSpecialTemperature);
        scene_manager_next_scene(scene_manager, UHFSceneSpecial);
        return true;
    }
    return false;
}

static void uhf_ignore_enter_callback(void* ctx, uint32_t index) {
    UNUSED(ctx);
    UNUSED(index);
}

void uhf_reset_variable_item_list(UHFApp* uhf_app) {
    // the list doesn't accept NULL
    variable_item_list_set_enter_callback(
        uhf_app->variable_item_list, uhf_ignore_enter_callback, NULL);
    variable_item_list_set_selected_item(uhf_app->variable_item_list, 0);
    variable_item_list_reset(uhf_app->variable_item_list);
}

DialogMessageButton
    uhf_ask(UHFApp* uhf_app, const char* question, const char* left, const char* right) {
    DialogMessage* message = dialog_message_alloc();
    dialog_message_set_header(message, question, 6, 28, AlignLeft, AlignCenter);
    dialog_message_set_icon(message, &I_DolphinAsk_60x54, 68, 0);
    dialog_message_set_buttons(message, left, NULL, right);
    DialogMessageButton button = dialog_message_show(uhf_app->uhf_device->dialogs, message);
    dialog_message_free(message);
    return button;
}

DialogMessageButton uhf_show_step(
    UHFApp* uhf_app,
    const Icon* icon,
    const char* header,
    const char* text,
    const char* left,
    const char* action) {
    DialogMessage* message = dialog_message_alloc();
    if(text) {
        dialog_message_set_header(message, header, 3, 3, AlignLeft, AlignTop);
        uint8_t y = strchr(header, '\n') ? 29 : 18; // below the header
        dialog_message_set_text(message, text, 3, y, AlignLeft, AlignTop);
    } else {
        dialog_message_set_header(message, header, 6, 28, AlignLeft, AlignCenter);
    }
    // above the buttons, if it is small enough
    if(icon) {
        uint8_t height = icon_get_height(icon);
        dialog_message_set_icon(
            message, icon, 128 - icon_get_width(icon), height < 52 ? 52 - height : 0);
    }
    dialog_message_set_buttons(message, left, left || action ? NULL : "OK", action);
    DialogMessageButton button = dialog_message_show(uhf_app->uhf_device->dialogs, message);
    dialog_message_free(message);
    return button;
}

bool uhf_show_message(
    UHFApp* uhf_app,
    const Icon* icon,
    const char* header,
    const char* text,
    const char* action) {
    return uhf_show_step(uhf_app, icon, header, text, action ? "Back" : NULL, action) ==
           DialogMessageButtonRight;
}

void uhf_worker_event_callback(UHFWorkerEvent event, void* ctx) {
    UHFApp* uhf_app = ctx;
    if(event == UHFWorkerEventAborted) return;
    view_dispatcher_send_custom_event(
        uhf_app->view_dispatcher,
        event == UHFWorkerEventSuccess    ? UHFCustomEventWorkerExit :
        event == UHFWorkerEventManyTags   ? UHFCustomEventWorkerManyTags :
        event == UHFWorkerEventNoAnswer   ? UHFCustomEventWorkerNoAnswer :
        event == UHFWorkerEventLocked     ? UHFCustomEventWorkerLocked :
        event == UHFWorkerEventNoPassword ? UHFCustomEventWorkerNoPassword :
        event == UHFWorkerEventSamePc     ? UHFCustomEventWorkerSamePc :
        event == UHFWorkerEventWrongTag   ? UHFCustomEventWorkerWrongTag :
        event == UHFWorkerEventNoModule   ? UHFCustomEventWorkerNoModule :
                                            UHFCustomEventWorkerFail);
}

bool uhf_show_worker_error(UHFApp* uhf_app, uint32_t event) {
    if(event == UHFCustomEventWorkerManyTags) {
        uhf_show_message(
            uhf_app, &I_WarningDolphinFlip_45x42, "Several Tags", "Move the\nothers away", NULL);
    } else if(event == UHFCustomEventWorkerNoAnswer) {
        uhf_show_message(
            uhf_app, &I_DolphinCry_49x54, "No Answer", "Move closer,\nread it again", NULL);
    } else if(event == UHFCustomEventWorkerWrongTag) {
        uhf_show_message(uhf_app, &I_DolphinMad_66x47, "Wrong Tag", "Nothing\nchanged", NULL);
    } else if(event == UHFCustomEventWorkerNoModule) {
        uhf_show_message(uhf_app, &I_DolphinCry_49x54, "No Module", "Check wiring\nand 5V", NULL);
    } else {
        return false;
    }
    return true;
}

bool uhf_ask_retry(UHFApp* uhf_app, const Icon* icon, const char* header, const char* text) {
    return uhf_show_step(uhf_app, icon, header, text, "Retry", NULL) == DialogMessageButtonLeft;
}

bool uhf_ask_retry_many(UHFApp* uhf_app) {
    return uhf_ask_retry(
        uhf_app, &I_WarningDolphinFlip_45x42, "Several Tags", "Move the\nothers away");
}

bool uhf_ask_retry_module(UHFApp* uhf_app, const char* text) {
    return uhf_ask_retry(
        uhf_app, &I_DolphinCry_49x54, "No Module", text ? text : "Check wiring\nand 5V");
}

void uhf_warn_not_put_back(UHFApp* uhf_app) {
    UHFWorker* worker = uhf_app->worker;
    if(!worker->not_put_back) return;
    worker->not_put_back = false;
    static const char* const banks[] = {
        [RFUBank] = "RFU", [EPCBank] = "EPC", [TIDBank] = "TID", [UserBank] = "User"};
    char text[40];
    snprintf(
        text,
        sizeof(text),
        "%s word %u\nwas %04X.\nWrite it back",
        banks[worker->changed_bank],
        worker->changed_address,
        worker->changed_from);
    notification_message(uhf_app->notifications, &sequence_error);
    uhf_show_message(uhf_app, &I_WarningDolphinFlip_45x42, "Tag Changed", text, NULL);
}

void uhf_show_loading_popup(void* ctx, bool show) {
    UHFApp* uhf_app = ctx;
    if(show) {
        // Raise timer priority so that animations can play
        furi_timer_set_thread_priority(FuriTimerThreadPriorityElevated);
        view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewLoading);
    } else {
        // Restore default timer priority
        furi_timer_set_thread_priority(FuriTimerThreadPriorityNormal);
    }
}

int32_t uhf_app_main(void* ctx) {
    UNUSED(ctx);
    Expansion* expansion = furi_record_open(RECORD_EXPANSION);
    expansion_disable(expansion);
    bool is_5v_enabled_by_app = false;
    // enable 5v pin if not enabled
    if(!furi_hal_power_is_otg_enabled()) {
        furi_hal_power_enable_otg();
        is_5v_enabled_by_app = true;
    }
    UHFApp* uhf_app = uhf_alloc();
    // enter app
    scene_manager_next_scene(uhf_app->scene_manager, UHFSceneModuleInfo);
    view_dispatcher_run(uhf_app->view_dispatcher);
    // A module that keeps its power also keeps the baud rate, and other apps don't expect that
    uhf_worker_stop(uhf_app->worker);
    if(m100_get_baudrate(uhf_app->worker->module) == UHF_FAST_BAUDRATE) {
        m100_set_baudrate(uhf_app->worker->module, UHF_UART_DEFAULT_BAUDRATE);
    }
    // disable 5v pin if enabled by app
    if(is_5v_enabled_by_app) {
        furi_hal_power_disable_otg();
    }
    // exit app
    uhf_free(uhf_app);
    expansion_enable(expansion);
    furi_record_close(RECORD_EXPANSION);
    return 0;
}
