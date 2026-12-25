/* Experimental single-thread H.264 CABAC repacker. Trusted local fixtures only.
   Input and output framing is described in solo.py. No access to external media. */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "libavcodec/avcodec.h"
#include "libavutil/mem.h"
#define CAP (8u<<20)
static unsigned teach;
static int use_edges;
static unsigned frame, dec, started, ended, n, head, pos, offset, code_len, idx;
static uint8_t raw[CAP+8], packet[CAP*2], coded[CAP*2], *contexts;
static uint32_t add[CAP+8], lo,hi,tag;
int dd_range;
static void fail(const char *msg){
    fprintf(stderr,"slice %u: %s (head %u bytes %u bit %u)\n",frame,msg,head,n,pos);
    exit(2);
}
static unsigned rd(void){ int c=getchar();if(c<0)fail("unexpected EOF");return c; }
static unsigned word(void){unsigned x=0; for(int i=0;i<4;i++)x=x*256+rd();return x;}
static void putword(unsigned v){for(int i=24;i>=0;i-=8)putchar((v>>i)&255);}
static void readbuf(uint8_t *p,unsigned len){if(fread(p,1,len,stdin)!=len) fail("short read");}
static void emit(unsigned x){ if(idx>=sizeof(coded)) fail("range coder overflow"); coded[idx++]=x; }
static unsigned take(void){ if(idx>=code_len)fail("range coder underflow"); return coded[idx++]; }
static inline unsigned rc(unsigned bit,unsigned p){
    uint32_t mid=lo+(uint32_t)(((uint64_t)(hi-lo)*p)>>16);
    if(dec)bit=tag<=mid;
    if(bit)hi=mid;else lo=mid+1;
    while((hi^lo)<(1u<<24)){
        if(dec)tag=(tag<<8)|take();else emit(lo>>24);
        lo<<=8;hi=(hi<<8)|255;
    }
    return bit;
}
/* Standard H.264 input offset. Simultaneously accumulate the inverse
   interval at the bit position where each increment belongs. */
static inline void add_at(unsigned x){
    add[head+((pos-1)>>3)]+=x<<((-pos)&7);
}
static inline void step(unsigned shift){
    if(pos+shift>(n-head)*8+8)fail("CABAC overrun");
    if(!dec){
        unsigned i=head+(pos>>3), v=((unsigned)raw[i]<<8)|raw[i+1];
        offset=(offset<<shift)|((v>>(16-(pos&7)-shift))&((1u<<shift)-1));
    }
    pos+=shift;
}
static inline void norm(void){
    if(dd_range<256){
        unsigned shift=__builtin_clz((unsigned)dd_range)-23;
        dd_range<<=shift; step(shift);
    }
}
/* Learn local coefficient neighborhoods as well as the standard CABAC history.
   All counters start from scratch for every restart group. */
#include "table.h"
typedef struct {unsigned short slow,fast;} Model;
static Model bank[8][1024];
static Model *model;
static unsigned phase, qp, nearby, count, location, gap, cat, speed, density, history, slice;
static unsigned posmask, nearbits, inrow, incol, span, levelEnergy, lastEnergy, totalnz;
static unsigned syntax, prevID,prevCount,rawHistory;
static uint64_t occupied;
static uint8_t coords[2][64];
static inline unsigned cap(unsigned x,unsigned limit){return x>limit?limit:x;}
static inline int clamp(int x,int lim){return x>lim?lim:(x<-lim?-lim:x);}
static inline unsigned group(unsigned x){ return x ? (32-__builtin_clz(x)) : 0; }
static void init_scan(void){
    for(int size=4;size<=8;size+=4){
        unsigned k=0;
        for(int s=0;s<=2*(size-1);s++){
            for(int j=0;j<size;j++){
                int x=(s&1)?s-j:j, y=s-x;
                if(x>=0 && y>=0 && x<size && y<size)coords[size==8][k++]=y*8+x;
            }
        }
    }
}
static inline unsigned xy(int loc){
    return coords[cat==5][cap(loc+(cat==1||cat==4),63)];
}
static inline unsigned active(int x,int y){
    return (unsigned)x<8 && (unsigned)y<8 ? (occupied>>(y*8+x))&1:0;
}
static inline void pattern(unsigned loc){
    unsigned p=xy(loc);
    int x=p&7,y=p>>3;
    nearbits=active(x-1,y)+2*active(x,y-1)+4*active(x-1,y-1)+8*active(x-2,y)+16*active(x,y-2);
    inrow=__builtin_popcountll(occupied&(255ULL<<(8*y)));
    incol=__builtin_popcountll(occupied&(0x0101010101010101ULL<<x));
    posmask=cap(inrow,3)*4+cap(incol,3);
}
/* Record a sparse picture of already decoded syntax. Neighbours are tagged
   by frame number, so absent blocks/non-sequential frames never leak state. */
typedef struct {
    uint64_t map, negative;
    uint16_t stamp, mass;
    int edge[4][8];
    uint8_t nz, last, dc;
} Tile;
typedef struct {unsigned stamp,cbp,activity,flags,motion,delta,q,actual,texture,branch,wide;} Summary;
#define MAXCOL 520
#define MAXROW 520
static Summary grid[MAXROW*MAXCOL],L,U,T,*here;
static Tile edges[MAXCOL*16*6],*tile,lh,uh;
static unsigned char levels[MAXCOL*16*6][64];
static unsigned char *lc,*la,*lt;
static unsigned mx0,my0,cclass,topcnt,leftcnt,modeCBP,isIntra,mcount,prevLevel,mag,peak;
static unsigned sumLevel,sumSquares,previousAt,local,axis,av,pmag,other,mbits,vect,slab,cbidx,cbl,cbt,motionBits;
static unsigned active4,sigblocks,ener8,sc4,sc8,blockcat,lastidx,mask8;
static unsigned axisHistory[2],lastmv[2],prevmag[2],numLevels,prevGap;
static int pred;
static inline unsigned absval(int a){return a<0?0u-(unsigned)a:(unsigned)a;}
static inline unsigned magbin(unsigned a){return a<=3?a:cap(group(a)+1,15);}
/* Reuse only luma from a frame already returned by this single-thread decoder.
   No input from a previous archive or a different group. */
static uint8_t visual[MAXROW*MAXCOL],vdir[MAXROW*MAXCOL],vmean[MAXROW*MAXCOL];
static unsigned activity,direction,light;
static unsigned idir,ipred,ileft,itop,isize,ipart,ipath,histdir,localdir[16];
static unsigned dk[9],dbest,dmass,dmargin;
static uint8_t luminance[4096*4096];
static int lastw,lasth;
static void prior_image(const AVFrame *f){
    if(f->format!=AV_PIX_FMT_YUV420P || !f->data[0])return;
    int w=f->width,h=f->height,stride=f->linesize[0];
    if(w<16||h<16||w>4096||h>4096||stride<w)return;
    const unsigned char *buf=f->data[0];
    lastw=w;lasth=h;
    for(int y=0;y<h;y++)memcpy(luminance+y*w,buf+y*stride,w);
    for(int y=0;y+16<=h;y+=16)for(int x=0;x+16<=w;x+=16){
        unsigned sx=0,sy=0,sum=0,hi=0,lo1=255;
        for(int j=0;j<15;j+=2)for(int i=0;i<15;i+=2){
            const unsigned char *p=buf+(y+j)*stride+x+i;
            sx+=absval(p[1]-p[0]);sy+=absval(p[stride]-p[0]);sum+=p[0];
            if(p[0]>hi)hi=p[0];
            if(p[0]<lo1)lo1=p[0];
        }
        unsigned k=(y/16+1)*MAXCOL+x/16+1;
        visual[k]=cap(group(sx+sy),15);
        vdir[k]=(sx>sy*2?2:sy>sx*2?1:0)+((hi-lo1)>40)*4;
        vmean[k]=sum>>10;
    }
}

/* Bidirectional motion. Compare the two known references to estimate
   the displacement before decoding the second vector, and record
   reference disagreement separately for each luma block. */
typedef struct {const uint8_t *p; int w,h,stride,dx,dy; int64_t dt;} View;
static int predicted[17][17],btm[MAXCOL][16],rhs[16];
static unsigned bstamp[MAXCOL],rstamp,rx,ry;
/* The reference with later display time has already been decoded.
   Keep only motion observed in this process, keyed by picture order and
   bounded decode age. Never inspect raw motion buffers in a reference. */
typedef struct {int stamp,poc,dt,dx,dy;} Track;
static Track motion_grid[MAXCOL*MAXROW][4];
static int picture_number;
static unsigned valid_scene;
static View scene[2];
static unsigned flow_ready,flow_size,flow_err,flow_mag;
static int along[2][2],forecast_delta;
static View views[2];
static unsigned viewmask,paired,area[16],texture[16],dispute[4],rough[4],diffsum,texsum,pattern8,cbindex;
static int cross[2],origin[2],shift[2],pairedTarget[16];
static unsigned cxerr,lowcost,beststep,mvdir;
static int sample4(View v,int xq,int yq,int *z){
    int x=xq>>2,y=yq>>2,fx=xq&3,fy=yq&3;
    if(x<0||y<0||x+4>=v.w||y+4>=v.h)return 0;
    for(int j=0;j<4;j++){
        const uint8_t *p=v.p+(y+j)*v.stride+x;
        for(int i=0;i<4;i++){
            int a=p[i]*(4-fx)+p[i+1]*fx,b=p[i+v.stride]*(4-fx)+p[i+1+v.stride]*fx;
            z[4*j+i]=(a*(4-fy)+b*fy+8)>>4;
        }
    }
    return 1;
}
static unsigned distance4(int dx,int dy){
    int z[16];
    if(!sample4(views[1],origin[0]+dx,origin[1]+dy,z))return 4096;
    unsigned cost=0;
    for(int j=0;j<16;j++)cost+=absval(z[j]-pairedTarget[j]);
    return cost;
}
void dd_pair(int n,int which,int l,int count0,const uint8_t *p,int st,int w,int h,int dx,int dy,int poc,int now){
    if(st<w||st>16384||w<16||w>4096||h<16||h>4096||l<0||l>1)return;
    views[l]=(View){p,w,h,st,dx,dy,(int64_t)poc-now};
    viewmask|=1u<<l;
}
void dd_pair_end(int n,int which){
    unsigned mask=viewmask;viewmask=0;
    if(n<0||n>=16)return;
    int x=64*mx0+16*((n&1)+((n>>1)&2)),y=64*my0+16*(((n>>1)&1)+((n>>2)&2));
    if(which){
        paired=0;
        if(mask!=3||!views[0].dt||views[0].dt>128||views[0].dt< -128||views[1].dt>128||views[1].dt< -128)return;
        if(!sample4(views[0],x+views[0].dx,y+views[0].dy,pairedTarget))return;
        paired=1;origin[0]=x;origin[1]=y;
        cross[0]=(int)(views[0].dx*views[1].dt/views[0].dt);
        cross[1]=(int)(views[0].dy*views[1].dt/views[0].dt);
        return;
    }
    if(!n&&(mask&1)&&views[0].dt&&absval((int)views[0].dt)<=128&&valid_scene){
        Track *g=motion_grid[here-grid];
        int k=0;
        for(int j=1;j<4;j++)if(g[j].stamp<g[k].stamp)k=j;
        g[k]=(Track){frame+1,picture_number,(int)views[0].dt,views[0].dx,views[0].dy};
    }
    unsigned tx=0,di=0;
    int a[2][16];
    for(int l=0;l<2;l++)if(mask&(1u<<l)){
        if(!sample4(views[l],x+views[l].dx,y+views[l].dy,a[l])){mask&=~(1u<<l);continue;}
        for(int k=0;k<16;k++){
            if(k&3)tx+=absval(a[l][k]-a[l][k-1]);
            if(k>=4)tx+=absval(a[l][k]-a[l][k-4]);
        }
    }
    if(mask==3){
        for(int k=0;k<16;k++)di+=absval(a[0][k]-a[1][k]);
        tx>>=1;
        pattern8|=1u<<(n>>2);
    }
    int col=1+4*((n&1)+((n>>1)&2)),row=1+4*(((n>>1)&1)+((n>>2)&2));
    for(int j=0;j<16;j++){
        int val=mask==3?(a[0][j]+a[1][j]+1)>>1:mask==1?a[0][j]:mask==2?a[1][j]:-1;
        predicted[row+j/4][col+j%4]=val;
    }
    if(n==15){
        for(int k=0;k<16;k++){
            rhs[k]=predicted[k+1][16];
            btm[mx0][k]=predicted[16][k+1];
        }
        rx=mx0;ry=my0;rstamp=frame+1;bstamp[mx0]=frame+1;
    }
    area[n]=di;texture[n]=tx;
    dispute[n>>2]+=di;rough[n>>2]+=tx;
    diffsum+=di;texsum+=tx;
}
static unsigned vc(int v){
    return axis?distance4(shift[0],shift[1]+v):distance4(shift[0]+v,shift[1]);
}
static void prepare_axis(int a,int p,int oth,int list){
    if(!list)paired=0;
    if(!paired)return;
    if(!a){shift[0]=p;shift[1]=oth;}
    else{shift[0]+=oth;shift[1]=p;}
    cxerr=vc(0);lowcost=cxerr;beststep=0;mvdir=0;
    for(int n=1;n<=8;n*=2)for(int t=-1;t<=1;t+=2){
        unsigned cost=vc(t*n);
        if(cost<lowcost){lowcost=cost;beststep=n;mvdir=t<0?2:1;}
    }
}

/* Before decoding skip or motion, compare co-located luma samples
   across completed references. A small search estimates common drift. */
static unsigned site,grain,changing,dark,coarse,drift,gain,slope,separate;
static int adv[2],past[64],lag;
void dd_survey(int l,const uint8_t *p,int stride,int w,int h,int poc,int now){
    int x=mx0*16,y=my0*16;
    if(!p||w<16||h<16||w>4096||h>4096||stride<w||stride>16384||x+16>w||y+16>h)return;
    int64_t dt=(int64_t)poc-now;
    if(!dt||dt>128||dt< -128)return;
    valid_scene=1;picture_number=now;
    scene[l]=(View){p,w,h,stride,0,0,dt};
    Track *records=motion_grid[here-grid];
    if(!l||site){
        for(int j=0;j<4;j++){
            Track r=records[j];
            if(!r.stamp||frame+1-r.stamp>12||r.poc!=poc||!r.dt)continue;
            flow_ready=l+1;
            for(int i=0;i<=l;i++){
                along[i][0]=clamp((int)(r.dx*scene[i].dt/r.dt),8192);
                along[i][1]=clamp((int)(r.dy*scene[i].dt/r.dt),8192);
            }
            flow_size=cap(group(absval(r.dx)+absval(r.dy)),15);
            break;
        }
    }
    if(!l){
        unsigned hi=0,lo=255,tx=0,ty=0,sum=0;
        for(int j=0;j<8;j++)for(int i=0;i<8;i++){
            const uint8_t *s=p+(y+2*j)*stride+x+2*i;
            int a=s[0];past[8*j+i]=a;tx+=absval(s[1]-a);ty+=absval(s[stride]-a);
            if(a<lo)lo=a;if(a>hi)hi=a;sum+=a;
        }
        site=1;lag=(int)dt;grain=cap(group(tx+ty),15);dark=sum>>10;
        coarse=group(hi-lo);slope=tx>2*ty?1:ty>2*tx?2:0;
    }else if(site){
        unsigned best=~0u,init=0;
        static const int delta[13][2]={{0,0},{-1,0},{1,0},{0,-1},{0,1},{-2,0},{2,0},{0,-2},{0,2},{-1,-1},{1,-1},{-1,1},{1,1}};
        int bx=0,by=0,scale=lag-(int)dt;
        for(int k=0;k<13;k++){
            unsigned cost=0;
            int dx=delta[k][0],dy=delta[k][1];
            for(int j=1;j<=6;j++)for(int i=1;i<=6;i++)
                cost+=absval(p[(y+j*2+dy)*stride+x+i*2+dx]-past[j*8+i]);
            if(!k)init=cost;
            if(cost<best){best=cost;bx=dx;by=dy;}
        }
        if(scale){adv[0]=-4*bx*lag/scale;adv[1]=-4*by*lag/scale;}
        site=2;changing=cap(group(init),15);gain=cap(group(init-best),15);
        drift=cap(group(best),15);separate=cap(absval(scale),7);
    }
}
/* Border samples are taken from a completed MB only, before the next
   macroblock's syntax is available. Two rows are enough for a slope. */
static unsigned occupied_mb;
static int east[2][16],south[MAXCOL][2][16],canvas[18][18];
static unsigned est,ey,exx,sst[MAXCOL],sy[MAXCOL];
void dd_borders(int x,int y,const uint8_t *p,int stride,int w,int h){
    if((unsigned)x>=MAXCOL|| (unsigned)y>=MAXROW||stride<w||stride>16384||
       x*16+16>w||y*16+16>h)return;
    p+=y*16*stride+x*16;
    for(int k=0;k<2;k++)for(int i=0;i<16;i++){
        east[k][i]=16*p[i*stride+15-k];
        south[x][k][i]=16*p[(15-k)*stride+i];
    }
    exx=x;ey=y;est=frame+1;sy[x]=y;sst[x]=frame+1;
}
static void init_border(unsigned x,unsigned y){
    memset(canvas,255,sizeof(canvas));
    for(int k=0;k<2;k++)for(int i=0;i<16;i++){
        if(exx+1==x&&ey==y&&est==frame+1)canvas[i+2][1-k]=east[k][i];
        if(sy[x]+1==y&&sst[x]==frame+1)canvas[1-k][i+2]=south[x][k][i];
    }
}

void dd_mb(unsigned x,unsigned y,int q){
    flow_ready=flow_size=valid_scene=0;
    site=grain=changing=dark=coarse=drift=gain=slope=separate=0;
    adv[0]=adv[1]=0;
    if(x>=MAXCOL-2||y>=MAXROW-2)fail("unsupported dimensions");
    occupied_mb=0;
    init_border(x,y);
    viewmask=paired=pattern8=cbindex=diffsum=texsum=0;
    memset(area,0,sizeof(area));memset(texture,0,sizeof(texture));
    memset(dispute,0,sizeof(dispute));memset(rough,0,sizeof(rough));
    memset(predicted,255,sizeof(predicted));
    for(int k=0;k<16;k++){
        if(rx+1==x&&ry==y&&rstamp==frame+1)predicted[k+1][0]=rhs[k];
        if(y&&bstamp[x]==frame+1)predicted[0][k+1]=btm[x][k];
    }
    bstamp[x]=0;
    mx0=x;my0=y;
    here=grid+(y+1)*MAXCOL+x+1;
    activity=visual[here-grid];direction=vdir[here-grid];light=vmean[here-grid];
    L=here[-1];U=here[-MAXCOL];T=*here;
    if(L.stamp!=frame+1)L=(Summary){0};
    if(U.stamp!=frame+1)U=(Summary){0};
    if(T.stamp!=frame)T=(Summary){0};
    *here=(Summary){.stamp=frame+1,.branch=1,.q=(unsigned)q,.actual=(unsigned)q};
    memset(localdir,0,sizeof(localdir));
    isIntra=modeCBP=mcount=mbits=motionBits=0;
    cbidx=0;vect=0;active4=sigblocks=ener8=sc4=sc8=mask8=0;lastidx=99;
}
/* Infer likely prediction directions from earlier modes. On inter
   pictures score directional consistency in the last returned image. */
void dd_direction(int n,int wide,int pred0,int left,int top){
    if((unsigned)n>=16 || (unsigned)pred0>8)fail("intra direction");
    idir=n; ipred=pred0; ileft=(unsigned)left>8?9:left; itop=(unsigned)top>8?9:top;
    isize=wide;ipart=ipath=0;
    dbest=9;dmass=dmargin=0;
    memset(dk,0,sizeof(dk));
    int x=mx0*16+4*((n&1)+((n>>1)&2)),y=my0*16+4*(((n>>1)&1)+((n>>2)&2));
    int d=wide?8:4;
    if(x+d>=lastw||y+d>=lasth)return;
    for(int j=1;j<d;j++)for(int i=1;i<d;i++){
        int p=(y+j)*lastw+x+i;
        int h=luminance[p]-luminance[p-1],v=luminance[p]-luminance[p-lastw];
        dk[0]+=2*absval(v);dk[1]+=2*absval(h);
        dk[3]+=absval(v-h);dk[4]+=absval(v+h);
        dk[5]+=absval(2*v+h)*2/3;dk[6]+=absval(2*h+v)*2/3;
        dk[7]+=absval(2*v-h)*2/3;dk[8]+=absval(2*h-v)*2/3;
    }
    dk[2]=(dk[0]+dk[1])/2;
    dmass=cap(group(dk[2]),15);
    unsigned best=~0u,second=~0u;
    for(int i=0;i<9;i++)if(i!=2){
        unsigned z=dk[i];
        if(z<best){second=best;best=z;dbest=i;}
        else if(z<second)second=z;
    }
    dmargin=cap(group(second-best),7);
    if(!dmass)dbest=2;
}
void dd_mode(int intra,int cbp){
    here->cbp=modeCBP=(unsigned)cbp;
    isIntra=(unsigned)intra;
    here->flags=1+isIntra;
}
static int candidates[2][3];
static unsigned validmv;
static unsigned md[3],ms[3],dist[3],vxy,alignmv;
void dd_candidates(int mask,int a,int b,int c,int d0,int e,int f){
    validmv=mask;
    candidates[0][0]=a;candidates[1][0]=b;
    candidates[0][1]=c;candidates[1][1]=d0;
    candidates[0][2]=e;candidates[1][2]=f;
}
static inline unsigned delta(int x){return x==0?0:2*cap(group(absval(x)),7)-(x<0);}
static void vector_features(int p){
    for(int j=0;j<3;j++){
       int z=candidates[axis][j]-p;
       md[j]=((validmv>>j)&1)?delta(z):15;
       ms[j]=((validmv>>j)&1)?(z==0?0:z<0?1:2):3;
       dist[j]=((validmv>>j)&1)?magbin(absval(z)):15;
    }
    vxy=(ms[0]*4+ms[1])*4+ms[2];alignmv=(dist[0]==0)+2*(dist[1]==0)+4*(dist[2]==0);
}

/* Sample the two sides of a hypothetical straight path through this
   block. Motion differences that align the references are more likely. */
static int trialx,trialy,originx,originy,triallist,bestmove,vel;
static unsigned zero_cost,min_cost,benefit;
static unsigned matchcost(int dif){
    int x=trialx+(axis?0:dif),y=trialy+(axis?dif:0);
    int r[2][16];
    for(int j=0;j<2;j++){
        int dx=x*scene[j].dt/scene[triallist].dt;
        int dy=y*scene[j].dt/scene[triallist].dt;
        if(!sample4(scene[j],originx+dx,originy+dy,r[j]))return 4096;
    }
    unsigned c=0;
    for(int j=0;j<16;j++)c+=absval(r[0][j]-r[1][j]);
    return c;
}
static void trajectory(int a,int p,int oth,int list,int n){
    vel=0;
    if(site!=2||list<0||list>1||n<0||n>=16)return;
    if(!a){trialx=clamp(p,32767);trialy=clamp(oth,32767);}
    else{trialx+=clamp(oth,32767);trialy=clamp(p,32767);}
    triallist=list;
    originx=mx0*64+16*((n&1)+((n>>1)&2));
    originy=my0*64+16*(((n>>1)&1)+((n>>2)&2));
    bestmove=0;zero_cost=min_cost=matchcost(0);
    if(zero_cost==4096)return;
    vel=1;
    for(int j=1;j<=8;j*=2)for(int t=-1;t<=1;t+=2){
        unsigned c=matchcost(t*j);
        if(c<min_cost){min_cost=c;bestmove=t*j;}
    }
    benefit=cap(group(zero_cost-min_cost),15);
}
/* Compare motion candidates against the two completed strips outside
   the current macroblock, before decoding its motion differences. */
static unsigned border0,border1,bordermix,details,contour;
static void examine(void){
    unsigned sum[3]={0},n=0,spread=0,level=0;
    for(int k=0;k<2;k++)for(int j=0;j<16;j++){
        int x=mx0*16+(k?j:-1),y=my0*16+(k?-1:j);
        int value=k?canvas[1][j+2]:canvas[j+2][1];
        if(value<0||x<0||y<0)continue;
        if(j)spread+=absval(value-(k?canvas[1][j+1]:canvas[j+1][1]));
        int r=16*scene[0].p[y*scene[0].stride+x],q=site>1?16*scene[1].p[y*scene[1].stride+x]:r;
        sum[0]+=absval(value-r);sum[1]+=absval(value-q);sum[2]+=absval(value-(r+q)/2);
        level+=value;n++;
    }
    border0=cap(group(sum[0]),15);border1=cap(group(sum[1]),15);
    bordermix=cap(group(sum[2]),15);details=cap(group(spread),15);
    contour=n?cap(level/(n*256),15):0;
}
static unsigned adjerr,lowerr,improve,edgeuse,edgegrad;
static int move_hint,dx0,dy0,li0,ox0,oy0;
static unsigned alignment(int add){
    View v=scene[li0];
    int x=mx0*64+dx0+(axis?0:add),y=my0*64+dy0+(axis?add:0);
    int fx=x&3,fy=y&3;
    unsigned n=0,loss=0;
    for(int k=0;k<2;k++){
        if(k?oy0:ox0)continue;
        int start=k?ox0:oy0;
        for(int i=start;i<16&&i<start+8;i++){
            int target=k?canvas[1][i+2]:canvas[i+2][1];
            if(target<0)continue;
            int a=(x>>2)+(k?i:-1),b=(y>>2)+(k?-1:i);
            if(a<0||b<0||a+1>=v.w||b+1>=v.h)return 16384;
            const uint8_t *p=v.p+b*v.stride+a;
            int z=(4-fy)*((4-fx)*p[0]+fx*p[1])+fy*((4-fx)*p[v.stride]+fx*p[v.stride+1]);
            loss+=cap(absval(z-target),1024);n++;
        }
    }
    return n?loss/n:16384;
}
static void scan_edge(int a,int p,int other,int list,int n){
    edgeuse=0;
    if(list<0||list>=site||n<0||n>=16)return;
    li0=list;
    ox0=4*((n&1)+((n>>1)&2));oy0=4*(((n>>1)&1)+((n>>2)&2));
    if(ox0&&oy0)return;
    if(!a){dx0=clamp(p,32767);dy0=clamp(other,32767);}
    else{dx0+=clamp(other,32767);dy0=clamp(p,32767);}
    adjerr=lowerr=alignment(0);
    if(adjerr==16384)return;
    edgeuse=1;move_hint=0;
    for(int i=1;i<=8;i*=2)for(int t=-1;t<=1;t+=2){
        unsigned c=alignment(t*i);
        if(c<lowerr){move_hint=t*i;lowerr=c;}
    }
    improve=cap(group(adjerr-lowerr),15);
    edgegrad=cap(group(adjerr),15);
}

void dd_vector(int a,int p,int oth,int am,int list,int n0){
    axis=a;prepare_axis(a,p,oth,list);pred=p;vector_features(p);
    trajectory(a,p,oth,list,n0);
    scan_edge(a,p,oth,list,n0);
    pmag=magbin(absval(p));other=magbin(absval(oth));
    av=magbin((unsigned)am);vect=1;speed=0;
    slab=(list<<1)+(n0!=0);
    flow_err=flow_mag=0;forecast_delta=0;
    if(flow_ready>list){
        forecast_delta=along[list][a]-p;
        flow_err=magbin(absval(forecast_delta));
        flow_mag=magbin(absval(along[list][a]));
    }
    motionBits=0;
}
void dd_vector_done(int v){vect=0;}
void dd_cbf(int cat0,int idx,int l,int t){blockcat=cat0;cbidx=idx&15;
    if(cat0==2 && (cbidx>>2)!=lastidx){
        lastidx=cbidx>>2;active4=ener8=mask8=sc8=0;
    }cbl=magbin(l);cbt=magbin(t);}
void dd_magnitude(unsigned v){mag=cap(v,511);}
static void tile_start(int index,int left,int top){
    int c=cat==5?1:cat==0?2:cat==3?3:cat==4?(index>=32?5:4):0;
    unsigned side=c==0?4:c==2?1:c==3?1:2;
    unsigned a=index&15,x=(a&1)|((a>>1)&2),y=((a>>1)&1)|((a>>2)&2);
    if(c==1){x>>=1;y>>=1;}
    if(side==1)x=y=0;
    if(c>=4){x&=1;y&=1;}
    local=y*side+x;
    int col=mx0*side+x+1,row=(my0*side+y)&3;
    Tile *base=edges+c*MAXCOL*16;
    tile=base+row*MAXCOL*4+col;
    lh=tile[-1];
    uh=base[((row+3)&3)*MAXCOL*4+col];
    if(lh.stamp!=frame+1||!left||left>=64)lh=(Tile){0};
    if(uh.stamp!=frame+1||!top||top>=64)uh=(Tile){0};
    lc=levels[tile-edges];
    la=levels[tile-edges-1];
    lt=levels[(base-edges)+((row+3)&3)*MAXCOL*4+col];
    memset(lc,0,64);
    *tile=(Tile){.stamp=frame+1};
    cclass=c;leftcnt=magbin(left);topcnt=magbin(top);
    mag=sumLevel=peak=prevLevel=sumSquares=previousAt=numLevels=prevGap=0;
}
static void complete_level(unsigned negative){
    uint64_t mask=1ULL<<xy(location);
    lc[xy(location)]=cap(mag,255);
    tile->map|=mask;
    if(negative)tile->negative|=mask;
    tile->mass=cap(tile->mass+mag,65535);
    if(location==0)tile->dc=cap(mag,255);
    tile->nz++;tile->last=span;
    here->activity+=mag;
    if(mag>peak)peak=mag;
    sumLevel+=mag;sumSquares+=mag*mag;prevLevel=mag;
    previousAt=location;numLevels++;
}
static inline unsigned neighbourhood(unsigned p){
    return ((lh.map>>p)&1)+2*((uh.map>>p)&1);
}

/* Estimate texture on the reference grid at the displacement already
   decoded for this tile. Use only bounded integer interpolation. */
/* Reconstructed luma in sixteenths. Evaluate the change to local
   contrast caused by a trial sign using only earlier decoded levels. */
static int plane[64],lean,tilt,reach;
static int spectrum[2][64],delta_x[64],delta_y[64];
/* Online ridge fit within one transform. Observations arrive in reverse
   scan order, only after their signs are available to the decoder. */
typedef struct {int gram[4][4],cross[4],beta[4];} Tangent;
static Tangent tang;
static inline void observe(int a,int b,int c,int d,int target,int weight){
    int x[4]={clamp(a,255),clamp(b,255),clamp(c,255),clamp(d,255)};
    for(int j=0;j<4;j++){
        tang.cross[j]+=x[j]*target*weight;
        for(int k=0;k<4;k++)tang.gram[j][k]+=x[j]*x[k]*weight;
    }
    if(target)for(int j=0;j<4;j++){
        int64_t z=(int64_t)tang.cross[j]*256;
        for(int k=0;k<4;k++)if(k!=j)z-=(int64_t)tang.gram[j][k]*tang.beta[k];
        int64_t v=z/(tang.gram[j][j]+128);
        tang.beta[j]=v>256?256:v< -256?-256:(int)v;
    }
}
static inline int fit(int a,int b,int c,int d){
    int y=tang.beta[0]*clamp(a,255)+tang.beta[1]*clamp(b,255)
         +tang.beta[2]*clamp(c,255)+tang.beta[3]*clamp(d,255);
    return clamp(y/16,4096);
}
static unsigned spectral_energy[2],source_mask,mvphase[2];
static const int cosine[8][8]={
    {8,8,8,8,8,8,8,8},{11,9,6,2,-2,-6,-9,-11},
    {10,4,-4,-10,-10,-4,4,10},{9,-2,-11,-6,6,11,2,-9},
    {8,-8,-8,8,8,-8,-8,8},{6,-11,2,9,-9,-2,11,-6},
    {4,-10,10,-4,-4,10,-10,4},{2,-6,9,-11,11,-9,6,-2}};
static const int co4[4][8]={{8,8,8,8},{10,5,-5,-10},{8,-8,-8,8},{5,-10,10,-5}};
static int clip8(int q){return q<0?0:q>255?255:q;}
static int six(const uint8_t *p,int d){
    return p[-2*d]+p[3*d]-5*(p[-d]+p[2*d])+20*(p[0]+p[d]);
}
static int interp(const uint8_t *p,int s,int fx,int fy){
    if(!fx&&!fy)return *p;
    int h=clip8((six(p+(fy==3?s:0),1)+16)>>5);
    int v=clip8((six(p+(fx==3),s)+16)>>5);
    if(!fy)return fx==2?h:(h+p[fx==3]+1)/2;
    if(!fx)return fy==2?v:(v+p[(fy==3)*s]+1)/2;
    if((fx&fy&1))return (h+v+1)/2;
    int a=six(p-2*s,1)+six(p+3*s,1)-5*(six(p-s,1)+six(p+2*s,1))+20*(six(p,1)+six(p+s,1));
    int c=clip8((a+512)>>10);
    return fx==2&&fy==2?c:(c+(fx==2?h:v)+1)/2;
}
static int outside[2][8],original[64],outside_h[8],outside_v[8];
static unsigned misslevel;
/* Follow the decoded vector to the opposite temporal reference. */
static int mirrored,otherx,othery,otherlist,opposite[64];
static unsigned disagree,distgroup;
static void compare_ref(int d){
    if(!mirrored||source_mask==3){mirrored=0;return;}
    View t=scene[otherlist];
    int row[8][8],z[8],best=1<<28,bx=0,by=0;
    const int (*co)[8]=d==8?cosine:co4;
    static const int moves[9][2]={{0,0},{-4,0},{4,0},{0,-4},{0,4},{-1,0},{1,0},{0,-1},{0,1}};
    for(int k=0;k<1;k++){
        int u=otherx+moves[k][0],v=othery+moves[k][1];
        int x=u>>2,y=v>>2,fx=u&3,fy=v&3;
        if(x<0||y<0||x+d>=t.w||y+d>=t.h)continue;
        int cost=0;
        for(int j=0;j<d;j+=2)for(int i=0;i<d;i+=2){
            const uint8_t *p=t.p+(y+j)*t.stride+x+i;
            int a=(4-fy)*((4-fx)*p[0]+fx*p[1])+fy*((4-fx)*p[t.stride]+fx*p[t.stride+1]);
            cost+=absval(a-plane[j*8+i]);
        }
        if(cost<best){best=cost;bx=u;by=v;}
    }
    if(best==1<<28){mirrored=0;return;}
    int x=bx>>2,y=by>>2,fx=bx&3,fy=by&3;
    for(int j=0;j<d;j++){
        for(int i=0;i<d;i++){
            const uint8_t *p=t.p+(y+j)*t.stride+x+i;
            int a=(4-fy)*((4-fx)*p[0]+fx*p[1])+fy*((4-fx)*p[t.stride]+fx*p[t.stride+1]);
            z[i]=(a+8-plane[j*8+i])>>4;
        }
        for(int k=0;k<d;k++){
            int a=0;
            for(int i=0;i<d;i++)a+=co[k][i]*z[i];
            row[j][k]=a;
        }
    }
    unsigned energy=0;
    for(int j=0;j<d;j++)for(int i=0;i<d;i++){
        int a=0;
        for(int r=0;r<d;r++)a+=co[j][r]*row[r][i];
        opposite[j*8+i]=(a+32*d)>>(d==8?9:8);
        energy+=absval(opposite[j*8+i]);
    }
    disagree=cap(group(energy),15);
}
void dd_ref(const uint8_t *src,int stride,int w,int h,int px,int py,int dx,int dy,int l){
    if(isIntra || w<16 || h<16 || w>4096 || h>4096 || stride<w || stride>16384 || (unsigned)l>1)return;
    int x=px+(dx>>2),y=py+(dy>>2),d=cat==5?8:4;
    if(x<0||y<0||x+d>=w||y+d>=h)return;
    int fx=dx&3,fy=dy&3; int interior=x>=2&&y>=2&&x+d+2<w&&y+d+2<h;
    mvphase[l]=fx*4+fy;
    source_mask|=1u<<l;
    if(site==2&&scene[l].p==src){
        View r=scene[1-l];
        int dt=scene[l].dt;
        otherx=4*px+(int)((int64_t)dx*r.dt/dt);
        othery=4*py+(int)((int64_t)dy*r.dt/dt);
        otherlist=1-l;mirrored=1;
        distgroup=cap(2*absval(r.dt)/absval(dt),7);
    }
    for(int k=0;k<2;k++)for(int i=0;i<d;i++){
        int a=x+(k?i:-1),b=y+(k?-1:i);
        int z=-1;
        if(a>=0&&b>=0){
            const uint8_t *p=src+b*stride+a;
            z=(4-fy)*((4-fx)*p[0]+fx*p[1])+fy*((4-fx)*p[stride]+fx*p[stride+1]);
            if(a>=2&&b>=2&&a+3<w&&b+3<h)z=16*interp(p,stride,fx,fy);
        }
        if(source_mask==3&&l==1)z=z>=0&&outside[k][i]>=0?(outside[k][i]+z+1)/2:-1;
        outside[k][i]=z;
    }
    int row[8][8],z[8],gx[8][8],gy[8][8],g[8],t[8];
    const int (*co)[8]=d==8?cosine:co4;
    for(int j=0;j<d;j++){
        const uint8_t *p=src+(j+y)*stride+x;
        for(int i=0;i<d;i++){
            int a=p[i]*(4-fx)+p[i+1]*fx;
            int b=p[i+stride]*(4-fx)+p[i+stride+1]*fx;
            z[i]=(a*(4-fy)+b*fy+8)/16;
            if(interior)z[i]=interp(p+i,stride,fx,fy);
            int ix=j*8+i;
            plane[ix]=(l==1&&source_mask==3)?(plane[ix]+16*z[i])/2:16*z[i];
            g[i]=(p[i+1]-p[i])*(4-fy)+(p[i+stride+1]-p[i+stride])*fy;
            t[i]=b-a;
        }
        for(int k=0;k<d;k++){
            int a=0;
            for(int i=0;i<d;i++)a+=co[k][i]*z[i];
            row[j][k]=a;
            int u=0,v=0;
            for(int i=0;i<d;i++){u+=co[k][i]*g[i];v+=co[k][i]*t[i];}
            gx[j][k]=u;gy[j][k]=v;
        }
    }
    for(int j=0;j<d;j++)for(int i=0;i<d;i++){
        int a=0;
        for(int r=0;r<d;r++)a+=co[j][r]*row[r][i];
        int v=(a+32*d)>>(d==8?9:8);
        if(!i&&!j)v=(v/d-128)/8;
        else spectral_energy[l]+=absval(v);
        spectrum[l][j*8+i]=v;
        int ax=0,ay=0;
        for(int r=0;r<d;r++){ax+=co[j][r]*gx[r][i];ay+=co[j][r]*gy[r][i];}
        unsigned ix=j*8+i;
        delta_x[ix]=((ax+128*d)>>(d==8?11:10))+((l==1&&source_mask==3)?delta_x[ix]:0);
        delta_y[ix]=((ay+128*d)>>(d==8?11:10))+((l==1&&source_mask==3)?delta_y[ix]:0);
    }
}
static inline int spectral(unsigned ix,int l){
    return (source_mask&(1u<<l))?spectrum[l][ix]:0;
}

/* Compare projected prediction edges on the two sides of each tile.
   The residual signs of the right and bottom neighbours are unknown. */
static int qgain;
static int xseam[2][8],yseam[2][8],cuts;
static int projection(int x,int y){
    if(x < -1 || y < -1 || x>=16 || y>=16)return -1;
    int a=(x<0)?0:x+1,b=(y<0)?0:y+1;
    return predicted[b][a];
}
static void seams(void){
    cuts=0;
    if(isIntra||(cat!=2&&cat!=5))return;
    int d=cat==5?8:4;
    int x=(local%(16/d))*d,y=(local/(16/d))*d;
    const int (*co)[8]=d==8?cosine:co4;
    for(int k=0;k<2;k++){
        int u=x+k*(d-1),v=y+k*(d-1),z=k?1:-1;
        int dx[8],dy[8];
        for(int i=0;i<d;i++){
            int a=projection(u+z,y+i),b=projection(u,y+i);
            int c=projection(x+i,v+z),e=projection(x+i,v);
            dx[i]=(a<0||b<0)?0:a-b;dy[i]=(c<0||e<0)?0:c-e;
            cuts+=absval(dx[i])+absval(dy[i]);
        }
        for(int j=0;j<d;j++){
            int a=0,b=0;
            for(int i=0;i<d;i++){a+=co[j][i]*dx[i];b+=co[j][i]*dy[i];}
            xseam[k][j]=a/d;yseam[k][j]=b/d;
        }
    }
}
static inline int horiz(unsigned x,unsigned y){return cuts?xseam[0][y]+((x&1)?-xseam[1][y]:xseam[1][y]):0;}
static inline int vert(unsigned x,unsigned y){return cuts?yseam[0][x]+((y&1)?-yseam[1][x]:yseam[1][x]):0;}

#include "libavcodec/h264idct.h"
#include "libavcodec/h264data.h"
/* Integer inverse transform on a private copy of the current patch.
   Flat scaling is a predictor only. Original decisions remain intact. */
static _Alignas(32) int16_t residues[64];
static _Alignas(32) uint8_t baseline[64];
static unsigned strength;
static int16_t level_value(int p,int sign){
    unsigned x=p&7,y=p>>3;
    unsigned a=cat==5?ff_h264_dequant8_coeff_init[strength%6][ff_h264_dequant8_coeff_init_scan[(y&3)*4+(x&3)]]:
        ff_h264_dequant4_coeff_init[strength%6][(x&1)+(y&1)];
    int z=(int)(a*mag*(1u<<(strength/6)))*sign;
    if(cat==5)z=(z+2)>>2;
    return (int16_t)clamp(z,32767);
}
#include "libavcodec/h264pred.h"
static H264PredContext intrapred;
static int left_sample[2][8],up_sample[2][8],offx,offy,side,paint;
static unsigned unexplained[2][8];
static int bridge[8],bend[8],variation;
static unsigned direction_mode;
static int border_h,border_v;
static unsigned free_h,free_v;
static int solved;
static void boundary_target(int p){
    int x=p&7,y=p>>3,d=side;
    const int (*c)[8]=d==8?cosine:co4;
    int a=0,b=0;
    for(int j=0;j<d;j++){
        if(left_sample[0][j]>=0)a+=c[y][j]*(left_sample[0][j]-plane[j*8]);
        if(up_sample[0][j]>=0)b+=c[x][j]*(up_sample[0][j]-plane[j]);
    }
    /* Only coefficients not yet decoded can explain the remaining
       discontinuity at a given row or column frequency. */
    uint64_t pending=occupied&~tile->map;
    free_h=__builtin_popcountll(pending&(255ULL<<(8*y)));
    free_v=__builtin_popcountll(pending&(0x0101010101010101ULL<<x));
    /* Solve the two sets of edge equations together. A nonzero
       position explains part of a row AND a column. Work from
       reconstructed samples only and regularize uncertain solutions. */
    int h[8]={0},t[8]={0},coeff[64]={0};
    for(int f=0;f<d;f++){
        if(!(pending&((255ULL<<(f*8))|(0x0101010101010101ULL<<f))))continue;
        for(int j=0;j<d;j++){
            if(left_sample[0][j]>=0)h[f]+=c[f][j]*(left_sample[0][j]-plane[8*j]);
            if(up_sample[0][j]>=0)t[f]+=c[f][j]*(up_sample[0][j]-plane[j]);
        }
        h[f]/=d;t[f]/=d;
        if(source_mask){
            h[f]+=4*(outside_h[f]-bridge[f]);
            t[f]+=4*(outside_v[f]-bend[f]);
        }
    }
    for(int pass=0;pass<3;pass++){
        for(uint64_t mask=pending;mask;mask&=mask-1){
            int k=__builtin_ctzll(mask),u=k&7,v=k>>3;
            int l=c[u][0],r=c[v][0];
            int sq=l*l+r*r;
            int next=(l*h[v]+r*t[u]+sq*coeff[k])/(sq+32);
            h[v]-=l*(next-coeff[k]);t[u]-=r*(next-coeff[k]);
            coeff[k]=next;
        }
    }
    solved=coeff[p];
    border_h=(int)((int64_t)a*qgain/(d*64*c[x][0]));
    border_v=(int)((int64_t)b*qgain/(d*64*c[y][0]));
}
static void init_patch(void){
    paint=(cat==2||cat==5)&&(isIntra||source_mask);
    if(!paint)return;
    int d=side=cat==5?8:4;
    if(mirrored)compare_ref(d);
    int x=offx=2+(local%(16/d))*d,y=offy=2+(local/(16/d))*d;
    direction_mode=isIntra?localdir[cat==5?local*4:(local&1)+((local&2)<<1)+((local&4)>>1)+(local&8)]:0;
    int m=direction_mode;
    int n=0,total=0;
    variation=0;
    for(int k=0;k<2;k++)for(int i=0;i<d;i++){
        int a=canvas[y+i][x-1-k],b=canvas[y-1-k][x+i];
        if(!isIntra){
            if(a<0&&x>=4)a=16*projection(x-3-k,y+i-2);
            if(b<0&&y>=4)b=16*projection(x+i-2,y-3-k);
        }
        left_sample[k][i]=a;up_sample[k][i]=b;
        if(!k){
            if(a>=0){total+=a;n++;}
            if(b>=0){total+=b;n++;}
            if(i&&a>=0&&left_sample[0][i-1]>=0)variation+=absval(a-left_sample[0][i-1]);
            if(i&&b>=0&&up_sample[0][i-1]>=0)variation+=absval(b-up_sample[0][i-1]);
        }
    }
    int mean=n?total/n:2048;
    if(isIntra){
        _Alignas(32) uint8_t buf[32*16];
        memset(buf,clip8((mean+8)>>4),sizeof(buf));
        uint8_t *ptr=buf+4*32+8;
        int known=(canvas[y-1][x-1]>=0);
        if(known)ptr[-33]=canvas[y-1][x-1]>>4;
        for(int i=0;i<d;i++){
            if(up_sample[0][i]>=0)ptr[-32+i]=up_sample[0][i]>>4;
            if(left_sample[0][i]>=0)ptr[32*i-1]=left_sample[0][i]>>4;
        }
        int above_right=x+2*d<=18&&canvas[y-1][x+d]>=0;
        for(int i=d;i<2*d;i++)
            ptr[-32+i]=above_right&&canvas[y-1][x+i]>=0?canvas[y-1][x+i]>>4:ptr[-32+d-1];
        if(m>=1&&m<=9){
            if(d==4)intrapred.pred4x4[m-1](ptr,ptr-28,32);
            else intrapred.pred8x8l[m-1](ptr,known,above_right,32);
        }
        for(int j=0;j<d;j++)for(int i=0;i<d;i++)plane[8*j+i]=16*ptr[32*j+i];
    }
    const int (*c)[8]=d==8?cosine:co4;
    memset(residues,0,sizeof(residues));
    for(int j=0;j<d;j++)for(int i=0;i<d;i++)baseline[8*j+i]=clip8((plane[j*8+i]+8)>>4);
    misslevel=0;
    if(source_mask){
        memcpy(original,plane,sizeof(plane));
        for(int f=0;f<d;f++){
            int a=0,b=0;
            for(int i=0;i<d;i++){
                int l=left_sample[0][i],t=up_sample[0][i];
                if(l>=0&&outside[0][i]>=0)a+=c[f][i]*(l-outside[0][i]);
                if(t>=0&&outside[1][i]>=0)b+=c[f][i]*(t-outside[1][i]);
            }
            outside_h[f]=a/(d*8);outside_v[f]=b/(d*8);
            misslevel+=absval(outside_h[f])+absval(outside_v[f]);
        }
        misslevel=cap(group(misslevel),15);
    }
    for(int f=0;f<d;f++){
        int a=0,b=0;
        for(int i=0;i<d;i++){
            int l=left_sample[0][i],t=up_sample[0][i];
            if(l>=0)a+=c[f][i]*(l-plane[8*i]);
            if(t>=0)b+=c[f][i]*(t-plane[i]);
        }
        bridge[f]=a/(d*8);bend[f]=b/(d*8);
        for(int k=0;k<2;k++){
            int value=k?bend[f]:bridge[f],approx=k?outside_v[f]:outside_h[f];
            if(!source_mask)approx=value;
            int m=2*value+approx;
            unsigned size=cap(absval(m)*qgain/(24*d),4095);
            unexplained[k][f]=size;
        }
    }
}
static void finish_patch(void){
    if(!paint)return;
    if(side==8)ff_h264_idct8_add_8_c(baseline,residues,8);
    else ff_h264_idct_add_8_c(baseline,residues,8);
    for(int j=0;j<side;j++)for(int i=0;i<side;i++)
        canvas[offy+j][offx+i]=16*baseline[8*j+i];
}
static void compare_edges(unsigned pos,int *a){
    int d=side;
    const int (*c)[8]=d==8?cosine:co4;
    int x=pos&7,y=pos>>3;
    memset(a,0,8*sizeof(*a));
    for(int k=0;k<2;k++)for(int i=0;i<d;i++){
        int *edge=k?up_sample[0]:left_sample[0];
        int outer=k?up_sample[1][i]:left_sample[1][i];
        if(edge[i]<0)continue;
        int w=k?c[y][0]*c[x][i]:c[x][0]*c[y][i];
        int z=plane[k?i:8*i];
        int dif=clamp(edge[i]-z,8192),slope=outer<0?0:edge[i]-outer;
        int g=clamp(dif+slope,8192);
        int delta=w*16*(int)cap(mag,32)/(qgain?qgain:1);
        a[k]+=w*dif;
        a[2+k]+=w*g;
        a[4+k]+=(int)absval(dif+delta)-(int)absval(dif-delta);
        a[6+k]+=(int)absval(g+delta)-(int)absval(g-delta);
    }
    for(int i=0;i<8;i++)a[i]/=i<4?64*d:d;
}

void dd_block(int category,int q,int left,int top,int index){
    memset(&tang,0,sizeof(tang));
    mirrored=0;source_mask=0;spectral_energy[0]=spectral_energy[1]=mvphase[0]=mvphase[1]=0;
    cat=category;sc4=0;
    if(cat==2){active4++;mask8|=1<<(cbidx&3);sigblocks++;}
    tile_start(index,left,top);seams();
    const int base[6]={102,91,81,72,64,57};
    unsigned level=cap(q,51);
    strength=level;
    qgain=(base[level%6]*(cat==5?8:4))>>(level/6);
    qp=cap((unsigned)q/4,15);
    nearby=cap(group(left+top),7);
    history=0;occupied=0;span=levelEnergy=0;
}
/* Rank each reference frequency relative to prior detections, skipped
   frequencies and the remaining spectrum. No later coded bits are read. */
static unsigned higher[64],peak_index[64],prior_on,prior_off;
static unsigned energy[64],sum_on,sum_off,peak_off,tail[65],on_count;
static unsigned suffix[65],peaks[65],mass[64];
void dd_sig(int at,int seen,int prev){
    if(!at)init_patch();
    if(at==0&&source_mask){
        int n=cat==5?64:16;
        suffix[n]=peaks[n]=0;
        prior_on=prior_off=0;
        sum_on=sum_off=peak_off=tail[n]=on_count=0;
        for(int j=n-1;j>=0;j--){
            unsigned p=xy(j);
            unsigned a=absval(spectral(p,0))+absval(spectral(p,1));
            unsigned b=absval(delta_x[p])+absval(delta_y[p]);
            unsigned c=absval(lh.edge[1][p>>3])+absval(uh.edge[3][p&7]);
            unsigned m=cap(a+b+(c>>1),4095);
            unsigned signal=absval(spectral(p,0)+spectral(p,1));
            unsigned spread=absval(spectral(p,0)-spectral(p,1));
            unsigned value=signal+2*b+(source_mask==3?2*spread:signal);
            energy[j]=cap((value*qgain+16)>>5,16383);
            tail[j]=tail[j+1]+energy[j];
            unsigned rank=0;
            for(int i=j+1;i<n;i++)rank+=energy[i]>energy[j];
            higher[j]=rank;
            peak_index[j]=(j==n-1||energy[j]>=energy[peak_index[j+1]])?j:peak_index[j+1];
            mass[j]=m;
            suffix[j]=suffix[j+1]+m;
            peaks[j]=m>peaks[j+1]?m:peaks[j+1];
        }
    }
    if(at>1 && source_mask){
        unsigned val=energy[at-1];
        if(seen && prev==at-1){sum_on+=val;on_count++;prior_on=cap(prior_on+(higher[at-1]<2),7);}
        else{sum_off+=val;prior_off=cap(prior_off+(higher[at-1]<2),7);if(val>peak_off)peak_off=val;}
    }
    phase=1;
    count=cap(seen,7);
    location=at;
    gap=cap(at-prev-1,7);
    density=(seen*8+2)/(at+1);
    speed=0;
    if(seen)occupied|=1ULL<<xy(prev);
    pattern(at);
}
void dd_level(int where,int earlier,int total){
    if(phase!=2){
        if(speed==2)occupied|=1ULL<<xy(location);
        span=where;
        occupied|=1ULL<<xy(where);
        totalnz=total;
        if(source_mask && total>1){
            for(int i=1;i<(cat==5?64:16);i++){
                unsigned p=xy(i);
                if((occupied>>p)&1)continue;
                int a=spectral(p,0),b=spectral(p,1);
                observe(delta_x[p],delta_y[p],a+b,a-b,0,1);
            }
        }
        if(cat==2 || cat==5){
            int zero=0;
            for(int i=0;i<=where;i++){
                if((occupied>>xy(i))&1){
                    sc4+=cat==2?(zero==0?3:zero<=2?2:zero<=5?1:0):(zero<=3?3:zero<=11?2:zero<=23?1:0);
                    zero=0;
                }else zero++;
            }
        }
    }
    phase=2;
    count=cap(total,15);
    density=cap(earlier,7);
    location=where;
    gap=cap(total-earlier-1,7);
    speed=0;
    pattern(where);
    if(paint)boundary_target(xy(where));
}
void dd_reset(void){
    if(phase==2)finish_patch();
    if(phase==2 && cat==2){sc8+=peak>1?9:sc4;ener8+=sumLevel;}
    phase=0;
    lastEnergy=cap(group(levelEnergy+totalnz),7);prevCount=cap(group(totalnz),7);
}
int dd_id(const uint8_t *ptr){
    ptrdiff_t id=ptr-contexts;
    if(id<0||id>=1024)fail("context index");
    return (int)id;
}
/* Both counts are halved on reaching 128. Pack neighboring
   contexts together so each syntax element has a small hot region. */
typedef struct {uint8_t c[2];} Counts;
enum { NUM=22, DIM=NUM+4 };
static Counts ctx[1024][NUM][128];
static int weights[1024][DIM],shared[32][DIM];
static int byclass[32][16][DIM],detail[32][32][DIM];
static inline int estimate(Counts *m,unsigned bitprior){
    unsigned a=m->c[1],b=m->c[0];
    unsigned p=((a<<12)+bitprior*4)/(a+b+4);
    return logit[p];
}
static inline void learn(Counts *m,unsigned bit){
    if(++m->c[bit]>=128){
        m->c[0]=(m->c[0]+1)>>1;
        m->c[1]=(m->c[1]+1)>>1;
    }
}
/* Invert the already coded unary prefix. At length k the next
   decision is whether to stop at this signed QP adjustment. */
static unsigned qrun;
static inline int signed_qp(unsigned k){
    return (k&1)?(int)((k+1)/2):-(int)(k/2);
}
static inline unsigned relbin(int a){return clamp(a,7)+7;}
static unsigned qavg[8],qseen[8];
/* Estimate quantizer offsets as a function of projected brightness
   variance. Learn the curve only from preceding decoded adjustments. */
static unsigned tonal[8][64],tonal_count[8][64],tonalbin,qexpect,contrast_group;
static void prior_q(void){
    unsigned sx=0,sxx=0,n=0;
    for(int y=1;y<=16;y++)for(int x=1;x<=16;x++){
        int p=predicted[y][x];if(p<0)continue;
        sx+=p;sxx+=p*p;n++;
    }
    unsigned variance=n>0?sxx-sx*sx/n:0;
    unsigned g=group(variance);
    tonalbin=n<128?48+activity:cap(g*2+((variance>>(g>1?g-2:0))&1),47);
    unsigned base=qseen[slice]?(qavg[slice]+128)>>8:here->q;
    qexpect=tonal_count[slice][tonalbin]?(tonal[slice][tonalbin]+128)>>8:base;
    contrast_group=g;
}
static inline unsigned rate(unsigned short *clock){
    unsigned n=*clock;
    if(n<65535)++*clock;
    return 1+(n>48)+(n>240)+(n>960)+(n>4096);
}
static inline void update(int *w,unsigned short *clock,int error,int active){
    unsigned r=active?rate(clock):3;
    *w=clamp(*w+(error>>r),1<<23);
}
static inline unsigned predict(unsigned id,unsigned s,unsigned lps,unsigned bit){
    Model *m=model+id;
    unsigned a=(lps<<16)/(unsigned)dd_range;
    if(s&1)a=65536-a;
    unsigned slow=m->slow?m->slow:a;
    unsigned fast=m->fast?m->fast:a;
    unsigned prior=(2*a+2*slow+4*fast)>>7;
    int *w=weights[id];
    unsigned at=group(location);
    unsigned key[NUM],family;
    if(phase){
        family=(phase-1)*2+(speed!=0)+(cat==5?4:0);
        key[0]=count*8+at;
        key[1]=nearby*16+qp;
        key[2]=gap*8+cap(speed,7);
        key[3]=(history&63)+(phase==2?64:0);
        key[4]=slice*16+cap(density,15);
        key[5]=phase==1?location*2+(gap==0):at*16+cap(speed,15);
        key[6]=phase==1?nearbits*4+cap(count,3):group(levelEnergy)*8+gap;
        key[7]=posmask*8+at;
        key[8]=phase==1?lastEnergy*8+nearby:group(span)*16+group(levelEnergy);
        key[9]=phase==1?count*16+nearby*2+(gap>0):cap(speed,7)*16+cap(density,7)*2+(location==0);
    }else{
        family=8+(id<11?0:id<24?1:id<40?2:id<60?3:id<70?4:id<85?5:id<105?6:7);
        key[0]=syntax&127;key[1]=s;
        key[2]=slice*16+(s>>3);key[3]=(history>>3)&127;
        key[4]=slice*16+(history&15);key[5]=prevID&127;
        key[6]=prevCount*16+qp;key[7]=rawHistory&127;
        key[8]=lastEnergy*16+(syntax&15);key[9]=((syntax>>7)^syntax)&127;
    }
    unsigned idx=xy(location),cx=idx&7,cy=idx>>3;
    unsigned combined=cap(group(L.activity+U.activity),15);
    unsigned temporal=cap(group(T.activity),15);
    if(phase){
        unsigned nz=neighbourhood(idx);
        unsigned nb=cap(group(lh.mass+uh.mass),7);
        unsigned nn=cap(group(here->activity),7);
        unsigned nt=cap(group(lh.last+uh.last),7);
        unsigned mask=cap(leftcnt,7)*8+cap(topcnt,7);

        unsigned cq=cap(speed,7);
        if(phase==1){
            key[10]=nz*32+nearbits;
            key[11]=mask*2+isIntra;
            key[12]=nb*16+nt*2+isIntra;
            key[13]=nn*16+cap(count,7)*2+(gap>1);
            key[14]=cap(group(gap),3)*32+posmask*2+(cx>cy);
            key[15]=cap(group(modeCBP&15),7)*16+local;
            key[16]=isIntra*64+cap(density,7)*8+at;
            key[17]=((here->motion>0)*2+isIntra)*32+cap(qp,7)*4+nz;
        }else{
            unsigned mean=cap(magbin(sumLevel/(numLevels?numLevels:1)),7);
            key[10]=cap(magbin(prevLevel),7)*16+cap(speed,15);
            key[11]=mean*16+at*2+isIntra;
            key[12]=nz*32+cap(group(peak),7)*4+cap(speed,3);
            key[13]=cap(group(location),7)*16+cap(group(totalnz),7)*2+(location==0);
            key[14]=cap(location,15)*8+cap(group(sumLevel),7);
            key[15]=cap((8*(location+1))/(span+1),7)*16+cap(speed,15);
            key[16]=cap(group(lh.dc+uh.dc),7)*16+cq*2+isIntra;
            key[17]=cap((15*totalnz)/(span+1),15)*8+cap(group(speed),7);
        }
    }else if(vect){
        family=16+axis*2+(speed!=0);
        key[0]=vxy*2+(other>0);
        key[1]=dist[0]*8+cap(speed,7);
        key[2]=dist[1]*8+cap(speed,7);
        key[3]=cap(dist[0],7)*16+dist[1];
        key[4]=alignmv*16+cap(other,15);
        key[5]=cap(av,7)*16+pmag;
        key[6]=validmv*16+slab*4+(speed&3);
        key[7]=slab*32+alignmv*4+cap(other,3);
        key[8]=((absval(pred)==speed+1)*64)+cap(speed,7)*8+(absval(pred)&7);
        key[9]=((absval(pred)==0)*64)+cap(speed,7)*8+cap(other,7);
        key[10]=pmag*8+cap(speed,7);
        key[11]=other*8+cap(speed,7);
        key[12]=av*8+cap(speed,7);
        key[13]=cap(prevmag[axis],7)*16+av;
        key[14]=((unsigned)pred&7)*16+cap(speed,15);
        key[15]=slab*32+pmag*2+(speed>1);
        key[16]=cap(group(L.motion+U.motion),7)*16+other;
        key[17]=axisHistory[axis]&127;
    }else{
        key[10]=combined*8+cap(group(T.motion),7);
        key[11]=((L.cbp&15)<<3)^(U.cbp&15);
        key[12]=temporal*8+cap(group(here->activity),7);
        key[13]=(mbits<<4)+(syntax&15);
        key[14]=(L.flags*3+U.flags)*8+cap(group(here->motion),7);
        key[15]=(T.cbp&31)*4+isIntra*2+(T.flags>0);
        key[16]=cap(group(here->motion),7)*16+cap(group(L.motion+U.motion),15);
        key[17]=cap(group(here->activity),7)*16+cap(here->q/3,15);
        if(id>=85&&id<105){
            key[10]=cap(cbl,7)*8+cap(cbt,7);
            key[11]=cbidx*8+cap(group(here->activity),7);
            key[13]=cbidx*8+cap(__builtin_popcount(modeCBP&15),7);
            key[14]=(modeCBP&15)*8+cap(group(here->motion),7);
            key[15]=cbidx*8+cap(prevCount,7);
        }
    }

    key[18]=activity*8+cap(group(here->motion),7);
    key[19]=activity*8+cap(here->q/5,7);
    key[20]=activity*8+direction;
    key[21]=light*8+cap(activity/2,7);
    unsigned a8=cap(active4,3),j8=cbidx&3,cnt=cap(count,3);
    if(!phase&&id>=93&&id<=96 && blockcat==2){
        key[1]=(j8*4+a8)*8+cap(group(ener8),7);
        key[2]=mask8*8+cap(group(sc8),7);
        key[3]=isIntra*64+cap(group(sigblocks),7)*8+cap(group(here->activity),7);
        key[7]=(modeCBP&15)*8+cap(group(sigblocks),7);
        key[9]=j8*32+cap(group(sc8),7)*4+cap(cbl+cbt,3);
    }
    if(phase&&cat==2){
        key[18]=(j8*4+a8)*8+cnt*2+isIntra;
        key[21]=phase==1?cap(group(ener8),7)*16+j8*4+cnt:
           cap(sc4+sc8,7)*16+j8*4+(peak>1)*2+(location==0);
    }
    int r0=spectral(idx,0), r1=spectral(idx,1);
    unsigned amp=cap(group(absval(r0+r1)),15), contrast=cap(group(absval(r0-r1)),15);
    unsigned power=cap(group(spectral_energy[0]+spectral_energy[1]),15);
    if(phase && source_mask){
        key[19]=amp*8+cap(at,7);
        key[20]=contrast*8+cap(group(count),7);
        key[21]=power*8+cap(qp,7);
    }
    if(vect&&paired){
        unsigned e=cap(group(cxerr),15),gain=cap(group(cxerr-lowcost),15);
        unsigned b=cap(speed,7),d=magbin(absval(cross[axis]-pred));
        key[1]=e*8+b;key[2]=gain*8+b;
        key[6]=d*8+b;key[7]=cap(beststep,7)*16+gain;
        key[13]=cap(group(lowcost),15)*8+b;key[17]=cap(beststep,7)*16+e;
    }
    unsigned ci=id>=73&&id<77?cap(cbindex,3):cbidx>>2;
    unsigned di=cap(group(dispute[ci]),15),tx=cap(group(rough[ci]),15);
    unsigned all=cap(group(diffsum),15),tex=cap(group(texsum),15);
    if(!phase&&!vect&&id>=73&&id<105){
        key[18]=di*8+cap(tx/2,7);key[19]=all*8+cap(tex/2,7);
        key[20]=cap(group(texture[cbidx]),15)*8+cap(group(area[cbidx]),7);
        key[21]=di*8+cap(group(here->motion),7);
    }
    int dq=!phase&&!vect&&id>=60&&id<=63;
    int testq=0;
    if(dq){
        qrun=id<62?0:cap(qrun+1,103);
        if(!qrun)prior_q();
        int d=signed_qp(qrun),q=here->q;
        testq=(q+d+104)%52;
        int top=U.stamp?U.actual:q,old=T.stamp?T.actual:q;
        int avg=qseen[slice]?(qavg[slice]+128)>>8:q;
        unsigned r=cap(qrun,31),f=cap(qrun,7);
        unsigned side=relbin(d);
        unsigned t=cap(group(texsum),15),mv=cap(group(here->motion),7);
        key[0]=r+32*isIntra;key[1]=q*2+(r&1);
        key[2]=testq*2+(r&1);
        key[3]=relbin(testq-top)*8+f;
        key[4]=relbin(testq-old)*8+f;
        key[5]=relbin(testq-avg)*8+f;
        key[6]=relbin(q-avg)*8+f;
        key[7]=relbin((int)L.q-q)*8+f;
        key[8]=side*8+cap(group(here->cbp),7);
        key[9]=relbin(top-q)*8+f;
        key[10]=relbin(old-q)*8+f;
        key[11]=cap(group(L.activity),15)*8+f;
        key[12]=cap(group(U.activity),15)*8+f;
        key[13]=t*8+f;
        key[14]=cap(group(diffsum),15)*8+f;
        key[15]=cap(testq/2,15)*8+mv;
        key[16]=cap(group(T.activity),15)*8+f;
        key[17]=cap(L.delta,15)*8+f;
        key[18]=activity*8+f;
        key[19]=cap(group(mbits),7)*16+side;
        key[20]=relbin((int)activity-(int)U.texture)*8+f;
        key[21]=r*4+slice;
        key[11]=relbin(testq-(int)qexpect)*8+f;
        key[12]=relbin(q-(int)qexpect)*8+f;
        key[13]=tonalbin*2+(r&1);
        key[15]=relbin(testq-(int)qexpect)*8+mv;
        key[17]=cap(contrast_group,31)*4+slice;
    }
    int coding_dir=!phase&&!vect&&(id==68||id==69);
    unsigned stepdir=0,dirvote=0;
    if(coding_dir){
        stepdir=id==68?0:(1u<<ipart)+ipath;
        if(id==69&&ipart>=3)fail("intra mode length");
        unsigned k=stepdir;
        unsigned last=histdir&15;
        key[0]=ipred*8+k;key[1]=ileft*8+k;key[2]=itop*8+k;
        key[3]=ileft*10+itop;key[4]=idir*8+k;key[5]=last*8+k;
        key[6]=((ileft==itop)*2+isize)*32+slice*8+k;
        key[7]=isize*64+ipred*4+ipart;key[8]=((histdir>>4)&15)*8+k;
        key[9]=ipred*10+last;key[10]=dbest*8+k;
        key[11]=ipred*10+dbest;key[12]=direction*8+k;
        key[13]=activity*8+k;key[14]=cap(here->q/4,15)*8+k;
        key[15]=(idir&3)*32+slice*8+k;key[16]=dmass*8+k;
        key[17]=dmargin*8+k;
        key[18]=cap(group(L.activity),15)*8+k;
        key[19]=cap(group(U.activity),15)*8+k;
        key[20]=(last==itop)*64+(last==ileft)*32+k;
        key[21]=cap(group(T.activity),15)*8+k;
        if(id==69){
            unsigned best=~0u;
            for(int m=ipath;m<8;m+=1<<ipart){
                unsigned z=dk[m+(m>=ipred)];
                if(z<best){dirvote=(m>>ipart)&1;best=z;}
            }
        }else dirvote=dbest==ipred;
    }
    if(phase&&isIntra&&(cat==2||cat==5)){
        unsigned m=localdir[cat==5?local*4:(local&1)+((local&2)<<1)+((local&4)>>1)+(local&8)];
        key[18]=m*8+cap(at,7);
        key[19]=m*8+cap(count,7);
        key[20]=m*8+cap(cx,7);
        key[21]=m*8+cap(cy,7);
    }
    if(!phase&&!vect&&site&&id<40){
        key[0]=grain*8+cap(coarse,7);
        key[1]=changing*8+cap(group(L.motion+U.motion),7);
        key[2]=changing*8+cap(group(L.activity+U.activity),7);
        key[3]=gain*8+cap(group(T.activity),7);
        key[4]=drift*8+cap(group(T.motion),7);
        key[8]=grain*8+slope;
        key[10]=drift*8+cap(group(L.activity+U.activity),7);
        key[11]=drift*8+separate;
        key[12]=changing*8+separate;
        key[17]=grain*8+cap(here->q/5,7);
        key[20]=grain*8+cap(group(L.motion+U.motion),7);
        key[21]=dark*8+cap(grain/2,7);
    }
    int *u=shared[family];
    if(!u[0]&&!u[1]&&!u[2]){
        u[0]=2048;u[1]=2048;u[2]=4096;
        for(int j=3;j<NUM+3;j++)u[j]=8192/NUM;
    }
    int x[DIM]={logit[a>>4],logit[slow>>4],logit[fast>>4]};
    x[DIM-1]=128;
    for(unsigned j=0;j<NUM;j++)x[j+3]=estimate(ctx[id][j]+(key[j]&127),prior);
    int64_t sum=0;
    unsigned tag1=phase==1?cap(group(count),3)*4+cap(at,3):phase==2?(location==0)*8+cap(speed,3)*2+(gap>0):vect?cap(speed,3)*4+cap(other,3):cap(group(here->activity),3)*4+isIntra;
    unsigned tag2=phase?nearby*4+cap(qp/2,3):vect?vxy:(mbits&7)*4+slice;
    int *u1=byclass[family][tag1&15],*u2=detail[family][tag2&31];
    int ref=logit[prior];sum=(int64_t)ref*16384;
    for(int j=0;j<DIM;j++){
        int diff=j==DIM-1?x[j]:x[j]-ref;
        sum+=diff*(w[j]+u[j]+u1[j]+u2[j]);
    }
    /* Residual probability calibration by coding context. */
    static int correction[1024][32],fine[32][128][16];
    int score=clamp(sum>>14,1500);
    int dd_votes[32]={0};
    dd_votes[0]=score-ref;
    unsigned slot=cap((score+1536)/96,31);
    int *d0=&correction[id][slot];
    unsigned bucket=phase==1?cap(count,7)*16+at*2+(gap==0):
        phase==2?cap(speed,7)*16+cap(location,15):
        vect?cap(speed,7)*16+pmag:(here->q&31)*4+isIntra;
    int *d2=&fine[family][bucket&127][slot>>1];
    // The first stage supplies a predicted probability. Calibrate residuals
    // with a separate set of location, neighbour and motion-conditioned weights.
    unsigned base_bin=cap((score+1536)/192,15);
    static int correction2[28][16][2048],roundoff[28][16][2048];
    unsigned shape=(phase==1?(speed?1:0):phase==2?(speed?3:2):vect?4+axis:6);
    unsigned mx[16];
    if(phase){
        unsigned row=cap(inrow,7),col=cap(incol,7);
        unsigned qbits=cap(qp,15),ge=group(sumLevel),gd=group(here->activity);
        unsigned run=cap(gap,7),rate=cap(density,7),m=cap(speed,15);
        unsigned nz=neighbourhood(idx);
        mx[0]=location*32+cap(count,15)*2+isIntra;
        mx[1]=location*32+slice*8+run;
        mx[2]=location*32+rate*4+cap(group(gap),3);
        mx[3]=location*32+nearbits;
        mx[4]=location*32+nearby*4+nz;
        mx[5]=(nearbits<<6)+(row<<3)+col;
        mx[6]=(activity<<7)+(qbits<<3)+cap(gd,7);
        mx[7]=cap(count,7)*256+cap(group(peak),15)*16+m;
        mx[8]=cap(count,15)*128+rate*16+run*2+(cx>cy);
        mx[9]=cap(ge,15)*128+at*16+m;
        mx[10]=cap(group(lh.mass+uh.mass),15)*128+cap(group(totalnz),7)*16+posmask;
        mx[11]=base_bin*128+location*2+(gap==0);
        mx[12]=(history&255)*8+cap(at,7);
        mx[13]=cap(group(modeCBP&15),7)*256+qbits*16+local;
        mx[14]=cap(group(U.activity+L.activity),15)*128+cap(gd,15)*8+cap(at,7);
        mx[15]=cap(group(T.activity),15)*128+cap(gd,15)*8+cap(group(here->motion),7);
    }else{
        for(int j=0;j<16;j++)mx[j]=(key[j]<<4)+base_bin;
        mx[0]=cap(group(T.motion),7)*256+cap(group(here->motion),7)*32+(mbits&31);
        mx[1]=(syntax&255)*8+slice;
        mx[2]=cap(group(T.activity),15)*128+cap(group(L.activity+U.activity),15)*8+cap(here->q/5,7);
        mx[3]=(U.cbp&15)*128+(L.cbp&15)*8+(T.cbp&7);
        if(vect){
            mx[4]=(validmv<<8)+(alignmv<<5)+cap(speed,15);
            mx[5]=vxy*32+cap(other,7)*4+cap(speed,3);
            mx[6]=pmag*128+cap(speed,7)*16+other;
            mx[7]=av*128+cap(speed,7)*16+other;
        }
    }
    if(phase==1){
        mx[7]=location*32+isIntra*16+cap(group(here->activity),7)*2+(gap==0);
        mx[9]=(cat==5)*1024+cap(count,15)*64+location;
        mx[12]=cap(group(lh.mass+uh.mass),7)*256+cap(count,7)*32+cap(location,31);
    }else if(phase==2){
        mx[1]=location*32+cap(speed,7)*4+cap(group(prevLevel),3);
        mx[2]=cap(group(totalnz),7)*256+cap(location,31)*8+cap(speed,7);
        mx[3]=cap(group(sumLevel),15)*128+cap(group(span),7)*16+cap(speed,15);
        mx[8]=cap(group(totalnz),7)*256+cap(group(peak),7)*32+cap(numLevels,7)*4+cap(speed,3);
        mx[12]=cap(group(here->activity),15)*128+cap(speed,15)*8+at;
    }
    if(phase){
        int h=lh.edge[1][cy],v=uh.edge[3][cx];
        if(phase==2){h-=tile->edge[0][cy];v-=tile->edge[2][cx];}
        unsigned sh=cap(group(absval(h)),15),sv=cap(group(absval(v)),15);
        unsigned tot=cap(group(absval(h)+absval(v)),15);
        mx[4]=sh*128+sv*8+cap(group(speed),7);
        mx[14]=tot*128+location*2+isIntra;
        if(phase==2){
            mx[6]=cap(group(absval(h+v)),15)*128+cap(speed,15)*8+at;
            mx[15]=tot*128+cap(group(totalnz),7)*16+cap(speed,15);
        }
    }
    if(phase&&source_mask){
        mx[13]=amp*128+location*2+(speed!=0);
        mx[10]=power*128+amp*8+cap(group(count),7);
    }
    if(phase&&source_mask){
        mx[12]=contrast*128+location*2+(speed!=0);
        mx[11]=amp*128+cap(qp,7)*16+cap(count,7)*2+(speed!=0);
        mx[15]=power*128+contrast*8+cap(group(count),7);
    }
    if(phase&&source_mask){
        int x=delta_x[idx],y=delta_y[idx];
        unsigned gr=cap(group(absval(x)+absval(y)),15);
        mx[12]=gr*128+location*2+(speed!=0);
        mx[11]=amp*128+gr*8+cap(group(count),7);
        mx[10]=gr*128+power*8+cap(group(speed),7);
        if(phase==2){
            unsigned f=cap(group(absval(fit(x,y,r0+r1,r0-r1))),15);
            mx[13]=f*128+gr*8+cap(speed,7);
        }
    }
    int *adjust[16],*errors[16];
    static unsigned seen[1024]; unsigned scale=2+(seen[id]>8000)+(seen[id]>64000); seen[id]++;
    int residual=0;
    for(unsigned j=0;j<16;j++){
        unsigned bank=(j&1)?family:20+shape;
        adjust[j]=&correction2[bank][j][mx[j]&2047];
        errors[j]=&roundoff[bank][j][mx[j]&2047];
        residual+=*adjust[j];
    }
    dd_votes[1]=(residual>>15);score+=dd_votes[1];

    static int extra[20][8][2048];
    int *ex[8];
    unsigned hq[8];
    if(phase){
        unsigned f=cap(group(lh.mass+uh.mass),7),gd=cap(group(here->activity),7);
        unsigned x=source_mask?cap(group(absval(delta_x[idx])+absval(delta_y[idx])),15):0;
        hq[0]=cap(group(T.activity),15)*128+gd*16+cap(group(count),7)*2+(gap==0);
        hq[1]=cap(group(modeCBP&15),7)*256+cap(qp,15)*16+local;
        hq[2]=f*256+cap(group(count),7)*32+posmask*2+isIntra;
        hq[3]=amp*128+cap(speed,15)*8+cap(group(count),7);
        hq[4]=power*128+location*2+(gap>0);
        hq[5]=x*128+cap(speed,15)*8+cap(group(count),7);
        hq[6]=cap(group(spectral_energy[0]),15)*128+cap(group(spectral_energy[1]),15)*8+cap(group(count),7);
        hq[7]=location*32+cap(group(lh.mass+uh.mass),7)*4+neighbourhood(idx);
    }else{
        for(int j=0;j<8;j++)hq[j]=(key[j]<<4)+(id&15);
        if(vect){
            hq[3]=cap(speed,7)*256+(md[0]*16+md[1]);
            hq[4]=cap(speed,7)*256+(md[1]*16+md[2]);
            hq[5]=cap(speed,7)*256+(md[0]*16+md[2]);
            hq[6]=cap(speed,7)*256+pmag*16+other;
            hq[7]=vxy*32+cap(speed,7)*4+slab;
        }
    }
    if(phase==1&&source_mask){
        unsigned k=cap(location,63),ng=cap(group(count),7);
        unsigned after=cap(group(suffix[k+1]),15),mxp=cap(group(peaks[k+1]),15);
        unsigned r=cap((mass[k]*16)/(peaks[k+1]+1),15);
        hq[6]=after*128+location*2+(gap==0);
        hq[4]=mxp*128+ng*16+r;
        if(speed){
            hq[0]=after*128+ng*16+qp;
            hq[1]=mxp*128+location*2+isIntra;
            hq[5]=after*128+cap(group(here->activity),7)*16+mxp;
        }
    }
    if(!phase&&!vect&&id>=73&&id<105){
        unsigned m=cap(group(area[cbidx]),15),r=cap(group(texture[cbidx]),15);
        hq[0]=di*128+tx*8+cap(here->q/5,7);hq[1]=all*128+tex*8+cap(group(here->motion),7);
        hq[2]=di*128+all*8+cap(group(L.activity+U.activity),7);
        hq[3]=tx*128+tex*8+cap(group(T.activity),7);
        hq[4]=m*128+r*8+cap(group(here->activity),7);
        hq[5]=m*128+di*8+cap(group(ener8),7);
        hq[6]=r*128+tx*8+cap(group(cbl+cbt),7);
        hq[7]=pattern8*128+di*8+ci;
    }

    if(phase&&cuts){
        unsigned edge=cap(group(absval(horiz(cx,cy))+absval(vert(cx,cy))),15);
        hq[2]=edge*128+cap(group(cuts),15)*8+cap(group(count),7);
        hq[7]=edge*128+location*2+(speed!=0);
    }
    if(phase&&cuts){
        int ax=horiz(cx,cy)*qgain/64,ay=vert(cx,cy)*qgain/64;
        int ex=lh.edge[1][cy]+uh.edge[3][cx]-tile->edge[0][cy]-tile->edge[2][cx];
        unsigned sz=cap(group(absval(ex+ax+ay)),15);
        hq[7]=sz*128+location*2+(speed!=0);
    }
    static int blend[20][8][2048];
    int *more[8];
    unsigned bkey[8];
    if(phase){
        unsigned n=cap(group(count),7),q=cap(qp,15);
        unsigned t=cap(group(texture[cbidx]),15),a=cap(group(area[cbidx]),15);
        unsigned rr=cap(group(here->activity),15);
        unsigned hm=cap(group(here->motion),7);
        unsigned k=cap(group(cuts),15);
        unsigned em=cap(group(absval(horiz(cx,cy)+vert(cx,cy))),15);
        bkey[0]=a*128+t*8+n;
        bkey[1]=k*128+power*8+n;
        bkey[2]=em*128+rr*8+cap(speed,7);
        bkey[3]=amp*128+contrast*8+cap(speed,7);
        bkey[4]=em*128+q*8+cap(group(speed),7);
        bkey[5]=k*128+location*2+(gap>0);
        bkey[6]=rr*128+cap(qp,15)*8+hm;
        bkey[7]=t*128+location*2+isIntra;
    }else{
        unsigned m=cap(group(area[cbidx]),15),t=cap(group(texture[cbidx]),15);
        for(int j=0;j<8;j++)bkey[j]=key[j+10]*16+cap(here->q/3,15);
        if(!vect&&id>=73&&id<105){
            bkey[0]=m*128+t*8+cap(group(ener8),7);
            bkey[1]=m*128+t*8+cap(group(here->motion),7);
            bkey[2]=di*128+tx*8+cap(group(here->activity),7);
            bkey[3]=tx*128+cbidx*8+cap(group(ener8),7);
        }
    }
    if(dq){
        unsigned k=cap(qrun,31);
        unsigned q=testq;
        unsigned t=cap(group(texsum),15),r=cap(group(diffsum),15);
        unsigned prev=cap(L.delta,15);
        unsigned pop=__builtin_popcount(modeCBP&15);
        unsigned st=cap(group(here->motion),7);
        unsigned l=cap(group(L.activity),15),u=cap(group(U.activity),15);
        unsigned vd=relbin((int)activity-(int)U.texture);
        unsigned z=relbin(testq-(int)(qavg[slice]>>8));
        bkey[0]=q*32+k;bkey[1]=prev*128+k*4+slice;
        bkey[2]=q*32+activity*2+isIntra;
        bkey[3]=q*32+t*2+(k&1);
        bkey[4]=z*128+t*8+cap(k,7);
        bkey[5]=z*128+activity*8+cap(k,7);
        bkey[6]=z*128+pop*16+cap(k,15);
        bkey[7]=z*128+r*8+st;
        hq[0]=k*64+here->q;hq[1]=l*128+u*8+cap(k,7);
        hq[2]=vd*128+relbin(testq-(int)U.actual)*8+cap(k,7);
        hq[3]=z*128+l*8+cap(k,7);
        hq[4]=k*64+st*8+pop;
        hq[5]=k*64+modeCBP;
        hq[6]=k*64+cap(group(T.activity),15)*4+slice;
        hq[7]=k*64+cap(group(here->motion),7)*8+cap(group(mbits),7);
        unsigned miss=relbin(testq-(int)qexpect);
        hq[0]=miss*128+k*4+slice;
        hq[1]=miss*128+z*8+cap(k,7);
        hq[2]=tonalbin*32+k;
        hq[3]=miss*128+relbin(testq-(int)U.actual)*8+cap(k,7);
        hq[4]=miss*128+relbin(testq-(int)T.actual)*8+cap(k,7);
        hq[6]=miss*128+cap(group(here->motion),7)*16+cap(k,15);
        hq[7]=miss*128+pop*16+cap(k,15);
        bkey[3]=cap(q,31)*64+tonalbin;
        bkey[4]=miss*128+cap(contrast_group,15)*8+cap(k,7);

    }
    if(coding_dir){
        unsigned k=stepdir,l=histdir&15;
        bkey[0]=(ileft*10+itop)*16+k*2+isize;
        bkey[1]=ipred*128+k*16+l;
        bkey[2]=ipred*128+k*16+dbest;
        bkey[3]=k*256+(histdir&255);
        bkey[4]=ileft*128+k*16+l;
        bkey[5]=itop*128+k*16+l;
        bkey[6]=ipred*128+k*16+idir;
        bkey[7]=k*256+dmass*16+dmargin*2+dirvote;
        hq[0]=k*256+activity*16+ipred;
        hq[1]=k*256+ileft*16+dbest;
        hq[2]=k*256+itop*16+dbest;
        hq[3]=k*256+ipred*16+itop;
        hq[4]=k*256+ipred*16+ileft;
        hq[5]=k*256+ipred*16+dmass;
        hq[6]=k*256+ipred*16+direction*2+dirvote;
        hq[7]=k*256+idir*16+l;
    }
    int bias=0;
    for(int j=0;j<8;j++){more[j]=&blend[family][j][bkey[j]&2047];bias+=*more[j];}
    dd_votes[2]=(bias>>15);score+=dd_votes[2];
    int corr3=0;
    for(int j=0;j<8;j++){ex[j]=&extra[family][j][hq[j]&2047];corr3+=*ex[j];}
    dd_votes[3]=(corr3>>15);score+=dd_votes[3];
    static int offsets[32][NUM][128];
    int finebias=0;
    for(int j=0;j<NUM;j++)finebias+=offsets[family][j][key[j]&127];
    dd_votes[4]=(finebias>>15);score+=dd_votes[4];
    static int profiletab[16][8][2048];
    int *profile[8];
    if(phase==1 && source_mask){
        unsigned z[8];
        unsigned val=energy[location],remaining=tail[location+1];
        unsigned act=cap(group(val),15),after=cap(group(remaining),15);
        unsigned rate=cap(group(sum_on/(on_count+1)),15);
        unsigned off=cap(group(sum_off/(location>on_count?location-on_count:1)),15);
        unsigned peak0=cap(group(peak_off),15);
        unsigned pos=cap(group(location),7),level=cap(group(count),7);
        unsigned rel=cap(group(((val+1)*32)/(remaining+1)),15);
        unsigned freq=cap(cx+cy,15);
        z[0]=act*128+freq*8+level;
        z[1]=act*128+rate*8+pos;
        z[2]=act*128+off*8+pos;
        z[3]=act*128+peak0*8+level;
        z[4]=after*128+rate*8+level;
        z[5]=after*128+off*8+pos;
        z[6]=rel*128+freq*8+level;
        z[7]=act*128+after*8+pos;
        int mix=0;
        for(int j=0;j<8;j++){
            profile[j]=&profiletab[family][j][z[j]&2047];
            mix+=*profile[j];
        }
        dd_votes[5]=(mix>>15);score+=dd_votes[5];
    }
    /* Calibrate the combined log odds by individual levels of
       agreement between the implicit and learned probabilities. */
    static int spline[20][8][1024];
    unsigned sv=cap((clamp(score,1500)+1536)/64,47);
    unsigned drift=cap((clamp(score-ref,1000)+1024)/64,31);
    unsigned sig=cap((clamp(ref,1500)+1536)/96,31);
    unsigned vi[8]={sv*16+cap(group(count),7)*2+(gap==0),
                    sv*16+cap(group(location),7)*2+isIntra,
                    drift*32+sig,drift*32+slot,
                    sv*16+cap(group(here->activity),15),
                    sv*16+cap(group(speed),15),
                    sv*16+cap(group(lh.mass+uh.mass),15),
                    drift*32+cap(speed,7)*4+cap(group(count),3)};
    int addv=0;
    if(!use_edges)for(int j=0;j<8;j++)addv+=spline[family][j][vi[j]];
    dd_votes[6]=(addv>>15);score+=dd_votes[6];
    static int surveytable[20][8][2048];
    int *survey[8];
    if(!phase&&site&&(vect||id<40)){
        unsigned z[8];
        unsigned m=cap(group(L.motion+U.motion),7),t=cap(group(T.activity),7);
        unsigned ac=cap(group(L.activity+U.activity),7),id0=id&7;
        unsigned keyid=cap(id,63);
        z[0]=grain*128+changing*8+id0;z[1]=drift*128+gain*8+id0;
        z[2]=changing*128+ac*16+grain;z[3]=drift*128+grain*8+m;
        z[4]=grain*128+t*16+cap(mbits,15);z[5]=keyid*32+grain*2+(m!=0);
        z[6]=keyid*32+drift*2+(gain!=0);z[7]=keyid*32+changing*2+(gain!=0);
        if(vect){
            unsigned d=cap(magbin(absval(adv[axis]-pred)),15),q=cap(speed,7);
            z[0]=d*128+q*16+grain;
            z[1]=d*128+gain*8+q;
            z[2]=changing*128+grain*8+q;
            z[3]=drift*128+gain*8+q;
            z[4]=d*128+pmag*8+q;
            z[5]=grain*128+pmag*8+q;
            z[6]=drift*128+pmag*8+q;
            z[7]=q*256+changing*16+pmag;
        }
        int mix=0;
        for(int j=0;j<8;j++){
            survey[j]=&surveytable[family][j][z[j]&2047];
            mix+=*survey[j];
        }
        dd_votes[7]=(mix>>15);score+=dd_votes[7];
    }
    static int directionaltable[20][8][2048];
    int *directional[8];
    if(phase&&isIntra&&(cat==2||cat==5)){
        unsigned z[8];
        unsigned m=localdir[cat==5?local*4:(local&1)+((local&2)<<1)+((local&4)>>1)+(local&8)];
        unsigned n=cap(count,7),q=cap(qp,15),k=cap(speed,7);
        unsigned pos=cap(group(location),7);
        unsigned dir=cap(group(lh.mass+uh.mass),7);
        unsigned c=cap(group(here->activity),7);
        unsigned sh=cap(group(absval(lh.edge[1][cy])),15),sv=cap(group(absval(uh.edge[3][cx])),15);
        z[0]=m*128+location*2+(gap>0);
        z[1]=m*128+q*8+pos;
        z[2]=m*128+n*16+cap(group(gap),7)*2+(cx>cy);
        z[3]=m*128+dir*16+k*2+(cx>cy);
        z[4]=m*128+c*16+pos*2+(gap>0);
        z[5]=m*128+sh*8+k;
        z[6]=m*128+sv*8+k;
        z[7]=m*128+cap(cx+cy,15)*8+k;
        int mix=0;
        for(int j=0;j<8;j++){
            directional[j]=&directionaltable[family][j][z[j]&2047];
            mix+=*directional[j];
        }
        dd_votes[8]=(mix>>15);score+=dd_votes[8];
    }
    static int pairedcosttable[20][8][2048];
    int *pairedcost[8];
    if(vect&&paired){
        unsigned z[8];
        unsigned q=cap(speed,7),av0=cap(group(cxerr),15);
        int predicted=cross[axis]-pred,step=predicted<0?-(int)speed:(int)speed;
        unsigned x=cap(magbin(absval(predicted)),15);
        unsigned e=cap(group(vc(step)),15),a=cap(group(lowcost),15);
        unsigned m=cap(group(vc(-step)),15);
        unsigned b=cap(group(cxerr-lowcost),15);
        unsigned d=cap(magbin(absval(predicted-step)),15);
        z[0]=x*128+b*8+q;z[1]=av0*128+x*8+q;
        z[2]=e*128+m*8+q;z[3]=a*128+e*8+q;
        z[4]=d*128+a*8+q;z[5]=d*128+e*8+q;
        z[6]=av0*128+e*8+q;z[7]=d*128+pmag*8+q;
        int mix=0;
        for(int j=0;j<8;j++){
            pairedcost[j]=&pairedcosttable[family][j][z[j]&2047];
            mix+=*pairedcost[j];
        }
        dd_votes[9]=(mix>>15);score+=dd_votes[9];
    }
    static int chooseblocktable[20][8][2048];
    int *chooseblock[8];
    if(site&&!phase&&!vect&&((id>=73&&id<105)||(id>=399&&id<=401))){
        unsigned z[8];
        unsigned r=cap(group(here->motion),15);
        unsigned t=cap(group(texsum),15),d=cap(group(diffsum),15);
        unsigned i0=cap(group(L.activity+U.activity),7);
        unsigned f=cap(group(T.activity),7),b=id&7;
        unsigned coded=__builtin_popcount(here->cbp&15);
        unsigned p=cap(here->q/3,15);
        z[0]=d*128+drift*8+b;
        z[1]=changing*128+d*8+b;
        z[2]=t*128+grain*8+b;
        z[3]=r*128+drift*8+b;
        z[4]=drift*128+gain*8+f;
        z[5]=grain*128+p*8+i0;
        z[6]=t*128+d*8+coded;
        z[7]=changing*128+drift*8+coded;
        int mix=0;
        for(int j=0;j<8;j++){
            chooseblock[j]=&chooseblocktable[family][j][z[j]&2047];
            mix+=*chooseblock[j];
        }
        dd_votes[10]=(mix>>15);score+=dd_votes[10];
    }
    static int rankingtable[20][8][2048];
    int *ranking[8];
    if(phase==1&&source_mask&&location+1<(cat==5?64u:16u)){
        unsigned z[8];
        unsigned n=cap(group(count),7),r=cap(group(higher[location]),7);
        unsigned a=cap(group(energy[location]),15),p=peak_index[location+1];
        unsigned d=cap(group(p-location),7),f=cap(group(energy[p]),15);
        unsigned q=cap(group(location),7);
        z[0]=r*256+location*4+cap(n,3);
        z[1]=r*256+a*16+cap(count,15);
        z[2]=a*128+f*8+r;
        z[3]=d*256+f*16+cap(count,15);
        z[4]=d*256+q*32+prior_on*4+cap(prior_off,3);
        z[5]=r*256+prior_on*32+prior_off*4+cap(n,3);
        z[6]=f*128+cap(group(peak_off),15)*8+n;
        z[7]=r*256+f*16+q*2+(gap==0);
        int mix=0;
        for(int j=0;j<8;j++){
            ranking[j]=&rankingtable[family][j][z[j]&2047];
            mix+=*ranking[j];
        }
        dd_votes[11]=(mix>>15);score+=dd_votes[11];
    }
    static int layouttable[20][8][2048];
    int *layout[8];
    if(phase==1&&(cat==2||cat==5)){
        unsigned z[8];
        uint64_t u=occupied&~1ULL;
        unsigned horizontal=__builtin_popcountll(u&0xff),vertical=__builtin_popcountll(u&0x0101010101010101ULL);
        unsigned along=0,across=0;
        for(unsigned j=1;j<=3;j++){
            along+=active((int)cx-j,cy+j);
            across+=active(cx+j,(int)cy-j);
        }
        unsigned mask=cap(horizontal,3)*4+cap(vertical,3);
        unsigned shape=cap(incol,3)*4+cap(inrow,3),spread=along*4+across;
        unsigned orientation=(cx>cy?1:cx<cy?2:0);
        unsigned n=cap(group(count),7),f=cap(cx+cy,15);
        unsigned ll=__builtin_popcountll(lh.map&0xff)+__builtin_popcountll(uh.map&0xff);
        unsigned tt=__builtin_popcountll(lh.map&0x0101010101010101ULL)+__builtin_popcountll(uh.map&0x0101010101010101ULL);
        z[0]=mask*128+location*2+isIntra;
        z[1]=shape*128+location*2+isIntra;
        z[2]=spread*128+location*2+(gap==0);
        z[3]=f*128+mask*8+n;
        z[4]=f*128+spread*8+n;
        z[5]=shape*128+spread*8+n;
        z[6]=cap(ll,7)*256+cap(tt,7)*32+cap(f,7)*4+orientation;
        z[7]=mask*128+nearbits*4+orientation;
        int mix=0;
        for(int j=0;j<8;j++){
            layout[j]=&layouttable[family][j][z[j]&2047];
            mix+=*layout[j];
        }
        dd_votes[12]=(mix>>15);score+=dd_votes[12];
    }
    static int partitionstable[20][8][2048];
    int *partitions[8];
    if(!phase&&!vect&&(id<40||(id>=73&&id<105)||(id>=399&&id<=401))){
        unsigned z[8];
        unsigned a=here->branch&63,b=L.branch&31,c=U.branch&31,t=T.branch&31;
        unsigned d=cap(group(L.activity+U.activity),7),r=cap(group(T.activity),7);
        unsigned m=group(L.motion+U.motion),k=cap(id,63);
        z[0]=b*64+k;
        z[1]=c*64+k;
        z[2]=t*64+k;
        z[3]=a*32+cap(group(here->motion),7)*4+slice;
        z[4]=a*32+cap(changing,7)*4+slice;
        z[5]=a*32+cap(grain,7)*4+slice;
        z[6]=b*64+c*2+(t==b||t==c);
        z[7]=d*256+r*32+cap(m,7)*4+slice;
        if(id>=73){
            z[3]=a*32+(cbindex&3)*8+cap(k-63,7);
            z[4]=a*32+(id&31);
            z[5]=here->wide*512+L.wide*128+U.wide*32+(id&31);
        }
        int mix=0;
        for(int j=0;j<8;j++){
            partitions[j]=&partitionstable[family][j][z[j]&2047];
            mix+=*partitions[j];
        }
        dd_votes[13]=(mix>>15);score+=dd_votes[13];
    }
    static int vectorpriortable[20][8][2048];
    int *vectorprior[8];
    if(!phase&&((vect&&flow_ready>(slab>>1))||(!vect&&flow_ready&&id<40))){
        unsigned z[8];
        unsigned d=cap(changing,15),g=cap(grain,15);
        unsigned t=cap(group(T.activity),7),q=cap(here->q/5,7);
        unsigned k=cap(speed,15);
        unsigned e=delta(forecast_delta);
        z[0]=flow_size*128+d*8+t;
        z[1]=flow_size*128+g*8+q;
        z[2]=flow_size*128+drift*8+slice;
        z[3]=flow_size*128+gain*8+slice;
        z[4]=flow_size*128+(here->branch&31)*4+slice;
        z[5]=flow_size*128+cap(group(L.motion+U.motion),15)*8+slice;
        z[6]=flow_size*128+cap(group(T.motion),15)*8+slice;
        z[7]=flow_size*128+(id&63)*2+(flow_ready==2);
        if(vect){
            z[0]=flow_err*128+k*8+cap(av,7);
            z[1]=flow_mag*128+k*8+cap(pmag,7);
            z[2]=flow_err*128+flow_mag*8+cap(k,7);
            z[3]=flow_err*128+pmag*8+cap(k,7);
            z[4]=e*128+k*8+slab;
            z[5]=flow_err*128+alignmv*16+k;
            z[6]=flow_err*128+k*8+cap(other,7);
            z[7]=flow_err*128+drift*8+cap(k,7);
        }
        int mix=0;
        for(int j=0;j<8;j++){
            vectorprior[j]=&vectorpriortable[family][j][z[j]&2047];
            mix+=*vectorprior[j];
        }
        dd_votes[14]=(mix>>15);score+=dd_votes[14];
    }
    static int testingtable[20][8][2048];
    int *testing[8];
    if(vect&&vel){
        unsigned z[8];
        unsigned c=cap(group(zero_cost),15),d=cap(group(min_cost),15);
        unsigned j=cap(speed,15),x=magbin(absval(bestmove));
        unsigned m=cap(av,7);
        z[0]=c*128+d*8+cap(j,7);
        z[1]=x*128+benefit*8+cap(j,7);
        z[2]=benefit*128+d*8+cap(j,7);
        z[3]=c*128+flow_err*8+cap(j,7);
        z[4]=x*128+j*8+m;
        z[5]=benefit*128+j*8+slab;
        z[6]=c*128+j*8+m;
        z[7]=d*128+j*8+cap(pmag,7);
        int mix=0;
        for(int j=0;j<8;j++){
            testing[j]=&testingtable[family][j][z[j]&2047];
            mix+=*testing[j];
        }
        dd_votes[15]=(mix>>15);score+=dd_votes[15];
    }
    static int locallevelstable[20][8][2048];
    int *locallevels[8];
    if(phase==2&&(cat==2||cat==5)){
        unsigned z[8];
        unsigned m=cap(speed,15),g=cap(group(totalnz),7);
        unsigned left=lh.stamp?la[idx]:0,top=uh.stamp?lt[idx]:0;
        unsigned a=magbin(left+top);
        unsigned x=cx<7?lc[idx+1]:0,y=cy<7?lc[idx+8]:0;
        unsigned neigh=magbin(x+y);
        unsigned nx=cap(group(x),7),ny=cap(group(y),7);
        unsigned peak0=magbin(peak),avg=cap(magbin(sumLevel/(numLevels+1)),7);
        unsigned k=cap(group(location),7);
        unsigned ratio=cap(16*totalnz/(span+1),15);
        z[0]=a*128+m*8+k;
        z[1]=a*128+m*8+g;
        z[2]=neigh*128+m*8+k;
        z[3]=neigh*128+m*8+g;
        z[4]=nx*256+ny*32+m*2+isIntra;
        z[5]=peak0*128+m*8+avg;
        z[6]=ratio*128+m*8+k;
        z[7]=avg*256+location*4+cap(m,3);
        int mix=0;
        for(int j=0;j<8;j++){
            locallevels[j]=&locallevelstable[family][j][z[j]&2047];
            mix+=*locallevels[j];
        }
        dd_votes[16]=(mix>>15);score+=dd_votes[16];
    }
    static int impulse[8][8][2048];
    int *predicted_weights[8];
    if(phase==2&&paint){
        unsigned a=cap(group(absval(border_h)),15),b=cap(group(absval(border_v)),15);
        unsigned h=cap(free_h,7),t=cap(free_v,7);
        int z=border_h/(int)(h?h:1)+border_v/(int)(t?t:1);
        unsigned amount=cap(group(absval(z)),15),step=cap(speed,15);
        unsigned err=relbin((int)(absval(z)/32)-(int)speed);
        unsigned pos=cap(group(location),7);
        unsigned index[8]={a*128+step*8+h,b*128+step*8+t,amount*128+step*8+pos,
            a*128+step*8+pos,b*128+step*8+pos,amount*128+location*2+isIntra,
            err*128+step*8+pos,amount*128+h*16+t*2+isIntra};
        int wsum=0;
        for(int j=0;j<8;j++){predicted_weights[j]=&impulse[family][j][index[j]&2047];wsum+=*predicted_weights[j];}
        dd_votes[17]=(wsum>>15);score+=dd_votes[17];
    }
    static int outlines[20][8][2048];
    int *op[8];
    if(site&&!phase&&!vect&&id<40){
        if(!mbits)examine();
        unsigned pref=here->branch&15;
        unsigned d=cap(group(L.motion+U.motion),7);
        unsigned mv=cap(group(T.motion),7),t=cap(group(T.activity),7);
        unsigned choose=relbin((int)border0-(int)border1);
        unsigned ahead=relbin((int)bordermix-(int)details);
        unsigned keys[8]={border0*128+border1*8+cap(pref,7),bordermix*128+details*8+slice,
            choose*128+pref*8+slice,bordermix*128+grain*8+t,details*128+contour*8+slice,
            bordermix*128+drift*8+mv,ahead*128+d*16+pref,bordermix*128+changing*8+d};
        int ym=0;
        for(int j=0;j<8;j++){op[j]=&outlines[family][j][keys[j]&2047];ym+=*op[j];}
        dd_votes[18]=(ym>>15);score+=dd_votes[18];
    }
    static int boundary_mv[4][8][2048];
    int *mvw[8];
    if(vect&&edgeuse){
        unsigned d=cap(group(lowerr),15),m=magbin(absval(move_hint));
        unsigned k=cap(speed,15),a=cap(av,7),c=cap(pmag,7);
        unsigned keys[8]={d*128+k*8+a,edgegrad*128+k*8+a,
            improve*128+k*8+c,m*128+k*8+c,
            m*128+improve*8+cap(k,7),d*128+improve*8+cap(k,7),
            improve*128+k*8+slab,edgegrad*128+grain*8+cap(k,7)};
        int b=0;
        for(int j=0;j<8;j++){mvw[j]=&boundary_mv[family-16][j][keys[j]&2047];b+=*mvw[j];}
        dd_votes[19]=(b>>15);score+=dd_votes[19];
    }
    static int outside_w[8][8][2048];
    int *out_w[8];
    if(phase&&source_mask){
        unsigned a=cap(group(absval(outside_h[cy])),15),b=cap(group(absval(outside_v[cx])),15);
        unsigned c=cap(group(absval(outside_h[cy]+outside_v[cx])),15);
        unsigned r=cap(group(count),7),u=cap(group(location),7),j=cap(speed,15);
        unsigned keys[8]={a*128+location*2+(speed!=0),b*128+location*2+(speed!=0),
            c*128+j*8+r,misslevel*128+j*8+r,misslevel*128+location*2+(gap==0),
            misslevel*128+power*8+r,c*128+misslevel*8+u,a*128+b*8+r};
        int y=0;
        for(int i=0;i<8;i++){out_w[i]=&outside_w[family][i][keys[i]&2047];y+=*out_w[i];}
        dd_votes[20]=(y>>15);score+=dd_votes[20];
    }
    static int rim[8][8][2048];
    int *rw[8];
    if(phase&&paint){
        unsigned a=cap(group(absval(bridge[cy])),15),b=cap(group(absval(bend[cx])),15);
        unsigned c=cap(group(absval(bridge[cy]+bend[cx])),15),n=cap(group(count),7);
        unsigned t=cap(group(variation),15),m=cap(speed,15);
        unsigned keys[8]={
            a*128+location*2+isIntra,b*128+location*2+isIntra,
            c*128+location*2+isIntra,c*128+m*8+n,
            a*128+b*8+n,t*128+m*8+n,
            t*128+location*2+isIntra,c*128+direction_mode*8+n
        };
        int bias0=0;
        for(int j=0;j<8;j++){rw[j]=&rim[family][j][keys[j]&2047];bias0+=*rw[j];}
        dd_votes[21]=(bias0>>15);score+=dd_votes[21];
    }
    static int ties_bank[20][8][2048];
    int *ties[8];
    int ties_used=!phase&&!vect&&((id>=73&&id<77)||(id>=93&&id<=96&&blockcat==2)||(id>=399&&id<=401));
    if(ties_used){
        unsigned z[8];
        int d=id<77?8:id<97?4:16;
        int k=d==8?ci*4:d==4?cbidx:0;
        int x=4*((k&1)+((k>>1)&2)),y=4*(((k>>1)&1)+((k>>2)&2));
        unsigned total0=0,edge=0,tex0=0,outer=0,roughness=0;
        int signed_h=0,signed_t=0;
        for(int j=0;j<d;j++){
            int a=canvas[y+j+2][x+1],b=canvas[y+1][x+j+2];
            int l=projection(x-1,y+j),t=projection(x+j,y-1);
            int p=projection(x,y+j),q=projection(x+j,y);
            if(a>=0&&p>=0){
                int err=(a>>4)-p;signed_h+=err;edge+=absval(err);total0++;
                if(l>=0)outer+=absval((a>>4)-l);
                if(j)roughness+=absval((a-canvas[y+j+1][x+1])>>4);
            }
            if(b>=0&&q>=0){
                int err=(b>>4)-q;signed_t+=err;edge+=absval(err);total0++;
                if(t>=0)outer+=absval((b>>4)-t);
                if(j)roughness+=absval((b-canvas[y+1][x+j+1])>>4);
            }
            if(l>=0&&p>=0)tex0+=absval(l-p);
            if(t>=0&&q>=0)tex0+=absval(t-q);
        }
        unsigned e=cap(group(edge),15),r=cap(group(roughness),15),f=cap(group(tex0),15);
        unsigned m=cap(group(absval(signed_h)+absval(signed_t)),15);
        unsigned h=cap(group(outer),15),p=cap(here->q/4,15),j=cap(group(here->activity),7);
        z[0]=e*128+r*8+cap(group(total0),7);
        z[1]=m*128+e*8+j;
        z[2]=h*128+e*8+slice;
        z[3]=e*128+p*8+cap(group(here->motion),7);
        z[4]=e*128+f*8+j;
        z[5]=e*128+di*8+ci;
        z[6]=f*128+tx*8+ci;
        z[7]=occupied_mb*128+e*8+ci;
        int total=0;
        for(int j=0;j<8;j++){ties[j]=&ties_bank[family][j][z[j]&2047];total+=*ties[j];}
        dd_votes[22]=(total>>15);score+=dd_votes[22];
    }
    static int mirror_bank[20][8][2048];
    int *mirror[8];
    int mirror_used=phase&&paint&&mirrored;
    if(mirror_used){
        unsigned z[8];
        unsigned a=cap(group(absval(opposite[xy(location)])),15),e=disagree;
        unsigned n=cap(group(count),7),j=cap(speed,7);
        z[0]=a*128+location*2+(gap==0);z[1]=a*128+e*8+n;
        z[2]=e*128+location*2+(gap==0);z[3]=e*128+j*8+n;
        z[4]=a*128+power*8+n;z[5]=a*128+qp*8+distgroup;
        z[6]=a*128+misslevel*8+n;z[7]=a*128+distgroup*16+e;
        int total=0;
        for(int j=0;j<8;j++){mirror[j]=&mirror_bank[family][j][z[j]&2047];total+=*mirror[j];}
        dd_votes[23]=(total>>15);score+=dd_votes[23];
    }
    static int needed_bank[20][8][2048];
    int *needed[8];
    int needed_used=phase==1&&paint;
    if(needed_used){
        unsigned z[8];
        unsigned left=0,both=0,peak=0,right=0;
        for(int j=0;j<side;j++){
            if(!(occupied&(255ULL<<(j*8)))){
                unsigned z0=unexplained[0][j];
                left+=z0;if(z0>peak)peak=z0;
                if(j==cy)both+=z0;else right+=z0;
            }
            if(!(occupied&(0x0101010101010101ULL<<j))){
                unsigned z0=unexplained[1][j];
                left+=z0;if(z0>peak)peak=z0;
                if(j==cx)both+=z0;else right+=z0;
            }
        }
        unsigned l=cap(group(left),15),s=cap(group(both),15),p=cap(group(peak),15);
        unsigned m=cap(group(right),15),k=cap(group(count),7);
        unsigned r=cap(group(unexplained[0][cy]),15),a=cap(group(unexplained[1][cx]),15);
        z[0]=l*128+location*2+isIntra;
        z[1]=s*128+location*2+isIntra;
        z[2]=p*128+m*8+k;
        z[3]=m*128+location*2+isIntra;
        z[4]=s*128+m*8+k;
        z[5]=r*128+cap(inrow,3)*32+cy*4+cap(cx,3);
        z[6]=a*128+cap(incol,3)*32+cx*4+cap(cy,3);
        z[7]=s*128+cap(variation?group(variation):0,15)*8+cap(group(location),7);
        int total=0;
        for(int j=0;j<8;j++){needed[j]=&needed_bank[family][j][z[j]&2047];total+=*needed[j];}
        dd_votes[24]=(total>>15);score+=dd_votes[24];
    }
    static int joint_bank[20][8][2048];
    int *joint[8];
    int joint_used=phase==2&&paint;
    if(joint_used){
        unsigned z[8];
        unsigned a=cap(group(absval(solved)),15),k=cap(group(speed),7);
        unsigned n=cap(group(absval(solved)*qgain/64),15),m=cap(group(location),7);
        z[0]=a*128+location*2+(speed>0);
        z[1]=n*128+location*2+(speed>0);
        z[2]=a*128+qp*8+k;
        z[3]=n*128+cap(free_h+free_v,15)*8+k;
        z[4]=n*128+cap(group(variation),15)*8+k;
        z[5]=n*128+cap(count,15)*8+k;
        z[6]=a*128+cap(speed,15)*8+m;
        z[7]=n*128+cap(speed,15)*8+m;
        int total=0;
        for(int j=0;j<8;j++){joint[j]=&joint_bank[family][j][z[j]&2047];total+=*joint[j];}
        dd_votes[25]=(total>>15);score+=dd_votes[25];
    }
    /* Eight pairs of rectified hidden units. Each pair starts at the
       same deterministic projection with opposite readout signs.
       Inputs are categorical. Decoder and encoder apply identical
       online gradients. There is no external trained model. */
    static int latent[8][16][128][16];
    int *rows14[16],h14[16]={0};
    if(phase){
        unsigned input[16]={cat*16+cap(qp,15),location,cap(count,15)*8+cap(speed,7),
            cap(gap,7)*16+cap(density,15),nearbits,cap(inrow,7)*8+cap(incol,7),
            cap(group(lh.mass),15)*8+cap(group(uh.mass),7),
            cap(group(here->activity),15)*8+cap(group(here->motion),7),
            slice*16+isIntra*8+source_mask,cap(group(peak),15)*8+cap(group(sumLevel),7),
            activity*8+direction,amp*8+cap(contrast,7),
            history&127,cap(group(totalnz),15)*8+cap(group(levelEnergy),7),
            (id&127),nearby*16+cap(qp,15)};
        for(int k=0;k<16;k++){
            unsigned idx=input[k]&127;
            int *w=rows14[k]=latent[family][k][idx];
            if(!w[0]&&!w[1]&&!w[2]&&!w[3]&&!w[4]&&!w[5]){
                unsigned seed=(idx+1)*37691u+(k+1)*15731u;
                for(int j=0;j<16;j+=2){
                    seed=seed*1664525u+1013904223u;
                    w[j]=w[j+1]=(int)(seed>>14)-131072;
                }
            }
            for(int j=0;j<16;j++)h14[j]+=w[j];
        }
        int vote=0;
        for(int j=0;j<16;j++)if(h14[j]>0)vote+=(j&1)?-h14[j]:h14[j];
        dd_votes[26]=(vote>>15);score+=dd_votes[26];
    }
    /* Every specialist initially keeps its Solo 13 contribution.
       Learn how reliable each one is at this stage of the scan.
       All observations come from earlier decoded bits in the group. */
    static int gate[20][17][32];
    unsigned cluster=phase?(cap(group(location),7)*2+isIntra):tag1&15;
    static int type_gate[1024][32];
    static int region_gate[20][16][32];
    int *g0=gate[family][16],*g1=gate[family][cluster];
    int *g2=type_gate[id],*g3=region_gate[family][(tag2>>1)&15];
    int64_t calibration=0;
    for(int j=0;j<32;j++){
        int v=dd_votes[j]=clamp(dd_votes[j],256);
        calibration+=(int64_t)v*(g0[j]+g1[j]+g2[j]+g3[j]);
    }
    score+=(int)((calibration+(1<<19))>>20);
    /* Learn a local correction to the accumulated score.
       Interpolate the nearest calibration knots, then update after coding. */
    static int knots[20][8][64][26];
    static uint16_t usage[20][8][64][26];
    int rawscore=clamp(score+((*d0+*d2)>>14),1536);
    unsigned bin=(rawscore+1536)>>7,frac=(rawscore+1536)&127;
    unsigned mat[8]={id&63,tag1&63,tag2&63,shape*8+slice,
                     phase?location:pmag*4+slab,
                     phase?cap(group(count),7)*8+cap(group(speed),7):group(here->motion),
                     ((clamp(score-ref,960)+960)>>5),slot*2+isIntra};
    int64_t residual2=0;
    for(int j=0;j<8;j++){
        int *k=&knots[family][j][mat[j]&63][bin];
        residual2+=(int64_t)k[0]*(128-frac)+(int64_t)k[1]*frac;
    }
    unsigned p=prob[1536+clamp(rawscore+(int)(residual2>>22),1536)];
    bit=rc(bit,p);
    for(int j=0;j<8;j++){
        int *k=&knots[family][j][mat[j]&63][bin];
        uint16_t *c=&usage[family][j][mat[j]&63][bin];
        int shift=2+(*c>256)+(*c>1024);
        if(*c<65535)++*c;
        int e=(bit?65536:0)-(int)p;
        k[0]=clamp(k[0]+((e*(128-(int)frac))>>(7+shift)),1<<20);
        k[1]=clamp(k[1]+((e*(int)frac)>>(7+shift)),1<<20);
    }
    if(!phase&&id>=73&&id<77){occupied_mb|=bit<<cap(cbindex,3);cbindex++;}
    if(coding_dir){
        if(id==69){ipath+=bit<<ipart;ipart++;}
        if((id==68&&bit)||ipart==3){
            unsigned mode=id==68?ipred:ipath+(ipath>=ipred);
            histdir=(histdir<<4)+mode;
            localdir[idir]=mode+1;
        }
    }
    if(!phase&&!vect){
        if(id<40)here->branch=(here->branch<<1)|bit;
        if(id>=399&&id<=401)here->wide=bit+1;
    }
    if(dq&&!bit){
        unsigned *freq=&tonal_count[slice][tonalbin],*mean=&tonal[slice][tonalbin];
        *freq=cap(*freq+1,32);
        *mean=(*mean*(*freq-1)+testq*256+*freq/2)/ *freq;
        here->actual=testq;here->q=testq;here->delta=qrun;here->texture=activity;
        if(!qseen[slice]){qavg[slice]=testq*256;qseen[slice]=1;}
        else qavg[slice]=((int)qavg[slice]*31+testq*256+16)>>5;
    }
    int error=(bit?65536:0)-(int)p;
    for(int j=0;j<32;j++){
        int e=error*dd_votes[j];
        g2[j]=clamp(g2[j]+((e+512)>>10),2<<20);
        g3[j]=clamp(g3[j]+((e+512)>>10),2<<20);
        g0[j]=clamp(g0[j]+((e+(1<<10))>>(10+1)),2<<20);
        g1[j]=clamp(g1[j]+((e+(1<<(10-1)))>>10),2<<20);
    }
    if(phase){
        int step[16];
        for(int j=0;j<16;j++)step[j]=h14[j]>0?(((j&1)?-error:error)+16)>>5:0;
        for(int k=0;k<16;k++)for(int j=0;j<16;j++)
            rows14[k][j]=clamp(rows14[k][j]+step[j],1<<21);
    }
    if(phase==2&&paint)for(int j=0;j<8;j++)*predicted_weights[j]=clamp(*predicted_weights[j]+(error>>1),1<<22);
    if(phase&&paint)for(int j=0;j<8;j++)*rw[j]=clamp(*rw[j]+(error>>2),1<<22);
    if(vect&&edgeuse)for(int j=0;j<8;j++)*mvw[j]=clamp(*mvw[j]+(error>>1),1<<22);
    if(site&&!phase&&!vect&&id<40)for(int j=0;j<8;j++)*op[j]=clamp(*op[j]+(error>>1),1<<22);
    if(phase&&source_mask)for(int j=0;j<8;j++)
        *out_w[j]=clamp(*out_w[j]+(error>>2),1<<22);
    if(ties_used)for(int j=0;j<8;j++)*ties[j]=clamp(*ties[j]+(error>>1),1<<22);
    if(mirror_used)for(int j=0;j<8;j++)*mirror[j]=clamp(*mirror[j]+(error>>2),1<<22);
    if(needed_used)for(int j=0;j<8;j++)*needed[j]=clamp(*needed[j]+(error>>2),1<<22);
    if(joint_used)for(int j=0;j<8;j++)*joint[j]=clamp(*joint[j]+(error>>2),1<<22);
    int sh=phase?((seen[id]>4000)+(seen[id]>50000)):0;
    for(int j=0;j<16;j++){
        static unsigned short counter[28][16][2048];
        unsigned short *q=&counter[(j&1)?family:20+shape][j][mx[j]&2047];
        if(phase)scale=rate(q);
        int d=*errors[j]+error;
        *adjust[j]=clamp(*adjust[j]+(d>>scale),1<<23);
        *errors[j]=d&((1<<scale)-1);
    }
    static unsigned short exuses[20][8][2048],blenduses[20][8][2048],offsetuses[32][NUM][128];
    for(int j=0;j<8;j++)update(ex[j],&exuses[family][j][hq[j]&2047],error,phase);
    for(int j=0;j<8;j++)update(more[j],&blenduses[family][j][bkey[j]&2047],error,phase);
    *d0=clamp(*d0+(error>>(2+sh)),1<<23);
    *d2=clamp(*d2+(error>>(2+sh)),1<<23);
    for(int j=0;j<NUM;j++){
        int *off=&offsets[family][j][key[j]&127];
        update(off,&offsetuses[family][j][key[j]&127],error,phase);
    }
    if(phase==1 && source_mask)for(int j=0;j<8;j++)
        *profile[j]=clamp(*profile[j]+(error>>(2+sh)),1<<23);
    if(!use_edges)for(int j=0;j<8;j++){
        int *p0=&spline[family][j][vi[j]];
        *p0=clamp(*p0+(error>>4),1<<23);
    }
    if(!phase&&site&&(vect||id<40))for(int j=0;j<8;j++)
        *survey[j]=clamp(*survey[j]+(error>>(2+sh)),1<<23);
    if(phase&&isIntra&&(cat==2||cat==5))for(int j=0;j<8;j++)
        *directional[j]=clamp(*directional[j]+(error>>(2+sh)),1<<23);
    if(vect&&paired)for(int j=0;j<8;j++)
        *pairedcost[j]=clamp(*pairedcost[j]+(error>>(2+sh)),1<<23);
    if(site&&!phase&&!vect&&((id>=73&&id<105)||(id>=399&&id<=401)))for(int j=0;j<8;j++)
        *chooseblock[j]=clamp(*chooseblock[j]+(error>>(2+sh)),1<<23);
    if(phase==1&&source_mask&&location+1<(cat==5?64u:16u))for(int j=0;j<8;j++)
        *ranking[j]=clamp(*ranking[j]+(error>>(3+sh)),1<<23);
    if(phase==1&&(cat==2||cat==5))for(int j=0;j<8;j++)
        *layout[j]=clamp(*layout[j]+(error>>(3+sh)),1<<23);
    if(!phase&&!vect&&(id<40||(id>=73&&id<105)||(id>=399&&id<=401)))for(int j=0;j<8;j++)
        *partitions[j]=clamp(*partitions[j]+(error>>(2+sh)),1<<23);
    if(!phase&&((vect&&flow_ready>(slab>>1))||(!vect&&flow_ready&&id<40)))for(int j=0;j<8;j++)
        *vectorprior[j]=clamp(*vectorprior[j]+(error>>(2+sh)),1<<23);
    if(vect&&vel)for(int j=0;j<8;j++)
        *testing[j]=clamp(*testing[j]+(error>>2),1<<23);
    if(phase==2&&(cat==2||cat==5))for(int j=0;j<8;j++)
        *locallevels[j]=clamp(*locallevels[j]+(error>>1),1<<23);
    static int carryW[1024][DIM],carryU[32][DIM];
    for(int j=0;j<DIM;j++){
        int e=error*(j==DIM-1?x[j]:x[j]-ref);
        int grad=e+carryW[id][j];
        w[j]=clamp(w[j]+(grad>>22),24576);
        carryW[id][j]=grad&((1<<22)-1);
        int de=error*(j==DIM-1?x[j]:x[j]-ref);
        u1[j]=clamp(u1[j]+((de+(1<<19))>>20),16384);
        u2[j]=clamp(u2[j]+((de+(1<<20))>>21),16384);
        grad=e+carryU[family][j];
        u[j]=clamp(u[j]+(grad>>22),24576);
        carryU[family][j]=grad&((1<<22)-1);
    }
    for(int j=0;j<NUM;j++)learn(ctx[id][j]+(key[j]&127),bit);
    int goal=bit?65535:1;
    m->slow=slow+((goal-(int)slow+128)>>8);
    m->fast=fast+((goal-(int)fast+16)>>5);
    history=(history<<1)|bit;
    if(phase==2)levelEnergy+=bit;
    if(!phase){mbits++;if(vect)speed=cap(speed,20);syntax=(syntax<<1)|bit;prevID=id;}
    rawHistory=(rawHistory<<1)|bit;
    speed++;
    return bit;
}
void dd_start(uint8_t *base,const uint8_t *buf,int h,int type){
    if(started++||h<1||h+2>n||type<0||type>=8)fail("unexpected slice header");
    if(memcmp(buf,raw,h))fail("NAL header mismatch");
    if(dec && head!=h)fail("header length mismatch");
    head=h;contexts=base;slice=type;model=bank[type];dd_range=510;pos=9;
    offset=dec?0:((raw[h]<<1)|(raw[h+1]>>7));
    if(offset>=510)fail("bad initial value");
    memset(add,0,(n+4)*sizeof(*add));
}
int dd_bit(int id,int s,int lps){
    unsigned cut=dd_range-lps;
    unsigned bit=predict(id,s,lps,(s&1)^(offset>=cut));
    if(bit!=(s&1)){
        add_at(cut); if(!dec)offset-=cut;
        dd_range=lps;
    }else dd_range=cut;
    norm();
    return bit;
}
/* Predict vector direction and residual signs separately. The decoder knows
   the magnitude, the vector predictor and the earlier signs by this point. */
// Basis weights at the low and high ends of each transform row.
// Accumulate coefficients in frequency space along the touching edges.
static int edgefactor(unsigned x) {
    static const int a[8]={8,11,10,9,8,6,4,2};
    static const int b[8]={8,10,8,5};
    return cat==5?a[x]:b[x];
}
static unsigned signbin(int a){
    return a?2*cap(group((absval(a)+4)>>3),7)-(a<0&&absval(a)>=4):0;
}
static void boundarykeys(unsigned *k){
    unsigned pos=xy(location),x=pos&7,y=pos>>3;
    int h=lh.edge[1][y],v=uh.edge[3][x];
    int m=tile->edge[0][y],n=tile->edge[2][x];
    k[8]=signbin(h-m)*16+signbin(v-n);
    k[9]=signbin(h)*16+signbin(v);
    k[10]=signbin(m)*16+signbin(n);
    k[11]=signbin(h-m+v-n)*16+cap(mag,7)*2+isIntra;
    k[12]=signbin(h)*16+x*2+isIntra;
    k[13]=signbin(v)*16+y*2+isIntra;
    k[14]=signbin(h-m)*16+x*2+(mag==1);
    k[15]=signbin(v-n)*16+y*2+(mag==1);
}
static void addedges(unsigned b){
    unsigned pos=xy(location),x=pos&7,y=pos>>3;
    int signedmag=b?-(int)mag:(int)mag;
    int h=signedmag*edgefactor(x),v=signedmag*edgefactor(y);
    tile->edge[0][y]+=h;
    tile->edge[1][y]+=(x&1)?-h:h;
    tile->edge[2][x]+=v;
    tile->edge[3][x]+=(y&1)?-v:v;
}
static void trialsign(unsigned pos,int apply){
    unsigned x=pos&7,y=pos>>3;
    int d=cat==5?8:4;
    const int (*basis)[8]=d==8?cosine:co4;
    int q=qgain?qgain:1;
    int amplitude=(int)cap(mag,32)*20;
    int cost=0,fine=0,strong=0;
    for(int j=0;j<d;j++)for(int i=0;i<d;i++){
        int z=j*8+i;
        int coeff=basis[x][i]*basis[y][j];
        if(apply){
            plane[z]+=apply*coeff*amplitude/q;
            continue;
        }
        for(int k=0;k<2;k++){
            if(!(k?j:i))continue;
            int u=z-(k?8:1);
            int change=coeff-basis[x][i-!k]*basis[y][j-k];
            int diff=clamp(plane[z]-plane[u],8192);
            int h=change*amplitude/q;
            int a=absval(diff+h),b=absval(diff-h);
            cost+=a-b;
            fine+=clamp(a,96)-clamp(b,96);
            strong+=(int)group(a)-(int)group(b);
        }
    }
    if(!apply){
        lean=cost/d;tilt=fine/d;reach=strong;
    }
}
static Counts polarity[16][16][256];
static int signweights[16][16];
static unsigned signhistory,previousSign;
static inline unsigned signprob(unsigned b,unsigned fam,const unsigned *key){
    int sv14[12]={0};
    static int sign_gate[16][17][12];
    int *gg=sign_gate[fam][16],*gs=sign_gate[fam][2*cap(group(location),7)+(mag>1)];
    int *w=signweights[fam];
    int x[16],sum=0; int dim=fam>=4?16:8;
    for(int j=0;j<dim;j++){
        Counts *c=&polarity[fam][j][key[j]&255];
        unsigned p=((c->c[1]<<12)+32768)/(c->c[0]+c->c[1]+16);
        x[j]=logit[p];
        sum+=w[j]*x[j];
    }
    unsigned p=prob[1536+clamp(sum>>14,800)];
    static int weights2[16][8][256];
    int combo=0;
    if(fam>=4){
        for(int j=0;j<8;j++) combo+=weights2[fam][j][key[8+j]&255];
        p=prob[1536+clamp((sum>>14)+(combo>>16),800)];
    }
    static int corr[16][12][1024];
    static int votes[16][8][1024];
    static int partial[16][8][1024];
    int *ca[8],*mw[8],pol=0,*sw[8],pol2=0;
    /* Odd symmetry. Learn a signed response shared by a feature and
       its negation. A zero input has no vote and gets no update. */
    static int response[16][16][256];
    static int singles[16][8][512];
    int *amounts[8],sense[8];
    static int boundary_correction[16][8][256];
    int *ww[8],os[8];
    static int contact[16][16][256];
    int *contact_weights[16],parity[16];
    int *odd[16],orientation[16];
    int *cv[8];
    int *c[12];
    if(fam>=4){
        unsigned ix=xy(location),cx=ix&7,cy=ix>>3;
        int h=lh.edge[1][cy],v=uh.edge[3][cx];
        int l=tile->edge[0][cy],t=tile->edge[2][cx];
        int a=spectral(ix,0),b1=spectral(ix,1);
        unsigned g=source_mask?signbin(8*fit(delta_x[ix],delta_y[ix],a+b1,a-b1)):0;
        unsigned r=signbin(h-l+v-t),ne=cap(group(totalnz),7);
        unsigned aux[12]={
            signbin(h-l)*64+cy*8+cx,signbin(v-t)*64+cx*8+cy,
            r*64+ne*8+cap(mag,7),r*64+cap(group(lh.mass+uh.mass),7)*8+ne,
            signbin(h+v)*64+signbin(l+t)*4+isIntra*2+(mag==1),
            signbin(h-l)*64+cap(inrow,7)*8+cap(incol,7),
            signbin(v-t)*64+cap(incol,7)*8+cap(inrow,7),
            signbin(8*(a+b1))*64+cap(group(mag),7)*8+cap(group(location),7),
            signbin(8*(a-b1))*64+cap(location,63),
            g*64+r*4+(mag>1)*2+(source_mask==3),
            g*64+ne*8+cap(mag,7),r*64+cap(group(location),7)*8+cap(group(here->activity),7)
        };
        if(cuts){
            int u=horiz(cx,cy),v=vert(cx,cy);
            aux[3]=signbin(u+v)*64+cap(group(cuts),15)*4+cap(mag,3);
            aux[5]=signbin(u)*64+signbin(h-l)*4+cap(mag,3);
            aux[6]=signbin(v)*64+signbin(uh.edge[3][cx]-t)*4+cap(mag,3);
            int edge=h-l+uh.edge[3][cx]-t+(u+v)*qgain/64;
            unsigned cf=signbin(edge);
            aux[11]=cf*64+ne*8+cap(mag,7);
            aux[3]=cf*64+cap(location,63);
        }
        int y=0;
        for(int j=0;j<12;j++){c[j]=&corr[fam][j][aux[j]&1023];sv14[2]+=*c[j];}
        if(paint){
            trialsign(ix,0);
            unsigned d=signbin(lean),f=signbin(tilt),j=signbin(8*reach);
            unsigned ne=cap(group(totalnz),7),m=cap(mag,7);
            unsigned aux2[8]={d*64+location,f*64+location,j*64+ne*8+m,
                d*64+f*4+cap(group(mag),3),f*64+ne*8+m,j*64+location,
                f*64+signbin(8*(a+b1))*4+cap(group(mag),3),d*64+ne*8+m};
            for(int k=0;k<8;k++){cv[k]=&votes[fam][k][aux2[k]&1023];sv14[3]+=*cv[k];}
        }
        if(cat==2||cat==5){
            unsigned mode=localdir[cat==5?local*4:(local&1)+((local&2)<<1)+((local&4)>>1)+(local&8)];
            unsigned ls=signbin(l),ts=signbin(t),fr=signbin(l+t);
            unsigned de=signbin(tile->edge[1][cy]+tile->edge[3][cx]);
            unsigned sign=signbin(h+v);
            unsigned q=cap(group(mag),7);
            unsigned tag[8]={
                ls*64+mode*4+cap(cx,3),ts*64+mode*4+cap(cy,3),
                fr*64+mode*4+cap(q,3),de*64+location,
                sign*64+mode*4+cap(q,3),
                ls*64+location,ts*64+location,fr*64+cap(group(location),7)*8+q
            };
            if(!isIntra){
                unsigned amplitude=signbin(8*(a+b1));
                unsigned grad=signbin(8*(a-b1));
                unsigned e=signbin(h-l+v-t+(horiz(cx,cy)+vert(cx,cy))*qgain/64);
                unsigned mv=cap(group(here->motion),7);
                tag[0]=e*64+mv*8+q;
                tag[1]=g*64+mv*8+q;
                tag[2]=g*64+amplitude*4+cap(q,3);
                tag[3]=g*64+grad*4+cap(q,3);
                tag[4]=amplitude*64+mv*8+q;
                tag[5]=grad*64+mv*8+q;
                tag[6]=amplitude*64+ne*8+q;
                tag[7]=grad*64+ne*8+q;
            }
            for(int j=0;j<8;j++){
                ca[j]=&partial[fam+isIntra*6][j][tag[j]&1023];
                sv14[4]+=*ca[j];
            }
        }
        if(cat==2||cat==5){
            int a1=h-l,a2=v-t;
            int e1=a1+horiz(cx,cy)*qgain/64,e2=a2+vert(cx,cy)*qgain/64;
            int proj=source_mask?8*fit(delta_x[ix],delta_y[ix],a+b1,a-b1):0;
            int q=cap(group(mag),7),n=cap(group(location),7);
            int use=paint;
            int u[16]={a1,a2,e1+e2,e1+e2,l,t,l+t,proj,
                8*(a+b1),8*(a-b1),use?lean:0,use?tilt:0,use?8*reach:0,
                proj,8*(a+b1),8*(a-b1)};
            unsigned m[16]={cx,cy,n,q,cx,cy,n,q,n,n,n,n,q,n,q,q};
            for(int j=0;j<16;j++){
                unsigned k=cap(group(absval(u[j])),15)*16+2*m[j]+isIntra;
                orientation[j]=(u[j]>0)-(u[j]<0);
                odd[j]=&response[fam][j][k];
                sv14[5]+=orientation[j]* *odd[j];
            }
        }
        if(paint){
            int e[8];compare_edges(ix,e);
            int h=free_h?free_h:1,t=free_v?free_v:1;
            int a=border_h/h,b0=border_v/t,mix=a+b0;
            int t0[8]={a,b0,a,b0,mix,mix,e[4],e[5]};
            unsigned label[8]={cap(h,7),cap(t,7),cap(mag,7),cap(mag,7),cap(mag,7),
                cap(group(location),7),cap(h,7),cap(t,7)};
            for(int j=0;j<8;j++){
                unsigned k=cap(group(absval(t0[j])),15)*32+label[j]*4+2*isIntra+(mag==1);
                sense[j]=(t0[j]>0)-(t0[j]<0);
                amounts[j]=&singles[fam][j][k];
                sv14[6]+=sense[j]* *amounts[j];
            }
            int m=cap(group(mag),7),f=cap(group(location),7);
            int u[16]={e[0],e[1],e[0]+e[1],e[0]+e[1],e[2],e[3],e[2]+e[3],e[2]+e[3],
                e[4],e[5],e[4]+e[5],e[4]+e[5],e[6],e[7],e[6]+e[7],e[6]+e[7]};
            unsigned tags[16]={cx,cy,m,f,cx,cy,m,f,cx,cy,m,f,cx,cy,m,f};
            for(int j=0;j<16;j++){
                int k=cap(group(absval(u[j])),15)*16+tags[j]*2+isIntra;
                parity[j]=(u[j]>0)-(u[j]<0);
                contact_weights[j]=&contact[fam][j][k];
                sv14[7]+=parity[j]* *contact_weights[j];
            }
        }
        if(source_mask){
            int x=outside_h[cy],z=outside_v[cx];
            int r=x,t=z;
            const int (*c)[8]=side==8?cosine:co4;
            for(int i=0;i<side;i++){
                r-=c[cy][i]*(plane[i*8]-original[i*8])/(side*8);
                t-=c[cx][i]*(plane[i]-original[i])/(side*8);
            }
            int g[8]={x,z,x+z,x+z,r,t,r+t,r+t};
            unsigned k[8]={cx,cy,cap(mag,7),cap(group(location),7),cap(free_h,7),cap(free_v,7),cap(mag,7),cap(group(location),7)};
            for(int i=0;i<8;i++){
                ww[i]=&boundary_correction[fam][i][cap(group(absval(g[i])),15)*16+k[i]*2+(source_mask==3)];
                os[i]=(g[i]>0)-(g[i]<0);
                sv14[8]+=*ww[i]*os[i];
            }
        }
        if(paint){
            static int fit_sign[16][8][256];
            pol2=(solved>0)-(solved<0);
            unsigned a=cap(group(absval(solved)),15);
            unsigned n=cap(group(absval(solved)*qgain/64),15);
            unsigned k[8]={a*16+cap(group(mag),15),a*16+qp,a*16+cap(group(location),15),
                a*16+cap(group(totalnz),15),n*16+cap(mag,15),n*16+cap(free_h+free_v,15),
                location*4+cap(group(mag),3),n*16+cap(group(variation),15)};
            for(int j=0;j<8;j++){sw[j]=&fit_sign[fam][j][k[j]&255];sv14[9]+=pol2* *sw[j];}
        }
        if(mirrored&&paint){
            static int mirror_sign[16][8][256];
            int q=opposite[xy(location)];
            pol=(q>0)-(q<0);
            unsigned a=cap(group(absval(q)),15);
            unsigned h[8]={a*16+disagree,a*16+distgroup*2+(mag==1),
                a*16+cap(group(mag),15),a*16+qp,a*16+cap(group(location),15),
                a*16+cap(group(here->motion),15),location*4+cap(distgroup,3),
                a*16+cap(group(totalnz),15)};
            for(int j=0;j<8;j++){mw[j]=&mirror_sign[fam][j][h[j]&255];sv14[10]+=pol* *mw[j];}
        }
        /* Preserve the direction of each signed proposal. Fit a
           second-stage gain from earlier decoded sign errors. */
        sv14[0]=clamp(sum>>14,256);
        sv14[1]=clamp(combo>>16,256);
        int64_t adapt=0;
        for(int j=0;j<11;j++){
            if(j>=2){y+=sv14[j];sv14[j]=clamp(sv14[j]>>15,256);}
            adapt+=(int64_t)sv14[j]*(gg[j]+gs[j]);
        }
        p=prob[1536+clamp((sum>>14)+(combo>>16)+(y>>15)+(int)((adapt+(1<<19))>>20),1000)];
    }
    static int direction_model[4][8][256];
    int *direction_w[8],orientation0=0;
    if(fam<4&&edgeuse){
        unsigned pos=alignment((int)mag),neg=alignment(-(int)mag);
        unsigned d=cap(group(absval((int)pos-(int)neg)),15);
        unsigned m=cap(magbin(mag),15);
        orientation0=(pos>neg)-(pos<neg);
        unsigned keys[8]={d*16+m,d*16+cap(group(lowerr),15),d*16+improve,
            d*16+edgegrad,d*16+cap(group(pos<neg?pos:neg),15),
            d*16+slab,d*16+pmag,d*16+other};
        int w0=0;
        for(int j=0;j<8;j++){direction_w[j]=&direction_model[fam][j][keys[j]&255];w0+=*direction_w[j];}
        p=prob[1536+clamp(logit[p>>4]+orientation0*(w0>>15),1200)];
    }
    /* Fold predictions around a half, then calibrate the strength
       of the vote. Both signs contribute to the same curve. */
    static int calibrate[16][8][32][16];
    int *points[8],dir=p>=32768?1:-1;
    if(fam>=4){
        unsigned k=absval((int)p-32768)>>11;
        unsigned z[8]={location&31,cap(group(mag),15)*2+isIntra,
            cap(group(totalnz),15)*2+(mag==1),source_mask*8+cap(group(here->motion),7),
            cap(qp,15)*2+isIntra,cap(group(location),7)*4+slice,
            cap(group(lh.mass+uh.mass),15)*2+(mag==1),cap(group(numLevels),7)*4+source_mask};
        int vote=0;
        for(int j=0;j<8;j++){
            points[j]=&calibrate[fam][j][z[j]&31][k];
            vote+=*points[j];
        }
        p=prob[1536+clamp(logit[p>>4]+dir*(vote>>15),1100)];
    }
    b=rc(b,p);
    if(fam>=4)for(int j=0;j<11;j++){
        int e=sv14[j]*((b?65536:0)-(int)p);
        gg[j]=clamp(gg[j]+((e+(1<<9))>>(9+1)),2<<20);
        gs[j]=clamp(gs[j]+((e+(1<<(9-1)))>>9),2<<20);
    }
    if(pol2)for(int j=0;j<8;j++)*sw[j]=clamp(*sw[j]+((pol2*((b?65536:0)-(int)p))>>1),1<<22);
    if(pol)for(int j=0;j<8;j++)*mw[j]=clamp(*mw[j]+((pol*((b?65536:0)-(int)p))>>1),1<<22);
    if(fam<4&&edgeuse)for(int j=0;j<8;j++)
        *direction_w[j]=clamp(*direction_w[j]+((orientation0*((b?65536:0)-(int)p))>>1),1<<22);
    if(fam>=4)for(int j=0;j<8;j++)
        *points[j]=clamp(*points[j]+((dir*((b?65536:0)-(int)p))>>1),1<<22);
    if(fam>=4&&source_mask)for(int j=0;j<8;j++)
        *ww[j]=clamp(*ww[j]+((os[j]*((b?65536:0)-(int)p))>>1),1<<22);
    if(fam>=4&&paint){
        unsigned at=xy(location);
        residues[(at&7)*side+(at>>3)]=level_value(at,b?-1:1);
        trialsign(xy(location),b?-1:1);
        for(int j=0;j<8;j++)
            *amounts[j]=clamp(*amounts[j]+((sense[j]*((b?65536:0)-(int)p))>>1),1<<22);
        for(int j=0;j<16;j++)
            *contact_weights[j]=clamp(*contact_weights[j]+((parity[j]*((b?65536:0)-(int)p))>>2),1<<22);
        for(int j=0;j<8;j++)*cv[j]=clamp(*cv[j]+(((b?65536:0)-(int)p)>>1),1<<23);
    }
    if(fam>=4&&(cat==2||cat==5))for(int j=0;j<8;j++)
        *ca[j]=clamp(*ca[j]+(((b?65536:0)-(int)p)>>1),1<<23);
    if(fam>=4&&(cat==2||cat==5))for(int j=0;j<16;j++)
        *odd[j]=clamp(*odd[j]+((orientation[j]*((b?65536:0)-(int)p))>>2),1<<23);
    if(fam>=4)for(int j=0;j<12;j++)*c[j]=clamp(*c[j]+(((b?65536:0)-(int)p)>>1),1<<23);

    if(fam>=4){
        for(int j=0;j<8;j++){
            int *u=&weights2[fam][j][key[8+j]&255];
            *u=clamp(*u+(((b?65536:0)-(int)p)>>1),1<<23);
        }
    }
    for(int j=0;j<dim;j++){
        int e=((b?65536:0)-(int)p)*x[j];
        w[j]=clamp(w[j]+((e+524288)>>20),30000);
        learn(&polarity[fam][j][key[j]&255],b);
    }
    return b;
}
int dd_sign(int val){
    step(1);
    unsigned b=offset>=dd_range;
    unsigned key[16],fam;
    if(vect){
        unsigned amount=absval(val), mb=magbin(amount), sign=pred<0;
        unsigned x=absval(pred);
        unsigned neg=magbin(absval(pred-(int)amount)),positive=magbin(absval(pred+(int)amount));
        fam=axis+2*(amount>2);
        key[0]=sign*128+pmag*8+cap(mb,7);
        key[1]=neg*16+positive;
        key[2]=(x==amount)*128+(x>amount)*64+sign*32+other;
        key[3]=(((unsigned)pred+amount)&7)*32+(((unsigned)pred-amount)&7)*4+slab;
        key[4]=vxy*4+cap(mb,3);
        key[5]=((unsigned)pred&15)*16+(amount&15);
        key[6]=md[0]*16+md[1];
        unsigned match=0;
        for(int j=0;j<3;j++){
            if(validmv&(1<<j)){
                int z=candidates[axis][j]-pred;
                match|=((z==(int)amount)+2*(z==-(int)amount))<<(2*j);
            }
        }
        key[7]=match*4+(x==amount)*2+sign;
        if(paired&&amount<=4096){
            unsigned a=vc(amount),c=vc(-(int)amount),ab=group(a),cd=group(c);
            int diff=cross[axis]-pred;
            key[0]=delta(diff)*16+mb;
            key[1]=magbin(absval(diff-(int)amount))*16+magbin(absval(diff+(int)amount));
            key[2]=ab*16+cd;
            key[3]=delta((int)a-(int)c)*16+mb;
            key[4]=mvdir*64+cap(group(cxerr-lowcost),7)*8+cap(mb,7);
            key[5]=delta((int)a-(int)c)*16+cap(group(cxerr),15);
        }
        if(flow_ready>(slab>>1)){
            unsigned d=delta(forecast_delta);
            key[4]=d*16+mb;
            key[5]=magbin(absval(forecast_delta-(int)amount))*16+magbin(absval(forecast_delta+(int)amount));
            key[6]=d*16+flow_mag;
        }
        if(vel&&amount<=4096){
            unsigned pos=matchcost(amount),neg=matchcost(-(int)amount);
            unsigned d=delta((int)pos-(int)neg);
            key[0]=d*16+mb;
            key[1]=d*16+cap(group(min_cost),15);
            key[2]=delta(bestmove)*16+mb;
            key[3]=d*16+delta(bestmove);
        }
        mag=cap(amount,4096);
        b=signprob(b,fam,key);
        lastmv[axis]=b;prevmag[axis]=mb;
        axisHistory[axis]=(axisHistory[axis]<<2)|(b+2*(amount>2));
        here->motion+=amount;
    }else if(phase==2){
        unsigned p=xy(location);
        unsigned neg=((lh.negative>>p)&1)+2*((uh.negative>>p)&1);
        unsigned pat=neighbourhood(p)*4+neg;
        unsigned j=previousAt,flip=location<j?(j-location):0;
        unsigned sp=xy(j);
        unsigned dx=((p^sp)&7)==0,dy=((p^sp)&56)==0;
        unsigned prev=previousSign;
        fam=4+((location==0)?0:(location<=3?1:2))+(cat==5?3:(cat==4||cat==3?6:0));
        key[0]=pat*16+cap(mag,7)*2+isIntra;
        key[1]=pat*16+cap(location,15);
        key[2]=signhistory&255;
        key[3]=dx*128+dy*64+cap(flip,7)*8+prev*4+cap(mag,3);
        key[4]=prev*128+cap(j,15)*8+cap(location,7);
        key[5]=cap(mag,7)*32+cap(prevLevel,7)*4+prev*2+isIntra;
        key[6]=isIntra*128+cap(group(totalnz),7)*16+(signhistory&15);
        key[7]=p*4+(signhistory&3);
        if(source_mask){
            int a=spectral(p,0),c=spectral(p,1);
            key[2]=signbin(8*(a+c))*16+cap(location,15);
            key[4]=signbin(8*(a-c))*16+cap(location,15);
            key[5]=signbin(8*a)*16+signbin(8*c);
            key[6]=signbin(8*(a+c))*16+cap(mag,7)*2+(source_mask==3);
            int u=delta_x[p],v=delta_y[p];
            unsigned estimate=signbin(8*fit(u,v,a+c,a-c));
            key[7]=estimate*16+cap(mag,7)*2+isIntra;
            key[6]=estimate*16+cap(location,15);
        }
        boundarykeys(key);
        if(cuts){
            int u=horiz(p&7,p>>3),v=vert(p&7,p>>3);
            key[0]=signbin(u)*16+signbin(v);
            key[1]=signbin(u+v)*16+cap(location,15);
            key[3]=signbin(u+v)*16+cap(group(mag),7)*2+(cat==5);
        }
        b=signprob(b,fam,key);
        if(source_mask){
            int sm=b?-(int)cap(mag,8):(int)cap(mag,8);
            int u=delta_x[p],v=delta_y[p],a=spectral(p,0),c=spectral(p,1);
            observe(u,v,a+c,a-c,sm,4);
        }
        addedges(b);
        previousSign=b;signhistory=(signhistory<<1)|b;
        complete_level(b);
    }else b=rc(b,32768);
    if(b){add_at(dd_range);if(!dec)offset-=dd_range;}
    return b;
}

int dd_bypass(void){
    step(1);
    unsigned b=rc(offset>=dd_range,32768);
    if(b){add_at(dd_range);if(!dec)offset-=dd_range;}
    return b;
}
int dd_end(void){
    dd_range-=2;
    if(rc(offset>=dd_range,8)){
        add_at(dd_range);
        if(!dec)offset-=dd_range;
        ended++;
        return 1;
    }
    norm();return 0;
}
static unsigned escape(void){
    unsigned j=0,z=0;
    for(unsigned i=0;i<n;i++){
        if(z==2&&raw[i]<4){packet[j++]=3;z=0;}
        packet[j++]=raw[i];
        z=raw[i]?0:z+1;
    }
    return j;
}
static void unescape(unsigned len){
    unsigned z=0;n=0;
    for(unsigned i=0;i<len;i++){
        if(z==2&&packet[i]==3){z=0;continue;}
        raw[n++]=packet[i];
        z=packet[i]?0:z+1;
    }
    memset(raw+n,0,8);
}
static void finish(void){
    if(started!=1||ended!=1||head>255||n<head+2)fail("unsupported slice");
    if(dec)offset=rd();
    if(offset>1)fail("termination offset");
    add_at(offset);
    /* Restore the final unconsumed alignment bits. */
    if(pos+16<(n-head)*8)fail("unexpected trailing data");
    unsigned tail=dec?rd()*256:raw[n-2]*256;
    tail+=dec?rd():raw[n-1];
    unsigned carry=0;
    for(int i=(int)n+1;i>=(int)head;i--){
        unsigned x=add[i]+carry; carry=x>>8;
        if(i>=n)continue;
        unsigned val=x&255;
        if(i>=n-2){
            int remaining=(i+1-head)*8-pos;
            unsigned mask=remaining>=8?255:(remaining>0?(1u<<remaining)-1:0);
            val|=(tail>>((n-1-i)*8))&mask;
        }
        if(!dec&&val!=raw[i])fail("CABAC reconstruction failed");
        raw[i]=val;
    }
    if(carry)fail("carry outside slice");
    if(dec){
        if(idx!=code_len)fail("unused coding bytes");
        unsigned bytes=escape();
        putword(bytes);fwrite(packet,1,bytes,stdout);
    }else{
        for(int i=24;i>=0;i-=8)emit(lo>>i);
        putword(n);putchar(head);fwrite(raw,1,head,stdout);
        putword(idx);fwrite(coded,1,idx,stdout);
        putchar(offset);putchar(tail>>8);putchar(tail&255);
    }
}

/* Serialize model weights in a portable format. The per-movie starter is
   quantized, embedded in the archive and included in every size result. */
static inline void seed_weight(int *w){
    if(teach)putchar(128+clamp((*w+64)>>7,127));
    else *w=((int)rd()-128)*128;
}
static void seed(void){
    for(int i=0;i<20;i++)
        for(int j=0;j<DIM;j++)seed_weight(&shared[i][j]);
    for(int i=0;i<460;i++)
        for(int j=0;j<DIM;j++)seed_weight(&weights[i][j]);
    if(use_edges)return;
    for(int i=0;i<16;i++)
        for(int j=0;j<16;j++)seed_weight(&signweights[i][j]);
    for(int i=0;i<20;i++)for(int k=0;k<48;k++)
        for(int j=0;j<DIM;j++)seed_weight(k<16?&byclass[i][k][j]:&detail[i][k-16][j]);
}
int main(int argc,char **argv){
    use_edges=argc==3&&!strcmp(argv[2],"lean");
    if(argc!=2&&!use_edges)return 2;
    teach=!strcmp(argv[1],"train");
    if(!teach)seed();
    dec=!strcmp(argv[1],"unpack");
    init_scan();
    ff_h264_pred_init(&intrapred,AV_CODEC_ID_H264,8,1);
    av_log_set_level(AV_LOG_FATAL);
    const AVCodec *codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    if(!codec)fail("H264 decoder unavailable");
    AVCodecContext *c=avcodec_alloc_context3(codec);
    unsigned extra=word();
    if(!extra||extra>65536)fail("bad avcC");
    c->extradata=av_mallocz(extra+AV_INPUT_BUFFER_PADDING_SIZE);
    c->extradata_size=extra;readbuf(c->extradata,extra);
    c->thread_count=1;c->skip_loop_filter=AVDISCARD_NONE;
    c->max_pixels=4096*2304;
    if(avcodec_open2(c,codec,NULL)<0)fail("avcodec_open2");
    AVPacket *p=av_packet_alloc();
    AVFrame *f=av_frame_alloc();
    unsigned frames=word();
    if(frames>4096)fail("too many frames");
    for(frame=0;frame<frames;frame++){
        started=ended=head=idx=pos=0;
        lo=tag=0;hi=0xffffffffu;
        unsigned bytes=word();
        if(bytes<4||bytes>CAP)fail("NAL size");
        if(dec){
            n=bytes;head=rd();
            if(head+2>n)fail("short NAL");
            readbuf(raw,head);
            memset(raw+head,0x80,n-head);
            code_len=word();
            if(code_len>sizeof(coded))fail("compressed size");
            readbuf(coded,code_len);
            for(int k=0;k<4;k++)tag=(tag<<8)|take();
            bytes=escape();
        }else{
            readbuf(packet,bytes);unescape(bytes);
            uint8_t *copy=av_memdup(packet,bytes);
            if(bytes!=escape()||memcmp(copy,packet,bytes))fail("noncanonical escaping");
            av_free(copy);
        }
        if(av_new_packet(p,bytes+4)<0)fail("packet allocation");
        for(int i=0;i<4;i++)p->data[i]=bytes>>(24-8*i);
        memcpy(p->data+4,packet,bytes);
        if(avcodec_send_packet(c,p)<0)fail("send packet");
        av_packet_unref(p);
        int ret;
        while((ret=avcodec_receive_frame(c,f))>=0){prior_image(f);av_frame_unref(f);}
        if(ret!=AVERROR(EAGAIN))fail("receive frame");
        if(!teach)finish();
    }
    if(teach)seed();
    if(getchar()!=EOF)fail("extra input");
    av_frame_free(&f);av_packet_free(&p);avcodec_free_context(&c);
    return fflush(stdout)?2:0;
}
