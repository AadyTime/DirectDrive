"""Insert the local research hooks into a clean FFmpeg 8.0.1 source tree."""

from pathlib import Path

d = Path("libavcodec")
p = d / "cabac_functions.h"
s = p.read_text()
start = s.index("#if !defined(get_cabac_bypass)")
end = s.index("/**\n * Skip @p n bytes", start)
s = s[:start] + """
/* DirectDrive experimental, single-threaded CABAC path. */
int dd_bit(int context, int probability_state, int lps);
int dd_bypass(void);
int dd_end(void);
int dd_id(const uint8_t *);
void dd_start(uint8_t *, const uint8_t *, int, int);
static inline int get_cabac_inline(CABACContext *c, uint8_t *state){
    int v=*state;
    extern int dd_range;
    int lps=ff_h264_lps_range[2*(dd_range & 0xC0)+v];
    int b=dd_bit(dd_id(state),v,lps);
    if (b!=(v&1)) v=~v;
    *state=(ff_h264_mlps_state+128)[v];
    return b;
}
#define get_cabac get_cabac_inline
#define get_cabac_noinline get_cabac_inline
#define get_cabac_bypass(c) dd_bypass()
#define get_cabac_bypass_sign(c,val) (dd_bypass() ? (val) : -(val))
#define get_cabac_terminate(c) dd_end()

""" + s[end:]
p.write_text(s)
p = d / "h264_slice.c"
s = p.read_text()
t = "ff_h264_init_cabac_states(h, sl);"
assert s.count(t) == 1
p.write_text(
    s.replace(
        t,
        t
        + "\n        dd_start(sl->cabac_state,sl->gb.buffer,get_bits_count(&sl->gb)/8,sl->slice_type_nos);",
    )
)
p = d / "h264_cabac.c"
s = p.read_text()


def sub(key, new):
    global s
    assert s.count(key) == 1, key
    s = s.replace(key, new)


sub(
    '#include "cabac_functions.h"',
    """#include "cabac_functions.h"
void dd_block(int,int,int,int);
void dd_sig(int,int,int);
void dd_level(int,int,int);
void dd_reset(void);""",
)
sub(
    "    if( !is_dc && max_coeff == 64 ) {",
    """    dd_block(cat, sl->qscale,
        is_dc ? 0 : sl->non_zero_count_cache[scan8[n]-1],
        is_dc ? 0 : sl->non_zero_count_cache[scan8[n]-8]);
    if( !is_dc && max_coeff == 64 ) {""",
)
sub(
    "if( get_cabac( CC, sig_ctx )) {",
    "dd_sig(last,coeff_count,coeff_count?index[coeff_count-1]:-1); if( get_cabac( CC, sig_ctx )) {",
)
sub(
    "    av_assert2(coeff_count > 0);",
    "    int dd_count = coeff_count;\n    av_assert2(coeff_count > 0);",
)
sub(
    "if( get_cabac( CC, ctx ) == 0 ) {",
    "dd_level(index[coeff_count],coeff_count,dd_count); if( get_cabac( CC, ctx ) == 0 ) {",
)
sub("STORE_BLOCK(int16_t)\n    }", "STORE_BLOCK(int16_t)\n    }\n    dd_reset();")
p.write_text(s)
# Solo 6 adds motion prediction and block coordinates. Only decoded, causal
# information is forwarded to the model.
p = d / "h264_cabac.c"
s = p.read_text()
sub(
    "void dd_block(int,int,int,int);",
    """void dd_block(int,int,int,int,int);
void dd_mb(unsigned,unsigned,int);
void dd_mode(int,int);
void dd_vector(int,int,int,int,int,int);
void dd_vector_done(int);
void dd_cbf(int,int,int,int);
void dd_magnitude(unsigned);
""",
)
sub(
    "is_dc ? 0 : sl->non_zero_count_cache[scan8[n]-8]);",
    "is_dc ? 0 : sl->non_zero_count_cache[scan8[n]-8],n);",
)
sub(
    "    mb_xy = sl->mb_xy = sl->mb_x + sl->mb_y*h->mb_stride;",
    "    mb_xy = sl->mb_xy = sl->mb_x + sl->mb_y*h->mb_stride;\n    dd_mb(sl->mb_x,sl->mb_y,sl->qscale);",
)
sub(
    "    h->cbp_table[mb_xy] = sl->cbp = cbp;",
    "    h->cbp_table[mb_xy] = sl->cbp = cbp;\n    dd_mode(IS_INTRA(mb_type)!=0,cbp);",
)
sub(
    "    int mxd = decode_cabac_mb_mvd(sl, 40, amvd0, &mpx);",
    "    dd_vector(0,mx,my,amvd0,list,n); int mxd = decode_cabac_mb_mvd(sl, 40, amvd0, &mpx);",
)
sub(
    "    int myd = decode_cabac_mb_mvd(sl, 47, amvd1, &mpy);",
    "    dd_vector(1,my,mxd,amvd1,list,n); int myd = decode_cabac_mb_mvd(sl, 47, amvd1, &mpy); dd_vector_done(myd);",
)
sub(
    "    return base_ctx[cat] + ctx;",
    "    dd_cbf(cat,idx,nza,nzb);\n    return base_ctx[cat] + ctx;",
)
sub(
    "            node_ctx = coeff_abs_level_transition[0][node_ctx];",
    "            dd_magnitude(1); node_ctx = coeff_abs_level_transition[0][node_ctx];",
)
sub(
    "            if( is_dc ) { \\\n                ((type*)block)[j] = get_cabac_bypass_sign( CC, -coeff_abs );",
    "            dd_magnitude(coeff_abs); if( is_dc ) { \\\n                ((type*)block)[j] = get_cabac_bypass_sign( CC, -coeff_abs );",
)
p.write_text(s)
p = d / "cabac_functions.h"
s = p.read_text()
sub("int dd_bypass(void);", "int dd_bypass(void);\nint dd_sign(int);")
sub("(dd_bypass() ? (val) : -(val))", "(dd_sign(val) ? (val) : -(val))")
p.write_text(s)
# Supply valid, already-decoded spatial vector candidates. A negative reference
# index indicates an unavailable partition and is always masked out.
p = d / "h264_cabac.c"
s = p.read_text()
sub(
    "void dd_mode(int,int);",
    """void dd_mode(int,int);
void dd_candidates(int,int,int,int,int,int,int);""",
)
sub(
    "    dd_vector(0,mx,my,amvd0,list,n);",
    r"""    int dd_i=scan8[n], dd_a=dd_i-1,dd_b=dd_i-8,dd_c=dd_i-9; \
    int dd_mask=(sl->ref_cache[list][dd_a]>=0) + (sl->ref_cache[list][dd_b]>=0)*2 + (sl->ref_cache[list][dd_c]>=0)*4; \
    dd_candidates(dd_mask, (dd_mask&1)?sl->mv_cache[list][dd_a][0]:0, (dd_mask&1)?sl->mv_cache[list][dd_a][1]:0, \
       (dd_mask&2)?sl->mv_cache[list][dd_b][0]:0,(dd_mask&2)?sl->mv_cache[list][dd_b][1]:0, \
       (dd_mask&4)?sl->mv_cache[list][dd_c][0]:0,(dd_mask&4)?sl->mv_cache[list][dd_c][1]:0); \
    dd_vector(0,mx,my,amvd0,list,n);""",
)
p.write_text(s)

# Solo 6. Pass the displacement and safe visible sample rectangle for
# each available luma reference. Ignore unavailable or synthetic references.
p=d/"h264_cabac.c"
s=p.read_text()
sub("    if( !is_dc && max_coeff == 64 ) {", """
    if ((cat==2 || cat==5) && n>=0 && n<16 && !IS_INTRA(h->cur_pic.mb_type[sl->mb_xy])) {
        extern void dd_ref(const uint8_t *, int,int,int,int,int,int,int,int);
        int px=16*sl->mb_x+4*((n&1)+((n>>1)&2));
        int py=16*sl->mb_y+4*(((n>>1)&1)+((n>>2)&2));
        for(int l=0; l<sl->list_count && l<2; l++){
            int a=scan8[n], r=sl->ref_cache[l][a];
            if(r<0 || r>=sl->ref_count[l] || r>=16) continue;
            const H264Ref *v=&sl->ref_list[l][r];
            if(!v->parent || !v->parent->f || !v->data[0] || v->data[0]!=v->parent->f->data[0])continue;
            dd_ref(v->data[0],v->linesize[0],v->parent->f->width,v->parent->f->height,
                   px,py,sl->mv_cache[l][a][0],sl->mv_cache[l][a][1],l);
        }
    }
    if( !is_dc && max_coeff == 64 ) {""")
p.write_text(s)

# Solo 7. Sample only previously decoded reference frames. In the vector
# path list 0 precedes list 1. The current list 1 displacement is unknown.
p=d/"h264_cabac.c"
s=p.read_text()
sub("#define DECODE_CABAC_MB_MVD", """
extern void dd_pair(int,int,int,int,const uint8_t *,int,int,int,int,int,int,int);
extern void dd_pair_end(int,int);
static void dd_inputs(const H264Context *h,H264SliceContext *sl,int n,int which){
    int a=scan8[n];
    for(int l=0;l<sl->list_count && l<2;l++){
        int r=sl->ref_cache[l][a];
        if(r<0 || r>=sl->ref_count[l] || r>=16)continue;
        const H264Ref *v=&sl->ref_list[l][r];
        if(!v->parent || !v->parent->f || !v->data[0] || v->data[0]!=v->parent->f->data[0])continue;
        dd_pair(n,which,l,sl->list_count,v->data[0],v->linesize[0],v->parent->f->width,
            v->parent->f->height,(which==1 && l==1)?0:sl->mv_cache[l][a][0],
            (which==1 && l==1)?0:sl->mv_cache[l][a][1],v->poc,h->cur_pic_ptr->poc);
    }
    dd_pair_end(n,which);
}
#define DECODE_CABAC_MB_MVD""")
sub("    dd_vector(0,mx,my,amvd0,list,n);", "    if(list==1)dd_inputs(h,sl,n,1); dd_vector(0,mx,my,amvd0,list,n);")
sub("        write_back_motion(h, sl, mb_type);","""        write_back_motion(h, sl, mb_type);
        for(int dd_n=0;dd_n<16;dd_n++)dd_inputs(h,sl,dd_n,0);""")
p.write_text(s)

# Only the prediction and neighbouring modes that are already decoded
# are passed here. No current mode or later pixel is available yet.
p=d/"h264_cabac.c"
s=p.read_text()
old="                    int pred = pred_intra_mode(h, sl, i);"
assert s.count(old)==2
s=s.replace(old,old+"""
                    extern void dd_direction(int,int,int,int,int);
                    dd_direction(i,IS_8x8DCT(mb_type)!=0,pred,
                        sl->intra4x4_pred_mode_cache[scan8[i]-1],
                        sl->intra4x4_pred_mode_cache[scan8[i]-8]);""")
p.write_text(s)

# Obtain a co-located reference only from a completed frame in this
# decoder group. Current picture data is never passed to the model.
p=d/"h264_cabac.c"
s=p.read_text()
sub("    dd_mb(sl->mb_x,sl->mb_y,sl->qscale);","""    dd_mb(sl->mb_x,sl->mb_y,sl->qscale);
    {
        extern void dd_survey(int,const uint8_t *,int,int,int,int,int);
        for(int li=0;li<2 && li<sl->list_count;li++){
            if(sl->ref_count[li]<1)continue;
            const H264Ref *v=&sl->ref_list[li][0];
            if(!v->parent || !v->parent->f || !v->data[0] || v->data[0]!=v->parent->f->data[0]
                || v->data[0]==h->cur_pic.f->data[0])continue;
            dd_survey(li,v->data[0],v->linesize[0],v->parent->f->width,
                      v->parent->f->height,v->poc,h->cur_pic_ptr->poc);
        }
    }""")
p.write_text(s)
# For progressive 8-bit CABAC pictures, sample only after reconstruction.
p=d/"h264_slice.c"
s=p.read_text()
mark="""            ret = ff_h264_decode_mb_cabac(h, sl);

            if (ret >= 0)
                ff_h264_hl_decode_mb(h, sl);"""
assert s.count(mark)==1
p.write_text(s.replace(mark,mark+"""
            if(ret>=0 && !FIELD_OR_MBAFF_PICTURE(h) && !h->pixel_shift &&
               h->cur_pic.f && h->cur_pic.f->data[0]){
                extern void dd_borders(int,int,const uint8_t*,int,int,int);
                const AVFrame *fr=h->cur_pic.f;
                dd_borders(sl->mb_x,sl->mb_y,fr->data[0],fr->linesize[0],fr->width,fr->height);
            }"""))
