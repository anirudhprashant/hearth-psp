/* Hearth – Pocket Desk Companion (Campfire Mode) */
#ifndef CAMPFIRE_H
#define CAMPFIRE_H

/* Full-screen ambient clock, cabin backdrop, dim control, battery, and music overlay.
 * Returns when O, HOME, or SELECT is pressed (or *running becomes 0). */
void campfire_run(volatile int *running);

#endif
