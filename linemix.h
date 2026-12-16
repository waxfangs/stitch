/* STITCH - puts the adapter's own output volume at full, so STITCH's volume
 * (the volume buttons) is the only control. The volumes it changed are
 * remembered and put back on the speaker and on quitting. */
#ifndef STITCH_LINEMIX_H
#define STITCH_LINEMIX_H

void line_mix_full(const char *card);   /* card id, as in /proc/asound/cards */
void line_mix_restore(void);

#endif
