#ifndef CARDREPAIR_H
#define CARDREPAIR_H

#include <stdbool.h>

#include "src/system/device/system.h"

// The question put before a card left dirty is repaired (see
// storage_set_repair_prompt() in system.h): a full-screen card with Repair
// and Skip, or, when the battery is too low for a repair, the reason and OK.
// Skipping says what it costs: the card read-only and the music library off
// until it is repaired.

// Asks on the calling thread, driving LVGL itself until it is answered: for
// the main thread at boot, before the interface's own loop runs. Touch input
// is all it needs, which display_init() has already set up.
bool cardrepair_ask_here(storage_repair_question_t question);

// Asks through the running interface (gui_post) and waits for the answer: for
// the card threads, once the interface is up. Turns the screen on.
bool cardrepair_ask_posted(storage_repair_question_t question);

// Answers a question still waiting as Skip, so nothing stays blocked on it:
// for a shutdown. Safe from any thread, and when nothing is asked.
void cardrepair_cancel(void);

#endif /* CARDREPAIR_H */
