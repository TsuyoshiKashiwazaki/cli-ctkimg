#include "codec.h"
#include "codec-io.h"
#include <stdlib.h>

int img_alloc(Img *im, uint32_t w, uint32_t h) {
    if (!im || im->rgba || !w || !h || w>CTK_MAX_SIDE || h>CTK_MAX_SIDE || (uint64_t)w*h>CTK_MAX_PIXELS) return 0;
    im->rgba = calloc((size_t)w*h, 4);
    if (!im->rgba) return 0;
    im->w = w; im->h = h; return 1;
}
void img_drop(Img *im) { free(im->rgba); im->rgba=NULL; im->w=0; im->h=0; }

static struct { uint8_t *data; size_t size; } meta[2];

int ctk_meta_set(int kind, const uint8_t *data, size_t size) {
    uint8_t *copy = NULL;
    if (kind < 0 || kind > 1 || size > CTK_MAX_META || (size && !data)) return 0;
    if (size) {
        copy = malloc(size);
        if (!copy) return 0;
        memcpy(copy, data, size);
    }
    free(meta[kind].data);
    meta[kind].data = copy;
    meta[kind].size = size;
    return 1;
}
const uint8_t *ctk_meta_get(int kind, size_t *size) {
    if (kind < 0 || kind > 1) { *size = 0; return NULL; }
    *size = meta[kind].size;
    return meta[kind].data;
}

static int file_size(FILE *f, uint64_t *size) {
    long n;
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || (uint64_t)n > CTK_MAX_INPUT) return 0;
    *size = (uint64_t)n;
    return 1;
}
static FILE *input_file(void) {
    static FILE *f;
    if (!f) f = ctk_open(NULL, "rb");
    return f;
}
int ctk_input_size(uint64_t *size) {
    FILE *f = input_file();
    return f && file_size(f, size);
}
int ctk_input_read(uint64_t offset, uint8_t *out, size_t size) {
    FILE *f = input_file();
    return f && offset <= CTK_MAX_INPUT && size <= CTK_MAX_INPUT &&
           fseek(f, (long)offset, SEEK_SET) == 0 && fread(out, 1, size, f) == size;
}

/* The encoders have closed their own handle by now; the file is reopened
 * through the inherited descriptor to add the metadata. */
static FILE *output_file(void) {
    int fd = ctk_dup(worker_output_fd());
    FILE *f;
    if (fd < 0) return NULL;
#ifdef _WIN32
    if (_setmode(fd, _O_BINARY) == -1) { ctk_close(fd); return NULL; }
#endif
    f = ctk_fdopen(fd, "r+b");
    if (!f) { ctk_close(fd); return NULL; }
    return f;
}
int ctk_output_size(uint64_t *size) {
    FILE *f = output_file();
    int ok = f && file_size(f, size);
    if (f) fclose(f);
    return ok;
}
int ctk_output_load(uint8_t *out, size_t size) {
    FILE *f = output_file();
    int ok = f && fseek(f, 0, SEEK_SET) == 0 && fread(out, 1, size, f) == size;
    if (f) fclose(f);
    return ok;
}
/* The stored image is never shorter than the one it replaces. */
int ctk_output_store(const uint8_t *data, size_t size) {
    FILE *f = output_file();
    int ok = f && size <= CTK_MAX_INPUT && fseek(f, 0, SEEK_SET) == 0 &&
             fwrite(data, 1, size, f) == size && fflush(f) == 0;
    if (f && fclose(f) != 0) ok = 0;
    return ok;
}
