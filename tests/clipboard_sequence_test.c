#include "../src/clipboard_sequence.h"
#include <assert.h>
int main(void){
 ClipSequence s={0};clip_baseline(&s,4);assert(!clip_event(&s,4));
 assert(clip_event(&s,5));assert(clip_busy(&s));assert(clip_retry(&s,5));
 assert(!clip_retry(&s,6));assert(clip_event(&s,6));assert(!clip_event(&s,6));
 for(int i=0;i<5;i++)assert(clip_busy(&s));
 assert(!clip_busy(&s));assert(!clip_retry(&s,6));
 clip_baseline(&s,7);assert(!clip_event(&s,7));assert(clip_event(&s,8));
 return 0;
}
