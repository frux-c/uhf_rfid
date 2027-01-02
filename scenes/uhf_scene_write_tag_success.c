#include "../uhf_app_i.h"

/*
 *  Write Success
 *  Wrote EPC + User
 *  ─────────────────────────
 *  E280 1160 6000 0209     (EPC that was written)
 *  1234 5678
 *  ◀ Again              Done ▶
 *
 *  If the tag shows another PC than the original, that and the reason come before the EPC. Then
 *  there is a button to try and change that. If it also refused some banks, those come first, and
 *  Again is Retry. If nothing was written, only those are shown, next to a sad dolphin.
 */

static void uhf_scene_write_tag_success_cat_refused(
    FuriString* text,
    const UHFWorker* worker,
    size_t banks_per_line) {
    if(!worker->refused) return;
    const uint8_t refused = worker->refused, known = worker->too_big | worker->unheard;
    const bool mixed = known && worker->too_big != refused && worker->unheard != refused;
    furi_string_cat(
        text,
        !known                     ? "Locked:" :
        worker->too_big == refused ? "Too big:" :
        worker->unheard == refused ? "No answer:" :
        worker->unheard            ? "Not written:" :
                                     "Locked/too big:");
    // next to the dolphin the banks need their own line
    furi_string_push_back(text, mixed || banks_per_line < 4 ? '\n' : ' ');
    uhf_format_banks(text, refused, banks_per_line);
    furi_string_push_back(text, '\n');
    if(worker->unheard && __builtin_popcount(refused) <= 2) {
        furi_string_cat_str(text, "Move closer\n");
    }
}

static void uhf_scene_write_tag_success_cat_pc(FuriString* text, const UHFWorker* worker) {
    const uint16_t difference = uhf_worker_get_pc_difference(worker);
    // an EPC without any words has a PC of 0
    if(!worker->written_pc && worker->written_epc.size &&
       worker->written & ~worker->refused & WRITE_EPC) {
        furi_string_cat(text, "\e#PC not checked\nAnother tag nearby\nhas the same EPC.\n");
    }
    if(!difference) return;
    const char* reason = "The tag sets\nthat itself.";
    if(difference & UHF_PC_UMI) {
        reason = !(worker->written_pc & UHF_PC_UMI) ?
                     "The tag doesn't show\nthat it has User data." :
                 worker->written & WRITE_USER ? "The tag sets that\nif it has User data." :
                                                "The tag still has its\nold User data.";
    }
    furi_string_cat_printf(
        text,
        "\e#PC %04X, not %04X\n%s\nSome readers check it.\n",
        worker->written_pc,
        worker->written_epc.pc,
        reason);
}

void uhf_scene_write_tag_success_widget_callback(GuiButtonType result, InputType type, void* ctx) {
    furi_assert(ctx);
    UHFApp* uhf_app = ctx;

    if(type == InputTypeShort) {
        view_dispatcher_send_custom_event(uhf_app->view_dispatcher, result);
    }
}

void uhf_scene_write_tag_success_on_enter(void* ctx) {
    UHFApp* uhf_app = ctx;
    UHFTag* uhf_tag = uhf_app->worker->uhf_tag_wrapper->uhf_tag;
    Widget* widget = uhf_app->widget;
    FuriString* temp_str = furi_string_alloc();

    const uint8_t written = uhf_app->worker->written;
    const uint8_t refused = uhf_app->worker->refused;
    if(written) uhf_app->tag_unsaved = false;
    widget_add_string_element(
        widget,
        2,
        1,
        AlignLeft,
        AlignTop,
        FontPrimary,
        written && refused ? "Partly Written" :
        written            ? "Write Success" :
        refused            ? "Write Failed" :
                             "Nothing Written");
    if(refused && !written) {
        uhf_scene_write_tag_success_cat_refused(temp_str, uhf_app->worker, 2);
        widget_add_string_multiline_element(
            widget, 2, 16, AlignLeft, AlignTop, FontSecondary, furi_string_get_cstr(temp_str));
        widget_add_icon_element(widget, 79, 0, &I_DolphinCry_49x54);
    } else {
        // without a refusal, there was nothing to write
        const uint8_t whole = written & ~refused;
        furi_string_set(
            temp_str,
            whole   ? "Wrote " :
            written ? "Only a part of " :
                      "Turn on Write in Settings");
        uhf_format_banks(temp_str, whole ? whole : written, 4);
        widget_add_string_element(
            widget, 2, 13, AlignLeft, AlignTop, FontSecondary, furi_string_get_cstr(temp_str));
        widget_add_line_element(widget, 0, 23, 127, 23);

        furi_string_reset(temp_str);
        uhf_scene_write_tag_success_cat_refused(temp_str, uhf_app->worker, 4);
        uhf_scene_write_tag_success_cat_pc(temp_str, uhf_app->worker);
        if(uhf_app->worker->user_cut) {
            furi_string_cat(
                temp_str, "\e#Less User memory\nThis tag keeps the end\nof a long EPC there.\n");
        }
        if(whole & WRITE_EPC) {
            uhf_format_hex_words(
                temp_str, uhf_tag_get_epc(uhf_tag), uhf_tag_get_epc_size(uhf_tag));
        }
        if(!furi_string_empty(temp_str)) {
            widget_add_text_scroll_element(
                widget,
                UHF_HEX_SCROLL_X,
                26,
                UHF_HEX_SCROLL_WIDTH,
                22,
                furi_string_get_cstr(temp_str));
        }
    }

    widget_add_button_element(
        widget,
        GuiButtonTypeLeft,
        written && !refused ? "Again" : "Retry",
        uhf_scene_write_tag_success_widget_callback,
        uhf_app);
    if(uhf_worker_get_pc_difference(uhf_app->worker) & UHF_PC_UMI) {
        widget_add_button_element(
            widget,
            GuiButtonTypeCenter,
            "Fix PC",
            uhf_scene_write_tag_success_widget_callback,
            uhf_app);
    }
    widget_add_button_element(
        widget, GuiButtonTypeRight, "Done", uhf_scene_write_tag_success_widget_callback, uhf_app);
    view_dispatcher_switch_to_view(uhf_app->view_dispatcher, UHFViewWidget);
    furi_string_free(temp_str);
}

static bool uhf_scene_write_tag_success_done(UHFApp* uhf_app) {
    // return to whichever menu started the write
    const uint32_t targets[] = {UHFSceneSavedMenu, UHFSceneTagMenu, UHFSceneStart};
    for(size_t i = 0; i < COUNT_OF(targets); i++) {
        if(scene_manager_has_previous_scene(uhf_app->scene_manager, targets[i])) {
            return scene_manager_search_and_switch_to_previous_scene(
                uhf_app->scene_manager, targets[i]);
        }
    }
    return false;
}

bool uhf_scene_write_tag_success_on_event(void* ctx, SceneManagerEvent event) {
    UHFApp* uhf_app = ctx;
    bool consumed = false;
    if(event.type == SceneManagerEventTypeBack) {
        consumed = uhf_scene_write_tag_success_done(uhf_app);
    } else if(event.type == SceneManagerEventTypeCustom) {
        if(event.event == GuiButtonTypeLeft) {
            // back to the write scene, which writes the next tag
            consumed = scene_manager_previous_scene(uhf_app->scene_manager);
        } else if(event.event == GuiButtonTypeCenter) {
            uhf_open_switch_pc(uhf_app);
            consumed = true;
        } else if(event.event == GuiButtonTypeRight) {
            consumed = uhf_scene_write_tag_success_done(uhf_app);
        }
    }
    return consumed;
}

void uhf_scene_write_tag_success_on_exit(void* ctx) {
    UHFApp* uhf_app = ctx;
    widget_reset(uhf_app->widget);
}
