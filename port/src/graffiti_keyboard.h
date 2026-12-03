#ifndef ISS_GRAFFITI_KEYBOARD_H
#define ISS_GRAFFITI_KEYBOARD_H
/* Explicit keyboard spray mode. T/G are edge-triggered: holding a key never toggles twice.
 * Cancellation keeps edge state, so capture loss cannot relatch a still-held key. */
typedef struct { int side, t_down, g_down; } GraffitiKeyboard;
static inline void graffiti_keyboard_cancel(GraffitiKeyboard *s) { s->side=0; }
static inline int graffiti_keyboard_update(GraffitiKeyboard *s,int t,int g,int cancel) {
 if(cancel)s->side=0;
 else if(t&&!s->t_down)s->side=s->side==1 ? 0 : 1;
 else if(g&&!s->g_down)s->side=s->side==-1 ? 0 : -1;
 s->t_down=t;s->g_down=g;return s->side;
}
#endif
