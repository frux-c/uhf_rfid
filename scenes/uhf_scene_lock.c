#include "../uhf_app_i.h"

// Choose what to lock or unlock on the current tag

enum {
    UHFLockItemAction,
    UHFLockItemFirstBank,
};

static const char* const uhf_scene_lock_actions[] = {
    [M100LockWithPassword] = "Lock",
    [M100LockOpen] = "Unlock",
    [M100LockForever] = "Lock Forever",
    [M100LockOpenForever] = "Unlock Forever",
};

static const struct {
    const char* label;
    WriteMask mask;
} uhf_scene_lock_banks[] = {
    {"EPC", WRITE_EPC},
    {"TID", WRITE_TID},
    {"User", WRITE_USER},
    {"Passwords", WRITE_RFU},
};

static void uhf_scene_lock_show_action(VariableItem* item, const UHFWorker* worker) {
    variable_item_set_current_value_index(item, worker->lock_action);
    variable_item_set_current_value_text(item, uhf_scene_lock_actions[worker->lock_action]);
}

static void uhf_scene_lock_show_bank(VariableItem* item, bool chosen) {
    variable_item_set_current_value_index(item, chosen);
    variable_item_set_current_value_text(item, chosen ? "Yes" : "No");
}

static void uhf_scene_lock_set_action(VariableItem* item) {
    UHFApp* uhf_app = variable_item_get_context(item);
    uhf_app->worker->lock_action = variable_item_get_current_value_index(item);
    uhf_scene_lock_show_action(item, uhf_app->worker);
}

static void uhf_scene_lock_set_bank(VariableItem* item) {
    UHFApp* uhf_app = variable_item_get_context(item);
    uint8_t row = variable_item_list_get_selected_item_index(uhf_app->variable_item_list);
    WriteMask mask = uhf_scene_lock_banks[row - UHFLockItemFirstBank].mask;
    bool chosen = variable_item_get_current_value_index(item);
    if(chosen) {
        uhf_app->worker->lock_banks |= mask;
    } else {
        uhf_app->worker->lock_banks &= ~mask;
    }
    uhf_scene_lock_show_bank(item, chosen);
}

static void uhf_scene_lock_enter_callback(void* ctx, uint32_t index) {
    UHFApp* uhf_app = ctx;
    view_dispatcher_send_custom_event(uhf_app->view_dispatcher, index);
}

void uhf_scene_lock_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    VariableItemList* list = uhf_app->variable_item_list;
    VariableItem* item = variable_item_list_add(
        list, "Action", COUNT_OF(uhf_scene_lock_actions), uhf_scene_lock_set_action, uhf_app);
    uhf_scene_lock_show_action(item, uhf_app->worker);
    for(size_t i = 0; i < COUNT_OF(uhf_scene_lock_banks); i++) {
        item = variable_item_list_add(
            list, uhf_scene_lock_banks[i].label, 2, uhf_scene_lock_set_bank, uhf_app);
        uhf_scene_lock_show_bank(item, uhf_app->worker->lock_banks & uhf_scene_lock_banks[i].mask);
    }
    variable_item_list_add(list, "Start", 1, NULL, uhf_app);
    variable_item_list_set_enter_callback(list, uhf_scene_lock_enter_callback, uhf_app);
    variable_item_list_set_selected_item(
        list, scene_manager_get_scene_state(uhf_app->scene_manager, UHFSceneLock));
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewVariableItemList);
}

bool uhf_scene_lock_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    if(event.type != SceneManagerEventTypeCustom ||
       event.event != UHFLockItemFirstBank + COUNT_OF(uhf_scene_lock_banks)) {
        return false;
    }
    scene_manager_set_scene_state(uhf_app->scene_manager, UHFSceneLock, event.event);
    if(!uhf_app->worker->lock_banks) {
        notification_message(uhf_app->notifications, &sequence_error);
        return true;
    }
    const M100LockAction action = uhf_app->worker->lock_action;
    const bool lock = action == M100LockForever;
    if((lock || action == M100LockOpenForever) && !uhf_show_message(
                                                      uhf_app,
                                                      &I_WarningDolphinFlip_45x42,
                                                      lock ? "Lock Forever?" : "Unlock\nForever?",
                                                      "Nobody can\nundo this",
                                                      lock ? "Lock" : "Unlock")) {
        return true;
    }
    scene_manager_set_scene_state(uhf_app->scene_manager, UHFSceneLockTag, UHFWriteStepWrite);
    scene_manager_next_scene(uhf_app->scene_manager, UHFSceneLockTag);
    return true;
}

void uhf_scene_lock_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    uhf_reset_variable_item_list(uhf_app);
}
