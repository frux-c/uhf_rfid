#include "uhf_check_view.h"
#include <gui/elements.h>

typedef struct {
    uint8_t step; // see check_step in UHFWorker
    UHFWritable writable[UHF_CHECK_BANKS];
} UHFCheckViewModel;

static void uhf_check_view_draw_callback(Canvas* canvas, void* model) {
    static const char* const banks[UHF_CHECK_BANKS] = {"EPC", "TID", "User", "RFU"};
    const UHFCheckViewModel* m = model;
    const size_t bank = m->step / UHF_CHECK_STEPS; // counts from 1, 0 until the tag is found
    char text[40];

    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 0, 0, AlignLeft, AlignTop, "Check What's Writable");
    if(bank) {
        snprintf(text, sizeof(text), "Trying bank: %s", banks[bank - 1]);
    } else {
        snprintf(text, sizeof(text), "Looking for the tag");
    }
    canvas_draw_str_aligned(canvas, 0, 10, AlignLeft, AlignTop, text);

    // starts at 1, as people think that it's stuck when they see 0
    snprintf(text, sizeof(text), "%u/%u", bank ? (unsigned)bank : 1, UHF_CHECK_BANKS);
    const float progress =
        bank ? (float)(m->step - UHF_CHECK_STEPS) / (UHF_CHECK_BANKS * UHF_CHECK_STEPS) : 0;
    elements_progress_bar_with_text(canvas, 0, 20, 128, progress, text);
    canvas_set_color(canvas, ColorBlack);

    strlcpy(text, "Can write:", sizeof(text));
    bool any = false;
    for(size_t i = 0; i + 1 < bank; i++) {
        if(m->writable[i] != UHFWritableYes && m->writable[i] != UHFWritableWithPassword) continue;
        strlcat(text, any ? ", " : " ", sizeof(text));
        strlcat(text, banks[i], sizeof(text));
        any = true;
    }
    canvas_draw_str_aligned(canvas, 0, 33, AlignLeft, AlignTop, text);
    canvas_draw_str_aligned(canvas, 0, 43, AlignLeft, AlignTop, "Keep the tag still");
}

View* uhf_check_view_alloc(void) {
    View* view = view_alloc();
    view_allocate_model(view, ViewModelTypeLocking, sizeof(UHFCheckViewModel));
    view_set_draw_callback(view, uhf_check_view_draw_callback);
    return view;
}

void uhf_check_view_refresh(View* view, const UHFWorker* worker) {
    with_view_model(
        view,
        UHFCheckViewModel * model,
        {
            model->step = worker->check_step; // first, the banks before it are done
            memcpy(model->writable, worker->writable, sizeof(model->writable));
        },
        true);
}
