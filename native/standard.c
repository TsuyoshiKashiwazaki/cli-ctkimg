#include "codec.h"
#include "codec-io.h"
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <jpeglib.h>

static int fail(char e[256], const char *s) { snprintf(e,256,"%s",s); return 0; }
static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0]<<24)|((uint32_t)p[1]<<16)|((uint32_t)p[2]<<8)|p[3];
}
static int png_subset(FILE *f,char e[256]) {
    uint8_t hdr[8], ihdr[13];
    if(fread(hdr,1,8,f)!=8 || png_sig_cmp(hdr,0,8)) return fail(e,"Invalid PNG signature");
    int first=1;
    while(fread(hdr,1,8,f)==8) {
        uint32_t n=be32(hdr); const uint8_t *t=hdr+4;
        if(n>CTK_MAX_INPUT) return fail(e,"PNG chunk too large");
        if(first) {
            if(memcmp(t,"IHDR",4)||n!=13||fread(ihdr,1,13,f)!=13) return fail(e,"Invalid PNG header");
            if(ihdr[8]>8) return fail(e,"High bit-depth PNG is not supported");
            n=0; first=0;
        }
        if(!memcmp(t,"acTL",4)) return fail(e,"Animated PNG is not supported");
        if(!memcmp(t,"cHRM",4)) {
            static const uint32_t srgb[8]={31270,32900,64000,33000,30000,60000,15000,6000};
            uint8_t xy[32];
            if(n!=sizeof(xy)||fread(xy,1,sizeof(xy),f)!=sizeof(xy)) return fail(e,"Invalid PNG cHRM");
            for(size_t i=0;i<8;i++) if(be32(xy+4*i)!=srgb[i])
                return fail(e,"PNG with non-sRGB chromaticities is not supported");
            n=0;
        }
        if(!memcmp(t,"iCCP",4)||!memcmp(t,"eXIf",4)||!memcmp(t,"cICP",4)||!memcmp(t,"mDCV",4)||!memcmp(t,"cLLI",4))
            return fail(e,"PNG with ICC, EXIF, or HDR metadata is not supported");
        if(!memcmp(t,"IEND",4)) return n==0 && fread(hdr,1,4,f)==4 && fgetc(f)==EOF && fseek(f,0,SEEK_SET)==0 ? 1 : fail(e,"Invalid PNG end");
        if(fseek(f,(long)n+4,SEEK_CUR)) break;
    }
    return fail(e,"Truncated PNG");
}
int png_read(const char *path,Img *out,char e[256]) {
    FILE *f=ctk_open(path,"rb"); if(!f) return fail(e,"Cannot open PNG");
    if(!png_subset(f,e)) { fclose(f); return 0; }
    png_image p={0}; p.version=PNG_IMAGE_VERSION;
    int ok=png_image_begin_read_from_stdio(&p,f)!=0;
    if(!ok) fail(e,p.message);
    else if(!img_alloc(out,p.width,p.height)) ok=fail(e,"PNG dimensions or memory limit exceeded");
    else {
        p.format=PNG_FORMAT_RGBA;
        ok=png_image_finish_read(&p,NULL,out->rgba,0,NULL)!=0;
        if(!ok) fail(e,p.message);
    }
    png_image_free(&p); fclose(f); return ok;
}
int png_write(const char *path,const Img *im,int quality,char e[256]) {
    (void)quality;
    png_image p={0}; p.version=PNG_IMAGE_VERSION; p.format=PNG_FORMAT_RGBA; p.width=im->w; p.height=im->h;
    /* RGBA pixels, one filter byte per row and deflate framing remain well
       below 128 MiB for the 24-million-pixel image limit. */
    if (!im->w || !im->h || (uint64_t)im->w * im->h > CTK_MAX_PIXELS ||
        im->w > CTK_MAX_SIDE || im->h > CTK_MAX_SIDE)
        return fail(e,"PNG dimensions exceed limits");
    if (path) {
        int ok=png_image_write_to_file(&p,path,0,im->rgba,0,NULL)!=0;
        if(!ok) fail(e,p.message);
        png_image_free(&p); return ok;
    }
    FILE *f=ctk_open(NULL,"wb");
    if(!f) return fail(e,"Cannot open PNG output");
    int ok=png_image_write_to_stdio(&p,f,0,im->rgba,0,NULL)!=0;
    if(!ok) fail(e,p.message);
    png_image_free(&p);
    if(fclose(f)!=0) ok=fail(e,"Cannot close PNG output");
    return ok;
}
struct jpeg_errors { struct jpeg_error_mgr base; jmp_buf bail; char *text; };
static void jpeg_error(j_common_ptr c) {
    struct jpeg_errors *e=(struct jpeg_errors*)c->err;
    (*c->err->format_message)(c,e->text); longjmp(e->bail,1);
}
static void jpeg_notice(j_common_ptr c,int level) { if(level<0) jpeg_error(c); }
static uint16_t ex16(const uint8_t *p,int le){return le?(uint16_t)(p[0]|p[1]<<8):(uint16_t)(p[0]<<8|p[1]);}
static uint32_t ex32(const uint8_t *p,int le){return le?(uint32_t)ex16(p,1)|((uint32_t)ex16(p+2,1)<<16):be32(p);}
struct exif_ifd { const uint8_t *entries; size_t count; };

static int exif_dir(const uint8_t *p, size_t n, size_t pos, int le, struct exif_ifd *dir) {
    if (n < 8 || pos < 8 || pos > n - 2) return 0;
    dir->count = ex16(p + pos, le);
    if (dir->count > (n - pos - 2) / 12) return 0;
    dir->entries = p + pos + 2;
    return 1;
}

static int exif_value(struct exif_ifd dir, int le, uint16_t tag, uint16_t type,
                     uint32_t count, const uint8_t **value) {
    *value = NULL;
    for (size_t i = 0; i < dir.count; ++i) {
        const uint8_t *entry = dir.entries + 12 * i;
        if (ex16(entry, le) != tag) continue;
        if (*value || ex16(entry + 2, le) != type || ex32(entry + 4, le) != count) return 0;
        *value = entry + 8;
    }
    return 1;
}

static int jpeg_exif(const uint8_t *p, size_t n, char e[256]) {
    struct exif_ifd primary, exif, interop;
    const uint8_t *orientation, *exif_offset, *color, *interop_offset, *index;
    if (n < 8) goto malformed;
    int le = p[0] == 'I' && p[1] == 'I';
    if ((!le && !(p[0] == 'M' && p[1] == 'M')) || ex16(p + 2, le) != 42 ||
        !exif_dir(p, n, ex32(p + 4, le), le, &primary) ||
        !exif_value(primary, le, 0x0112, 3, 1, &orientation) ||
        !exif_value(primary, le, 0x8769, 4, 1, &exif_offset)) goto malformed;
    if (orientation && ex16(orientation, le) != 1)
        return fail(e, "Rotated JPEG EXIF is not supported");
    if (!exif_offset) return 1;
    if (!exif_dir(p, n, ex32(exif_offset, le), le, &exif) ||
        !exif_value(exif, le, 0xa001, 3, 1, &color) ||
        !exif_value(exif, le, 0xa005, 4, 1, &interop_offset)) goto malformed;
    if (color && ex16(color, le) != 1)
        return fail(e, "JPEG EXIF color space is not sRGB");
    if (!interop_offset) return 1;
    if (!exif_dir(p, n, ex32(interop_offset, le), le, &interop) ||
        !exif_value(interop, le, 0x0001, 2, 4, &index)) goto malformed;
    if (index && memcmp(index, "R98\0", 4) != 0)
        return fail(e, "JPEG EXIF color space is not sRGB");
    return 1;
malformed:
    return fail(e, "Malformed JPEG EXIF is not supported");
}
int jpeg_read(const char *path,Img *out,char e[256]) {
    FILE *f=ctk_open(path,"rb"); if(!f) return fail(e,"Cannot open JPEG");
    struct jpeg_decompress_struct *c=calloc(1,sizeof(*c));
    if(!c){fclose(f);return fail(e,"Not enough memory");}
    struct jpeg_errors j; c->err=jpeg_std_error(&j.base); j.text=e; j.base.error_exit=jpeg_error; j.base.emit_message=jpeg_notice;
    if(setjmp(j.bail)){jpeg_destroy_decompress(c);free(c);fclose(f);return 0;}
    jpeg_create_decompress(c); jpeg_stdio_src(c,f);
    jpeg_save_markers(c,JPEG_APP0+1,65535); jpeg_save_markers(c,JPEG_APP0+2,65535);
    int ok=0; jpeg_read_header(c,TRUE);
    for(jpeg_saved_marker_ptr m=c->marker_list;m;m=m->next) {
        if(m->marker==JPEG_APP0+2 && m->data_length>=4 && !memcmp(m->data,"MPF\0",4)) { fail(e,"MPF/MPO JPEG is not supported"); goto end; }
        if(m->marker==JPEG_APP0+2 && m->data_length>=12 && !memcmp(m->data,"ICC_PROFILE\0",12)) { fail(e,"ICC-profiled JPEG is not supported"); goto end; }
        if(m->marker==JPEG_APP0+1 && m->data_length>=6 && !memcmp(m->data,"Exif\0\0",6) &&
           !jpeg_exif(m->data+6,m->data_length-6,e)) goto end;
    }
    if(c->data_precision!=8 || !(c->jpeg_color_space==JCS_RGB||c->jpeg_color_space==JCS_YCbCr||c->jpeg_color_space==JCS_GRAYSCALE)) {fail(e,"JPEG must be 8-bit RGB, YCbCr, or grayscale");goto end;}
    if(!img_alloc(out,c->image_width,c->image_height)){fail(e,"JPEG dimensions or memory limit exceeded");goto end;}
    c->out_color_space=JCS_EXT_RGBA; jpeg_start_decompress(c);
    if(c->output_width!=out->w||c->output_height!=out->h||c->output_components!=4) {fail(e,"Unexpected JPEG layout");goto end;}
    while(c->output_scanline<c->output_height) {JSAMPROW row=out->rgba+4*(size_t)out->w*c->output_scanline;if(jpeg_read_scanlines(c,&row,1)!=1){fail(e,"Incomplete JPEG");goto end;}}
    ok=jpeg_finish_decompress(c);
end:
    jpeg_destroy_decompress(c); free(c); fclose(f); return ok;
}
