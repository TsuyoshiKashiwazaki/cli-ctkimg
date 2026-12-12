#include "codec.h"
#include "codec-io.h"
#include <JXRGlue.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { struct WMPStream stream; int *close_error; } CtkJxrStream;
static ERR jxr_close(struct WMPStream **stream) {
    CtkJxrStream *s=(CtkJxrStream *)*stream;
    int bad=fclose(s->stream.state.file.pFile)!=0;
    if (bad && s->close_error) *s->close_error=1;
    free(s); *stream=NULL;
    return bad ? WMP_errFileIO : WMP_errSuccess;
}
static Bool jxr_eos(struct WMPStream *s) { return feof(s->state.file.pFile) != 0; }
static ERR jxr_stream_read(struct WMPStream *s, void *p, size_t n) {
    return fread(p,1,n,s->state.file.pFile)==n ? WMP_errSuccess : WMP_errFileIO;
}
static ERR jxr_stream_write(struct WMPStream *s, const void *p, size_t n) {
    return ctk_bounded_write(s->state.file.pFile,p,n) ? WMP_errSuccess : WMP_errFileIO;
}
static ERR jxr_setpos(struct WMPStream *s, size_t n) {
    return n<=CTK_MAX_INPUT && ctk_bounded_seek(s->state.file.pFile,(int64_t)n,SEEK_SET) ? WMP_errSuccess : WMP_errFileIO;
}
static ERR jxr_getpos(struct WMPStream *s, size_t *out) {
    long n=ftell(s->state.file.pFile);
    if(n<0) return WMP_errFileIO;
    *out=(size_t)n; return WMP_errSuccess;
}
static struct WMPStream *jxr_open(const char *path, const char *mode, int *close_error) {
    FILE *f=ctk_open(path,mode);
    CtkJxrStream *s;
    if(!f) return NULL;
    s=calloc(1,sizeof(*s));
    if(!s) { fclose(f); return NULL; }
    s->stream.state.file.pFile=f; s->close_error=close_error;
    s->stream.Close=jxr_close; s->stream.EOS=jxr_eos;
    s->stream.Read=jxr_stream_read; s->stream.Write=jxr_stream_write;
    s->stream.SetPos=jxr_setpos; s->stream.GetPos=jxr_getpos;
    return &s->stream;
}

/* The glue decoder reports one frame unconditionally. Inspect the container's
 * next-IFD offset ourselves so a multi-image container is not silently cut. */
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24;
}
static int single_frame(const char *path) {
    unsigned char b[8], n[2], next[4];
    FILE *f = ctk_open(path, "rb");
    int ok = 0;
    if (!f) return 0;
    if (fread(b, 1, 8, f) != 8 || b[0]!='I' || b[1]!='I' || b[2]!=0xbc || b[3]>1) goto done;
    if (fseek(f, (long)le32(b+4), SEEK_SET) || fread(n, 1, 2, f)!=2) goto done;
    unsigned int count = (unsigned)n[0] | (unsigned)n[1]<<8;
    if (!count || count==65535 || fseek(f, (long)count*12, SEEK_CUR) || fread(next,1,4,f)!=4) goto done;
    ok = le32(next)==0;
done:
    fclose(f);
    return ok;
}
static int same(PKPixelFormatGUID a, PKPixelFormatGUID b) { return memcmp(&a,&b,sizeof(a))==0; }

int jxr_read(const char *path, Img *out, char err[256]) {
    PKImageDecode *dec = NULL;
    struct WMPStream *s = NULL;
    PKPixelFormatGUID pf;
    PKRect rect;
    I32 w=0,h=0;
    unsigned char *buf=NULL;
    Img tmp={0};
    int channels=0, bgr=0, alpha=0, ok=0;
    if (!out || !err) return 0;
    err[0]=0;
    if (!single_frame(path)) { snprintf(err,256,"Invalid JPEG XR or multiple images not supported"); goto done; }
    s=jxr_open(path,"rb",NULL);
    if (!s) { snprintf(err,256,"Cannot open JPEG XR image"); goto done; }
    if (PKImageDecode_Create_WMP(&dec)!=WMP_errSuccess || dec->Initialize(dec,s)!=WMP_errSuccess) { snprintf(err,256,"Cannot open JPEG XR image"); goto done; }
    if (dec->WMP.wmiDEMisc.uColorProfileByteCount || dec->WMP.wmiDEMisc.uEXIFMetadataByteCount || dec->WMP.wmiDEMisc.uXMPMetadataByteCount || dec->WMP.wmiI.oOrientation != O_NONE) { snprintf(err,256,"JPEG XR with color profile, EXIF/XMP or orientation is not supported"); goto done; }
    if (dec->GetPixelFormat(dec,&pf)!=WMP_errSuccess || dec->GetSize(dec,&w,&h)!=WMP_errSuccess || w<=0 || h<=0) { snprintf(err,256,"Invalid JPEG XR image"); goto done; }
    if (same(pf,GUID_PKPixelFormat8bppGray)) channels=1;
    else if (same(pf,GUID_PKPixelFormat24bppRGB)) channels=3;
    else if (same(pf,GUID_PKPixelFormat24bppBGR)) channels=3,bgr=1;
    else if (same(pf,GUID_PKPixelFormat32bppRGBA)) channels=4,alpha=1;
    else if (same(pf,GUID_PKPixelFormat32bppBGRA)) channels=4,bgr=1,alpha=1;
    else if (same(pf,GUID_PKPixelFormat32bppRGB)) channels=4;
    else if (same(pf,GUID_PKPixelFormat32bppBGR)) channels=4,bgr=1;
    else { snprintf(err,256,"Unsupported JPEG XR pixel format (only 8-bit RGB, RGBA and gray supported)"); goto done; }
    if ((uint64_t)(unsigned)w * (unsigned)channels > UINT_MAX || (size_t)w > SIZE_MAX/(size_t)h/(size_t)channels || !img_alloc(&tmp,(uint32_t)w,(uint32_t)h)) { snprintf(err,256,"JPEG XR dimensions exceed limits or out of memory"); goto done; }
    buf=malloc((size_t)w*(size_t)h*(size_t)channels);
    if (!buf) { snprintf(err,256,"Out of memory decoding JPEG XR"); goto done; }
    dec->WMP.wmiSCP.uAlphaMode = alpha ? 2 : 0;
    rect.X=0; rect.Y=0; rect.Width=w; rect.Height=h;
    if (dec->Copy(dec,&rect,buf,(U32)w*(U32)channels)!=WMP_errSuccess) { snprintf(err,256,"JPEG XR decoding failed"); goto done; }
    for (size_t i=0, count=(size_t)w*(size_t)h; i<count; ++i) {
        unsigned char *p=buf+i*(size_t)channels, *q=tmp.rgba+i*4;
        if (channels==1) q[0]=q[1]=q[2]=p[0];
        else { q[0]=p[bgr?2:0]; q[1]=p[1]; q[2]=p[bgr?0:2]; }
        q[3]=alpha?p[3]:255;
    }
    *out=tmp; tmp.rgba=NULL; ok=1;
done:
    free(buf); free(tmp.rgba);
    if (dec) dec->Release(&dec);
    if (s) s->Close(&s);
    return ok;
}

int jxr_write(const char *path, const Img *im, int quality, char err[256]) {
    struct WMPStream *s=NULL;
    PKImageEncode *enc=NULL;
    CWMIStrCodecParam p;
    int ok=0, close_error=0;
    if (!im || !err) return 0;
    err[0]=0;
    if (!im->rgba || !im->w || !im->h || im->w>INT_MAX || im->h>INT_MAX || im->w>UINT_MAX/4 || quality<0 || quality>100) { snprintf(err,256,"Invalid JPEG XR image or quality"); return 0; }
    memset(&p,0,sizeof(p));
    p.cfColorFormat=YUV_444; p.bdBitDepth=BD_LONG; p.bfBitstreamFormat=FREQUENCY;
    p.bProgressiveMode=TRUE; p.olOverlap=OL_ONE; p.sbSubband=SB_ALL;
    p.uAlphaMode=2; p.uiDefaultQPIndex=(U8)(1+(100-quality)*2); p.uiDefaultQPIndexAlpha=1;
    s=jxr_open(path,"wb",&close_error);
    if (!s) { snprintf(err,256,"Cannot open JPEG XR output"); goto done; }
    if (PKImageEncode_Create_WMP(&enc)!=WMP_errSuccess) { snprintf(err,256,"Cannot create JPEG XR encoder"); goto done; }
    /* Release_WMP closes pStream, even when initialization fails. */
    enc->pStream=s; s=NULL;
    if (enc->Initialize(enc,enc->pStream,&p,sizeof(p))!=WMP_errSuccess) { snprintf(err,256,"JPEG XR encoder initialization failed"); goto done; }
    enc->WMP.wmiSCP_Alpha.uiDefaultQPIndex=1;
    if (enc->SetPixelFormat(enc,GUID_PKPixelFormat32bppRGBA)!=WMP_errSuccess ||
        enc->SetSize(enc,(I32)im->w,(I32)im->h)!=WMP_errSuccess ||
        enc->SetResolution(enc,96,96)!=WMP_errSuccess ||
        enc->WritePixels(enc,im->h,im->rgba,im->w*4)!=WMP_errSuccess) {
        snprintf(err,256,"JPEG XR encoding failed"); goto done;
    }
    /* The library's close routine discards fclose errors. Flush explicitly. */
    if (fflush(enc->pStream->state.file.pFile)!=0 || ferror(enc->pStream->state.file.pFile)) { snprintf(err,256,"JPEG XR output flush failed"); goto done; }
    ok=1;
done:
    if (enc && enc->Release(&enc)!=WMP_errSuccess) { snprintf(err,256,"JPEG XR output close failed"); ok=0; }
    if (s && s->Close(&s)!=WMP_errSuccess) { snprintf(err,256,"JPEG XR output close failed"); ok=0; }
    if (close_error) { snprintf(err,256,"JPEG XR output close failed"); ok=0; }
    return ok;
}
