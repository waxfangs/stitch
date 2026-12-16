/* STITCH - the volume buttons. The system only turns its own sound card up and
 * down, so for a USB adapter STITCH reads the two buttons itself (without taking
 * them away from the system) and turns its own output. */
#ifndef STITCH_VOLKEYS_H
#define STITCH_VOLKEYS_H

void volkeys_open(void);
int  volkeys_found(void);          /* 1 if the buttons can be read here */
int  volkeys_poll(double now);     /* steps since the last call: + up, - down; held, it repeats */
void volkeys_close(void);

#endif
