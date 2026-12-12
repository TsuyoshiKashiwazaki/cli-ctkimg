#include "codec.h"
#include <stdlib.h>

int img_alloc(Img *im, uint32_t w, uint32_t h) {
    if (!im || im->rgba || !w || !h || w>CTK_MAX_SIDE || h>CTK_MAX_SIDE || (uint64_t)w*h>CTK_MAX_PIXELS) return 0;
    im->rgba = calloc((size_t)w*h, 4);
    if (!im->rgba) return 0;
    im->w = w; im->h = h; return 1;
}
void img_drop(Img *im) { free(im->rgba); im->rgba=NULL; im->w=0; im->h=0; }
