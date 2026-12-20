#include "codec.h"
#include "codec-io.h"
#include <avif/avif.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>

static int fail(char err[256], const char *message) {
    snprintf(err, 256, "%s", message);
    return 0;
}

static int avif_failure(char err[256], const char *where, avifResult r) {
    snprintf(err, 256, "%s: %s", where, avifResultToString(r));
    return 0;
}

static int supported(const avifImage *image, char err[256]) {
    if (image->depth != 8) return fail(err, "AVIF: only 8-bit images are supported");
    if (image->icc.size) return fail(err, "AVIF: ICC color profiles are not supported");
    if (image->transformFlags != AVIF_TRANSFORM_NONE) return fail(err, "AVIF: image transforms cannot be preserved");
    if (image->colorPrimaries != AVIF_COLOR_PRIMARIES_BT709 ||
        image->transferCharacteristics != AVIF_TRANSFER_CHARACTERISTICS_SRGB)
        return fail(err, "AVIF: unsupported or unspecified color primaries/transfer function");
    if (image->matrixCoefficients != AVIF_MATRIX_COEFFICIENTS_BT709 &&
        image->matrixCoefficients != AVIF_MATRIX_COEFFICIENTS_BT601 &&
        image->matrixCoefficients != AVIF_MATRIX_COEFFICIENTS_IDENTITY)
        return fail(err, "AVIF: unsupported or unspecified color matrix");
    if (!image->width || !image->height || image->width > UINT32_MAX / 4)
        return fail(err, "AVIF: invalid image dimensions");
    return 1;
}

typedef struct {
    avifIO io;
    FILE *file;
    uint8_t *buffer;
    size_t capacity;
    size_t length;
} CtkAvifIO;

static avifResult ctk_avif_read(avifIO *base, uint32_t flags, uint64_t offset, size_t size, avifROData *out) {
    CtkAvifIO *io = (CtkAvifIO *)base;
    if (flags || offset > io->length) return AVIF_RESULT_IO_ERROR;
    if (size > io->length - (size_t)offset) size = io->length - (size_t)offset;
    if (size > io->capacity) {
        uint8_t *p = realloc(io->buffer, size);
        if (!p) return AVIF_RESULT_OUT_OF_MEMORY;
        io->buffer = p; io->capacity = size;
    }
    if (fseek(io->file, (long)offset, SEEK_SET) ||
        (size && fread(io->buffer, 1, size, io->file) != size)) return AVIF_RESULT_IO_ERROR;
    out->data = io->buffer; out->size = size;
    return AVIF_RESULT_OK;
}

static int check_still_brand(const char *path, char err[256]) {
    FILE *f = ctk_open(path, "rb");
    unsigned char header[16], brand[4];
    uint32_t size, i;
    if (!f) return fail(err, "AVIF: cannot open input file");
    if (fread(header, 1, sizeof(header), f) != sizeof(header)) {
        fclose(f); return fail(err, "AVIF: invalid file type box");
    }
    size = ((uint32_t)header[0] << 24) | ((uint32_t)header[1] << 16) |
           ((uint32_t)header[2] << 8) | header[3];
    if (header[4] != 'f' || header[5] != 't' || header[6] != 'y' || header[7] != 'p' ||
        size < 16 || size > 1048576 || (size % 4) != 0) {
        fclose(f); return fail(err, "AVIF: unsupported file type box");
    }
    if (header[8] == 'a' && header[9] == 'v' && header[10] == 'i' && header[11] == 's') {
        fclose(f); return fail(err, "AVIF: image sequences are not supported");
    }
    for (i = 16; i < size; i += 4) {
        if (fread(brand, 1, 4, f) != 4) { fclose(f); return fail(err, "AVIF: truncated file type box"); }
        if (brand[0] == 'a' && brand[1] == 'v' && brand[2] == 'i' && brand[3] == 's') {
            fclose(f); return fail(err, "AVIF: image sequences are not supported");
        }
    }
    fclose(f);
    return 1;
}

int avif_read(const char *path, Img *out, char err[256]) {
    avifDecoder *decoder = avifDecoderCreate();
    avifResult r;
    avifRGBImage rgb;
    Img result = {0};
    CtkAvifIO input = {0};
    int ok = 0;
    if (!decoder) return fail(err, "AVIF: unable to allocate decoder");
    if (!check_still_brand(path, err)) goto done;
    decoder->codecChoice = AVIF_CODEC_CHOICE_DAV1D;
    decoder->maxThreads = 1;
    decoder->imageCountLimit = 2;
    decoder->imageSizeLimit = CTK_MAX_PIXELS;
    decoder->imageDimensionLimit = CTK_MAX_SIDE;
    if (path) {
        r = avifDecoderSetIOFile(decoder, path);
        if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: opening file", r); goto done; }
    } else {
        long length;
        input.file = ctk_open(NULL, "rb");
        if (!input.file || fseek(input.file, 0, SEEK_END) ||
            (length = ftell(input.file)) < 0 || (uint64_t)length > CTK_MAX_INPUT) {
            fail(err, "AVIF: cannot open input file"); goto done;
        }
        input.length = (size_t)length;
        input.io.read = ctk_avif_read;
        input.io.sizeHint = input.length;
        avifDecoderSetIO(decoder, &input.io);
    }
    r = avifDecoderParse(decoder);
    if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: parsing file", r); goto done; }
    if (decoder->imageCount != 1) {
        fail(err, "AVIF: image sequences are not supported"); goto done;
    }
    if (!supported(decoder->image, err)) goto done;
    r = avifDecoderNextImage(decoder);
    if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: decoding image", r); goto done; }
    if (!supported(decoder->image, err)) goto done;
    if (decoder->image->exif.size > CTK_MAX_META || decoder->image->xmp.size > CTK_MAX_META ||
        !ctk_meta_set(CTK_META_EXIF, decoder->image->exif.data, decoder->image->exif.size) ||
        !ctk_meta_set(CTK_META_XMP, decoder->image->xmp.data, decoder->image->xmp.size)) {
        fail(err, "AVIF: embedded metadata is too large"); goto done;
    }
    if (!img_alloc(&result, decoder->image->width, decoder->image->height)) {
        fail(err, "AVIF: unable to allocate image"); goto done;
    }
    avifRGBImageSetDefaults(&rgb, decoder->image);
    rgb.depth = 8;
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.alphaPremultiplied = AVIF_FALSE;
    rgb.maxThreads = 1;
    rgb.pixels = result.rgba;
    rgb.rowBytes = result.w * 4;
    r = avifImageYUVToRGB(decoder->image, &rgb);
    if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: converting pixels", r); goto done; }
    *out = result;
    result.rgba = NULL;
    ok = 1;
done:
    free(result.rgba);
    avifDecoderDestroy(decoder);
    free(input.buffer);
    if (input.file) fclose(input.file);
    return ok;
}

int avif_write(const char *path, const Img *im, int quality, char err[256]) {
    avifImage *image = NULL;
    avifEncoder *encoder = NULL;
    avifRWData data = AVIF_DATA_EMPTY;
    avifRGBImage rgb;
    avifResult r;
    FILE *f = NULL;
    int ok = 0;
    if (!im || !im->rgba || !im->w || !im->h || im->w > UINT32_MAX / 4 || quality < 0 || quality > 100)
        return fail(err, "AVIF: invalid image dimensions or quality");
    image = avifImageCreate(im->w, im->h, 8, AVIF_PIXEL_FORMAT_YUV444);
    encoder = avifEncoderCreate();
    if (!image || !encoder) { fail(err, "AVIF: unable to allocate encoder"); goto done; }
    image->colorPrimaries = AVIF_COLOR_PRIMARIES_BT709;
    image->transferCharacteristics = AVIF_TRANSFER_CHARACTERISTICS_SRGB;
    image->matrixCoefficients = AVIF_MATRIX_COEFFICIENTS_BT709;
    image->yuvRange = AVIF_RANGE_FULL;
    avifRGBImageSetDefaults(&rgb, image);
    rgb.depth = 8;
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.pixels = im->rgba;
    rgb.rowBytes = im->w * 4;
    r = avifImageRGBToYUV(image, &rgb);
    if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: converting pixels", r); goto done; }
    {
        size_t exif_size, xmp_size;
        const uint8_t *exif = ctk_meta_get(CTK_META_EXIF, &exif_size);
        const uint8_t *xmp = ctk_meta_get(CTK_META_XMP, &xmp_size);
        if (exif_size) {
            r = avifImageSetMetadataExif(image, exif, exif_size);
            if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: storing EXIF", r); goto done; }
            /* The pixels are written upright; no transform may be derived from the EXIF data. */
            image->transformFlags = AVIF_TRANSFORM_NONE;
        }
        if (xmp_size) {
            r = avifImageSetMetadataXMP(image, xmp, xmp_size);
            if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: storing XMP", r); goto done; }
        }
    }
    encoder->codecChoice = AVIF_CODEC_CHOICE_AOM;
    encoder->maxThreads = 1;
    encoder->speed = 6;
    encoder->quality = quality;
    encoder->qualityAlpha = 100;
    r = avifEncoderWrite(encoder, image, &data);
    if (r != AVIF_RESULT_OK) { avif_failure(err, "AVIF: encoding image", r); goto done; }
    if (data.size > CTK_MAX_INPUT) { fail(err, "AVIF: output is too large"); goto done; }
    f = ctk_open(path, "wb");
    if (!f) { fail(err, "AVIF: cannot open output file"); goto done; }
    if (fwrite(data.data, 1, data.size, f) != data.size) {
        fail(err, "AVIF: writing output failed"); goto done;
    }
    if (fclose(f) != 0) { f = NULL; fail(err, "AVIF: closing output failed"); goto done; }
    f = NULL;
    ok = 1;
done:
    if (f) fclose(f);
    avifRWDataFree(&data);
    if (encoder) avifEncoderDestroy(encoder);
    if (image) avifImageDestroy(image);
    return ok;
}
