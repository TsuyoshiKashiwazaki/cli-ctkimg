#include "codec.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int simulate_failure;
static unsigned closes;
int __real_fclose(FILE *file);

int __wrap_fclose(FILE *file)
{
    int result = __real_fclose(file);
    ++closes;
    if (simulate_failure && result == 0) {
        errno = EIO;
        return EOF;
    }
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    uint8_t pixel[] = {80, 155, 70, 255};
    Img image = {1, 1, pixel};
    char error[256];
    if (!jp2_write(argv[1], &image, 100, error) || closes != 1) return 1;
    simulate_failure = 1;
    closes = 0;
    if (jp2_write(argv[1], &image, 100, error) || closes != 1 ||
        strcmp(error, "Could not close JP2 output") != 0) return 1;
    puts("PASS: JP2 reports output close failure and closes exactly once");
    return 0;
}
