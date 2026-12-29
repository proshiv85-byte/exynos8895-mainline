// AMR and AMR-WB from Android's own codecs, with the functions of opencore-amr and
// vo-amrwbenc that imsd.py calls. Frames as in files (RFC 4867 5.3): a header byte, speech bits.
#include <cmnMemory.h>
#include <gsmamr_dec.h>
#include <gsmamr_enc.h>
#include <pvamrwbdecoder.h>
#include <pvamrwbdecoder_api.h>
#include <stdlib.h>
#include <string.h>
#include <voAMRWB.h>

// typedefs.h of the AMR-WB encoder renames it
#undef Copy

#define EXPORT extern "C" __attribute__((visibility("default")))

struct NbEnc { void *enc, *sid; };
struct WbEnc { VO_AUDIO_CODECAPI api; VO_MEM_OPERATOR mem; VO_HANDLE h; };
struct WbDec { void* h; void* buf; int16_t* cookie; RX_State_wb rx; int16_t bits[KAMRWB_NB_BITS_MAX]; };

EXPORT void* Encoder_Interface_init(int dtx) {
    NbEnc* e = (NbEnc*)calloc(1, sizeof(*e));
    if (AMREncodeInit(&e->enc, &e->sid, dtx) == 0) return e;
    free(e);
    return nullptr;
}

EXPORT int Encoder_Interface_Encode(void* p, int mode, const short* pcm, unsigned char* out, int) {
    NbEnc* e = (NbEnc*)p;
    Frame_Type_3GPP type;
    int n = AMREncode(e->enc, e->sid, (Mode)mode, (Word16*)pcm, out, &type, AMR_TX_WMF);
    out[0] = ((out[0] << 3) | 4) & 0x7c;
    return n;
}

EXPORT void* Decoder_Interface_init(void) {
    void* d = nullptr;
    return GSMInitDecode(&d, (Word8*)"Decoder") ? nullptr : d;
}

EXPORT void Decoder_Interface_Decode(void* d, const unsigned char* in, short* out, int) {
    AMRDecode(d, (Frame_Type_3GPP)(in[0] >> 3 & 15), (UWord8*)in + 1, out, MIME_IETF);
}

EXPORT void* E_IF_init(void) {
    WbEnc* e = (WbEnc*)calloc(1, sizeof(*e));
    e->mem.Alloc = cmnMemAlloc;
    e->mem.Free = cmnMemFree;
    e->mem.Set = cmnMemSet;
    e->mem.Copy = cmnMemCopy;
    e->mem.Check = cmnMemCheck;
    VO_CODEC_INIT_USERDATA u = {};
    u.memflag = VO_IMF_USERMEMOPERATOR;
    u.memData = &e->mem;
    VOAMRWBFRAMETYPE type = VOAMRWB_RFC3267;
    if (voGetAMRWBEncAPI(&e->api) == VO_ERR_NONE &&
        e->api.Init(&e->h, VO_AUDIO_CodingAMRWB, &u) == VO_ERR_NONE &&
        e->api.SetParam(e->h, VO_PID_AMRWB_FRAMETYPE, &type) == VO_ERR_NONE)
        return e;
    free(e);
    return nullptr;
}

EXPORT int E_IF_encode(void* p, int mode, const short* pcm, unsigned char* out, int) {
    WbEnc* e = (WbEnc*)p;
    e->api.SetParam(e->h, VO_PID_AMRWB_MODE, &mode);
    VO_CODECBUFFER in = {}, o = {};
    VO_AUDIO_OUTPUTINFO info = {};
    in.Buffer = (VO_PBYTE)pcm;
    in.Length = 640;
    e->api.SetInputData(e->h, &in);
    o.Buffer = out;
    o.Length = 64;
    return e->api.GetOutputData(e->h, &o, &info) == VO_ERR_NONE ? o.Length : 0;
}

EXPORT void* D_IF_init(void) {
    WbDec* d = (WbDec*)calloc(1, sizeof(*d));
    d->buf = malloc(pvDecoder_AmrWbMemRequirements());
    pvDecoder_AmrWb_Init(&d->h, d->buf, &d->cookie);
    return d;
}

EXPORT void D_IF_decode(void* p, const unsigned char* in, short* out, int) {
    WbDec* d = (WbDec*)p;
    int16_t mode = in[0] >> 3 & 15, type, n = 0;
    if (mode >= 9) {  // comfort noise, lost, no data: silence, as Android's decoder
        memset(out, 0, 640);
        return;
    }
    mime_unsorting((uint8_t*)in + 1, d->bits, &type, &mode, 1, &d->rx);
    pvDecoder_AmrWb(mode, d->bits, out, &n, d->buf, type, d->cookie);
    for (int i = 0; i < 320; i++) out[i] &= 0xfffc;
}
