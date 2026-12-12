#include "codec.h"
#include "codec-io.h"
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>

static int fail(char err[256], const char *message) {
    snprintf(err, 256, "%s", message);
    return 0;
}

int webp_read(const char *path, Img *out, char err[256]) {
    FILE *f = NULL;
    uint8_t *bytes = NULL;
    long length;
    WebPData data;
    WebPDemuxer *demux = NULL;
    WebPBitstreamFeatures features;
    uint32_t flags;
    Img result = {0};
    int ok = 0;
    f = ctk_open(path, "rb");
    if (!f) { fail(err, "WebP: cannot open input file"); goto done; }
    if (fseek(f, 0, SEEK_END) || (length = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET)) {
        fail(err, "WebP: cannot determine input size"); goto done;
    }
    if ((uintmax_t)length > SIZE_MAX) { fail(err, "WebP: input is too large"); goto done; }
    bytes = malloc((size_t)length);
    if (!bytes) { fail(err, "WebP: unable to allocate input buffer"); goto done; }
    if (fread(bytes, 1, (size_t)length, f) != (size_t)length) {
        fail(err, "WebP: reading input failed"); goto done;
    }
    data.bytes = bytes;
    data.size = (size_t)length;
    demux = WebPDemux(&data);
    if (!demux) { fail(err, "WebP: invalid or incomplete input"); goto done; }
    flags = WebPDemuxGetI(demux, WEBP_FF_FORMAT_FLAGS);
    if ((flags & ANIMATION_FLAG) || WebPDemuxGetI(demux, WEBP_FF_FRAME_COUNT) != 1) {
        fail(err, "WebP: animation is not supported"); goto done;
    }
    if (flags & ICCP_FLAG) { fail(err, "WebP: ICC color profiles are not supported"); goto done; }
    if (flags & (EXIF_FLAG | XMP_FLAG)) { fail(err, "WebP: EXIF/XMP metadata cannot be preserved"); goto done; }
    if (WebPGetFeatures(bytes, (size_t)length, &features) != VP8_STATUS_OK ||
        features.has_animation || features.width <= 0 || features.height <= 0 ||
        features.width > INT_MAX / 4) {
        fail(err, "WebP: unsupported image or invalid dimensions"); goto done;
    }
    if (!img_alloc(&result, (uint32_t)features.width, (uint32_t)features.height)) {
        fail(err, "WebP: unable to allocate image"); goto done;
    }
    if ((size_t)features.height > SIZE_MAX / ((size_t)features.width * 4) ||
        !WebPDecodeRGBAInto(bytes, (size_t)length, result.rgba,
                           (size_t)features.width * (size_t)features.height * 4,
                           features.width * 4)) {
        fail(err, "WebP: decoding image failed"); goto done;
    }
    *out = result;
    result.rgba = NULL;
    ok = 1;
done:
    free(result.rgba);
    if (demux) WebPDemuxDelete(demux);
    free(bytes);
    if (f) fclose(f);
    return ok;
}

static int write_data(const uint8_t *data, size_t size, const WebPPicture *picture) {
    return ctk_bounded_write((FILE *)picture->custom_ptr, data, size);
}

int webp_write(const char *path, const Img *im, int quality, char err[256]) {
    WebPConfig config;
    WebPPicture picture;
    FILE *f = NULL;
    int ok = 0;
    if (!im || !im->rgba || !im->w || !im->h ||
        im->w > WEBP_MAX_DIMENSION || im->h > WEBP_MAX_DIMENSION || quality < 0 || quality > 100)
        return fail(err, "WebP: invalid image dimensions or quality");
    if (!WebPConfigInit(&config) || !WebPPictureInit(&picture))
        return fail(err, "WebP: incompatible library version");
    config.quality = (float)quality;
    config.alpha_quality = 100;
    config.exact = 1;
    config.thread_level = 0;
    if (!WebPValidateConfig(&config)) return fail(err, "WebP: invalid encoder configuration");
    picture.width = (int)im->w;
    picture.height = (int)im->h;
    picture.use_argb = 1;
    if (!WebPPictureImportRGBA(&picture, im->rgba, (int)im->w * 4)) {
        fail(err, "WebP: unable to import pixels"); goto done;
    }
    f = ctk_open(path, "wb");
    if (!f) { fail(err, "WebP: cannot open output file"); goto done; }
    picture.writer = write_data;
    picture.custom_ptr = f;
    if (!WebPEncode(&config, &picture)) {
        snprintf(err, 256, "WebP: encoding or writing failed (code %d)", (int)picture.error_code);
        goto done;
    }
    if (fclose(f) != 0) { f = NULL; fail(err, "WebP: closing output failed"); goto done; }
    f = NULL;
    ok = 1;
done:
    if (f) fclose(f);
    WebPPictureFree(&picture);
    return ok;
}
