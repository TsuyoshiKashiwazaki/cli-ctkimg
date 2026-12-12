#ifndef CTKIMG_CODEC_H
#define CTKIMG_CODEC_H
#include <stdint.h>
#define CTK_MAX_PIXELS UINT64_C(24000000)
#define CTK_MAX_SIDE 32768u
#define CTK_MAX_INPUT UINT64_C(134217728)
typedef struct { uint32_t w, h; uint8_t *rgba; } Img;
int img_alloc(Img *im, uint32_t w, uint32_t h);
void img_drop(Img *im);
int worker_limits(uint32_t parent, uint64_t nonce);
int watch_interrupts(void);
int cancel_signal(void);
int worker_input_header(unsigned char *out, unsigned len);
int worker_output_fd(void);
#define READER(name) int name##_read(const char *path, Img *out, char err[256])
#define WRITER(name) int name##_write(const char *path, const Img *im, int quality, char err[256])
READER(png); READER(jpeg); READER(webp); READER(avif); READER(jp2); READER(jxr);
WRITER(png); WRITER(webp); WRITER(avif); WRITER(jp2); WRITER(jxr);
#endif
