#include "../uhf_app_i.h"

// Choose what to lock or unlock on the current tag

static VariableItem* uhf_scene_lock_start_item; // says what it will do

enum {
    UHFLockItemAction,
    UHFLockItemForever,
    UHFLockItemFirstBank,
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

static bool uhf_scene_lock_unlocks(const UHFWorker* worker) {
    return worker->lock_action == M100LockOpen || worker->lock_action == M100LockOpenForever;
}

static bool uhf_scene_lock_is_forever(const UHFWorker* worker) {
    return worker->lock_action == M100LockForever || worker->lock_action == M100LockOpenForever;
}

static void uhf_scene_lock_choose(UHFWorker* worker, bool unlock, bool forever) {
    worker->lock_action = unlock ? (forever ? M100LockOpenForever : M100LockOpen) :
                                   (forever ? M100LockForever : M100LockWithPassword);
}

static void uhf_scene_lock_show_action(VariableItem* item, bool unlock) {
    variable_item_set_current_value_index(item, unlock);
    variable_item_set_current_value_text(item, unlock ? "Unlock" : "Lock");
}

static void uhf_scene_lock_show_start(const UHFWorker* worker) {
    const bool forever = uhf_scene_lock_is_forever(worker);
    variable_item_set_item_label(
        uhf_scene_lock_start_item,
        uhf_scene_lock_unlocks(worker) ? (forever ? "Unlock Forever" : "Unlock Now") :
                                         (forever ? "Lock Forever" : "Lock Now"));
}

static void uhf_scene_lock_show_yes(VariableItem* item, bool chosen) {
    variable_item_set_current_value_index(item, chosen);
    variable_item_set_current_value_text(item, chosen ? "Yes" : "No");
}

static void uhf_scene_lock_set_action(VariableItem* item) {
    UHFApp* uhf_app = variable_item_get_context(item);
    const bool unlock = variable_item_get_current_value_index(item);
    uhf_scene_lock_choose(uhf_app->worker, unlock, uhf_scene_lock_is_forever(uhf_app->worker));
    uhf_scene_lock_show_action(item, unlock);
    uhf_scene_lock_show_start(uhf_app->worker);
}

static void uhf_scene_lock_set_forever(VariableItem* item) {
    UHFApp* uhf_app = variable_item_get_context(item);
    const bool forever = variable_item_get_current_value_index(item);
    uhf_scene_lock_choose(uhf_app->worker, uhf_scene_lock_unlocks(uhf_app->worker), forever);
    uhf_scene_lock_show_yes(item, forever);
    uhf_scene_lock_show_start(uhf_app->worker);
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
    uhf_scene_lock_show_yes(item, chosen);
}

static void uhf_scene_lock_enter_callback(void* ctx, uint32_t index) {
    UHFApp* uhf_app = ctx;
    view_dispatcher_send_custom_event(uhf_app->view_dispatcher, index);
}

void uhf_scene_lock_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    VariableItemList* list = uhf_app->variable_item_list;
    VariableItem* item =
        variable_item_list_add(list, "Action", 2, uhf_scene_lock_set_action, uhf_app);
    uhf_scene_lock_show_action(item, uhf_scene_lock_unlocks(uhf_app->worker));
    item = variable_item_list_add(list, "Forever", 2, uhf_scene_lock_set_forever, uhf_app);
    uhf_scene_lock_show_yes(item, uhf_scene_lock_is_forever(uhf_app->worker));
    for(size_t i = 0; i < COUNT_OF(uhf_scene_lock_banks); i++) {
        item = variable_item_list_add(
            list, uhf_scene_lock_banks[i].label, 2, uhf_scene_lock_set_bank, uhf_app);
        uhf_scene_lock_show_yes(item, uhf_app->worker->lock_banks & uhf_scene_lock_banks[i].mask);
    }
    uhf_scene_lock_start_item = variable_item_list_add(list, "", 1, NULL, uhf_app);
    uhf_scene_lock_show_start(uhf_app->worker);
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
        uhf_show_message(
            uhf_app,
            &I_WarningDolphinFlip_45x42,
            "Choose a Bank",
            "Set at least\none to Yes",
            NULL);
        return true;
    }
    const bool unlock = uhf_scene_lock_unlocks(uhf_app->worker);
    if(uhf_scene_lock_is_forever(uhf_app->worker) &&
       !uhf_show_message(
           uhf_app,
           &I_WarningDolphinFlip_45x42,
           unlock ? "Unlock\nForever?" : "Lock Forever?",
           "Nobody can\nundo this",
           unlock ? "Unlock" : "Lock")) {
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
