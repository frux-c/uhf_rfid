#pragma once

#include <gui/view.h>
#include "uhf_worker.h"

// Shows how far the writable check is, laid out like the NFC app's dictionary attack

View* uhf_check_view_alloc(void);

/** Show how far the worker is now. */
void uhf_check_view_refresh(View* view, const UHFWorker* worker);
