#ifndef CTKIMG_IO_H
#define CTKIMG_IO_H
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#define ctk_dup _dup
#define ctk_close _close
#define ctk_fdopen _fdopen
#else
#include <unistd.h>
#define ctk_dup dup
#define ctk_close close
#define ctk_fdopen fdopen
#endif

/* The inherited handles are seekable files; the duplicate alone is owned here. */
static inline FILE *ctk_open(const char *path, const char *mode) {
    int fd;
    FILE *f;
    if (path) return fopen(path, mode);
    fd = ctk_dup(mode[0] == 'r' ? 0 : worker_output_fd());
    if (fd < 0) return NULL;
#ifdef _WIN32
    if (_setmode(fd, _O_BINARY) == -1) { ctk_close(fd); return NULL; }
#endif
    f = ctk_fdopen(fd, mode);
    if (!f) { ctk_close(fd); return NULL; }
    if (fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    return f;
}

static inline int ctk_bounded_write(FILE *f, const void *data, size_t size) {
    long pos = ftell(f);
    return pos >= 0 && (uint64_t)pos <= CTK_MAX_INPUT &&
           size <= CTK_MAX_INPUT - (uint64_t)pos && fwrite(data, 1, size, f) == size;
}
static inline int ctk_bounded_seek(FILE *f, int64_t offset, int origin) {
    long pos = ftell(f);
    int64_t target;
    if (origin == SEEK_CUR) {
        if (pos < 0 || offset < -(int64_t)pos || offset > (int64_t)CTK_MAX_INPUT - pos) return 0;
        target = pos + offset;
    } else {
        target = offset;
    }
    return target >= 0 && (uint64_t)target <= CTK_MAX_INPUT && fseek(f, (long)target, SEEK_SET) == 0;
}
#endif
