#ifndef SG_CLIPBOARD_SEQUENCE_H
#define SG_CLIPBOARD_SEQUENCE_H
#include <stdint.h>
#include <stdbool.h>
typedef struct { uint32_t seen; unsigned tries; bool pending; } ClipSequence;
static inline void clip_baseline(ClipSequence *s,uint32_t seq){*s=(ClipSequence){.seen=seq};}
static inline bool clip_event(ClipSequence *s,uint32_t seq){
    if (seq==s->seen)return false;
    clip_baseline(s,seq);return true;
}
static inline bool clip_busy(ClipSequence *s){return s->pending=++s->tries<=5;}
static inline bool clip_retry(ClipSequence *s,uint32_t seq){
    bool ok=s->pending && s->seen==seq;s->pending=false;return ok;
}
#endif
