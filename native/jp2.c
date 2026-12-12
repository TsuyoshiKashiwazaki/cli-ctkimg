#include "codec.h"
#include "codec-io.h"
#include <openjpeg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void jp2_error(const char *message, void *context)
{
    char *err = (char *)context;
    if (err && !err[0]) snprintf(err, 256, "OpenJPEG: %.240s", message);
}

static int fail(char err[256], const char *message)
{
    if (err && !err[0]) snprintf(err, 256, "%s", message);
    return 0;
}

/* Validate both the reference grid and every component before allocating or decoding. */
static int geometry(const opj_image_t *image)
{
    OPJ_UINT32 i, w, h;
    if (!image || !image->comps || image->x1 <= image->x0 ||
        image->y1 <= image->y0 || !image->numcomps || image->numcomps > 4)
        return 0;
    w = image->x1 - image->x0;
    h = image->y1 - image->y0;
    if ((size_t)w > SIZE_MAX / 4 / h) return 0;
    for (i = 0; i < image->numcomps; ++i) {
        const opj_image_comp_t *c = &image->comps[i];
        if (c->dx != 1 || c->dy != 1 || c->x0 != image->x0 ||
            c->y0 != image->y0 || c->w != w || c->h != h ||
            c->prec != 8 || c->sgnd || c->factor) return 0;
    }
    return 1;
}

static OPJ_SIZE_T jp2_input_read(void *data, OPJ_SIZE_T count, void *file)
{
    size_t n = fread(data, 1, count, file);
    return n ? n : (OPJ_SIZE_T)-1;
}
static OPJ_OFF_T jp2_input_skip(OPJ_OFF_T count, void *file)
{
    return ctk_bounded_seek(file, count, SEEK_CUR) ? count : (OPJ_OFF_T)-1;
}
static OPJ_BOOL jp2_input_seek(OPJ_OFF_T position, void *file)
{
    return ctk_bounded_seek(file, position, SEEK_SET);
}

int jp2_read(const char *path, Img *out, char err[256])
{
    opj_dparameters_t params;
    opj_codec_t *codec = NULL;
    opj_stream_t *stream = NULL;
    opj_image_t *image = NULL;
    FILE *file = NULL;
    Img result = {0};
    size_t n, j;
    unsigned int i, colors;
    int ok = 0, has_alpha;

    if (err) err[0] = '\0';
    if (!out) return fail(err, "Invalid JP2 input arguments");
    opj_set_default_decoder_parameters(&params);
    codec = opj_create_decompress(OPJ_CODEC_JP2);
    if (!codec) goto done;
    opj_set_error_handler(codec, jp2_error, err);
    if (!opj_setup_decoder(codec, &params)) goto done;
    if (path) stream = opj_stream_create_default_file_stream(path, OPJ_TRUE);
    else {
        long length;
        file = ctk_open(NULL, "rb");
        if (!file || fseek(file, 0, SEEK_END) || (length = ftell(file)) < 0 ||
            (uint64_t)length > CTK_MAX_INPUT || fseek(file, 0, SEEK_SET)) goto done;
        stream = opj_stream_default_create(OPJ_TRUE);
        if (stream) {
            opj_stream_set_user_data(stream, file, NULL);
            opj_stream_set_user_data_length(stream, (OPJ_UINT64)length);
            opj_stream_set_read_function(stream, jp2_input_read);
            opj_stream_set_skip_function(stream, jp2_input_skip);
            opj_stream_set_seek_function(stream, jp2_input_seek);
        }
    }
    if (!stream || !opj_read_header(stream, codec, &image)) goto done;
    if (!geometry(image)) {
        fail(err, "Unsupported JP2 dimensions, component geometry or precision");
        goto done;
    }
    /* img_alloc applies the caller's image-size limits before the codec decodes. */
    if (!img_alloc(&result, image->x1 - image->x0, image->y1 - image->y0)) {
        fail(err, "JP2 image allocation failed or size exceeds limits");
        goto done;
    }
    if (!opj_decode(codec, stream, image) || !opj_end_decompress(codec, stream)) goto done;
    if (!geometry(image) || image->x1 - image->x0 != result.w ||
        image->y1 - image->y0 != result.h || image->icc_profile_buf || image->icc_profile_len) {
        fail(err, "Unsupported JP2 components or ICC color profile");
        goto done;
    }
    if (image->color_space == OPJ_CLRSPC_SRGB) colors = 3;
    else if (image->color_space == OPJ_CLRSPC_GRAY) colors = 1;
    else {
        fail(err, "Unsupported or unspecified JP2 color space");
        goto done;
    }
    has_alpha = image->numcomps == colors + 1;
    if (image->numcomps != colors && !has_alpha) {
        fail(err, "Unsupported JP2 component count");
        goto done;
    }
    for (i = 0; i < image->numcomps; ++i) {
        if (!image->comps[i].data ||
            image->comps[i].alpha != (unsigned)(has_alpha && i == colors)) {
            fail(err, "Unsupported JP2 alpha or component layout");
            goto done;
        }
    }
    n = (size_t)result.w * result.h;
    for (j = 0; j < n; ++j) {
        int r = image->comps[0].data[j];
        int g = image->comps[colors == 3 ? 1 : 0].data[j];
        int b = image->comps[colors == 3 ? 2 : 0].data[j];
        int a = has_alpha ? image->comps[colors].data[j] : 255;
        if ((unsigned)r > 255 || (unsigned)g > 255 ||
            (unsigned)b > 255 || (unsigned)a > 255) {
            fail(err, "JP2 sample outside 8-bit range");
            goto done;
        }
        result.rgba[j * 4] = (uint8_t)r;
        result.rgba[j * 4 + 1] = (uint8_t)g;
        result.rgba[j * 4 + 2] = (uint8_t)b;
        result.rgba[j * 4 + 3] = (uint8_t)a;
    }
    *out = result;
    result.rgba = NULL;
    ok = 1;
done:
    free(result.rgba);
    if (image) opj_image_destroy(image);
    if (stream) opj_stream_destroy(stream);
    if (file) fclose(file);
    if (codec) opj_destroy_codec(codec);
    if (!ok) fail(err, "Could not read JP2 image");
    return ok;
}

static OPJ_SIZE_T jp2_output_write(void *data, OPJ_SIZE_T count, void *file)
{
    return ctk_bounded_write(file, data, count) ? count : (OPJ_SIZE_T)-1;
}

static OPJ_OFF_T jp2_output_skip(OPJ_OFF_T count, void *file)
{
    return ctk_bounded_seek(file, count, SEEK_CUR) ? count : (OPJ_OFF_T)-1;
}

static OPJ_BOOL jp2_output_seek(OPJ_OFF_T position, void *file)
{
    return ctk_bounded_seek(file, position, SEEK_SET);
}

int jp2_write(const char *path, const Img *im, int quality, char err[256])
{
    opj_cparameters_t params;
    opj_image_cmptparm_t components[4];
    opj_image_t *image = NULL;
    opj_codec_t *codec = NULL;
    opj_stream_t *stream = NULL;
    FILE *file = NULL;
    size_t n, j;
    uint32_t small;
    unsigned int i, count = 3;
    int ok = 0;

    if (err) err[0] = '\0';
    if (!im || !im->rgba || !im->w || !im->h ||
        (size_t)im->w > SIZE_MAX / 4 / im->h || quality < 0 || quality > 100)
        return fail(err, "Invalid JP2 output arguments");
    n = (size_t)im->w * im->h;
    for (j = 0; j < n; ++j) {
        if (im->rgba[j * 4 + 3] != 255) { count = 4; break; }
    }
    memset(components, 0, sizeof(components));
    for (i = 0; i < count; ++i) {
        components[i].dx = components[i].dy = 1;
        components[i].w = im->w;
        components[i].h = im->h;
        components[i].prec = 8;
    }
    image = opj_image_create(count, components, OPJ_CLRSPC_SRGB);
    if (!image) goto done;
    image->x1 = im->w;
    image->y1 = im->h;
    if (count == 4) image->comps[3].alpha = 1;
    for (j = 0; j < n; ++j)
        for (i = 0; i < count; ++i)
            image->comps[i].data[j] = im->rgba[j * 4 + i];
    opj_set_default_encoder_parameters(&params);
    params.tcp_numlayers = 1;
    params.cp_disto_alloc = 1;
    /* Preserve every alpha sample exactly; fully opaque images may be lossy. */
    if (count == 4 || quality == 100) {
        params.tcp_rates[0] = 0;
        params.irreversible = 0;
    } else {
        params.tcp_rates[0] = 1.0f + (100 - quality) * 0.39f;
        params.irreversible = 1;
    }
    small = im->w < im->h ? im->w : im->h;
    params.numresolution = 1;
    while (small >= 2 && params.numresolution < 6) {
        small >>= 1;
        ++params.numresolution;
    }
    codec = opj_create_compress(OPJ_CODEC_JP2);
    if (!codec) goto done;
    opj_set_error_handler(codec, jp2_error, err);
    if (!opj_setup_encoder(codec, &params, image)) goto done;
    file = ctk_open(path, "wb");
    if (!file) { fail(err, "Could not open JP2 output"); goto done; }
    stream = opj_stream_default_create(OPJ_FALSE);
    if (!stream) goto done;
    /* The adapter owns the FILE so it can report fclose failure. */
    opj_stream_set_user_data(stream, file, NULL);
    opj_stream_set_write_function(stream, jp2_output_write);
    opj_stream_set_skip_function(stream, jp2_output_skip);
    opj_stream_set_seek_function(stream, jp2_output_seek);
    if (!opj_start_compress(codec, image, stream) ||
        !opj_encode(codec, stream) || !opj_end_compress(codec, stream)) goto done;
    ok = 1;
done:
    if (stream) opj_stream_destroy(stream);
    if (file) {
        if (ok && (fflush(file) != 0 || ferror(file))) ok = fail(err, "Could not flush JP2 output");
        if (fclose(file) != 0) ok = fail(err, "Could not close JP2 output");
    }
    if (codec) opj_destroy_codec(codec);
    if (image) opj_image_destroy(image);
    if (!ok) fail(err, "Could not write JP2 image");
    return ok;
}
