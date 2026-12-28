/* Lab builds: is a press of X being swallowed at the start-up notice? (2026-12-26: the hint stays in, but shows only when the press is not caught)
 * One call per console reading, in order. Yes only after the SECOND press of X that went down under the PS5's mark (such readings are not given to
 * the game), while the notice still waits. No again with the first unmarked reading, which also starts the count over, and for good once the game
 * has taken its button. A single swallowed press says nothing: the next one may go through. */
#pragma once
struct pad_lost_press { int lost, x_was, show; };
static inline int pad_lost_press_step(struct pad_lost_press* s, int marked, int x_down, int notice_waits)
{
    if (!notice_waits || !marked) { s->lost = 0; s->show = 0; s->x_was = x_down; return 0; }
    if (x_down && !s->x_was) s->lost++;
    s->x_was = x_down;
    if (s->lost >= 2) s->show = 1;
    return s->show;
}
