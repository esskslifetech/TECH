/* jit.c — the machine's x86-64 native backend (Phase A4).
 *
 * Translates a .tbc program (integer core) into native x86-64 code and
 * packages it in the documented .techbin container:
 *
 *   32-byte header:  "TECHBIN\0" + version u16 + arch u16 + flags u32
 *                    + entry u64 + section count u16 + reserved
 *   sections:        .meta | .tbc | .native
 *
 * arch = 1 (x86-64). Generated code is one function
 *   void f(int64_t *stack, int64_t *out, int64_t *outn, int64_t *glob)
 * with the operand stack growing upward from stack[0] (rbx = sp).
 *
 * Register budget:
 *   rdi = stack base    rbx = sp index      rsi = out base
 *   rdx = outn pointer  rcx = glob base
 *   r9  = loop-stack pointer (on the C stack)  rax, r10, r11 = scratch
 *   (rdx and rcx are saved/restored around idiv / shl which need them)
 *
 * Scope (honest first slice): integer constants, globals, arithmetic,
 * comparison/logic, branches, counted loops (LOOPINIT/ILOAD/LOOP), OUT,
 * DUP/SWAP/ROT/DROP/NOP/HALT. Floats, objects, builtins and user
 * function CALLs are rejected with a clear error; vm.c remains the full
 * interpreter for everything else.
 *
 * Build:  cc -O2 -o techbin jit.c
 * Usage:  techbin <in.tbc> <out.techbin>
 * Run:    techbin-run <out.techbin>   (loader, same file)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <math.h>

/* ---------------- .tbc decoder ---------------- */
static uint8_t *data; static size_t dlen; static size_t rp;
static uint8_t r8(void){ return data[rp++]; }
static uint64_t rvar(void){ uint64_t v=0; int sh=0; for(;;){ uint8_t b=r8(); v|=(uint64_t)(b&0x7F)<<sh; if(!(b&0x80)) return v; sh+=7; } }
static int64_t rzig(void){ uint64_t v=rvar(); return (int64_t)((v>>1)^-(int64_t)(v&1)); }
static uint32_t ru32(void){ uint32_t v=0; for(int i=0;i<4;i++) v|=(uint32_t)r8()<<(8*i); return v; }

static int *co_op,*co_a,*co_b; static int ninstr;
static int64_t *cp_i; static double *cp_f; static int *cp_t; static int ncp;
static uint8_t **cp_sb; static int64_t *cp_sn;   /* L1: string const bytes */
static int *fn_ac,*fn_nl,*fn_cs; static int nfunc;
static int64_t *sym_addr; static int *sym_float; static int nsym;
/* L1: full global classification so the native runtime can materialize
   object globals: 0 numeric, 1 float, 2 buffer (sym_bsz bytes), 3 string,
   4 set/data (unsupported natively -> honest compile-time reject) */
static int *sym_kind; static int64_t *sym_bsz;
static int64_t parse_bsz(const uint8_t *t, size_t tl){  /* digits after "buf<" */
    size_t sz=0, j=4;
    while(j<tl && t[j]>='0' && t[j]<='9'){ sz=sz*10+(t[j]-'0'); j++; }
    return (int64_t)sz; }

static int load_tbc(const char *path){
    FILE *f=fopen(path,"rb"); if(!f){ fprintf(stderr,"techbin: cannot open %s\n",path); return 0; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    data=malloc((size_t)n); if(fread(data,1,(size_t)n,f)!=(size_t)n){ fclose(f); return 0; }
    dlen=(size_t)n; fclose(f);
    size_t sec_off[6], sec_len[6]; rp=16;
    for(int i=0;i<6;i++){ sec_len[i]=rvar(); sec_off[i]=rp; rp+=sec_len[i]; }
    rp=sec_off[1];
    { int cnt=(int)rvar();
      cp_t=malloc((size_t)cnt*sizeof(int)); cp_i=malloc((size_t)cnt*8);
      cp_f=malloc((size_t)cnt*8); ncp=cnt;
      cp_sb=calloc((size_t)cnt,sizeof(uint8_t*)); cp_sn=calloc((size_t)cnt,8);
      for(int i=0;i<cnt;i++){ int tag=r8(); cp_t[i]=tag;
        if(tag==0) cp_i[i]=rzig();
        else if(tag==1){ uint64_t bits=0; for(int k=0;k<8;k++) bits|=(uint64_t)r8()<<(8*k); memcpy(&cp_f[i],&bits,8); }
        else if(tag==2){ size_t l=rvar(); cp_sn[i]=(int64_t)l;
            cp_sb[i]=malloc(l?l:1); memcpy(cp_sb[i],data+rp,l); rp+=l; }
        else if(tag==3){ }
        else rp+=1; } }
    rp=sec_off[2];
    { int s2=(int)rvar();
      sym_addr=malloc((size_t)s2*8); sym_float=malloc((size_t)s2*sizeof(int)); nsym=s2;
      sym_kind=malloc((size_t)s2*sizeof(int)); sym_bsz=malloc((size_t)s2*8);
      for(int i=0;i<s2;i++){ size_t nlen=rvar(); rp+=nlen; sym_addr[i]=(int64_t)rvar(); size_t tlen=rvar();
        sym_float[i] = (tlen>=5 && !memcmp(data+rp,"float",5)) ? 1 : 0;
        /* classification mirrors vm.c decode_tbc's symbol rules exactly:
           int/float/bool/null numeric; set/str/data object; else buffer */
        const uint8_t *tp=data+rp;
        if (sym_float[i] || (tlen>=3 && !memcmp(tp,"int",3)) ||
            (tlen>=4 && !memcmp(tp,"bool",4)) || (tlen>=4 && !memcmp(tp,"null",4))) {
            sym_kind[i]=sym_float[i]?1:0; sym_bsz[i]=0;
        } else if (tlen>=4 && !memcmp(tp,"set<",4)) { sym_kind[i]=4; sym_bsz[i]=0; }
        else if (tlen>=4 && !memcmp(tp,"str<",4)) { sym_kind[i]=3; sym_bsz[i]=0; }
        else if (tlen>=5 && !memcmp(tp,"data<",5)) { sym_kind[i]=4; sym_bsz[i]=0; }
        else { sym_kind[i]=2; sym_bsz[i]=parse_bsz(tp,tlen); }
        rp+=tlen; } }
    rp=sec_off[5];
    { int f2=(int)rvar();
      fn_ac=malloc((size_t)f2*4); fn_nl=malloc((size_t)f2*4); fn_cs=malloc((size_t)f2*4); nfunc=f2;
      for(int i=0;i<f2;i++){ size_t nlen=rvar(); rp+=nlen; fn_ac[i]=(int)rvar(); fn_nl[i]=(int)rvar(); fn_cs[i]=(int)rvar(); } }
    rp=sec_off[3];
    { int c2=(int)rvar();
      co_op=malloc((size_t)c2*4); co_a=malloc((size_t)c2*4); co_b=malloc((size_t)c2*4); ninstr=c2;
      for(int i=0;i<c2;i++){
        int op=r8(); int a1=0,a2=0;
        if(op>=240){ a1=op&15; op=240; }
        else if(op==32||op==33||op==34||op==37||op==38||op==39) a1=(int)ru32();
        else if(op==0||op==35||op==40||op==41||op==42||op==43||op==44||op==45||op==46||op==49||op==54||op==59||op==60) a1=(int)rvar();
        else if(op==47||op==48){ a1=(int)rvar(); a2=(int)rvar(); }
        co_op[i]=op; co_a[i]=a1; co_b[i]=a2;
      } }
    return 1;
}

/* ==================================================================
 * L1 — JIT builtin runtime (Code Generation Optimization Plan, layer 1)
 *
 * The native world represents objects as JObj handles (raw pointers in
 * int64 stack slots — the JIT operand stack is untagged).  A JObj is
 *   { int64 len; int64 cap; uint8_t *bytes; int64 magic; }
 * the bytes pointer is indirect on purpose: buf_store growth reallocs
 * bytes while the handle stays put, exactly like vm.c's Obj.
 * Helpers are C functions in the RUNNER process; emitted code reaches
 * them through the rt table passed via glob[nsym] (see glob_init in
 * main), so blobs contain no absolute host addresses (PIE-safe).
 * Every helper replicates its vm.c builtin case bit-for-bit; the magic
 * field lets helpers distinguish object handles from raw ints in the
 * cases where the interpreter would take a T_INT branch (strbuf/fnv1a).
 * ================================================================== */
#define JOBJ_MAGIC 0x54454A4F424A4F42LL   /* "TEJOB对象" marker */
enum { JK_BUF = 0, JK_STR = 2 };   /* mirrors vm.c's K_BUF / K_STR */
typedef struct { int64_t len, cap; uint8_t *bytes; int64_t magic; int64_t kind; } JObj;

/* object headers live in a fixed arena so jobj_of can validate a handle
   WITHOUT dereferencing it first (a raw int operand must fall through to
   vm's T_INT branches, not segfault the helper) */
static uint8_t jobj_arena[16u<<20] __attribute__((aligned(64)));
static size_t jobj_arena_used;
static JObj *jobj_new(int64_t sz, int64_t kind){
    if(jobj_arena_used + sizeof(JObj) > sizeof(jobj_arena)){
        fprintf(stderr,"techbin-run: object arena exhausted\n"); exit(2); }
    JObj *o=(JObj*)(jobj_arena+jobj_arena_used); jobj_arena_used+=sizeof(JObj);
    o->len=sz; o->cap=sz; o->magic=JOBJ_MAGIC; o->kind=kind;
    o->bytes = sz>0 ? calloc((size_t)sz,1) : NULL;
    return o;
}
static void jobj_setsz(JObj *o, int64_t need){   /* vm.c obj_set_bytes */
    if(need>o->cap){ int64_t nc=o->cap?o->cap:16; while(nc<need) nc*=2;
        o->bytes=realloc(o->bytes,(size_t)nc); memset(o->bytes+o->cap,0,(size_t)(nc-o->cap)); o->cap=nc; }
    if(o->len<need) o->len=need;
}
static JObj *jobj_of(int64_t h){
    uint64_t u=(uint64_t)h;
    if((u & 7) || u < (uint64_t)jobj_arena || u >= (uint64_t)jobj_arena + jobj_arena_used) return NULL;
    JObj *o=(JObj*)h; return o->magic==JOBJ_MAGIC ? o : NULL;
}

/* rt table: function pointers, argument scratch, then runner fields.
   Keep the offsets symbolic: the JIT emitter writes this ABI directly. */
#define RT_FN_COUNT 21
#define RT_ARG_BASE (RT_FN_COUNT * 8)
#define RT_STRTAB_OFF (RT_ARG_BASE + 8 * 8)
typedef struct {
    int64_t (*fn[RT_FN_COUNT])(void *); /* offset 0 */
    int64_t args[8];                    /* offset RT_ARG_BASE */
    int64_t *strtab;                    /* offset RT_STRTAB_OFF */
    char **pargv; int pargc;             /* offset RT_STRTAB_OFF + 8 */
} JRt;
enum { RT_BUF_LOAD, RT_BUF_STORE, RT_BUF_LOAD_F, RT_BUF_STORE_F,
       RT_BUF_STORE_F_I, RT_BUF_STORE_GROW, RT_ARG, RT_STRBUF,
       RT_STRBUF_F, RT_MKSTR, RT_SLICE, RT_LOAD, RT_SAVE, RT_FNV1A,
       RT_SYS_MS, RT_SYS_RAND, RT_COS, RT_SIN, RT_EXP, RT_LOG, RT_FMOD, RT_N };

static int64_t rt_buf_load(void *Rp){   /* vm builtin 3, exact */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t idx=R->args[1], stride=R->args[2];
    if(!o){ return 0; }
    int64_t off=idx*stride;
    if(off<0 || off+stride>o->len) return 0;
    int64_t val=0;
    if(stride==1) val=o->bytes[off];
    else if(stride==2){ int16_t x; memcpy(&x,o->bytes+off,2); val=x; }
    else if(stride==4){ int32_t x; memcpy(&x,o->bytes+off,4); val=x; }
    else memcpy(&val,o->bytes+off,8);
    return val;
}
static int64_t rt_buf_store(void *Rp){  /* vm builtin 4, exact */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t idx=R->args[1], stride=R->args[2], val=R->args[3];
    if(!o) return 0;
    int64_t off=idx*stride;
    if(off<0) return 0;
    jobj_setsz(o, off+stride);
    if(stride==1) o->bytes[off]=(uint8_t)(val&0xFF);
    else if(stride==2){ int16_t x=(int16_t)val; memcpy(o->bytes+off,&x,2); }
    else if(stride==4){ int32_t x=(int32_t)val; memcpy(o->bytes+off,&x,4); }
    else memcpy(o->bytes+off,&val,8);
    return 0;
}
static int64_t d2bits(double d){ int64_t b; memcpy(&b,&d,8); return b; }
static double bits2d(int64_t b){ double d; memcpy(&d,&b,8); return d; }
static int64_t rt_buf_load_f(void *Rp){ /* vm builtin 5, exact (8-byte read even for stride<4) */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t idx=R->args[1], stride=R->args[2];
    double d=0.0;
    if(o){ int64_t off=idx*stride;
        if(!(off<0 || off+stride>o->len)){
            if(stride==4){ float x; memcpy(&x,o->bytes+off,4); d=x; }
            else memcpy(&d,o->bytes+off,8); } }
    return d2bits(d);
}
static int64_t rt_buf_store_f(void *Rp){ /* vm builtin 6, exact */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t idx=R->args[1], stride=R->args[2];
    if(!o) return 0;
    double d=bits2d(R->args[3]);
    int64_t off=idx*stride;
    if(off<0) return 0;
    jobj_setsz(o, off+stride);
    if(stride==4){ float x=(float)d; memcpy(o->bytes+off,&x,4); }
    else memcpy(o->bytes+off,&d,8);
    return 0;
}
static int64_t rt_buf_store_f_i(void *Rp){ double d=(double)((JRt*)Rp)->args[3]; ((JRt*)Rp)->args[3]=d2bits(d); return rt_buf_store_f(Rp); }
static int64_t rt_buf_store_grow(void *Rp){ /* fast-path offload: (h, off, stride, rawbits) */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t off=R->args[1], stride=R->args[2], val=R->args[3];
    if(!o) return 0;
    if(off<0) return 0;
    jobj_setsz(o, off+stride);
    if(stride==1) o->bytes[off]=(uint8_t)(val&0xFF);
    else if(stride==2){ int16_t x=(int16_t)val; memcpy(o->bytes+off,&x,2); }
    else if(stride==4){ int32_t x=(int32_t)val; memcpy(o->bytes+off,&x,4); }
    else memcpy(o->bytes+off,&val,8);
    return 0;
}
static int64_t rt_arg(void *Rp){         /* vm builtin 28, exact */
    JRt *R=Rp; int64_t i=R->args[0];
    if(i>=0 && i<R->pargc){
        const char *s=R->pargv[i]; size_t n=strlen(s);
        JObj *o=jobj_new((int64_t)n, JK_STR); memcpy(o->bytes,s,n); return (int64_t)o;
    }
    return (int64_t)jobj_new(0, JK_STR);
}
static int64_t rt_strbuf(void *Rp){      /* vm builtin 27 (object/int operand), exact */
    JRt *R=Rp; JObj *s=jobj_of(R->args[0]);
    if(s){ JObj *n=jobj_new(s->len, JK_BUF); if(s->len) memcpy(n->bytes,s->bytes,(size_t)s->len); return (int64_t)n; }
    char b[64]; snprintf(b,sizeof(b),"%lld",(long long)R->args[0]);
    JObj *n=jobj_new((int64_t)strlen(b), JK_BUF); memcpy(n->bytes,b,strlen(b)); return (int64_t)n;
}
static int64_t rt_strbuf_f(void *Rp){    /* builtin 27 on a float operand (%.6g) */
    char b[64]; snprintf(b,sizeof(b),"%.6g",bits2d(((JRt*)Rp)->args[0]));
    JObj *n=jobj_new((int64_t)strlen(b), JK_BUF); memcpy(n->bytes,b,strlen(b)); return (int64_t)n;
}
static int64_t rt_mkstr(void *Rp){       /* vm builtin 30, exact (JObj kinds unified) */
    JObj *b=jobj_of(((JRt*)Rp)->args[0]);
    if(!b) return 0;
    JObj *n=jobj_new(b->len, JK_STR); if(b->len) memcpy(n->bytes,b->bytes,(size_t)b->len); return (int64_t)n;
}
static int64_t rt_slice(void *Rp){       /* vm builtin 29, exact */
    JRt *R=Rp; JObj *o=jobj_of(R->args[0]); int64_t st=R->args[1], ln=R->args[2];
    if(!o || st<0 || ln<0) return 0;
    JObj *n=jobj_new(0, JK_BUF);
    if(st+ln<=o->len){ jobj_setsz(n,ln); if(ln) memcpy(n->bytes,o->bytes+st,(size_t)ln); }
    return (int64_t)n;
}
static int64_t rt_load(void *Rp){        /* vm builtin 22, exact */
    JObj *p=jobj_of(((JRt*)Rp)->args[0]);
    if(!p) return 0;
    char *path=malloc((size_t)p->len+1); memcpy(path,p->bytes,(size_t)p->len); path[p->len]=0;
    FILE *f=fopen(path,"rb"); free(path);
    if(!f) return 0;
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    JObj *o=jobj_new((int64_t)n, JK_BUF);
    if(n>0 && fread(o->bytes,1,(size_t)n,f)!=(size_t)n){ }
    fclose(f);
    return (int64_t)o;
}
static int64_t rt_save(void *Rp){        /* vm builtin 21, exact */
    JRt *R=Rp; JObj *po=jobj_of(R->args[0]), *bo=jobj_of(R->args[1]);
    if(po && bo){
        char *path=malloc((size_t)po->len+1); memcpy(path,po->bytes,(size_t)po->len); path[po->len]=0;
        FILE *f=fopen(path,"wb");
        if(f){ if(bo->len>0) fwrite(bo->bytes,1,(size_t)bo->len,f); fclose(f); }
        free(path);
    }
    return 0;
}
static int64_t rt_fnv1a(void *Rp){       /* vm builtin 25, exact */
    JObj *b=jobj_of(((JRt*)Rp)->args[0]);
    uint32_t h=2166136261u;
    if(b) for(int64_t i=0;i<b->len;i++){ h^=b->bytes[i]; h*=16777619u; }
    return (int64_t)(uint64_t)h;
}
static int64_t rt_sys_ms(void *Rp){      /* vm builtin 32 */
    (void)Rp; struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
    return (int64_t)ts.tv_sec*1000 + ts.tv_nsec/1000000;
}
static int64_t rt_sys_rand(void *Rp){    /* vm builtin 36 */
    (void)Rp; return (int64_t)(rand()&0x7FFFFFFF);
}
/* Float math builtins use the same raw IEEE-754 stack representation as
   the native float path.  These helpers let the x86 JIT run the full
   visual/audio workload while preserving vm.c's libm semantics. */
static int64_t rt_math_cos(void *Rp){ return d2bits(cos(bits2d(((JRt*)Rp)->args[0]))); }
static int64_t rt_math_sin(void *Rp){ return d2bits(sin(bits2d(((JRt*)Rp)->args[0]))); }
static int64_t rt_math_exp(void *Rp){ return d2bits(exp(bits2d(((JRt*)Rp)->args[0]))); }
static int64_t rt_math_log(void *Rp){
    double x = bits2d(((JRt*)Rp)->args[0]);
    return d2bits(x > 0.0 ? log(x) : -1e300);
}
static int64_t rt_math_fmod(void *Rp){
    JRt *R = Rp;
    return d2bits(fmod(bits2d(R->args[0]), bits2d(R->args[1])));
}

/* ---------------- x86-64 emitter ---------------- */
typedef struct { uint8_t *b; size_t n, cap; } EBuf;
static void eput(EBuf *e, uint8_t c){ if(e->n>=e->cap){ e->cap=e->cap?e->cap*2:8192; e->b=realloc(e->b,e->cap);} e->b[e->n++]=c; }
static void ebytes(EBuf *e, const uint8_t *p, size_t n){ for(size_t i=0;i<n;i++) eput(e,p[i]); }
static void er64(EBuf *e, uint64_t v){ for(int i=0;i<8;i++) eput(e,(uint8_t)(v>>(8*i))); }
static void eimm32(EBuf *e, int32_t v){ for(int i=0;i<4;i++) eput(e,(uint8_t)((uint32_t)v>>(8*i))); }

/* pop -> rax : dec rbx; mov rax,[rdi+rbx*8] */
static void epop_rax(EBuf *e){ eput(e,0x48); eput(e,0xFF); eput(e,0xCB); eput(e,0x48); eput(e,0x8B); eput(e,0x04); eput(e,0xDF); }
/* pop -> r10 */
static void epop_r10(EBuf *e){ eput(e,0x48); eput(e,0xFF); eput(e,0xCB); eput(e,0x4C); eput(e,0x8B); eput(e,0x14); eput(e,0xDF); }
/* swap rax <-> r10.  L1 fix: the old sequence moved via r11, but r11 is
   the LOCALS BASE inside functions — MOD/IDIV/shifts inside a function
   with locals corrupt every later LDLOCAL/STLOCAL.  xchg is 2 bytes,
   touches nothing else. */
static void eswap_rax_r10(EBuf *e){
    eput(e,0x49); eput(e,0x92);                 /* xchg rax, r10 */
}
/* pop -> r11 / push r11 (scratch, e.g. ROT) */
static void epop_r11(EBuf *e){ eput(e,0x48); eput(e,0xFF); eput(e,0xCB); eput(e,0x4C); eput(e,0x8B); eput(e,0x1C); eput(e,0xDF); }
static void epush_r11(EBuf *e){ eput(e,0x4C); eput(e,0x89); eput(e,0x1C); eput(e,0xDF); eput(e,0x48); eput(e,0xFF); eput(e,0xC3); }
/* push rax */
static void epush_rax(EBuf *e){ eput(e,0x48); eput(e,0x89); eput(e,0x04); eput(e,0xDF); eput(e,0x48); eput(e,0xFF); eput(e,0xC3); }
/* push r10 */
static void epush_r10(EBuf *e){ eput(e,0x4C); eput(e,0x89); eput(e,0x14); eput(e,0xDF); eput(e,0x48); eput(e,0xFF); eput(e,0xC3); }
/* OUT (int): value in rax; out[count]=rax; flags[count]=0; count++
   signature: f(rdi=stack, rsi=out, rdx=outn_ptr, rcx=glob, r8=flags) */
static void eout(EBuf *e){
    eput(e,0x49); eput(e,0x89); eput(e,0xC3);                   /* mov r11, rax */
    eput(e,0x48); eput(e,0x8B); eput(e,0x02);                   /* mov rax, [rdx]  (count) */
    eput(e,0x4C); eput(e,0x89); eput(e,0x1C); eput(e,0xC6);     /* mov [rsi+rax*8], r11 */
    eput(e,0x41); eput(e,0xC6); eput(e,0x04); eput(e,0x00); eput(e,0x00); /* mov byte [r8+rax],0 */
    eput(e,0x48); eput(e,0x83); eput(e,0xC0); eput(e,0x01);     /* add rax, 1 */
    eput(e,0x48); eput(e,0x89); eput(e,0x02);                   /* mov [rdx], rax */
}
/* OUT (float): value bits in rax; out[count]=bits; flags[count]=1; count++ */
static void eout_f(EBuf *e){
    eput(e,0x49); eput(e,0x89); eput(e,0xC3);                   /* mov r11, rax */
    eput(e,0x48); eput(e,0x8B); eput(e,0x02);                   /* mov rax, [rdx]  (count) */
    eput(e,0x4C); eput(e,0x89); eput(e,0x1C); eput(e,0xC6);     /* mov [rsi+rax*8], r11 */
    eput(e,0x41); eput(e,0xC6); eput(e,0x04); eput(e,0x00); eput(e,0x01); /* mov byte [r8+rax],1 */
    eput(e,0x48); eput(e,0x83); eput(e,0xC0); eput(e,0x01);     /* add rax, 1 */
    eput(e,0x48); eput(e,0x89); eput(e,0x02);                   /* mov [rdx], rax */
}
/* pop two doubles: xmm1=[sp-1] (bv/top), xmm0=[sp-2] (av), sp-=2 */
static void epop2_xmm(EBuf *e){
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);                   /* dec rbx */
    eput(e,0xF2); eput(e,0x0F); eput(e,0x10); eput(e,0x0C); eput(e,0xDF); /* movsd xmm1,[rdi+rbx*8] */
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);
    eput(e,0xF2); eput(e,0x0F); eput(e,0x10); eput(e,0x04); eput(e,0xDF); /* movsd xmm0,[rdi+rbx*8] */
}
/* pop one double -> xmm0 */
static void epop1_xmm(EBuf *e){
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);
    eput(e,0xF2); eput(e,0x0F); eput(e,0x10); eput(e,0x04); eput(e,0xDF);
}
/* push xmm0 as bits */
static void epush_xmm(EBuf *e){
    eput(e,0x66); eput(e,0x48); eput(e,0x0F); eput(e,0x7E); eput(e,0xC0); /* movq rax, xmm0 */
    eput(e,0x48); eput(e,0x89); eput(e,0x04); eput(e,0xDF);               /* mov [rdi+rbx*8], rax */
    eput(e,0x48); eput(e,0xFF); eput(e,0xC3);                             /* inc rbx */
}
/* convert an int64 bit-pattern in xmm to a double (cvtsi2sd) */
static void econv_xmm0(EBuf *e){
    eput(e,0x66); eput(e,0x48); eput(e,0x0F); eput(e,0x7E); eput(e,0xC0); /* movq rax, xmm0 */
    eput(e,0xF2); eput(e,0x48); eput(e,0x0F); eput(e,0x2A); eput(e,0xC0); /* cvtsi2sd xmm0, rax (REX.W!) */
}
static void econv_xmm1(EBuf *e){
    eput(e,0x66); eput(e,0x48); eput(e,0x0F); eput(e,0x7E); eput(e,0xC8); /* movq rax, xmm1 */
    eput(e,0xF2); eput(e,0x48); eput(e,0x0F); eput(e,0x2A); eput(e,0xC8); /* cvtsi2sd xmm1, rax (REX.W!) */
}
/* float binary op with int->float conversion of the int operand(s) */
static void efloat_bin(EBuf *e, char ta, char tb, const uint8_t *op, size_t n){
    epop2_xmm(e);
    if(ta=='I') econv_xmm0(e);
    if(tb=='I') econv_xmm1(e);
    ebytes(e, op, n); epush_xmm(e);
}
/* float unary op (xmm0):  e.g. sqrtsd  F2 0F 51 C0; converts int->float */
static void efloat_un(EBuf *e, char t, const uint8_t *op, size_t n){
    epop1_xmm(e);
    if(t=='I') econv_xmm0(e);
    ebytes(e, op, n); epush_xmm(e);
}
/* float compare: (xmm1 OP xmm0) via ucomisd; setcc -> al; int operands converted */
static void efloat_cmp(EBuf *e, char ta, char tb, const uint8_t *setcc, size_t n){
    epop2_xmm(e);
    if(ta=='I') econv_xmm0(e);
    if(tb=='I') econv_xmm1(e);
    eput(e,0x66); eput(e,0x0F); eput(e,0x2E); eput(e,0xC1);   /* ucomisd xmm0, xmm1 */
    ebytes(e, setcc, n);
    eput(e,0x0F); eput(e,0xB6); eput(e,0xC0);                 /* movzx eax, al */
    eput(e,0x48); eput(e,0x89); eput(e,0x04); eput(e,0xDF);
    eput(e,0x48); eput(e,0xFF); eput(e,0xC3);
}
/* float negate: xmm0 ^= sign bit */
static void efloat_neg(EBuf *e){
    epop1_xmm(e);
    eput(e,0x48); eput(e,0xB8); er64(e, 0x8000000000000000ULL); /* mov rax, sign */
    eput(e,0x66); eput(e,0x48); eput(e,0x0F); eput(e,0x6E); eput(e,0xC8); /* movq xmm1, rax */
    eput(e,0x66); eput(e,0x0F); eput(e,0x57); eput(e,0xC1);     /* xorpd xmm0, xmm1 */
    epush_xmm(e);
}

/* static type stack for value-type tracking (INT/FLT) */
#define TY_CAP (1<<20)
static char *ty; static size_t tysp;
/* Per-frame local type facts.  The original first-slice JIT treated every
   LDLOCAL as int, which made float locals/parameters silently wrong.  We
   learn declaration/assignment types from STLOCAL and reuse them at later
   LDLOCAL sites; parameters default to int (the source can explicitly
   convert integer parameters to float at the first expression). */
static char *lty; static int lty_n;
static void push_ty(char c){ ty[tysp++]=c; }
static char pop_ty(void){ return ty[--tysp]; }
static char top_ty(void){ return ty[tysp-1]; }

/* binary op: rax = rax OP r10  (pop r10 first) */
static void ebin(EBuf *e, const uint8_t *bytes, size_t n){ epop_r10(e); ebytes(e,bytes,n); }
/* add rax,r10 = 4C 01 D0 ; sub = 4C 29 D0 ; and = 4C 21 D0 ; or = 4C 09 D0 ; xor = 4C 31 D0 ; imul = 4C 0F AF D0 */

/* idiv r10 with rdx saved/restored (cqo uses rdx) */
static void eidiv_mod(EBuf *e, int want_mod){
    /* push rdx (outn ptr) onto the C stack: r11 is the locals base and
       must NOT be clobbered (same class of bug as the S5 port ops) */
    eput(e,0x52);                                      /* push rdx */
    /* cqo */                  eput(e,0x48); eput(e,0x99);
    /* idiv r10 */             eput(e,0x4D); eput(e,0xF7); eput(e,0xFA);
    if(want_mod){ /* rax = rdx (remainder) BEFORE restoring rdx */ eput(e,0x48); eput(e,0x89); eput(e,0xD0); }
    eput(e,0x5A);                                      /* pop rdx */
}

/* shl/shr/sar rax, cl with rcx saved/restored (rcx = glob base) */
static void eshift(EBuf *e, int op){
    /* push rcx */             eput(e,0x51);
    /* mov rcx, r10 */         eput(e,0x4C); eput(e,0x89); eput(e,0xD1);
    if(op==0){ /* shl */       eput(e,0x48); eput(e,0xD3); eput(e,0xE0); }
    else if(op==1){ /* shr (logical) */ eput(e,0x48); eput(e,0xD3); eput(e,0xE8); }
    else { /* sar (arithmetic) */       eput(e,0x48); eput(e,0xD3); eput(e,0xF8); }
    /* pop rcx */              eput(e,0x59);
}

/* setcc helper: pop bv->rax, av->r10; result = (r10 OP rax) = av OP bv.
   cmp r10,rax = 49 39 C2. */
static void ecmp(EBuf *e, int cc){ /* cc: 0 eq,1 ne,2 lt,3 gt,4 le,5 ge */
    epop_rax(e); epop_r10(e);
    eput(e,0x49); eput(e,0x39); eput(e,0xC2);                    /* cmp r10, rax */
    static const uint8_t setcc[6][3] = {
        {0x0F,0x94,0xC0},{0x0F,0x95,0xC0},{0x0F,0x9C,0xC0},
        {0x0F,0x9F,0xC0},{0x0F,0x9E,0xC0},{0x0F,0x9D,0xC0} };
    ebytes(e,setcc[cc],3);
    eput(e,0x0F); eput(e,0xB6); eput(e,0xC0);                    /* movzx eax, al */
}

/* ---- L1 x86-64 builtin lowering ---------------------------------------
   Hot builtins are emitted as inline code with EXACT vm.c semantics;
   cold-but-common ones go through ecall_rt (generic C-helper shim).
   Everything else keeps the historical honest "unsupported" error.     */

/* peek operand stack slot: mov rax/r10, [rdi+rbx*8+disp8] */
static void epeek_rax(EBuf *e, int8_t d){ eput(e,0x48); eput(e,0x8B); eput(e,0x44); eput(e,0xDF); eput(e,(uint8_t)d); }
static void epeek_r10(EBuf *e, int8_t d){ eput(e,0x4C); eput(e,0x8B); eput(e,0x54); eput(e,0xDF); eput(e,(uint8_t)d); }
/* short-branch patch helpers (all within one builtin's emission) */
static size_t ejcc8(EBuf *e, uint8_t cc){ eput(e,cc); eput(e,0); return e->n-1; }
static void epatch8(EBuf *e, size_t off){ e->b[off]=(uint8_t)(e->n-(off+1)); }

/* mov r10, [rcx+imm32]  (rt ptr from the extra glob slot) */
static void ert_r10(EBuf *e){ eput(e,0x4C); eput(e,0x8B); eput(e,0x91); eimm32(e,(int32_t)(nsym*8)); }
/* save all live caller-saved regs (r12 is generated-code-dead, so it is
   the rsp pivot: it survives the helper call), align, call rax, restore */
static void ecall_tail(EBuf *e){
    eput(e,0x57); eput(e,0x56); eput(e,0x52); eput(e,0x51);          /* push rdi rsi rdx rcx */
    eput(e,0x41); eput(e,0x50); eput(e,0x41); eput(e,0x51);          /* push r8 r9 */
    eput(e,0x41); eput(e,0x53); eput(e,0x41); eput(e,0x54);          /* push r11 r12 */
    eput(e,0x4C); eput(e,0x89); eput(e,0xD7);                        /* mov rdi, r10 (rt) */
    eput(e,0x49); eput(e,0x89); eput(e,0xE4);                        /* mov r12, rsp */
    eput(e,0x48); eput(e,0x83); eput(e,0xE4); eput(e,0xF0);          /* and rsp, -16 */
    eput(e,0xFF); eput(e,0xD0);                                      /* call rax */
    eput(e,0x4C); eput(e,0x89); eput(e,0xE4);                        /* mov rsp, r12 */
    eput(e,0x41); eput(e,0x5C); eput(e,0x41); eput(e,0x5B);          /* pop r12 r11 */
    eput(e,0x41); eput(e,0x59); eput(e,0x41); eput(e,0x58);          /* pop r9 r8 */
    eput(e,0x59); eput(e,0x5A); eput(e,0x5E); eput(e,0x5F);          /* pop rcx rdx rsi rdi */
}
/* generic shim: copy nargs args (top-of-stack, deepest = arg0) into
   rt->args, call rt->fn[rtidx], drop npop operand slots, optionally push */
static void ecall_rt(EBuf *e, int rtidx, int nargs, int npop, int pushes){
    ert_r10(e);
    for(int j=0;j<nargs;j++){
        epeek_rax(e,(int8_t)(-8*(nargs-j)));
        eput(e,0x49); eput(e,0x89); eput(e,0x82); eimm32(e,(int32_t)(RT_ARG_BASE+8*j)); /* mov [r10+args+j],rax */
    }
    /* disp32 is intentional: the extended math helpers live at
       indices 16..19, whose byte offsets do not fit a signed disp8. */
    eput(e,0x49); eput(e,0x8B); eput(e,0x82); eimm32(e,8*rtidx);   /* mov rax,[r10+8*rtidx] */
    ecall_tail(e);
    if(npop){ eput(e,0x48); eput(e,0x83); eput(e,0xEB); eput(e,(uint8_t)npop); } /* sub rbx,npop */
    if(pushes) epush_rax(e);
}
/* constant stride of the just-pushed operand (PUSHI / int CONST), else -1 */
/* constant stride of a just-pushed operand whose emitting instruction sits
   at .tbc index pi (loads: pc-1; stores: pc-2, since [h idx K val] pushes K
   before val).  Any other single-instruction expression shape conservatively
   misses the fast path and takes the exact C helper. */
static int jit_stride_const(int pi){
    if(pi<0) return -1;
    if(co_op[pi]==240){ int v=co_a[pi]; return (v==1||v==2||v==4||v==8)?v:-1; }
    if(co_op[pi]==0 && cp_t[co_a[pi]]==0){ int64_t v=cp_i[co_a[pi]];
        return (v==1||v==2||v==4||v==8)?(int)v:-1; }
    return -1;
}
/* pi pushes exactly one operand slot consuming none (a pure producer).
   The store fast path requires this of the val instruction: only then is
   pc-2 provably the stride push rather than the middle of a longer val
   expression (e.g. `$i*3+1' = ILOAD PUSHI mul PUSHI add — pc-2 = PUSHI 1,
   which must NOT be read as a stride). */
static int jit_pure_push(int pi){
    if(pi<0) return 0;
    int o=co_op[pi];
    return o==240 || o==0 || o==54 || o==40 || o==59;
}
/* buf_load with constant stride k: [h idx K] -> val.  Exact vm bounds:
   off<0 or off+stride>len -> 0 (signed test/branch pair mirrors int64) */
static void ebufload_k(EBuf *e, int k){
    epop_r10(e);                                    /* K (dead) */
    epop_rax(e);                                    /* idx */
    epeek_r10(e,-8);                                /* h */
    eput(e,0x4D); eput(e,0x85); eput(e,0xD2);       /* test r10,r10 */
    size_t jz1=ejcc8(e,0x74);                       /* h==0 -> 0 */
    eput(e,0x4D); eput(e,0x8B); eput(e,0x12);       /* mov r10,[r10]  len */
    eput(e,0x49); eput(e,0x83); eput(e,0xEA); eput(e,(uint8_t)k); /* sub r10,k */
    if(k>1){ eput(e,0x48); eput(e,0xC1); eput(e,0xE0); eput(e,(uint8_t)(k==2?1:k==4?2:3)); }  /* shl rax,log2k */
    eput(e,0x48); eput(e,0x85); eput(e,0xC0);       /* test rax,rax */
    size_t js1=ejcc8(e,0x78);                       /* off<0 -> 0 */
    eput(e,0x4C); eput(e,0x39); eput(e,0xD0);       /* cmp rax,r10 */
    size_t jg1=ejcc8(e,0x7F);                       /* off>len-k -> 0 */
    epeek_r10(e,-8);                                /* h */
    eput(e,0x4D); eput(e,0x8B); eput(e,0x52); eput(e,0x10); /* mov r10,[r10+16] bytes */
    /* SIB base 010 is [rdx+rax]; REX.B extends it to r10 — bytes base. */
    if(k==1){ eput(e,0x41); eput(e,0x0F); eput(e,0xB6); eput(e,0x04); eput(e,0x02); }        /* movzx eax,byte[r10+rax] */
    else if(k==2){ eput(e,0x49); eput(e,0x0F); eput(e,0xBF); eput(e,0x04); eput(e,0x02); } /* movsx rax,word[r10+rax] */
    else if(k==4){ eput(e,0x49); eput(e,0x63); eput(e,0x04); eput(e,0x02); }   /* movsxd rax,dword[r10+rax] */
    else { eput(e,0x49); eput(e,0x8B); eput(e,0x04); eput(e,0x02); }           /* mov rax,[r10+rax] */
    size_t je=ejcc8(e,0xEB);
    epatch8(e,jz1); epatch8(e,js1); epatch8(e,jg1);
    eput(e,0x31); eput(e,0xC0);                     /* xor eax,eax */
    epatch8(e,je);
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);       /* dec rbx (consume h) */
    epush_rax(e);
}
/* buf_load_f with constant stride k (k==4 float cvt, k==8 movsd) */
static void ebufload_fk(EBuf *e, int k){
    epop_r10(e); epop_rax(e);
    epeek_r10(e,-8);
    eput(e,0x4D); eput(e,0x85); eput(e,0xD2);
    size_t jz1=ejcc8(e,0x74);
    eput(e,0x4D); eput(e,0x8B); eput(e,0x12);
    eput(e,0x49); eput(e,0x83); eput(e,0xEA); eput(e,(uint8_t)k);
    if(k>1){ eput(e,0x48); eput(e,0xC1); eput(e,0xE0); eput(e,(uint8_t)(k==4?2:3)); }
    eput(e,0x48); eput(e,0x85); eput(e,0xC0);
    size_t js1=ejcc8(e,0x78);
    eput(e,0x4C); eput(e,0x39); eput(e,0xD0);
    size_t jg1=ejcc8(e,0x7F);
    epeek_r10(e,-8);
    eput(e,0x4D); eput(e,0x8B); eput(e,0x52); eput(e,0x10);
    if(k==8){ eput(e,0xF2); eput(e,0x41); eput(e,0x0F); eput(e,0x10); eput(e,0x04); eput(e,0x02); } /* movsd xmm0,[r10+rax] */
    else { eput(e,0xF3); eput(e,0x41); eput(e,0x0F); eput(e,0x10); eput(e,0x04); eput(e,0x02);      /* movss xmm0,[r10+rax] */
           eput(e,0xF3); eput(e,0x0F); eput(e,0x5A); eput(e,0xC0); }                          /* cvtss2sd xmm0,xmm0 (F3!) */
    size_t je=ejcc8(e,0xEB);
    epatch8(e,jz1); epatch8(e,js1); epatch8(e,jg1);
    eput(e,0x66); eput(e,0x0F); eput(e,0xEF); eput(e,0xC0);   /* pxor xmm0,xmm0 */
    epatch8(e,je);
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);
    epush_xmm(e);
}
/* buf_store[/f] with constant stride k: [h idx K val] -> (no result).
   In-range: single scaled store; out-of-range/grow: rt_buf_store_grow
   helper on the byte offset (bit-exact vm tail incl. growth & no-ops).
   is_f selects the _f builtin; tv is the static type of the val operand
   ('I' -> int64 that vm first converts to double). */
static void ebufstore_k(EBuf *e, int k, int is_f, char tv){
    epop_r10(e);                                    /* val (bits) */
    if(!is_f && tv=='F'){
        /* vm builtin 4 casts a float value to int64 before storing raw
           bytes; the JIT stack carries float values as IEEE-754 bits. */
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x6E); eput(e,0xC2); /* movq xmm0,r10 */
        eput(e,0xF2); eput(e,0x4C); eput(e,0x0F); eput(e,0x2C); eput(e,0xD0); /* cvttsd2si r10,xmm0 */
    }
    if(is_f && tv=='I'){
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x6E); eput(e,0xC2); /* movq xmm0,r10 */
        eput(e,0xF2); eput(e,0x49); eput(e,0x0F); eput(e,0x2A); eput(e,0xC2); /* cvtsi2sd xmm0,r10 */
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x7E); eput(e,0xC2); /* movq r10,xmm0 */
    }
    if(is_f && k==4){
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x6E); eput(e,0xC2); /* movq xmm0,r10 */
        eput(e,0xF2); eput(e,0x0F); eput(e,0x5A); eput(e,0xC0);              /* cvtsd2ss xmm0,xmm0 */
        eput(e,0x66); eput(e,0x41); eput(e,0x0F); eput(e,0x7E); eput(e,0xC2); /* movd r10d,xmm0 */
    }
    eput(e,0x41); eput(e,0x52);                     /* push r10 (C: val) */
    epop_r10(e);                                    /* K (dead) */
    epop_rax(e);                                    /* idx */
    if(k>1){ eput(e,0x48); eput(e,0xC1); eput(e,0xE0); eput(e,(uint8_t)(k==2?1:k==4?2:3)); } /* off */
    eput(e,0x48); eput(e,0x85); eput(e,0xC0);       /* test rax,rax */
    size_t js=ejcc8(e,0x78);                        /* off<0 -> vm no-op */
    eput(e,0x50);                                   /* push rax (C: val off) */
    epeek_r10(e,-8);                                /* h */
    eput(e,0x4D); eput(e,0x85); eput(e,0xD2);
    size_t jz=ejcc8(e,0x74);                        /* h==0 -> no-op */
    eput(e,0x4D); eput(e,0x8B); eput(e,0x12);       /* mov r10,[r10]  len */
    eput(e,0x49); eput(e,0x83); eput(e,0xEA); eput(e,(uint8_t)k); /* len-k */
    eput(e,0x4C); eput(e,0x39); eput(e,0xD0);       /* cmp rax,r10 */
    size_t jg=ejcc8(e,0x7F);                        /* grow */
    /* in range: dst = bytes + off */
    eput(e,0x4C); eput(e,0x8B); eput(e,0x14); eput(e,0x24);  /* mov r10,[rsp] off */
    epeek_rax(e,-8);                                /* h */
    eput(e,0x48); eput(e,0x8B); eput(e,0x40); eput(e,0x10);  /* mov rax,[rax+16] bytes */
    eput(e,0x4C); eput(e,0x01); eput(e,0xD0);       /* add rax,r10 */
    eput(e,0x41); eput(e,0x5A);                     /* pop r10 (off) */
    eput(e,0x41); eput(e,0x5A);                     /* pop r10 (val) */
    if(k==1){ eput(e,0x44); eput(e,0x88); eput(e,0x10); }              /* mov [rax],r10b */
    else if(k==2){ eput(e,0x66); eput(e,0x44); eput(e,0x89); eput(e,0x10); } /* mov [rax],r10w */
    else if(k==4){ eput(e,0x44); eput(e,0x89); eput(e,0x10); }         /* mov [rax],r10d */
    else { eput(e,0x4C); eput(e,0x89); eput(e,0x10); }                 /* mov [rax],r10 */
    size_t jdone=ejcc8(e,0xEB);
    /* grow path: C stack holds [val][off]; helper(h, off, k, val) */
    epatch8(e,jg);
    eput(e,0x41); eput(e,0x5A);                     /* pop r10 (off) */
    eput(e,0x48); eput(e,0x8B); eput(e,0x81); eimm32(e,(int32_t)(nsym*8)); /* mov rax,[rcx+nsym*8] */
    eput(e,0x4C); eput(e,0x89); eput(e,0x90); eimm32(e,RT_ARG_BASE+8);   /* mov [rax+arg1],r10  off */
    epeek_r10(e,-8);                                /* h */
    eput(e,0x4C); eput(e,0x89); eput(e,0x90); eimm32(e,RT_ARG_BASE);   /* mov [rax+arg0],r10  h */
    eput(e,0x48); eput(e,0xC7); eput(e,0x80); eimm32(e,RT_ARG_BASE+16); eimm32(e,k); /* mov qword [rax+arg2],k */
    eput(e,0x4C); eput(e,0x8B); eput(e,0x14); eput(e,0x24);    /* mov r10,[rsp] val */
    eput(e,0x4C); eput(e,0x89); eput(e,0x90); eimm32(e,RT_ARG_BASE+24);   /* mov [rax+arg3],r10  val */
    eput(e,0x41); eput(e,0x5A);                     /* pop r10 (drop val slot) */
    eput(e,0x49); eput(e,0x89); eput(e,0xC2);       /* mov r10,rax (rt base) */
    eput(e,0x49); eput(e,0x8B); eput(e,0x42); eput(e,(uint8_t)(8*RT_BUF_STORE_GROW)); /* mov rax,[r10+d8] */
    ecall_tail(e);
    size_t jgdone=ejcc8(e,0xEB);
    epatch8(e,js);
    eput(e,0x48); eput(e,0x83); eput(e,0xC4); eput(e,0x08);    /* add rsp,8 (drop val) */
    size_t j8=ejcc8(e,0xEB);
    epatch8(e,jz);
    eput(e,0x48); eput(e,0x83); eput(e,0xC4); eput(e,0x10);    /* add rsp,16 */
    epatch8(e,jdone); epatch8(e,jgdone); epatch8(e,j8);
    eput(e,0x48); eput(e,0xFF); eput(e,0xCB);       /* dec rbx (consume h) */
}

/* len (10): null(0) -> 0 else [h].len — inline */
static void elen(EBuf *e){
    epop_rax(e);
    eput(e,0x48); eput(e,0x85); eput(e,0xC0);       /* test rax,rax */
    size_t jz=ejcc8(e,0x74);
    eput(e,0x48); eput(e,0x8B); eput(e,0x00);       /* mov rax,[rax] */
    size_t je=ejcc8(e,0xEB);
    epatch8(e,jz);
    eput(e,0x31); eput(e,0xC0);                     /* xor eax,eax */
    epatch8(e,je);
    epush_rax(e);
}
static void eabs_i(EBuf *e){   /* int abs: exact vm (INT64_MIN wraps) */
    epop_rax(e);
    eput(e,0x49); eput(e,0x89); eput(e,0xC2);       /* mov r10,rax */
    eput(e,0x49); eput(e,0xF7); eput(e,0xDA);       /* neg r10 */
    eput(e,0x48); eput(e,0x85); eput(e,0xC0);       /* test rax,rax */
    eput(e,0x49); eput(e,0x0F); eput(e,0x48); eput(e,0xC2); /* cmovs rax,r10 */
    epush_rax(e);
}
static void eabs_f(EBuf *e){   /* float abs via mask (vm: fabs) */
    epop1_xmm(e);
    eput(e,0x48); eput(e,0xB8); er64(e,0x7FFFFFFFFFFFFFFFULL); /* mov rax,mask */
    eput(e,0x66); eput(e,0x48); eput(e,0x0F); eput(e,0x6E); eput(e,0xC8); /* movq xmm1,rax */
    eput(e,0x66); eput(e,0x0F); eput(e,0x54); eput(e,0xC1);   /* andpd xmm0,xmm1 */
    epush_xmm(e);
}
/* min/max (same-typed operands only — vm keeps the winner's tag) */
static void eminmax(EBuf *e, int is_max, char t){
    epop_r10(e);                                    /* b */
    epop_rax(e);                                    /* a */
    if(t=='I'){
        eput(e,0x4C); eput(e,0x39); eput(e,0xD0);   /* cmp rax,r10 */
        /* min: a>=b -> b (cmovge); max: a<=b -> b (cmovle) */
        eput(e,0x49); eput(e,0x0F); eput(e,is_max?0x4E:0x4D); eput(e,0xC2);
    } else {
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x6E); eput(e,0xC2); /* movq xmm0,rax */
        eput(e,0x66); eput(e,0x49); eput(e,0x0F); eput(e,0x6E); eput(e,0xCA); /* movq xmm1,r10 */
        eput(e,0x66); eput(e,0x0F); eput(e,0x2E); eput(e,0xC1);   /* ucomisd xmm0,xmm1 */
        /* min: CF=0 (a>=b) -> b (cmovnc); max: CF=1 (a<b) -> b (cmovc) */
        eput(e,0x49); eput(e,0x0F); eput(e,is_max?0x42:0x43); eput(e,0xC2);
    }
    epush_rax(e);
}
/* clamp(v,lo,hi) int-only (both comparisons signed, vm's v_num path) */
static void eclamp_i(EBuf *e){
    epop_r10(e);                                    /* hi */
    epop_rax(e);                                    /* lo */
    eput(e,0x50);                                   /* push rax (lo) */
    epop_rax(e);                                    /* v */
    eput(e,0x48); eput(e,0x3B); eput(e,0x04); eput(e,0x24); /* cmp rax,[rsp] */
    eput(e,0x48); eput(e,0x0F); eput(e,0x4C); eput(e,0x04); eput(e,0x24); /* cmovl rax,[rsp] */
    eput(e,0x4C); eput(e,0x39); eput(e,0xD0);       /* cmp rax,r10 */
    eput(e,0x49); eput(e,0x0F); eput(e,0x4F); eput(e,0xC2); /* cmovg rax,r10 */
    eput(e,0x48); eput(e,0x83); eput(e,0xC4); eput(e,0x08); /* add rsp,8 */
    epush_rax(e);
}

/* dispatcher: bid -> native emission; 0 = unsupported (caller errors) */
static int emit_builtin_x86(EBuf *code, int bid, int pc){
    switch(bid){
    case 3: { pop_ty(); pop_ty(); pop_ty();
        int k=jit_stride_const(pc-1);
        if(k>0) ebufload_k(code,k); else ecall_rt(code,RT_BUF_LOAD,3,3,1);
        push_ty('I'); return 1; }
    case 5: { pop_ty(); pop_ty(); pop_ty();
        int k=jit_stride_const(pc-1);
        if(k==4||k==8) ebufload_fk(code,k); else ecall_rt(code,RT_BUF_LOAD_F,3,3,1);
        push_ty('F'); return 1; }
    case 4: { char tv=top_ty(); pop_ty(); pop_ty(); pop_ty(); pop_ty();
        int k = jit_pure_push(pc-1) ? jit_stride_const(pc-2) : -1;
        if(k>0) ebufstore_k(code,k,0,tv);
        else {
            if(tv=='F'){
                /* normalize the top value to the int64 representation
                   expected by the generic vm-accurate buf_store helper. */
                epop_r10(code);
                eput(code,0x66); eput(code,0x49); eput(code,0x0F); eput(code,0x6E); eput(code,0xC2);
                eput(code,0xF2); eput(code,0x4C); eput(code,0x0F); eput(code,0x2C); eput(code,0xD0);
                epush_r10(code);
            }
            ecall_rt(code,RT_BUF_STORE,4,4,0);
        }
        return 1; }
    case 6: { char tv=top_ty(); pop_ty(); pop_ty(); pop_ty(); pop_ty();
        int k = jit_pure_push(pc-1) ? jit_stride_const(pc-2) : -1;
        if(k==4||k==8) ebufstore_k(code,k,1,tv);
        else ecall_rt(code, tv=='I'?RT_BUF_STORE_F_I:RT_BUF_STORE_F,4,4,0);
        return 1; }
    case 10: pop_ty(); elen(code); push_ty('I'); return 1;
    case 11: { char t=top_ty(); pop_ty();
        if(t=='F') eabs_f(code); else eabs_i(code);
        push_ty(t); return 1; }
    case 12: case 13: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
        if(ta!=tb) return 0;                 /* mixed: vm tag semantics, stays interpreted */
        eminmax(code, bid==13, ta); push_ty(ta); return 1; }
    case 14: { if(tysp<3 || ty[tysp-1]!='I' || ty[tysp-2]!='I' || ty[tysp-3]!='I') return 0;
        pop_ty(); pop_ty(); pop_ty(); eclamp_i(code); push_ty('I'); return 1; }
    case 26: { char t=top_ty(); pop_ty(); push_ty(t=='F'?'I':'F'); return 1; }  /* f64bits: tag flip only */
    case 21: pop_ty(); pop_ty(); ecall_rt(code,RT_SAVE,2,2,0); return 1;
    case 22: pop_ty(); ecall_rt(code,RT_LOAD,1,1,1); push_ty('I'); return 1;
    case 25: pop_ty(); ecall_rt(code,RT_FNV1A,1,1,1); push_ty('I'); return 1;
    case 27: { char t=top_ty(); pop_ty();
        ecall_rt(code, t=='F'?RT_STRBUF_F:RT_STRBUF,1,1,1); push_ty('I'); return 1; }
    case 28: pop_ty(); ecall_rt(code,RT_ARG,1,1,1); push_ty('I'); return 1;
    case 29: pop_ty(); pop_ty(); pop_ty(); ecall_rt(code,RT_SLICE,3,3,1); push_ty('I'); return 1;
    case 30: pop_ty(); ecall_rt(code,RT_MKSTR,1,1,1); push_ty('I'); return 1;
    case 32: ecall_rt(code,RT_SYS_MS,0,0,1); push_ty('I'); return 1;
    case 36: ecall_rt(code,RT_SYS_RAND,0,0,1); push_ty('I'); return 1;
    case 34: case 35: case 42: case 43: {
        if(top_ty()!='F') return 0;
        int rt = bid==34 ? RT_COS : bid==35 ? RT_SIN : bid==42 ? RT_EXP : RT_LOG;
        pop_ty();
        ecall_rt(code,rt,1,1,1);
        push_ty('F');
        return 1;
    }
    }
    return 0;
}

/* ---------------- fixups ---------------- *//* ---------------- fixups ---------------- */
typedef struct { size_t off; int target; } Fixup;
static Fixup *fix; static int nfix, fixcap;
static void addfix(size_t off, int t){ if(nfix>=fixcap){ fixcap=fixcap?fixcap*2:256; fix=realloc(fix,(size_t)fixcap*sizeof(Fixup));} fix[nfix].off=off; fix[nfix].target=t; nfix++; }
typedef struct { size_t off; int target; } CFixup;
static CFixup *cfix; static int ncfix, cfixcap;
static void addcfix(size_t off, int t){ if(ncfix>=cfixcap){ cfixcap=cfixcap?cfixcap*2:256; cfix=realloc(cfix,(size_t)cfixcap*sizeof(CFixup));} cfix[ncfix].off=off; cfix[ncfix].target=t; ncfix++; }
static size_t *instr_off;
static int *fn_of_instr;   /* which function encloses each instruction (-1 = top level) */

static int glob_slot(int64_t addr){
    for(int i=0;i<nsym;i++) if(sym_addr[i]==addr) return i;
    return -1;
}

static int jit_compile(EBuf *code){
    instr_off=calloc((size_t)ninstr,sizeof(size_t));
    fn_of_instr=malloc((size_t)ninstr*sizeof(int));
    { int cur=-1, fi=0;
      /* function ranges are contiguous: fn_cs[fid] .. next function start or top-level */
      for(int i=0;i<ninstr;i++){
          while(fi<nfunc && fn_cs[fi]==i){ cur=fi; fi++; }
          fn_of_instr[i]=cur;
      } }
    /* NOTE: the .tbc symbol section carries the self-hosted compiler's own
       globals too (incl. set<>/data<> ones the USER program never touches).
       vm.c materializes them and moves on; the JIT does the same and only
       rejects a set/data slot if user code actually reads/writes it
       (lazy honesty: see cases 40/41). */
    nfix=0; ncfix=0;
    /* prologue: push rbp; mov rbp,rsp; push rbx; sub rsp,6144; lea r11,[rsp];
       lea r9,[rsp+6144]; xor ebx,ebx.
       rbx is the generated code's operand-stack index AND a callee-saved
       SysV register: it MUST be restored before returning to techbin-run's
       main (its print loop keeps state there — clobbering it silently ate
       float OUT lines). */
    eput(code,0x55);
    eput(code,0x48); eput(code,0x89); eput(code,0xE5);
    eput(code,0x53);                                              /* push rbx */
    eput(code,0x48); eput(code,0x81); eput(code,0xEC); eimm32(code,6144);
    eput(code,0x4C); eput(code,0x8D); eput(code,0x1C); eput(code,0x24);          /* lea r11,[rsp] */
    eput(code,0x4C); eput(code,0x8D); eput(code,0x8C); eput(code,0x24); eimm32(code,6144); /* lea r9,[rsp+6144] */
    eput(code,0x31); eput(code,0xDB);
    ty = malloc(TY_CAP); tysp = 0;
    lty_n = 512;
    lty = calloc((size_t)lty_n, 1);
    memset(lty, 'I', (size_t)lty_n);
    for(int i=0;i<ninstr;i++){
        int op=co_op[i], a=co_a[i];
        /* function entry prologue: only when this instruction is a function body start
           and we are NOT in the top-level stream that jumps over it (the JMP over is
           emitted at the FUNC statement position, before fn_cs) */
        int is_fn_start = (fn_of_instr[i]>=0 && (i==0 || fn_of_instr[i-1]!=fn_of_instr[i]) && i!=0);
        instr_off[i]=code->n;   /* function entry offset OR instruction start (once) */

        if(is_fn_start){
            int fid=fn_of_instr[i];
            int fr = fn_nl[fid]*8 + 2048;
            tysp = 0;   /* functions are independent frames: reset the type stack */
            free(lty);
            lty_n = fn_nl[fid] > 0 ? fn_nl[fid] : 1;
            lty = calloc((size_t)lty_n, 1);
            memset(lty, 'I', (size_t)lty_n);
            eput(code,0x55);                                              /* push rbp */
            eput(code,0x48); eput(code,0x89); eput(code,0xE5);            /* mov rbp,rsp */
            eput(code,0x41); eput(code,0x53);                             /* push r11 (locals base) */
            eput(code,0x41); eput(code,0x51);                             /* push r9  (loop-stack base) */
            eput(code,0x48); eput(code,0x81); eput(code,0xEC); eimm32(code,fr); /* sub rsp,fr */
            eput(code,0x4C); eput(code,0x8D); eput(code,0x1C); eput(code,0x24);  /* lea r11,[rsp] */
            eput(code,0x4C); eput(code,0x8D); eput(code,0x8C); eput(code,0x24); eimm32(code,fr); /* lea r9,[rsp+fr] */
            /* copy argc args: arg i at stack[rbx-argc+i] -> locals[i] */
            for(int ai=0; ai<fn_ac[fid]; ai++){
                eput(code,0x48); eput(code,0x89); eput(code,0xD8);        /* mov rax,rbx */
                eput(code,0x48); eput(code,0x83); eput(code,0xE8); eput(code,(uint8_t)(fn_ac[fid]-ai)); /* sub rax, argc-ai */
                eput(code,0x48); eput(code,0x8B); eput(code,0x04); eput(code,0xC7); /* mov rax,[rdi+rax*8] */
                eput(code,0x49); eput(code,0x89); eput(code,0x83); eimm32(code,(int32_t)(ai*8)); /* mov [r11+ai*8],rax */
            }
            eput(code,0x48); eput(code,0x83); eput(code,0xEB); eput(code,(uint8_t)fn_ac[fid]); /* sub rbx, argc */
            /* fall through: the instruction at fn_cs is the FIRST BODY INSTRUCTION
               and must still be emitted after the prologue */
        }
        switch(op){
            case 240: { /* PUSHI */
                eput(code,0x48); eput(code,0xB8); er64(code,(uint64_t)(int64_t)a);
                epush_rax(code); push_ty('I'); break; }
            case 0: { /* CONST */
                if(cp_t[a]==0){ eput(code,0x48); eput(code,0xB8); er64(code,(uint64_t)cp_i[a]); epush_rax(code); push_ty('I'); break; }
                if(cp_t[a]==1){ uint64_t bits; memcpy(&bits,&cp_f[a],8); eput(code,0x48); eput(code,0xB8); er64(code,bits); epush_rax(code); push_ty('F'); break; }
                if(cp_t[a]==2){ /* L1 string const: runner materializes; load rt->strtab[a] */
                    eput(code,0x48); eput(code,0x8B); eput(code,0x81); eimm32(code,(int32_t)(nsym*8));  /* mov rax,[rcx+nsym*8] */
                    eput(code,0x48); eput(code,0x8B); eput(code,0x80); eimm32(code,RT_STRTAB_OFF);              /* mov rax,[rax+strtab] */
                    eput(code,0x48); eput(code,0x8B); eput(code,0x80); eimm32(code,(int32_t)(a*8));   /* mov rax,[rax+a*8] */
                    epush_rax(code); push_ty('I'); break; }
                if(cp_t[a]==3){ eput(code,0x31); eput(code,0xC0); epush_rax(code); push_ty('I'); break; }  /* null */
                fprintf(stderr,"techbin: const tag %d unsupported at instr %d\n",cp_t[a],i); return 0; }
            case 1: case 6: epop_rax(code); pop_ty(); break;                /* DROP */
            case 2: { char t=top_ty(); epop_rax(code); epush_rax(code); epush_rax(code); push_ty(t); push_ty(t); break; }/* DUP */
            case 3: { /* SWAP */
                char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                epop_rax(code); epop_r10(code); epush_rax(code); epush_r10(code);
                push_ty(tb); push_ty(ta); break; }
            case 4: { /* ROT: [x y z] -> [y z x].
                         L1 fix: r11 is the locals base, never scratch;
                         use the C stack for the third value instead. */
                char tz=top_ty(); pop_ty(); char tyy=top_ty(); pop_ty(); char tx=top_ty(); pop_ty();
                epop_rax(code);                 /* z */
                epop_r10(code);                 /* y */
                eput(code,0x50);                /* push rax (z) */
                epop_rax(code);                 /* x */
                epush_r10(code);                /* y */
                eput(code,0x41); eput(code,0x5A); /* pop r10 (z) */
                epush_r10(code);                /* z */
                epush_rax(code);                /* x */
                push_ty(tyy); push_ty(tz); push_ty(tx); break; }
            case 8:  { /* add */
                char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0xF2,0x0F,0x58,0xC1}; efloat_bin(code,ta,tb,o,4); push_ty('F'); }
                else { epop_rax(code); epop_r10(code); eput(code,0x4C); eput(code,0x01); eput(code,0xD0); epush_rax(code); push_ty('I'); }
                break; }
            case 9:  { /* sub */
                char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0xF2,0x0F,0x5C,0xC1}; efloat_bin(code,ta,tb,o,4); push_ty('F'); }
                else { epop_rax(code); epop_r10(code); eput(code,0x4C); eput(code,0x29); eput(code,0xD0); eput(code,0x48); eput(code,0xF7); eput(code,0xD8); epush_rax(code); push_ty('I'); }
                break; }
            case 10: { /* mul */
                char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0xF2,0x0F,0x59,0xC1}; efloat_bin(code,ta,tb,o,4); push_ty('F'); }
                else { epop_rax(code); epop_r10(code); eput(code,0x49); eput(code,0x0F); eput(code,0xAF); eput(code,0xC2); epush_rax(code); push_ty('I'); }
                break; }
            case 11: { /* float div — always converts to double */
                char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                static const uint8_t o[]={0xF2,0x0F,0x5E,0xC1};
                efloat_bin(code, ta=='F'?'F':'I', tb=='F'?'F':'I', o,4); push_ty('F'); break; }
            case 12: { /* MOD: vm uses fmod whenever either operand is float. */
                char tb = top_ty(); pop_ty();
                char ta = top_ty(); pop_ty();
                if(ta=='F' && tb=='F') {
                    ecall_rt(code, RT_FMOD, 2, 2, 1);
                    push_ty('F');
                } else {
                    epop_rax(code); epop_r10(code); eswap_rax_r10(code);
                    eidiv_mod(code,1); epush_rax(code); push_ty('I');
                }
                break; }
            case 56: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eswap_rax_r10(code); eidiv_mod(code,0); epush_rax(code); push_ty('I'); break;  /* IDIV */
            case 14: { /* sqrt */
                char t=top_ty(); pop_ty();
                static const uint8_t o[]={0xF2,0x0F,0x51,0xC0}; efloat_un(code,t,o,4); push_ty('F'); break; }
            case 15: { /* neg */
                char t=top_ty(); pop_ty();
                if(t=='F'){ efloat_neg(code); push_ty('F'); }
                else { epop_rax(code); eput(code,0x48); eput(code,0xF7); eput(code,0xD8); epush_rax(code); push_ty('I'); }
                break; }
            case 16: epop_rax(code); eput(code,0x48); eput(code,0xFF); eput(code,0xC0); epush_rax(code); push_ty('I'); break;  /* inc */
            case 17: epop_rax(code); eput(code,0x48); eput(code,0xFF); eput(code,0xC8); epush_rax(code); push_ty('I'); break;  /* dec */
            case 18: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eput(code,0x4C); eput(code,0x21); eput(code,0xD0); epush_rax(code); push_ty('I'); break;  /* and */
            case 19: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eput(code,0x4C); eput(code,0x09); eput(code,0xD0); epush_rax(code); push_ty('I'); break;  /* or */
            case 20: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eput(code,0x4C); eput(code,0x31); eput(code,0xD0); epush_rax(code); push_ty('I'); break;  /* xor */
            case 22: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eswap_rax_r10(code); eshift(code,0); epush_rax(code); push_ty('I'); break;  /* shl */
            case 23: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eswap_rax_r10(code); eshift(code,1); epush_rax(code); push_ty('I'); break;  /* shr */
            case 24: pop_ty(); pop_ty(); epop_rax(code); epop_r10(code); eswap_rax_r10(code); eshift(code,2); epush_rax(code); push_ty('I'); break;  /* sar */
            case 55: pop_ty(); epop_rax(code); eput(code,0x48); eput(code,0xF7); eput(code,0xD0); epush_rax(code); push_ty('I'); break;  /* not */
            case 26: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x94,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,0); epush_rax(code); }
                push_ty('I'); break; }
            case 27: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x95,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,1); epush_rax(code); }
                push_ty('I'); break; }
            case 28: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x92,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,2); epush_rax(code); }
                push_ty('I'); break; }
            case 29: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x97,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,3); epush_rax(code); }
                push_ty('I'); break; }
            case 30: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x96,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,4); epush_rax(code); }
                push_ty('I'); break; }
            case 31: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ static const uint8_t o[]={0x0F,0x93,0xC0}; efloat_cmp(code,ta,tb,o,3); }
                else { ecmp(code,5); epush_rax(code); }
                push_ty('I'); break; }
            case 57: { /* LAND */
                pop_ty(); pop_ty();
                epop_rax(code); epop_r10(code);
                /* rax = (r10 != 0 && rax != 0) */
                eput(code,0x48); eput(code,0x85); eput(code,0xC0);            /* test rax,rax */
                eput(code,0x0F); eput(code,0x95); eput(code,0xC0);            /* setne al */
                eput(code,0x0F); eput(code,0xB6); eput(code,0xC0);            /* movzx eax,al */
                eput(code,0x4D); eput(code,0x85); eput(code,0xD2);            /* test r10,r10 */
                eput(code,0x41); eput(code,0x0F); eput(code,0x95); eput(code,0xC2); /* setne r10b */
                eput(code,0x45); eput(code,0x0F); eput(code,0xB6); eput(code,0xD2); /* movzx r10d,r10b */
                eput(code,0x44); eput(code,0x21); eput(code,0xD0);            /* and eax,r10d */
                epush_rax(code);
                break; }
            case 58: { /* LOR */
                pop_ty(); pop_ty();
                epop_rax(code); epop_r10(code);
                eput(code,0x48); eput(code,0x85); eput(code,0xC0);
                eput(code,0x0F); eput(code,0x95); eput(code,0xC0);
                eput(code,0x0F); eput(code,0xB6); eput(code,0xC0);
                eput(code,0x4D); eput(code,0x85); eput(code,0xD2);
                eput(code,0x41); eput(code,0x0F); eput(code,0x95); eput(code,0xC2);
                eput(code,0x45); eput(code,0x0F); eput(code,0xB6); eput(code,0xD2);
                eput(code,0x44); eput(code,0x09); eput(code,0xD0);            /* or eax,r10d */
                epush_rax(code);
                break; }
            case 21: /* NOT: rax = (rax==0) */
                pop_ty();
                epop_rax(code);
                eput(code,0x48); eput(code,0x85); eput(code,0xC0);
                eput(code,0x0F); eput(code,0x94); eput(code,0xC0);
                eput(code,0x0F); eput(code,0xB6); eput(code,0xC0);
                epush_rax(code);
                break;
            case 32: eput(code,0xE9); addfix(code->n,a); eimm32(code,0); break;   /* jmp rel32 */
            case 33: pop_ty(); epop_rax(code); eput(code,0x48); eput(code,0x85); eput(code,0xC0); eput(code,0x0F); eput(code,0x84); addfix(code->n,a); eimm32(code,0); break; /* jz */
            case 34: pop_ty(); epop_rax(code); eput(code,0x48); eput(code,0x85); eput(code,0xC0); eput(code,0x0F); eput(code,0x85); addfix(code->n,a); eimm32(code,0); break; /* jnz */
            case 53: { /* LOOPINIT: pop count; r9 -= 16; [r9]=count; [r9+8]=0 */
                pop_ty();
                epop_rax(code);
                eput(code,0x49); eput(code,0x83); eput(code,0xE9); eput(code,0x10);       /* sub r9,16 */
                eput(code,0x49); eput(code,0x89); eput(code,0x01);                        /* mov [r9], rax */
                eput(code,0x49); eput(code,0xC7); eput(code,0x41); eput(code,0x08);       /* mov qword [r9+8], 0 */
                eput(code,0x00); eput(code,0x00); eput(code,0x00); eput(code,0x00);
                break; }
            case 54: { /* ILOAD depth a: rax = [r9 + a*16 + 8] (index of that loop level)
                          BUGFIX: the old sequence went through r11 (lea r11,[r9+d];
                          mov rax,[r11]) — but r11 is the FUNCTION LOCALS BASE, so any
                          FLOW inside a FUNC that also uses locals read a clobbered
                          base afterwards and crashed. Address [r9+disp8] directly. */
                eput(code,0x49); eput(code,0x8B); eput(code,0x41); eput(code,(uint8_t)(a*16+8)); /* mov rax,[r9+imm8] */
                epush_rax(code);
                push_ty('I');
                break; }
            case 37: { /* LOOP: dec [r9]; if >0 jump a; else r9 += 16 */
                eput(code,0x49); eput(code,0xFF); eput(code,0x09);                        /* dec qword [r9] */
                eput(code,0x49); eput(code,0xFF); eput(code,0x41); eput(code,0x08);       /* inc qword [r9+8] (loop index) */
                eput(code,0x49); eput(code,0x83); eput(code,0x39); eput(code,0x00);       /* cmp qword [r9], 0 */
                eput(code,0x0F); eput(code,0x8F); addfix(code->n,a); eimm32(code,0);      /* jg rel32 */
                eput(code,0x49); eput(code,0x83); eput(code,0xC1); eput(code,0x10);       /* add r9, 16 */
                break; }
            case 40: { /* GVLOAD addr -> glob[slot] */
                int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                if(sym_kind[s]==4){ fprintf(stderr,"techbin: set/data global USED at addr %d unsupported natively\n",a); return 0; }
                eput(code,0x48); eput(code,0x8B); eput(code,0x81); eimm32(code,(int32_t)(s*8));
                epush_rax(code); push_ty(sym_float[s]?'F':'I'); break; }
            case 41: { /* GVSTORE addr: glob[slot] = pop */
                int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                if(sym_kind[s]==4){ fprintf(stderr,"techbin: set/data global USED at addr %d unsupported natively\n",a); return 0; }
                pop_ty();
                epop_rax(code);
                eput(code,0x48); eput(code,0x89); eput(code,0x81); eimm32(code,(int32_t)(s*8)); break; }
            case 69: { /* PEEK(addr) -> real 64-bit load: pop rax; mov rax,[rax]; push */
                pop_ty();
                epop_rax(code);
                eput(code,0x48); eput(code,0x8B); eput(code,0x00);   /* mov rax,[rax] */
                epush_rax(code); push_ty('I');
                break; }
            case 70: { /* POKE(addr,val): pop rax(val); pop r10(addr); mov [r10],rax */
                pop_ty();
                epop_rax(code);   /* val */
                epop_r10(code);   /* addr */
                eput(code,0x49); eput(code,0x89); eput(code,0x02);   /* mov [r10],rax */
                break; }
            case 71: { /* PORT_IN(port): pop rax; rdx=rax; in al,dx; movzx rax,al; push
                          (rdx is outn ptr: save on the C stack — r11 is the
                          locals base and MUST NOT be clobbered) */
                pop_ty();
                epop_rax(code);
                eput(code,0x52);                                     /* push rdx */
                eput(code,0x48); eput(code,0x89); eput(code,0xC2);   /* mov rdx,rax */
                eput(code,0xEC);                                     /* in al,dx */
                eput(code,0x48); eput(code,0x0F); eput(code,0xB6); eput(code,0xC0); /* movzx rax,al */
                eput(code,0x5A);                                     /* pop rdx */
                epush_rax(code); push_ty('I');
                break; }
            case 72: { /* PORT_OUT(port,byte): pop rax(val); pop r10(port); rdx=r10; out dx,al */
                pop_ty();
                epop_rax(code);   /* val */
                epop_r10(code);   /* port */
                eput(code,0x52);                                     /* push rdx */
                eput(code,0x4C); eput(code,0x89); eput(code,0xD2);   /* mov rdx,r10 */
                eput(code,0xEE);                                     /* out dx,al */
                eput(code,0x5A);                                     /* pop rdx */
                break; }
            case 35: { /* CALL: builtins rejected; user calls are native 'call' */
                if(a==15){ /* sqrt builtin -> SSE sqrt, always float result */
                    char t=top_ty(); pop_ty();
                    static const uint8_t o[]={0xF2,0x0F,0x51,0xC0};
                    efloat_un(code,t,o,4); push_ty('F'); break;
                }
                if(a<53){ /* L1: hot builtins lower natively (exact vm semantics) */
                    if(!emit_builtin_x86(code,a,i)){
                        fprintf(stderr,"techbin: builtin %d unsupported at instr %d\n",a,i); return 0; }
                    break; }
                int fid=a-53;
                for(int ai=0; ai<fn_ac[fid]; ai++) pop_ty();
                eput(code,0xE8); addcfix(code->n, fn_cs[fid]); eimm32(code,0);   /* call rel32 */
                push_ty('I');
                break; }
            case 36: { /* RET: function epilogue */
                int fid=fn_of_instr[i];
                int fr = (fid>=0 ? fn_nl[fid]*8+2048 : 6144);
                eput(code,0x48); eput(code,0x81); eput(code,0xC4); eimm32(code,fr); /* add rsp,fr */
                eput(code,0x41); eput(code,0x59);                    /* pop r9  (caller's loop base) */
                eput(code,0x41); eput(code,0x5B);                    /* pop r11 */
                eput(code,0x5D);                                     /* pop rbp */
                eput(code,0xC3);                                     /* ret */
                break; }
            case 59: { /* LDLOCAL a: push [r11 + a*8] */
                char lt = (lty && a >= 0 && a < lty_n && lty[a] == 'F') ? 'F' : 'I';
                eput(code,0x49); eput(code,0x8B); eput(code,0x83); eimm32(code,(int32_t)(a*8));
                epush_rax(code); push_ty(lt);
                break; }
            case 60: { /* STLOCAL a: [r11 + a*8] = pop */
                char lt = top_ty();
                if(lty && a >= 0 && a < lty_n) lty[a] = lt;
                pop_ty();
                epop_rax(code);
                eput(code,0x49); eput(code,0x89); eput(code,0x83); eimm32(code,(int32_t)(a*8));
                break; }
            case 50: { char t=top_ty(); pop_ty(); epop_rax(code); if(t=='F') eout_f(code); else eout(code); break; }
            case 51: break; /* NOP */
            case 52: /* HALT: rsp=rbp-8; pop rbx; pop rbp; ret */
                eput(code,0x48); eput(code,0x8D); eput(code,0x65); eput(code,0xF8); /* lea rsp,[rbp-8] */
                eput(code,0x5B);                                     /* pop rbx */
                eput(code,0x5D);                                     /* pop rbp */
                eput(code,0xC3);
                break;
            default: fprintf(stderr,"techbin: op %d unsupported at instr %d\n",op,i); return 0;
        }
    }
    /* trailing fallthrough: same epilogue as HALT */
    eput(code,0x48); eput(code,0x8D); eput(code,0x65); eput(code,0xF8);
    eput(code,0x5B);
    eput(code,0x5D);
    eput(code,0xC3);
    /* patch branches */
    for(int k=0;k<nfix;k++){
        size_t jump_off = fix[k].off;
        size_t target = instr_off[fix[k].target];
        size_t insn_end = jump_off + 4;   /* disp32 starts at jump_off */
        int32_t disp = (int32_t)(target - insn_end);
        code->b[jump_off+0]=(uint8_t)disp;
        code->b[jump_off+1]=(uint8_t)((uint32_t)disp>>8);
        code->b[jump_off+2]=(uint8_t)((uint32_t)disp>>16);
        code->b[jump_off+3]=(uint8_t)((uint32_t)disp>>24);
    }
    /* patch calls (E8 + rel32; rel32 sits at off, instruction ends at off+4) */
    for(int k=0;k<ncfix;k++){
        size_t off = cfix[k].off;
        size_t target = instr_off[cfix[k].target];
        size_t insn_end = off + 4;
        int32_t disp = (int32_t)(target - insn_end);

        code->b[off+0]=(uint8_t)disp;
        code->b[off+1]=(uint8_t)((uint32_t)disp>>8);
        code->b[off+2]=(uint8_t)((uint32_t)disp>>16);
        code->b[off+3]=(uint8_t)((uint32_t)disp>>24);
    }
    return 1;
}



/* ==================================================================
 * AArch64 backend (arch 2) — same instruction stream, AAPCS64 C-ABI.
 *
 * Entry:  void f(int64_t *stack, int64_t *out, int64_t *outn,
 *                int64_t *glob, uint8_t *flags)
 * args:   x0=stack  x1=out  x2=outn  x3=glob  x4=flags
 * registers: x19=stack base  x20=operand sp index  x21=out
 *            x22=outn ptr    x23=glob base        x24=flags
 *            x25=loop-stack ptr   (x26 spare)
 * scratch: x0,x1,x2,x9-x15   float: d0,d1
 * locals live at [sp + a*8]; each function's frame is sp..sp+fr-1 with
 * the caller's x25 saved at [sp + fr - 8].
 * ================================================================== */
static void a64w(EBuf *e, uint32_t w){ eput(e,(uint8_t)w); eput(e,(uint8_t)(w>>8)); eput(e,(uint8_t)(w>>16)); eput(e,(uint8_t)(w>>24)); }
static void a64_mov(EBuf *e, uint32_t rd, uint32_t rm){ a64w(e, 0xAA0003E0u | (rm<<16) | rd); }
static void a64_movz(EBuf *e, uint32_t rd, uint32_t imm16, uint32_t hw){ a64w(e, 0xD2800000u | (hw<<21) | (imm16<<5) | rd); }
static void a64_movk(EBuf *e, uint32_t rd, uint32_t imm16, uint32_t hw){ a64w(e, 0xF2800000u | (hw<<21) | (imm16<<5) | rd); }
static void a64_load64(EBuf *e, uint64_t v){
    a64_movz(e, 0, (uint32_t)(v & 0xFFFF), 0);
    a64_movk(e, 0, (uint32_t)((v>>16) & 0xFFFF), 1);
    a64_movk(e, 0, (uint32_t)((v>>32) & 0xFFFF), 2);
    a64_movk(e, 0, (uint32_t)((v>>48) & 0xFFFF), 3);
}
static void a64_addi(EBuf *e, uint32_t rd, uint32_t rn, uint32_t imm12){ a64w(e, 0x91000000u | (imm12<<10) | (rn<<5) | rd); }
static void a64_subi(EBuf *e, uint32_t rd, uint32_t rn, uint32_t imm12){ a64w(e, 0xD1000000u | (imm12<<10) | (rn<<5) | rd); }
static void a64_addi_sh(EBuf *e, uint32_t rd, uint32_t rn, uint32_t imm12){ a64w(e, 0x91000000u | (1u<<22) | (imm12<<10) | (rn<<5) | rd); }
static void a64_subi_sh(EBuf *e, uint32_t rd, uint32_t rn, uint32_t imm12){ a64w(e, 0xD1000000u | (1u<<22) | (imm12<<10) | (rn<<5) | rd); }
static void a64_add(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x8B000000u | (rm<<16) | (rn<<5) | rd); }
static void a64_sub(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xCB000000u | (rm<<16) | (rn<<5) | rd); }
static void a64_mul(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x9B007C00u | (rm<<16) | (rn<<5) | rd); }
static void a64_sdiv(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x9AC00C00u | (rm<<16) | (rn<<5) | rd); }
static void a64_msub(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra){ a64w(e, 0x9B008000u | (rm<<16) | (ra<<10) | (rn<<5) | rd); }
static void a64_and(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x8A000000u | (rm<<16) | (rn<<5) | rd); }
static void a64_orr(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xAA000000u | (rm<<16) | (rn<<5) | rd); }
static void a64_eor(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xCA000000u | (rm<<16) | (rn<<5) | rd); }
static void a64_mvn(EBuf *e, uint32_t rd, uint32_t rm){ a64w(e, 0xAA2003E0u | (rm<<16) | rd); }
static void a64_lslv(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x9AC02000u | (rm<<16) | (rn<<5) | rd); }
static void a64_lsrv(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x9AC02400u | (rm<<16) | (rn<<5) | rd); }
static void a64_asrv(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x9AC02800u | (rm<<16) | (rn<<5) | rd); }
static void a64_cmp(EBuf *e, uint32_t rn, uint32_t rm){ a64w(e, 0xEB00001Fu | (rm<<16) | (rn<<5)); }
static void a64_tst(EBuf *e, uint32_t rn){ a64w(e, 0xEA00001Fu | (rn<<16) | (rn<<5)); }
static void a64_cset(EBuf *e, uint32_t rd, uint32_t cond){ a64w(e, 0x9A9F07E0u | (((cond^1)&15)<<12) | rd); }
static void a64_ldr_u(EBuf *e, uint32_t rd, uint32_t rn, uint32_t n8){ a64w(e, 0xF9400000u | ((n8&0xFFF)<<10) | (rn<<5) | rd); }
static void a64_str_u(EBuf *e, uint32_t rd, uint32_t rn, uint32_t n8){ a64w(e, 0xF9000000u | ((n8&0xFFF)<<10) | (rn<<5) | rd); }
static void a64_ldr_reg(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xF8607800u | (rm<<16) | (rn<<5) | rd); }
static void a64_str_reg(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xF8207800u | (rm<<16) | (rn<<5) | rd); }
static void a64_strb_reg(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x38206800u | (rm<<16) | (rn<<5) | rd); }
static void a64_add_sp0(EBuf *e, uint32_t rd){ a64_addi(e, 9, 31, 0); a64_add(e, rd, 9, 0); }
static void a64_stp_pre(EBuf *e, uint32_t rt1, uint32_t rt2, int32_t off){ a64w(e, 0xA9800000u | (((uint32_t)(off>>3)&0x7F)<<15) | (rt2<<10) | (31u<<5) | rt1); }
static void a64_ldp_post(EBuf *e, uint32_t rt1, uint32_t rt2, int32_t off){ a64w(e, 0xA8C00000u | (((uint32_t)(off>>3)&0x7F)<<15) | (rt2<<10) | (31u<<5) | rt1); }
static void a64_fadd(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x1E612800u | (rm<<16) | (rn<<5) | rd); }
static void a64_fsub(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x1E613800u | (rm<<16) | (rn<<5) | rd); }
static void a64_fmul(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x1E610800u | (rm<<16) | (rn<<5) | rd); }
static void a64_fdiv(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0x1E611800u | (rm<<16) | (rn<<5) | rd); }
static void a64_fsqrt(EBuf *e, uint32_t rd, uint32_t rn){ a64w(e, 0x1E61C000u | (rn<<5) | rd); }
static void a64_fneg(EBuf *e, uint32_t rd, uint32_t rn){ a64w(e, 0x1E614000u | (rn<<5) | rd); }
static void a64_fcmp(EBuf *e, uint32_t rn, uint32_t rm){ a64w(e, 0x1E602000u | (rm<<16) | (rn<<5)); }
static void a64_scvtf(EBuf *e, uint32_t rd, uint32_t rn){ a64w(e, 0x9E620000u | (rn<<5) | rd); }
static void a64_fmov_xd(EBuf *e, uint32_t rd, uint32_t rn){ a64w(e, 0x9E660000u | (rn<<5) | rd); }
static void a64_fmov_dx(EBuf *e, uint32_t rd, uint32_t rn){ a64w(e, 0x9E670000u | (rn<<5) | rd); }
static void a64_ldr_d_reg(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xFC607800u | (rm<<16) | (rn<<5) | rd); }
static void a64_str_d_reg(EBuf *e, uint32_t rd, uint32_t rn, uint32_t rm){ a64w(e, 0xFC207800u | (rm<<16) | (rn<<5) | rd); }
static void a64_ret(EBuf *e){ a64w(e, 0xD65F03C0u); }

/* operand stack helpers (AArch64) */
static void a64_pop(EBuf *e, uint32_t rd){ a64_subi(e, 20, 20, 1); a64_ldr_reg(e, rd, 19, 20); }
static void a64_push(EBuf *e, uint32_t rs){ a64_str_reg(e, rs, 19, 20); a64_addi(e, 20, 20, 1); }
static void a64_popd(EBuf *e, uint32_t fd){ a64_subi(e, 20, 20, 1); a64_ldr_d_reg(e, fd, 19, 20); }   /* f0/f1 */
static void a64_pushd(EBuf *e, uint32_t fs){ a64_str_d_reg(e, fs, 19, 20); a64_addi(e, 20, 20, 1); }

/* frame helpers: sub/add sp by n using ADD/SUB immediate (shift-0/1 chunks) */
static void a64_subsp(EBuf *e, uint32_t n){
    while(n){
        if(n >= 4096){ uint32_t k = n >> 12; if(k > 4095) k = 4095; a64_subi_sh(e, 31, 31, k); n -= k << 12; }
        else { a64_subi(e, 31, 31, n); n = 0; }
    }
}
static void a64_addsp(EBuf *e, uint32_t n){
    while(n){
        if(n >= 4096){ uint32_t k = n >> 12; if(k > 4095) k = 4095; a64_addi_sh(e, 31, 31, k); n -= k << 12; }
        else { a64_addi(e, 31, 31, n); n = 0; }
    }
}

/* AArch64 fixups (branch kinds): 0=b,1=b.cond,2=bl,3=cbz,4=cbnz */
typedef struct { size_t off; int target; int kind; } AFix;
static AFix *afx; static int nafx, afxcap;
static void addafx(size_t off, int t, int k){ if(nafx>=afxcap){ afxcap=afxcap?afxcap*2:256; afx=realloc(afx,(size_t)afxcap*sizeof(AFix));} afx[nafx].off=off; afx[nafx].target=t; afx[nafx].kind=k; nafx++; }

static void a64_b(EBuf *e, int target){ addafx(e->n, target, 0); a64w(e, 0x14000000u); }
static void a64_bcond(EBuf *e, int target, uint32_t cond){ addafx(e->n, target, 1); a64w(e, 0x54000000u | cond); }
static void a64_bl(EBuf *e, int target){ addafx(e->n, target, 2); a64w(e, 0x94000000u); }
static void a64_cbz(EBuf *e, int target, uint32_t rt, int nz){ addafx(e->n, target, nz?4:3); a64w(e, (nz?0xB5000000u:0xB4000000u) | rt); }

/* OUT helpers */
static void a64_out(EBuf *e){               /* value bits in x0, int */
    a64_mov(e, 11, 0);
    a64_ldr_u(e, 9, 22, 0);
    a64_str_reg(e, 11, 21, 9);
    a64_strb_reg(e, 31, 24, 9);
    a64_addi(e, 9, 9, 1);
    a64_str_u(e, 9, 22, 0);
}
static void a64_out_f(EBuf *e){             /* value bits in x0, float flag */
    a64_mov(e, 11, 0);
    a64_ldr_u(e, 9, 22, 0);
    a64_str_reg(e, 11, 21, 9);
    a64_movz(e, 10, 1, 0);
    a64_strb_reg(e, 10, 24, 9);
    a64_addi(e, 9, 9, 1);
    a64_str_u(e, 9, 22, 0);
}

static int emit_aarch64(EBuf *e){
    instr_off=calloc((size_t)ninstr,sizeof(size_t));
    fn_of_instr=malloc((size_t)ninstr*sizeof(int));
    { int cur=-1, fi=0;
      for(int i=0;i<ninstr;i++){
          while(fi<nfunc && fn_cs[fi]==i){ cur=fi; fi++; }
          fn_of_instr[i]=cur;
      } }
    nafx=0;
    /* top-level prologue: save callee-saved x19-x26, allocate 6144 frame */
    a64_stp_pre(e,19,20,-16);
    a64_stp_pre(e,21,22,-16);
    a64_stp_pre(e,23,24,-16);
    a64_stp_pre(e,25,30,-16);      /* save LR (x30) so HALT can return to the C caller */
    a64_subsp(e,6144);
    a64_mov(e,19,0);
    a64_mov(e,21,1);
    a64_mov(e,22,2);
    a64_mov(e,23,3);
    a64_mov(e,24,4);
    a64_mov(e,20,31);                 /* mov x20, xzr */
    a64_load64(e,6144);
    a64_add_sp0(e,25);               /* x25 = sp + 6144 */
    ty = malloc(TY_CAP); tysp = 0;
    for(int i=0;i<ninstr;i++){
        int op=co_op[i], a=co_a[i];
        int is_fn_start = (fn_of_instr[i]>=0 && (i==0 || fn_of_instr[i-1]!=fn_of_instr[i]) && i!=0);
        instr_off[i]=e->n;
        if(is_fn_start){
            int fid=fn_of_instr[i];
            uint32_t fr = (uint32_t)(((fn_nl[fid]*8 + 2048 + 15) & ~15));
            tysp = 0;
            a64_subsp(e, fr);
            a64_load64(e, fr-16);
            a64_add_sp0(e, 9);         /* x9 = sp + fr-16 */
            a64_str_u(e, 25, 9, 0);    /* save caller's x25 */
            a64_str_u(e, 30, 9, 1);    /* save LR (x30) at [sp+fr-8] */
            a64_load64(e, fr);
            a64_add_sp0(e, 25);        /* x25 = sp + fr */
            for(int ai=0; ai<fn_ac[fid]; ai++){
                a64_subi(e, 0, 20, (uint32_t)(fn_ac[fid]-ai));   /* x0 = sp_index - (argc-ai) */
                a64_ldr_reg(e, 0, 19, 0);                        /* x0 = stack[x0] */
                a64_str_u(e, 0, 31, (uint32_t)ai);               /* [sp + ai*8] = x0 */
            }
            a64_subi(e, 20, 20, (uint32_t)fn_ac[fid]);
        }
        switch(op){
            case 240: a64_load64(e,(uint64_t)(int64_t)a); a64_push(e,0); push_ty('I'); break;
            case 0: {
                if(cp_t[a]==0){ a64_load64(e,(uint64_t)cp_i[a]); a64_push(e,0); push_ty('I'); break; }
                if(cp_t[a]==1){ uint64_t bits; memcpy(&bits,&cp_f[a],8); a64_load64(e,bits); a64_push(e,0); push_ty('F'); break; }
                fprintf(stderr,"techbin: const tag %d unsupported at instr %d\n",cp_t[a],i); return 0; }
            case 1: case 6: a64_pop(e,0); pop_ty(); break;
            case 2: { char t=top_ty(); a64_pop(e,0); a64_push(e,0); a64_push(e,0); push_ty(t); push_ty(t); break; }
            case 3: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                a64_pop(e,0); a64_pop(e,1); a64_push(e,1); a64_push(e,0);
                push_ty(tb); push_ty(ta); break; }
            case 4: { char tz=top_ty(); pop_ty(); char tyy=top_ty(); pop_ty(); char tx=top_ty(); pop_ty();
                a64_pop(e,0); a64_pop(e,1); a64_pop(e,2); a64_push(e,1); a64_push(e,0); a64_push(e,2);
                push_ty(tyy); push_ty(tz); push_ty(tx); break; }
            case 8: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ a64_popd(e,1); a64_popd(e,0);
                    if(ta=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                    if(tb=='I'){ a64_fmov_xd(e,0,1); a64_scvtf(e,0,1); }
                    a64_fadd(e,0,0,1); a64_pushd(e,0); push_ty('F'); }
                else { a64_pop(e,1); a64_pop(e,0); a64_add(e,0,0,1); a64_push(e,0); push_ty('I'); }
                break; }
            case 9: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ a64_popd(e,1); a64_popd(e,0);
                    if(ta=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                    if(tb=='I'){ a64_fmov_xd(e,0,1); a64_scvtf(e,0,1); }
                    a64_fsub(e,0,0,1); a64_pushd(e,0); push_ty('F'); }
                else { a64_pop(e,1); a64_pop(e,0); a64_sub(e,0,0,1); a64_push(e,0); push_ty('I'); }
                break; }
            case 10: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ a64_popd(e,1); a64_popd(e,0);
                    if(ta=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                    if(tb=='I'){ a64_fmov_xd(e,0,1); a64_scvtf(e,0,1); }
                    a64_fmul(e,0,0,1); a64_pushd(e,0); push_ty('F'); }
                else { a64_pop(e,1); a64_pop(e,0); a64_mul(e,0,0,1); a64_push(e,0); push_ty('I'); }
                break; }
            case 11: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                a64_popd(e,1); a64_popd(e,0);
                if(ta=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                if(tb=='I'){ a64_fmov_xd(e,0,1); a64_scvtf(e,0,1); }
                a64_fdiv(e,0,0,1); a64_pushd(e,0); push_ty('F'); break; }
            case 12: case 56: { pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0);
                /* bv in x1, av in x0; guard bv==0 -> 0
                   cbz x1,L0 (+12); op(+8); b L1(+4); L0: mov x0,xzr; L1: push */
                a64w(e, 0xB4000000u | (3u<<5) | 1u);  /* cbz x1, #12 */
                if(op==12){ a64_sdiv(e,2,0,1); a64_msub(e,0,2,1,0); }
                else a64_sdiv(e,0,0,1);
                a64w(e, 0x14000000u | 2u);            /* b #8 -> L1 */
                a64_mov(e,0,31);                      /* L0 */
                a64_push(e,0); push_ty('I');          /* L1 */
                break; }
            case 14: { char t=top_ty(); pop_ty(); a64_popd(e,0);
                if(t=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                a64_fsqrt(e,0,0); a64_pushd(e,0); push_ty('F'); break; }
            case 15: { char t=top_ty(); pop_ty();
                if(t=='F'){ a64_popd(e,0); a64_fneg(e,0,0); a64_pushd(e,0); push_ty('F'); }
                else { a64_pop(e,0); a64_mvn(e,0,0); a64_addi(e,0,0,1); a64_push(e,0); push_ty('I'); }
                break; }
            case 16: a64_pop(e,0); a64_addi(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 17: a64_pop(e,0); a64_subi(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 18: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_and(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 19: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_orr(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 20: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_eor(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 22: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_lslv(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 23: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_lsrv(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 24: pop_ty(); pop_ty(); a64_pop(e,1); a64_pop(e,0); a64_asrv(e,0,0,1); a64_push(e,0); push_ty('I'); break;
            case 55: pop_ty(); a64_pop(e,0); a64_mvn(e,0,0); a64_push(e,0); push_ty('I'); break;
            case 26: case 27: case 28: case 29: case 30: case 31: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){ a64_popd(e,1); a64_popd(e,0);
                    if(ta=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                    if(tb=='I'){ a64_fmov_xd(e,0,1); a64_scvtf(e,0,1); }
                    a64_fcmp(e,0,1); a64_cset(e,0,(uint32_t)(op==26?0:op==27?1:op==28?11:op==29?12:op==30?13:10));
                    a64_push(e,0); }
                else { a64_pop(e,1); a64_pop(e,0); a64_cmp(e,0,1);
                    a64_cset(e,0,(uint32_t)(op==26?0:op==27?1:op==28?11:op==29?12:op==30?13:10));
                    a64_push(e,0); }
                push_ty('I'); break; }
            case 57: pop_ty(); pop_ty(); a64_pop(e,0); a64_pop(e,1);
                a64_tst(e,0); a64_cset(e,0,1);   /* ne */
                a64_tst(e,1); a64_cset(e,1,1);
                a64_and(e,0,0,1); a64_push(e,0); break;
            case 58: pop_ty(); pop_ty(); a64_pop(e,0); a64_pop(e,1);
                a64_tst(e,0); a64_cset(e,0,1);
                a64_tst(e,1); a64_cset(e,1,1);
                a64_orr(e,0,0,1); a64_push(e,0); break;
            case 21: pop_ty(); a64_pop(e,0); a64_tst(e,0); a64_cset(e,0,0); a64_push(e,0); break;
            case 32: a64_b(e,a); break;
            case 33: pop_ty(); a64_pop(e,0); a64_cbz(e,a,0,0); break;
            case 34: pop_ty(); a64_pop(e,0); a64_cbz(e,a,0,1); break;
            case 53: pop_ty(); a64_pop(e,0);
                a64_subi(e,25,25,16);
                a64_str_u(e,0,25,0);
                a64_mov(e,0,31);
                a64_str_u(e,0,25,1);
                break;
            case 54: a64_ldr_u(e,0,25,(uint32_t)(a*2+1)); a64_push(e,0); push_ty('I'); break;
            case 37: /* LOOP */
                a64_ldr_u(e,9,25,0);
                a64_subi(e,9,9,1);
                a64_str_u(e,9,25,0);
                a64_ldr_u(e,10,25,1);
                a64_addi(e,10,10,1);
                a64_str_u(e,10,25,1);
                a64_tst(e,9);
                a64_bcond(e,a,12);   /* gt */
                a64_addi(e,25,25,16);
                break;
            case 40: { int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                a64_ldr_u(e,0,23,(uint32_t)s); a64_push(e,0); push_ty(sym_float[s]?'F':'I'); break; }
            case 41: { int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                pop_ty(); a64_pop(e,0); a64_str_u(e,0,23,(uint32_t)s); break; }
            case 35: {
                if(a==15){ char t=top_ty(); pop_ty(); a64_popd(e,0);
                    if(t=='I'){ a64_fmov_xd(e,0,0); a64_scvtf(e,0,0); }
                    a64_fsqrt(e,0,0); a64_pushd(e,0); push_ty('F'); break; }
                if(a<53){ fprintf(stderr,"techbin: builtin %d unsupported at instr %d\n",a,i); return 0; }
                int fid=a-53;
                for(int ai=0; ai<fn_ac[fid]; ai++) pop_ty();
                a64_bl(e, fn_cs[fid]);
                push_ty('I'); break; }
            case 36: { int fid=fn_of_instr[i];
                uint32_t fr = (uint32_t)(((fn_nl[fid]*8 + 2048 + 15) & ~15));
                a64_load64(e, fr-16); a64_add_sp0(e,9);
                a64_ldr_u(e,25,9,0);
                a64_ldr_u(e,30,9,1);
                a64_addsp(e, fr);
                a64_ret(e); break; }
            case 59: a64_ldr_u(e,0,31,(uint32_t)a); a64_push(e,0); push_ty('I'); break;
            case 60: pop_ty(); a64_pop(e,0); a64_str_u(e,0,31,(uint32_t)a); break;
            case 50: { char t=top_ty(); pop_ty(); if(t=='F'){ a64_popd(e,0); a64_fmov_xd(e,0,0); a64_out_f(e); } else { a64_pop(e,0); a64_out(e); } break; }
            case 51: break;
            case 52: /* HALT */
                a64_addsp(e,6144);
                a64_ldp_post(e,25,30,16);
                a64_ldp_post(e,23,24,16);
                a64_ldp_post(e,21,22,16);
                a64_ldp_post(e,19,20,16);
                a64_ret(e);
                break;
            default: fprintf(stderr,"techbin: op %d unsupported at instr %d\n",op,i); return 0;
        }
    }
    /* patch AArch64 branches: imm26/imm19 relative to the branch pc */
    for(int k=0;k<nafx;k++){
        size_t pc = afx[k].off;
        size_t tgt = instr_off[afx[k].target];
        int64_t rel = (int64_t)(tgt - pc);
        uint32_t w = (uint32_t)(e->b[pc] | ((uint32_t)e->b[pc+1]<<8) | ((uint32_t)e->b[pc+2]<<16) | ((uint32_t)e->b[pc+3]<<24));
        if(afx[k].kind==0 || afx[k].kind==2){
            uint32_t imm26 = (uint32_t)((rel>>2) & 0x3FFFFFF);
            w = (w & 0xFC000000u) | imm26;
        } else {
            uint32_t imm19 = (uint32_t)((rel>>2) & 0x7FFFF);
            w = (w & 0xFF00001Fu) | (imm19<<5);
        }
        e->b[pc]=(uint8_t)w; e->b[pc+1]=(uint8_t)(w>>8); e->b[pc+2]=(uint8_t)(w>>16); e->b[pc+3]=(uint8_t)(w>>24);
    }
    return 1;
}


/* ==================================================================
 * RISC-V 64 backend (arch 3) — RV64GC, C ABI.
 *
 * Entry:  void f(int64_t *stack, int64_t *out, int64_t *outn,
 *                int64_t *glob, uint8_t *flags)
 * args:   a0=stack  a1=out  a2=outn  a3=glob  a4=flags
 * registers: s0(x8)=stack base  s1(x9)=sp index  s2(x18)=out
 *            s3(x19)=outn ptr   s4(x20)=glob     s5(x21)=flags
 *            s6(x22)=loop-stack ptr
 * scratch: a0,a1,a2,t0..t4   float: f0,f1
 * locals at [sp + a*8]; caller's s6 saved at [sp + frame - 8].
 * Branch/jump offsets are in BYTES (even), per the assembler.
 * ================================================================== */
static void rvw(EBuf *e, uint32_t w){ eput(e,(uint8_t)w); eput(e,(uint8_t)(w>>8)); eput(e,(uint8_t)(w>>16)); eput(e,(uint8_t)(w>>24)); }
static void rv_addi(EBuf *e, int rd, int rs1, int32_t imm){ rvw(e, 0x13u | ((uint32_t)(imm&0xFFF)<<20) | ((uint32_t)rs1<<15) | ((uint32_t)rd<<7)); }
static void rv_slti(EBuf *e, int rd, int rs1, int32_t imm){ rvw(e, 0x13u | ((uint32_t)(imm&0xFFF)<<20) | ((uint32_t)rs1<<15) | (3u<<12) | ((uint32_t)rd<<7)); }
static void rv_lui(EBuf *e, int rd, int32_t imm20){ rvw(e, 0x37u | ((uint32_t)(imm20&0xFFFFF)<<12) | ((uint32_t)rd<<7)); }
static void rv_li(EBuf *e, int rd, int64_t v){
    /* v fits in 32 bits for all uses here (frame sizes, offsets) */
    if(v >= -2048 && v <= 2047){ rv_addi(e, rd, 0, (int32_t)v); return; }
    int32_t hi = (int32_t)((v + 0x800) >> 12);
    int32_t lo = (int32_t)(v - ((int64_t)hi << 12));
    rv_lui(e, rd, hi);
    if(lo != 0) rv_addi(e, rd, rd, lo);
}
static void rv_add(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | ((uint32_t)rd<<7)); }
static void rv_sub(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | (0x20u<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | ((uint32_t)rd<<7)); }
static void rv_mul(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | (1u<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | ((uint32_t)rd<<7)); }
static void rv_div(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | (1u<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (4u<<12) | ((uint32_t)rd<<7)); }
static void rv_rem(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | (1u<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (6u<<12) | ((uint32_t)rd<<7)); }
static void rv_and(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (7u<<12) | ((uint32_t)rd<<7)); }
static void rv_or(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (6u<<12) | ((uint32_t)rd<<7)); }
static void rv_xor(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (4u<<12) | ((uint32_t)rd<<7)); }
static void rv_sll(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (1u<<12) | ((uint32_t)rd<<7)); }
static void rv_srl(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (5u<<12) | ((uint32_t)rd<<7)); }
static void rv_sra(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | (0x20u<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (5u<<12) | ((uint32_t)rd<<7)); }
static void rv_slt(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x33u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (2u<<12) | ((uint32_t)rd<<7)); }
static void rv_snez(EBuf *e, int rd, int rs){ rvw(e, 0x33u | ((uint32_t)rs<<20) | (0u<<15) | (3u<<12) | ((uint32_t)rd<<7)); } /* sltu rd, x0, rs */
static void rv_seqz(EBuf *e, int rd, int rs){ rv_slti(e, rd, rs, 1); }
static void rv_ld(EBuf *e, int rd, int rs1, int32_t imm12){ rvw(e, 0x03u | ((uint32_t)(imm12&0xFFF)<<20) | ((uint32_t)rs1<<15) | (3u<<12) | ((uint32_t)rd<<7)); }
static void rv_sd(EBuf *e, int rs2, int rs1, int32_t imm12){ rvw(e, 0x23u | ((uint32_t)((imm12>>5)&0x7F)<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (3u<<12) | ((uint32_t)(imm12&0x1F)<<7)); }
static void rv_sb(EBuf *e, int rs2, int rs1, int32_t imm12){ rvw(e, 0x23u | ((uint32_t)((imm12>>5)&0x7F)<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (0u<<12) | ((uint32_t)(imm12&0x1F)<<7)); }
static void rv_fld(EBuf *e, int rd, int rs1, int32_t imm12){ rvw(e, 0x07u | ((uint32_t)(imm12&0xFFF)<<20) | ((uint32_t)rs1<<15) | (3u<<12) | ((uint32_t)rd<<7)); }
static void rv_fsd(EBuf *e, int rs2, int rs1, int32_t imm12){ rvw(e, 0x27u | ((uint32_t)((imm12>>5)&0x7F)<<25) | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (3u<<12) | ((uint32_t)(imm12&0x1F)<<7)); }
static void rv_fadd_d(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x53u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (1u<<25) | ((uint32_t)rd<<7)); }
static void rv_fsub_d(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x53u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (5u<<25) | ((uint32_t)rd<<7)); }
static void rv_fmul_d(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x53u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (9u<<25) | ((uint32_t)rd<<7)); }
static void rv_fdiv_d(EBuf *e, int rd, int rs1, int rs2){ rvw(e, 0x53u | ((uint32_t)rs2<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (0xDu<<25) | ((uint32_t)rd<<7)); }
static void rv_fsqrt_d(EBuf *e, int rd, int rs1){ rvw(e, 0x53u | ((uint32_t)rs1<<15) | (7u<<12) | (0x2Du<<25) | ((uint32_t)rd<<7)); }
static void rv_fcvt_d_l(EBuf *e, int rd, int rs1){ rvw(e, 0x53u | (2u<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (0x69u<<25) | ((uint32_t)rd<<7)); }
static void rv_fcvt_l_d(EBuf *e, int rd, int rs1){ rvw(e, 0x53u | (2u<<20) | ((uint32_t)rs1<<15) | (7u<<12) | (0x61u<<25) | ((uint32_t)rd<<7)); }
static void rv_flt_d(EBuf *e, int rd, int fs1, int fs2){ rvw(e, 0x53u | ((uint32_t)fs2<<20) | ((uint32_t)fs1<<15) | (1u<<12) | (0x51u<<25) | ((uint32_t)rd<<7)); }
static void rv_fle_d(EBuf *e, int rd, int fs1, int fs2){ rvw(e, 0x53u | ((uint32_t)fs2<<20) | ((uint32_t)fs1<<15) | (0u<<12) | (0x51u<<25) | ((uint32_t)rd<<7)); }
static void rv_feq_d(EBuf *e, int rd, int fs1, int fs2){ rvw(e, 0x53u | ((uint32_t)fs2<<20) | ((uint32_t)fs1<<15) | (2u<<12) | (0x51u<<25) | ((uint32_t)rd<<7)); }
static void rv_fmv_x_d(EBuf *e, int rd, int fs1){ rvw(e, 0x53u | ((uint32_t)fs1<<15) | (0u<<12) | (0x71u<<25) | ((uint32_t)rd<<7)); }
static void rv_fmv_d_x(EBuf *e, int rd, int rs1){ rvw(e, 0x53u | ((uint32_t)rs1<<15) | (0u<<12) | (0x79u<<25) | ((uint32_t)rd<<7)); }
static void rv_fneg_d(EBuf *e, int rd, int rs1){ rvw(e, 0x53u | ((uint32_t)rs1<<15) | (1u<<12) | (0x11u<<25) | ((uint32_t)rd<<7)); }
static void rv_mv(EBuf *e, int rd, int rs){ rv_addi(e, rd, rs, 0); }
static void rv_ret(EBuf *e){ rvw(e, 0x00008067u); }
static void rv_slli(EBuf *e, int rd, int rs1, int shamt){ rvw(e, 0x13u | ((uint32_t)(shamt&0x3F)<<20) | ((uint32_t)rs1<<15) | (1u<<12) | ((uint32_t)rd<<7)); }
static void rv_xori(EBuf *e, int rd, int rs1, int32_t imm){ rvw(e, 0x13u | ((uint32_t)(imm&0xFFF)<<20) | ((uint32_t)rs1<<15) | (4u<<12) | ((uint32_t)rd<<7)); }

/* operand stack helpers (RISC-V): stack base s0, sp index s1 */
static void rv_pop(EBuf *e, int rd){ rv_addi(e, 9, 9, -1); rv_slli(e, 5, 9, 3); rv_add(e, 5, 8, 5); rv_ld(e, rd, 5, 0); }
static void rv_push(EBuf *e, int rs){ rv_slli(e, 5, 9, 3); rv_add(e, 5, 8, 5); rv_sd(e, rs, 5, 0); rv_addi(e, 9, 9, 1); }
static void rv_popd(EBuf *e, int fd){ rv_addi(e, 9, 9, -1); rv_slli(e, 5, 9, 3); rv_add(e, 5, 8, 5); rv_fld(e, fd, 5, 0); }
static void rv_pushd(EBuf *e, int fs){ rv_slli(e, 5, 9, 3); rv_add(e, 5, 8, 5); rv_fsd(e, fs, 5, 0); rv_addi(e, 9, 9, 1); }
/* OUT helpers: value bits in a0 */
static void rv_out(EBuf *e){
    rv_ld(e, 6, 19, 0);                 /* t0 = count */
    rv_slli(e, 7, 6, 3);
    rv_add(e, 7, 18, 7);                /* t1 = out + count*8 */
    rv_sd(e, 10, 7, 0);                 /* out[count] = a0 */
    rv_add(e, 5, 21, 6);                /* t0 = flags + count */
    rv_sb(e, 0, 5, 0);                  /* flags[count] = 0 */
    rv_addi(e, 6, 6, 1);
    rv_sd(e, 6, 19, 0);                 /* outn = count+1 */
}
static void rv_out_f(EBuf *e){
    rv_ld(e, 6, 19, 0);
    rv_slli(e, 7, 6, 3);
    rv_add(e, 7, 18, 7);
    rv_sd(e, 10, 7, 0);
    rv_add(e, 5, 21, 6);
    rv_li(e, 11, 1);
    rv_sb(e, 11, 5, 0);
    rv_addi(e, 6, 6, 1);
    rv_sd(e, 6, 19, 0);
}

/* RISC-V fixups: kind 0 = B-type, 1 = J-type (offsets in BYTES) */
typedef struct { size_t off; int target; int kind; } RVFix;
static RVFix *rvfix; static int nrvfix, rvfixcap;
static void addrvfix(size_t off, int t, int k){ if(nrvfix>=rvfixcap){ rvfixcap=rvfixcap?rvfixcap*2:256; rvfix=realloc(rvfix,(size_t)rvfixcap*sizeof(RVFix));} rvfix[nrvfix].off=off; rvfix[nrvfix].target=t; rvfix[nrvfix].kind=k; nrvfix++; }
/* pool fixups: auipc + ld pairs */
typedef struct { size_t off; int lit; } RVPool;
static RVPool *rvpool; static int nrvpool, rvpoolcap;
static void addrvpool(size_t off, int lit){ if(nrvpool>=rvpoolcap){ rvpoolcap=rvpoolcap?rvpoolcap*2:256; rvpool=realloc(rvpool,(size_t)rvpoolcap*sizeof(RVPool));} rvpool[nrvpool].off=off; rvpool[nrvpool].lit=lit; nrvpool++; }
static EBuf rv_lits;    /* 8-byte literal pool */

static void rv_load_const(EBuf *e, uint64_t v){
    /* auipc t0, hi ; ld a0, lo(t0) ; pool entry appended later */
    addrvpool(e->n, (int)nrvpool);
    rvw(e, 0x17u | (5u<<7));           /* auipc t0, 0 (patched) */
    rvw(e, 0x03u | (5u<<15) | (3u<<12) | (10u<<7));  /* ld a0, 0(t0) (patched) */
    for(int i=0;i<8;i++) eput(&rv_lits, (uint8_t)(v >> (8*i)));
}

static int emit_riscv64(EBuf *e){
    instr_off=calloc((size_t)ninstr,sizeof(size_t));
    fn_of_instr=malloc((size_t)ninstr*sizeof(int));
    { int cur=-1, fi=0;
      for(int i=0;i<ninstr;i++){
          while(fi<nfunc && fn_cs[fi]==i){ cur=fi; fi++; }
          fn_of_instr[i]=cur;
      } }
    nrvfix=0; nrvpool=0; memset(&rv_lits,0,sizeof(rv_lits));
    /* top-level prologue: save s0-s6, allocate 6144 frame */
    rv_addi(e, 2, 2, -64);
    rv_sd(e, 8, 2, 0);     /* s0 */
    rv_sd(e, 9, 2, 8);     /* s1 */
    rv_sd(e, 18, 2, 16);   /* s2 */
    rv_sd(e, 19, 2, 24);   /* s3 */
    rv_sd(e, 20, 2, 32);   /* s4 */
    rv_sd(e, 21, 2, 40);   /* s5 */
    rv_sd(e, 22, 2, 48);   /* s6 */
    rv_sd(e, 1, 2, 56);    /* save ra (x1) so HALT can return to the C caller */
    rv_li(e, 5, -6144);
    rv_add(e, 2, 2, 5);    /* sp -= 6144 */
    rv_mv(e, 8, 10);       /* s0 = a0 */
    rv_mv(e, 9, 0);        /* s1 = 0 */
    rv_mv(e, 18, 11);      /* s2 = a1 */
    rv_mv(e, 19, 12);      /* s3 = a2 */
    rv_mv(e, 20, 13);      /* s4 = a3 */
    rv_mv(e, 21, 14);      /* s5 = a4 */
    rv_li(e, 5, 6144);
    rv_add(e, 22, 2, 5);   /* s6 = sp + 6144 */
    ty = malloc(TY_CAP); tysp = 0;
    for(int i=0;i<ninstr;i++){
        int op=co_op[i], a=co_a[i];
        int is_fn_start = (fn_of_instr[i]>=0 && (i==0 || fn_of_instr[i-1]!=fn_of_instr[i]) && i!=0);
        instr_off[i]=e->n;
        if(is_fn_start){
            int fid=fn_of_instr[i];
            int fr = (fn_nl[fid]*8 + 2048 + 15) & ~15;
            tysp = 0;
            rv_li(e, 5, -fr);
            rv_add(e, 2, 2, 5);        /* sp -= fr */
            rv_li(e, 5, fr-16);
            rv_add(e, 5, 2, 5);        /* t0 = sp + fr-16 */
            rv_sd(e, 1, 5, 0);         /* save ra at [sp+fr-16] */
            rv_sd(e, 22, 5, 8);        /* save caller's s6 at [sp+fr-8] */
            rv_li(e, 5, fr);
            rv_add(e, 22, 2, 5);       /* s6 = sp + fr */
            for(int ai=0; ai<fn_ac[fid]; ai++){
                rv_addi(e, 5, 9, -(fn_ac[fid]-ai));  /* t0 = sp_index - (argc-ai) */
                rv_slli(e, 5, 5, 3);
                rv_add(e, 5, 8, 5);
                rv_ld(e, 10, 5, 0);                  /* a0 = stack[t0] */
                rv_sd(e, 10, 2, ai*8);               /* [sp + ai*8] = a0 */
            }
            rv_addi(e, 9, 9, -fn_ac[fid]);
        }
        switch(op){
            case 240: rv_li(e, 10, a); rv_push(e, 10); push_ty('I'); break;
            case 0: {
                if(cp_t[a]==0){ rv_load_const(e,(uint64_t)cp_i[a]); rv_push(e,10); push_ty('I'); break; }
                if(cp_t[a]==1){ uint64_t bits; memcpy(&bits,&cp_f[a],8); rv_load_const(e,bits); rv_push(e,10); push_ty('F'); break; }
                fprintf(stderr,"techbin: const tag %d unsupported at instr %d\n",cp_t[a],i); return 0; }
            case 1: case 6: rv_pop(e,10); pop_ty(); break;
            case 2: { char t=top_ty(); rv_pop(e,10); rv_push(e,10); rv_push(e,10); push_ty(t); push_ty(t); break; }
            case 3: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                rv_pop(e,10); rv_pop(e,11); rv_push(e,11); rv_push(e,10);
                push_ty(tb); push_ty(ta); break; }
            case 4: { char tz=top_ty(); pop_ty(); char tyy=top_ty(); pop_ty(); char tx=top_ty(); pop_ty();
                rv_pop(e,10); rv_pop(e,11); rv_pop(e,12);
                rv_push(e,11); rv_push(e,10); rv_push(e,12);
                push_ty(tyy); push_ty(tz); push_ty(tx); break; }
            case 8: case 9: case 10: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){
                    rv_popd(e,1); rv_popd(e,0);
                    if(ta=='I'){ rv_fmv_x_d(e,10,0); rv_fcvt_d_l(e,0,10); }
                    if(tb=='I'){ rv_fmv_x_d(e,10,1); rv_fcvt_d_l(e,1,10); }
                    if(op==8) rv_fadd_d(e,0,0,1); else if(op==9) rv_fsub_d(e,0,0,1); else rv_fmul_d(e,0,0,1);
                    rv_pushd(e,0); push_ty('F'); }
                else { rv_pop(e,11); rv_pop(e,10);
                    if(op==8) rv_add(e,10,10,11); else if(op==9) rv_sub(e,10,10,11); else rv_mul(e,10,10,11);
                    rv_push(e,10); push_ty('I'); }
                break; }
            case 11: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                rv_popd(e,1); rv_popd(e,0);
                if(ta=='I'){ rv_fmv_x_d(e,10,0); rv_fcvt_d_l(e,0,10); }
                if(tb=='I'){ rv_fmv_x_d(e,10,1); rv_fcvt_d_l(e,1,10); }
                rv_fdiv_d(e,0,0,1); rv_pushd(e,0); push_ty('F'); break; }
            case 12: case 56: { pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10);
                /* bv in a1, av in a0; guard bv==0 -> 0
                   bnez a1,L(+12); li a0,0(+8); j Lend(+4); L: op; Lend: */
                rvw(e, 0x63u | (0u<<31) | (0u<<25) | (0u<<20) | (11u<<15) | (0u<<12) | (6u<<8) | (0u<<7)); /* beqz a1, +12 */
                if(op==12) rv_rem(e,10,10,11); else rv_div(e,10,10,11);
                rvw(e, 0x6Fu | (4u<<21) | (0u<<7));  /* j +8 -> Lend */
                rv_li(e,10,0);
                rv_push(e,10); push_ty('I');
                break; }
            case 14: { char t=top_ty(); pop_ty(); rv_popd(e,0);
                if(t=='I'){ rv_fmv_x_d(e,10,0); rv_fcvt_d_l(e,0,10); }
                rv_fsqrt_d(e,0,0); rv_pushd(e,0); push_ty('F'); break; }
            case 15: { char t=top_ty(); pop_ty();
                if(t=='F'){ rv_popd(e,0); rv_fneg_d(e,0,0); rv_pushd(e,0); push_ty('F'); }
                else { rv_pop(e,10); rv_sub(e,10,0,10); rv_push(e,10); push_ty('I'); }
                break; }
            case 16: rv_pop(e,10); rv_addi(e,10,10,1); rv_push(e,10); push_ty('I'); break;
            case 17: rv_pop(e,10); rv_addi(e,10,10,-1); rv_push(e,10); push_ty('I'); break;
            case 18: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_and(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 19: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_or(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 20: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_xor(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 22: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_sll(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 23: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_srl(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 24: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10); rv_sra(e,10,10,11); rv_push(e,10); push_ty('I'); break;
            case 55: pop_ty(); rv_pop(e,10); rv_xori(e,10,10,-1); rv_push(e,10); push_ty('I'); break;
            case 26: case 27: case 28: case 29: case 30: case 31: { char tb=top_ty(); pop_ty(); char ta=top_ty(); pop_ty();
                if(ta=='F'||tb=='F'){
                    rv_popd(e,1); rv_popd(e,0);
                    if(ta=='I'){ rv_fmv_x_d(e,10,0); rv_fcvt_d_l(e,0,10); }
                    if(tb=='I'){ rv_fmv_x_d(e,10,1); rv_fcvt_d_l(e,1,10); }
                    if(op==26) rv_feq_d(e,10,0,1);
                    else if(op==27){ rv_feq_d(e,10,0,1); rv_seqz(e,10,10); }
                    else if(op==28) rv_flt_d(e,10,0,1);
                    else if(op==29) rv_flt_d(e,10,1,0);
                    else if(op==30) rv_fle_d(e,10,0,1);
                    else rv_fle_d(e,10,1,0);
                    rv_push(e,10); }
                else {
                    rv_pop(e,11); rv_pop(e,10);
                    if(op==26){ rv_xor(e,12,10,11); rv_seqz(e,10,12); }
                    else if(op==27){ rv_xor(e,12,10,11); rv_snez(e,10,12); }
                    else if(op==28) rv_slt(e,10,10,11);
                    else if(op==29) rv_slt(e,10,11,10);
                    else if(op==30){ rv_slt(e,12,11,10); rv_seqz(e,10,12); }
                    else { rv_slt(e,12,10,11); rv_seqz(e,10,12); }
                    rv_push(e,10);
                }
                push_ty('I'); break; }
            case 57: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10);
                rv_snez(e,10,10); rv_snez(e,11,11); rv_and(e,10,10,11); rv_push(e,10); break;
            case 58: pop_ty(); pop_ty(); rv_pop(e,11); rv_pop(e,10);
                rv_snez(e,10,10); rv_snez(e,11,11); rv_or(e,10,10,11); rv_push(e,10); break;
            case 21: pop_ty(); rv_pop(e,10); rv_seqz(e,10,10); rv_push(e,10); break;
            case 32: addrvfix(e->n, a, 1); rvw(e, 0x6Fu | (0u<<7)); break;  /* j target */
            case 33: pop_ty(); rv_pop(e,10); addrvfix(e->n, a, 0);
                rvw(e, 0x63u | (10u<<15) | (0u<<20) | (0u<<12) | 0x63u); break;  /* beq a0, x0, target (JZ) */
            case 34: pop_ty(); rv_pop(e,10); addrvfix(e->n, a, 0);
                rvw(e, 0x63u | (10u<<15) | (0u<<20) | (1u<<12) | 0x63u); break;  /* bne a0, x0, target (JNZ) */
            case 53: pop_ty(); rv_pop(e,10);
                rv_addi(e,22,22,-16);
                rv_sd(e,10,22,0);
                rv_sd(e,0,22,8);
                break;
            case 54: rv_ld(e,10,22,(int32_t)(a*16+8)); rv_push(e,10); push_ty('I'); break;
            case 37: /* LOOP */
                rv_ld(e,6,22,0);
                rv_addi(e,6,6,-1);
                rv_sd(e,6,22,0);
                rv_ld(e,7,22,8);
                rv_addi(e,7,7,1);
                rv_sd(e,7,22,8);
                addrvfix(e->n, a, 0);
                rvw(e, 0x63u | (6u<<20) | (0u<<15) | (4u<<12) | 0x63u);  /* blt x0, t0, target */
                rv_addi(e,22,22,16);
                break;
            case 40: { int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                if(s*8 >= -2048 && s*8 <= 2047){ rv_ld(e,10,20,s*8); }
                else { rv_li(e,5,s*8); rv_add(e,5,20,5); rv_ld(e,10,5,0); }
                rv_push(e,10); push_ty(sym_float[s]?'F':'I'); break; }
            case 41: { int s=glob_slot((int64_t)a);
                if(s<0){ fprintf(stderr,"techbin: unknown global addr %d\n",a); return 0; }
                pop_ty(); rv_pop(e,10);
                if(s*8 >= -2048 && s*8 <= 2047){ rv_sd(e,10,20,s*8); }
                else { rv_li(e,5,s*8); rv_add(e,5,20,5); rv_sd(e,10,5,0); }
                break; }
            case 35: {
                if(a==15){ char t=top_ty(); pop_ty(); rv_popd(e,0);
                    if(t=='I'){ rv_fmv_x_d(e,10,0); rv_fcvt_d_l(e,0,10); }
                    rv_fsqrt_d(e,0,0); rv_pushd(e,0); push_ty('F'); break; }
                if(a<53){ fprintf(stderr,"techbin: builtin %d unsupported at instr %d\n",a,i); return 0; }
                int fid=a-53;
                for(int ai=0; ai<fn_ac[fid]; ai++) pop_ty();
                addrvfix(e->n, fn_cs[fid], 1);
                rvw(e, 0x6Fu | (1u<<7));   /* jal ra, target */
                push_ty('I'); break; }
            case 36: { int fid=fn_of_instr[i];
                int fr = (fn_nl[fid]*8 + 2048 + 15) & ~15;
                rv_li(e,5,fr-16); rv_add(e,5,2,5); rv_ld(e,1,5,0); rv_ld(e,22,5,8);
                rv_li(e,5,fr); rv_add(e,2,2,5);
                rv_ret(e); break; }
            case 59: rv_ld(e,10,2,(int32_t)(a*8)); rv_push(e,10); push_ty('I'); break;
            case 60: pop_ty(); rv_pop(e,10); rv_sd(e,10,2,(int32_t)(a*8)); break;
            case 50: { char t=top_ty(); pop_ty();
                if(t=='F'){ rv_popd(e,0); rv_fmv_x_d(e,10,0); rv_out_f(e); }
                else { rv_pop(e,10); rv_out(e); }
                break; }
            case 51: break;
            case 52: /* HALT */
                rv_li(e,5,6144); rv_add(e,2,2,5);
                rv_ld(e,22,2,48);
                rv_ld(e,21,2,40);
                rv_ld(e,20,2,32);
                rv_ld(e,19,2,24);
                rv_ld(e,18,2,16);
                rv_ld(e,9,2,8);
                rv_ld(e,8,2,0);
                rv_ld(e,1,2,56);   /* restore ra */
                rv_addi(e,2,2,64);
                rv_ret(e);
                break;
            default: fprintf(stderr,"techbin: op %d unsupported at instr %d\n",op,i); return 0;
        }
    }
    /* append literal pool (8-byte entries) */
    size_t pool_start = e->n;
    for(int k=0;k<nrvpool;k++) for(int i=0;i<8;i++) eput(e, rv_lits.b[k*8+i]);
    /* patch branches: offsets in bytes */
    for(int k=0;k<nrvfix;k++){
        size_t pc = rvfix[k].off;
        size_t tgt = instr_off[rvfix[k].target];
        int64_t rel = (int64_t)(tgt - pc);
        uint32_t w = (uint32_t)(e->b[pc] | ((uint32_t)e->b[pc+1]<<8) | ((uint32_t)e->b[pc+2]<<16) | ((uint32_t)e->b[pc+3]<<24));
        if(rvfix[k].kind==1){ /* J-type: preserve rd + opcode (bits 19:0) */
            uint32_t imm = (uint32_t)(rel & 0x1FFFFF);
            w = (w & 0x000FFFFFu) | ((imm>>20 & 1)<<31) | ((imm>>1 & 0x3FF)<<21) | ((imm>>11 & 1)<<20) | ((imm>>12 & 0xFF)<<12);
        } else { /* B-type */
            uint32_t imm = (uint32_t)(rel & 0x1FFF);
            w = (w & 0x01FFF07Fu) | ((imm>>12 & 1)<<31) | ((imm>>5 & 0x3F)<<25) | ((imm>>1 & 0xF)<<8) | ((imm>>11 & 1)<<7);
        }
        e->b[pc]=(uint8_t)w; e->b[pc+1]=(uint8_t)(w>>8); e->b[pc+2]=(uint8_t)(w>>16); e->b[pc+3]=(uint8_t)(w>>24);
    }
    /* patch pool pcrel pairs */
    for(int k=0;k<nrvpool;k++){
        size_t pc = rvpool[k].off;
        int64_t dist = (int64_t)(pool_start + 8*rvpool[k].lit) - (int64_t)pc;
        int64_t hi = (dist + 0x800) >> 12;
        int32_t lo = (int32_t)(dist - (hi << 12));
        uint32_t w1 = (uint32_t)(e->b[pc] | ((uint32_t)e->b[pc+1]<<8) | ((uint32_t)e->b[pc+2]<<16) | ((uint32_t)e->b[pc+3]<<24));
        w1 = (w1 & 0x00000FFFu) | ((uint32_t)(hi & 0xFFFFF) << 12);
        e->b[pc]=(uint8_t)w1; e->b[pc+1]=(uint8_t)(w1>>8); e->b[pc+2]=(uint8_t)(w1>>16); e->b[pc+3]=(uint8_t)(w1>>24);
        uint32_t w2 = (uint32_t)(e->b[pc+4] | ((uint32_t)e->b[pc+5]<<8) | ((uint32_t)e->b[pc+6]<<16) | ((uint32_t)e->b[pc+7]<<24));
        w2 = (w2 & 0x000FFFFFu) | ((uint32_t)(lo & 0xFFF) << 20);
        e->b[pc+4]=(uint8_t)w2; e->b[pc+5]=(uint8_t)(w2>>8); e->b[pc+6]=(uint8_t)(w2>>16); e->b[pc+7]=(uint8_t)(w2>>24);
    }
    return 1;
}

/* ---------------- loader / runner ---------------- */
typedef void (*jitfn)(int64_t *stack, int64_t *out, int64_t *outn, int64_t *glob, uint8_t *flags);

/* ---------------- L2: .tec register-IR -> x86-64 (plan 2.1-2.3) -----------
 * Consumes a .tec from mcp/regalloc.tech and emits native code that keeps
 * every value in the linear-scanned homes (rbx, r10..r15) with spills to a
 * C-stack frame.  No operand stack, no PUSH/POP/DUP/SWAP/DROP records —
 * those ops never reach here (2.3).  Entry ABI identical to jit_compile:
 * fn(rdi=stack, rsi=out, rdx=&outn, rcx=glob, r8=flags); glob slots are the
 * .tec's dense sym table, numeric-only (v1 eligibility guaranteed that).
 *
 * Frame layout (rbp frame, 5 callee-saved regs preserved):
 *   [rsp+0]  out ptr       [rsp+8]  &outn       [rsp+16] glob      [rsp+24] flags
 *   [rsp+32 ..] spill slots (slot*8)
 *   [rsp+32+nspill*8 .. +6144] loop-cell stack, r9 growing downward
 *
 * Constraint-reserved: rax/rdx idiv+OUT index scratch; rcx shift count and
 * glob-reload scratch.  All emitted instructions use disp32 for rsp slots.
 */
static uint8_t *tecd; static long tecn; static size_t tecp;
static int64_t nglob_out;
static uint8_t tr8(void){ return tecp<(size_t)tecn?tecd[tecp++]:0; }
static uint64_t tr64(void){ uint64_t v=0; for(int i=0;i<8;i++) v|=((uint64_t)tr8())<<(8*i); return v; }
static uint16_t tr16(void){ uint16_t v=tr8(); return (uint16_t)(v|((uint16_t)tr8()<<8)); }

static const int home_enc[7]={3,10,11,12,13,14,15};   /* rbx r10 r11 r12 r13 r14 r15 */

/* low-level x86 emitters; enc inputs are architectural (0..15) */
static void xrex(EBuf*e,int rhi,int bhi){ eput(e,(uint8_t)(0x48|((rhi?1:0)<<2)|(bhi?1:0))); }
static void xmodrm(EBuf*e,int mod,int reg,int rm){ eput(e,(uint8_t)(((mod&3)<<6)|((reg&7)<<3)|(rm&7))); }
static void xmov_rr(EBuf*e,int d,int s){ if(d==s)return; xrex(e,(s>>3)&1,(d>>3)&1); eput(e,0x89); xmodrm(e,3,s,d); }
static void xmov_ldrsp(EBuf*e,int d,int off){ xrex(e,(d>>3)&1,0); eput(e,0x8B); xmodrm(e,2,d,4); eput(e,0x24); eimm32(e,off); }
static void xmov_strsp(EBuf*e,int off,int s){ xrex(e,(s>>3)&1,0); eput(e,0x89); xmodrm(e,2,s,4); eput(e,0x24); eimm32(e,off); }
static void xmov_ri(EBuf*e,int d,int64_t imm){
    if((int64_t)(int32_t)imm==imm){ xrex(e,0,(d>>3)&1); eput(e,0xC7); xmodrm(e,3,0,d); eimm32(e,(int32_t)imm); }
    else { xrex(e,0,(d>>3)&1); eput(e,(uint8_t)(0xB8+(d&7))); er64(e,(uint64_t)imm); }
}
static void xalu_rr(EBuf*e,int opc,int d,int s){ xrex(e,(s>>3)&1,(d>>3)&1); eput(e,(uint8_t)opc); xmodrm(e,3,s,d); }
static void xalu_rsp(EBuf*e,int opc,int d,int off){ xrex(e,(d>>3)&1,0); eput(e,(uint8_t)opc); xmodrm(e,2,d,4); eput(e,0x24); eimm32(e,off); }
static void ximul_rr(EBuf*e,int d,int s){ xrex(e,(d>>3)&1,(s>>3)&1); eput(e,0x0F); eput(e,0xAF); xmodrm(e,3,d,s); }
static void ximul_rsp(EBuf*e,int d,int off){ xrex(e,(d>>3)&1,0); eput(e,0x0F); eput(e,0xAF); xmodrm(e,2,d,4); eput(e,0x24); eimm32(e,off); }
static void xshx(EBuf*e,int digit,int d){ xrex(e,0,(d>>3)&1); eput(e,0xD3); xmodrm(e,3,digit,d); }
static void xgrp(EBuf*e,int opc,int digit,int d){ xrex(e,0,(d>>3)&1); eput(e,(uint8_t)opc); xmodrm(e,3,digit,d); }  /* F7/FF /digit */
static void xtest_rr(EBuf*e,int d){ xrex(e,(d>>3)&1,(d>>3)&1); eput(e,0x85); xmodrm(e,3,d,d); }
static void xsetcc(EBuf*e,int cc,int d){
    eput(e,0x0F); eput(e,(uint8_t)(0x90|cc)); eput(e,0xC0);          /* setcc al */
    if((d>>3)&1){ eput(e,(uint8_t)(0x40|0x4)); }                     /* REX.R for zx dst */
    eput(e,0x0F); eput(e,0xB6); xmodrm(e,3,d,0);                     /* movzx d, al (32b -> zero-extend) */
}

/* abstract-operand helpers: x<128 -> home enc; 128+s -> [rsp+32+s*8] */
static int xenc(int x){ return home_enc[x&7]; }
static int xsp(int x){ return 32 + (x - 128)*8; }
static void xloadv(EBuf*e,int denc,int x){ if(x<128) xmov_rr(e,denc,xenc(x)); else xmov_ldrsp(e,denc,xsp(x)); }
static void xstorev(EBuf*e,int x,int senc){ if(x<128) xmov_rr(e,xenc(x),senc); else xmov_strsp(e,xsp(x),senc); }

enum { RAX=0, RCX=1, RDX=2 };

static int emit_tec_x86(EBuf *code){
    /* ---- parse header ---- */
    if(tecn<72 || memcmp(tecd,"TECREG\0\0",8)){ fprintf(stderr,"techbin-reg: bad .tec magic\n"); return 0; }
    tecp=8;
    uint64_t ver=tr64(), nvr=tr64(), nrec=tr64(), nlab=tr64(), nhome=tr64(), nspill=tr64(), nglob=tr64(), flg=tr64();
    if(ver!=1){ fprintf(stderr,"techbin-reg: .tec version %llu unsupported\n",(unsigned long long)ver); return 0; }
    if(nhome!=14){ fprintf(stderr,"techbin-reg: homes table %llu != 14 (wrong arch table)\n",(unsigned long long)nhome); return 0; }
    if(!(flg&1)){ fprintf(stderr,"techbin-reg: .tec marked ineligible\n"); return 0; }
    if(nrec>1000000 || nlab>4096 || nspill>120 || nglob>65536){
        fprintf(stderr,"techbin-reg: implausible sizes\n"); return 0;
    }
    static const uint16_t want_homes[14]={3,10,11,12,13,14,15,0,1,2,6,7,8,9};
    for(int i=0;i<14;i++){ if(tr16()!=want_homes[i]){ fprintf(stderr,"techbin-reg: homes table mismatch at %d\n",i); return 0; } }
    tecp += (size_t)nvr;      /* phys map (allocation already baked into records) */
    tecp += (size_t)nvr;      /* slot map */
    static int64_t rg_ad[65536];
    for(uint64_t i=0;i<nglob;i++){ rg_ad[i]=(int64_t)tr64(); uint64_t kd=tr64(); if(kd!=0){ fprintf(stderr,"techbin-reg: non-int global in sym table\n"); return 0; } }
    nglob_out = nglob;
    /* ---- records into flat arrays ---- */
    static uint8_t rop[1000000], rd8[1000000], ra8[1000000], rb8[1000000];
    static uint32_t raux[1000000];
    static int64_t rimm[1000000];
    for(uint64_t i=0;i<nrec;i++){
        int op=tr8(), d=tr8(), a=tr8(), b=tr8();
        uint32_t aux=(uint32_t)tr8()|((uint32_t)tr8()<<8)|((uint32_t)tr8()<<16)|((uint32_t)tr8()<<24);
        int64_t imm=(int64_t)tr64();
        /* operand validation: 0..6 homes, 255 none, 128+s spill within nspill */
        int ok=1;
        int f[3]={d,a,b};
        for(int k=0;k<3;k++){ int v=f[k]; if(v==255) continue; if(v<128){ if(v>=7) ok=0; } else if(v-128>=(int)nspill) ok=0; }
        if(!ok){ fprintf(stderr,"techbin-reg: bad operand on record %llu\n",(unsigned long long)i); return 0; }
        if(op>38){ fprintf(stderr,"techbin-reg: bad op %d on record %llu\n",op,(unsigned long long)i); return 0; }
        if((op==32||op==33||op==34||op==35) && aux>=nlab){ fprintf(stderr,"techbin-reg: bad label %u on record %llu\n",aux,(unsigned long long)i); return 0; }
        rop[i]=(uint8_t)op; rd8[i]=(uint8_t)d; ra8[i]=(uint8_t)a; rb8[i]=(uint8_t)b;
        raux[i]=aux; rimm[i]=imm;
    }
    /* ---- frames ---- */
    int FR = 32 + (int)nspill*8 + 6144;
    /* label anchors + fixups */
    static size_t laboff[4096];
    static size_t fixpos[65536]; static int fixlab[65536]; static int nfix2=0;
    nfix2=0;
    /* ---- prologue ---- */
    eput(code,0x55);                                   /* push rbp */
    eput(code,0x48); eput(code,0x89); eput(code,0xE5); /* mov rbp,rsp */
    eput(code,0x53);                                   /* push rbx */
    eput(code,0x41); eput(code,0x54);                  /* push r12 */
    eput(code,0x41); eput(code,0x55);                  /* push r13 */
    eput(code,0x41); eput(code,0x56);                  /* push r14 */
    eput(code,0x41); eput(code,0x57);                  /* push r15 */
    eput(code,0x48); eput(code,0x81); eput(code,0xEC); eimm32(code,FR);        /* sub rsp,FR */
    eput(code,0x48); eput(code,0x89); eput(code,0x74); eput(code,0x24); eput(code,0x00);   /* mov [rsp+0],rsi (out) */
    eput(code,0x48); eput(code,0x89); eput(code,0x54); eput(code,0x24); eput(code,0x08);   /* mov [rsp+8],rdx (&outn) */
    eput(code,0x48); eput(code,0x89); eput(code,0x4C); eput(code,0x24); eput(code,0x10);   /* mov [rsp+16],rcx (glob) */
    eput(code,0x4C); eput(code,0x89); eput(code,0x44); eput(code,0x24); eput(code,0x18);   /* mov [rsp+24],r8 (flags) */
    eput(code,0x4C); eput(code,0x8D); eput(code,0x8C); eput(code,0x24); eimm32(code,32+(int)nspill*8+6144); /* lea r9,[rsp+...] (loop base) */

    for(uint64_t i=0;i<nrec;i++){
        int op=rop[i], d=rd8[i], a=ra8[i], b=rb8[i];
        uint32_t aux=raux[i]; int64_t imm=rimm[i];
        int DSP = (d<128) ? xenc(d) : RAX;
        switch(op){
        case 0: break;                                                          /* NOP */
        case 1: {                                                               /* LI d,imm */
            if(d<128) xmov_ri(code,DSP,imm);
            else { xmov_ri(code,RAX,imm); xmov_strsp(code,xsp(d),RAX); }
            break; }
        case 2: {                                                               /* MOV d,a */
            if(d==a) break;
            if(d<128){ if(a<128) xmov_rr(code,DSP,xenc(a)); else xmov_ldrsp(code,DSP,xsp(a)); }
            else { if(a<128) xmov_strsp(code,xsp(d),xenc(a)); else { xmov_ldrsp(code,RAX,xsp(a)); xmov_strsp(code,xsp(d),RAX); } }
            break; }
        case 3: case 4: case 5: case 8: case 9: case 10: {                      /* ALU/MUL */
            int opc = op==3?0x01: op==4?0x29: op==8?0x21: op==9?0x09: 0x31;
            int ismul = (op==5), comm = (op!=4);
            if(d==b && !comm && d!=a){
                /* d = a - b with d==b: compute in rcx */
                xloadv(code,RCX,a);
                if(b<128) xalu_rr(code,0x29,RCX,xenc(b)); else xalu_rsp(code,0x29,RCX,xsp(b));
                xstorev(code,d,RCX);
                break;
            }
            if(d!=a){ xloadv(code,DSP,a); }
            if(ismul){ if(b<128) ximul_rr(code,DSP,xenc(b)); else ximul_rsp(code,DSP,xsp(b)); }
            else { if(b<128) xalu_rr(code,opc,DSP,xenc(b)); else xalu_rsp(code,opc,DSP,xsp(b)); }
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 6: case 7: {                                                       /* MOD / IDIV */
            xloadv(code,RAX,a);
            xloadv(code,RCX,b);
            xtest_rr(code,RCX);
            /* division path: cqo(2) idiv(3) result-move(3 or 0) jmp(2) */
            int movt = (op==6) ? 3 : ((d<128)?3:0);
            int zsize = (d<128) ? 7 : 11;
            eput(code,0x74); eput(code,(uint8_t)(2+3+movt+2));                   /* jz .Z */
            eput(code,0x48); eput(code,0x99);                                    /* cqo */
            eput(code,0x48); eput(code,0xF7); eput(code,0xF9);                   /* idiv rcx */
            if(op==6){ eput(code,0x48); eput(code,0x89); eput(code,0xD0); }      /* MOD: rax = rdx */
            if(d<128){ if(!(op==7 && DSP==RAX)) xmov_rr(code,DSP,RAX); }
            else if(movt) xmov_strsp(code,xsp(d),RAX);
            eput(code,0xEB); eput(code,(uint8_t)zsize);                          /* jmp .end */
            /* .Z: d = 0 (vm semantics: x%0 == 0, x/0 == 0) */
            if(d<128){ xmov_ri(code,DSP,0); }
            else { eput(code,0x48); eput(code,0xC7); eput(code,0x84); eput(code,0x24); eimm32(code,xsp(d)); eimm32(code,0); }
            break; }
        case 11: case 12: case 13: case 14: {                                   /* SHL/SHR/SAR/ROTL */
            int digit = op==11?4: op==12?5: op==13?7: 0;
            if(d!=a || d>=128) xloadv(code,DSP,a);
            xloadv(code,RCX,b);
            xshx(code,digit,DSP);
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 15: case 16: case 17: case 19: {                                   /* NEG/INC/DEC/BNOT */
            if(d!=a || d>=128) xloadv(code,DSP,a);
            if(op==15) xgrp(code,0xF7,3,DSP);
            else if(op==16) xgrp(code,0xFF,0,DSP);
            else if(op==17) xgrp(code,0xFF,1,DSP);
            else xgrp(code,0xF7,2,DSP);
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 18: {                                                              /* LNOT */
            if(d!=a || d>=128) xloadv(code,DSP,a);
            xtest_rr(code,DSP);
            xsetcc(code,4,DSP);                                                  /* sete */
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 20: case 21: case 22: case 23: case 24: case 25: {                 /* compares */
            int cc = op==20?4: op==21?5: op==22?12: op==23?15: op==24?14: 13;    /* e,ne,l,g,le,ge */
            /* cmp a,b : computes a-b (a must be the modrm.rm side) */
            if(a<128){ if(b<128) xalu_rr(code,0x39,xenc(a),xenc(b)); else xalu_rsp(code,0x39,xenc(a),xsp(b)); }
            else { xloadv(code,RCX,a);
                   if(b<128) xalu_rr(code,0x39,RCX,xenc(b)); else xalu_rsp(code,0x39,RCX,xsp(b)); }
            xsetcc(code,cc,DSP);
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 26: case 27: {                                                     /* LAND / LOR */
            xloadv(code,RAX,a); xtest_rr(code,RAX);
            eput(code,0x0F); eput(code,0x95); eput(code,0xC0);                   /* setne al */
            xloadv(code,RCX,b); xtest_rr(code,RCX);
            eput(code,0x0F); eput(code,0x95); eput(code,0xC1);                   /* setne cl */
            eput(code,(uint8_t)(op==26?0x20:0x08)); eput(code,0xC8);             /* and/or al,cl */
            if((DSP>>3)&1) eput(code,0x44);                                      /* REX.R (hi dst!) */
            eput(code,0x0F); eput(code,0xB6); xmodrm(code,3,DSP,0);              /* movzx DSP, al */
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 28: {                                                              /* GVL d,aux */
            xmov_ldrsp(code,RCX,16);
            /* mov DSP,[rcx+aux*8] */
            xrex(code,(DSP>>3)&1,0); eput(code,0x8B); xmodrm(code,2,DSP,1); eimm32(code,(int32_t)aux*8);
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 29: {                                                              /* GVS aux,a */
            xmov_ldrsp(code,RCX,16);
            xloadv(code,RAX,a);
            eput(code,0x48); eput(code,0x89); xmodrm(code,2,0,1); eimm32(code,(int32_t)aux*8); /* mov [rcx+aux*8],rax */
            break; }
        case 30: {                                                              /* ILOAD d,aux */
            xrex(code,(DSP>>3)&1,1); eput(code,0x8B); xmodrm(code,2,DSP,1); eimm32(code,(int32_t)aux*16+8);
            if(d>=128) xmov_strsp(code,xsp(d),RAX);
            break; }
        case 31: {                                                              /* LOOPINIT a */
            eput(code,0x49); eput(code,0x83); eput(code,0xE9); eput(code,0x10);  /* sub r9,16 */
            if(a<128){ xrex(code,(xenc(a)>>3)&1,1); eput(code,0x89); xmodrm(code,0,xenc(a),1); }
            else { xmov_ldrsp(code,RAX,xsp(a)); eput(code,0x49); eput(code,0x89); eput(code,0x01); /* mov [r9],rax */ }
            eput(code,0x49); eput(code,0xC7); eput(code,0x41); eput(code,0x08); eimm32(code,0); /* mov qword[r9+8],0 */
            break; }
        case 32: {                                                              /* LOOP aux=label */
            eput(code,0x49); eput(code,0xFF); eput(code,0x09);                   /* dec qword[r9] */
            eput(code,0x49); eput(code,0xFF); eput(code,0x41); eput(code,0x08);  /* inc qword[r9+8] */
            eput(code,0x49); eput(code,0x83); eput(code,0x39); eput(code,0x00);  /* cmp qword[r9],0 */
            eput(code,0x0F); eput(code,0x8F); fixpos[nfix2]=code->n; fixlab[nfix2]=(int)aux; nfix2++; eimm32(code,0); /* jg */
            eput(code,0x49); eput(code,0x83); eput(code,0xC1); eput(code,0x10);  /* add r9,16 */
            break; }
        case 33: { eput(code,0xE9); fixpos[nfix2]=code->n; fixlab[nfix2]=(int)aux; nfix2++; eimm32(code,0); break; } /* JMP */
        case 34: case 35: {                                                     /* JZ / JNZ */
            if(a<128) xtest_rr(code,xenc(a));
            else { xmov_ldrsp(code,RAX,xsp(a)); xtest_rr(code,RAX); }
            eput(code,0x0F); eput(code,(uint8_t)(op==34?0x84:0x85));
            fixpos[nfix2]=code->n; fixlab[nfix2]=(int)aux; nfix2++; eimm32(code,0);
            break; }
        case 36: {                                                              /* OUT a (int) */
            xmov_ldrsp(code,RDX,8);                                              /* rdx = &outn */
            eput(code,0x48); eput(code,0x8B); eput(code,0x02);                   /* mov rax,[rdx] */
            xmov_ldrsp(code,6,0);                                                /* rsi = out */
            if(a<128){ xrex(code,(xenc(a)>>3)&1,0); eput(code,0x89); xmodrm(code,0,xenc(a),4); eput(code,0xC6); }
            else { xmov_ldrsp(code,RCX,xsp(a)); eput(code,0x48); eput(code,0x89); eput(code,0x0C); eput(code,0xC6); }
            eput(code,0x48); eput(code,0xFF); eput(code,0x02);                   /* inc qword [rdx] */
            break; }
        case 37: laboff[aux]=code->n; break;                                    /* LABEL anchor */
        case 38: {                                                              /* HALT: epilogue */
            eput(code,0x48); eput(code,0x8D); eput(code,0x65); eput(code,0xD8);  /* lea rsp,[rbp-40] */
            eput(code,0x41); eput(code,0x5F);                                    /* pop r15 */
            eput(code,0x41); eput(code,0x5E); eput(code,0x5D);                   /* pop r14, r13 */
            eput(code,0x41); eput(code,0x5C);                                    /* pop r12 */
            eput(code,0x5B); eput(code,0x5D); eput(code,0xC3);                   /* pop rbx, rbp, ret */
            break; }
        default: fprintf(stderr,"techbin-reg: record %llu op %d unsupported\n",(unsigned long long)i,op); return 0;
        }
    }
    /* trailing safety epilogue (unreachable when HALT exists) */
    eput(code,0x48); eput(code,0x8D); eput(code,0x65); eput(code,0xD8);
    eput(code,0x41); eput(code,0x5F); eput(code,0x41); eput(code,0x5E); eput(code,0x41); eput(code,0x5D);
    eput(code,0x41); eput(code,0x5C); eput(code,0x5B); eput(code,0x5D); eput(code,0xC3);
    /* patch label fixups */
    for(int k=0;k<nfix2;k++){
        int64_t rel = (int64_t)laboff[fixlab[k]] - (int64_t)(fixpos[k]+4);
        int32_t r32=(int32_t)rel;
        for(int j=0;j<4;j++) code->b[fixpos[k]+j]=(uint8_t)((uint32_t)r32>>(8*j));
    }
    return 1;
}

int main(int argc, char **argv){
    if(argc<3){ fprintf(stderr,"usage: techbin <in.tbc> <out.techbin> | techbin-run <out.techbin> | techbin-cross <arch 2|3> <in.tbc> <out.techbin> | techbin-reg <in.tec> <out.techbin>\n"); return 2; }
    if(strcmp(argv[1],"techbin-reg")==0){
        /* L2 path: .tec register IR (from mcp/regalloc.tech) -> native v2 */
        if(argc<4){ fprintf(stderr,"techbin-reg: need <in.tec> <out.techbin>\n"); return 2; }
        FILE *lf=fopen(argv[2],"rb"); if(!lf){ fprintf(stderr,"techbin-reg: cannot open %s\n",argv[2]); return 1; }
        fseek(lf,0,SEEK_END); tecn=ftell(lf); fseek(lf,0,SEEK_SET);
        tecd=malloc((size_t)tecn); if(fread(tecd,1,(size_t)tecn,lf)!=(size_t)tecn){ fclose(lf); return 1; }
        fclose(lf);
        EBuf code={0};
        if(!emit_tec_x86(&code)){ fprintf(stderr,"techbin-reg: rejected\n"); return 1; }
        FILE *f=fopen(argv[3],"wb"); if(!f){ fprintf(stderr,"techbin-reg: cannot write %s\n",argv[3]); return 1; }
        fwrite("TECHBIN\0",1,8,f);
        uint8_t hdr[24]={0};
        hdr[8]=2; hdr[9]=0;
        hdr[10]=1; hdr[11]=0;
        hdr[16]=3; hdr[17]=0;
        fwrite(hdr,1,24,f);
        uint64_t z=0;
        fwrite(&z,8,1,f);
        fwrite(&z,8,1,f);
        uint64_t nc=code.n+8+(uint64_t)nglob_out*16+8;
        fwrite(&nc,8,1,f);
        fwrite(&nglob_out,8,1,f);
        for(int64_t i=0;i<nglob_out;i++){ int64_t kd=0, sz=0; fwrite(&kd,8,1,f); fwrite(&sz,8,1,f); }
        int64_t nstr=0; fwrite(&nstr,8,1,f);
        fwrite(code.b,1,code.n,f);
        fclose(f);
        fprintf(stderr,"techbin-reg: %s -> %s (%zu bytes of native code, %lld syms)\n", argv[2], argv[3], code.n, (long long)nglob_out);
        return 0;
    }
    if(strcmp(argv[1],"techbin-cross")==0){
        if(argc<5){ fprintf(stderr,"techbin-cross: need <arch> <in.tbc> <out.techbin>\n"); return 2; }
        int arch = atoi(argv[2]);
        if(arch!=2 && arch!=3){ fprintf(stderr,"techbin-cross: arch must be 2 (AArch64) or 3 (RISC-V)\n"); return 2; }
        if(!load_tbc(argv[3])) return 1;
        EBuf code={0};
        int ok = (arch==2) ? emit_aarch64(&code) : emit_riscv64(&code);
        if(!ok){ fprintf(stderr,"techbin: JIT rejected program\n"); return 1; }
        FILE *f=fopen(argv[4],"wb"); if(!f){ fprintf(stderr,"techbin: cannot write %s\n",argv[4]); return 1; }
        fwrite("TECHBIN\0",1,8,f);
        uint8_t hdr[24]={0};
        hdr[8]=1; hdr[9]=0;            /* version 1 */
        hdr[10]=(uint8_t)arch; hdr[11]=0; /* arch */
        hdr[16]=3; hdr[17]=0;          /* section count 3 */
        fwrite(hdr,1,24,f);
        uint64_t z=0;
        fwrite(&z,8,1,f);              /* meta len */
        fwrite(&z,8,1,f);              /* tbc len */
        uint64_t nc=code.n+8;
        fwrite(&nc,8,1,f);
        int64_t g=nsym;
        fwrite(&g,8,1,f);
        fwrite(code.b,1,code.n,f);
        fclose(f);
        fprintf(stderr,"techbin: arch %d %s -> %s (%zu bytes of native code)\n", arch, argv[3], argv[4], code.n);
        return 0;
    }
    if(strcmp(argv[1],"techbin-run")==0){
        FILE *f=fopen(argv[2],"rb"); if(!f){ fprintf(stderr,"techbin-run: cannot open %s\n",argv[2]); return 1; }
        fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
        uint8_t *whole=malloc((size_t)n); if(fread(whole,1,(size_t)n,f)!=(size_t)n) return 1; fclose(f);
        if(memcmp(whole,"TECHBIN\0",8)){ fprintf(stderr,"techbin-run: bad header\n"); return 1; }
        int ver=whole[16] | (whole[17]<<8);   /* de-facto header layout: writer's hdr[] is offset by 8 */
        int arch=whole[18];
        if(arch!=1){ fprintf(stderr,"techbin-run: blob targets arch %d; this host runs arch 1 (x86-64)\n",arch); return 1; }
        if(ver!=1 && ver!=2){ fprintf(stderr,"techbin-run: unsupported blob version %d\n",ver); return 1; }
        size_t p=32;
        uint64_t meta_n=0; for(int i=0;i<8;i++) meta_n|=((uint64_t)whole[p+i])<<(8*i); p+=8; p+=meta_n;
        uint64_t tbc_n=0;  for(int i=0;i<8;i++) tbc_n |=((uint64_t)whole[p+i])<<(8*i); p+=8; p+=tbc_n;
        uint64_t nat_n=0;  for(int i=0;i<8;i++) nat_n |=((uint64_t)whole[p+i])<<(8*i); p+=8;
        uint8_t *nat=whole+p;
        int64_t ng; if(nat_n<8){ fprintf(stderr,"techbin-run: empty native section\n"); return 1; }
        memcpy(&ng, nat, 8);
        size_t hlen=8;
        static int64_t gkinds[65536], gsizes[65536];
        static int64_t strvals[65536];   /* materialized string consts by cp index */
        int64_t nstr=0;
        if(ver>=2){
            hlen += (size_t)ng*16;
            for(int64_t i=0;i<ng;i++){
                memcpy(&gkinds[i], nat+8+i*16, 8);
                memcpy(&gsizes[i], nat+8+i*16+8, 8);
            }
            memcpy(&nstr, nat+hlen, 8); hlen += 8;
            for(int64_t i=0;i<nstr;i++){
                int64_t ix, L;
                memcpy(&ix, nat+hlen, 8); hlen+=8;
                memcpy(&L,  nat+hlen, 8); hlen+=8;
                JObj *o=jobj_new(L, JK_STR); if(L>0){ memcpy(o->bytes, nat+hlen, (size_t)L); hlen+=(size_t)L; }
                if(ix>=0 && ix<65536) strvals[ix]=(int64_t)o;
            }
        }
        size_t code_len = nat_n - hlen;
        void *mem=mmap(NULL, code_len, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
        memcpy(mem, nat+hlen, code_len);
        if(mprotect(mem, code_len, PROT_READ|PROT_EXEC)){ perror("mprotect"); return 1; }
        int64_t *stack=calloc(1<<20,8);
        int64_t *out=calloc(4096,8);
        uint8_t *flags=calloc(4096,1);
        int64_t outn=0;
        int64_t *glob=calloc((size_t)(ng>0?ng:1)+1,8);
        /* L1 runtime: helper table + program args + object globals */
        static JRt R; memset(&R,0,sizeof R);
        R.fn[RT_BUF_LOAD]=(int64_t(*)(void*))rt_buf_load;
        R.fn[RT_BUF_STORE]=(int64_t(*)(void*))rt_buf_store;
        R.fn[RT_BUF_LOAD_F]=(int64_t(*)(void*))rt_buf_load_f;
        R.fn[RT_BUF_STORE_F]=(int64_t(*)(void*))rt_buf_store_f;
        R.fn[RT_BUF_STORE_F_I]=(int64_t(*)(void*))rt_buf_store_f_i;
        R.fn[RT_BUF_STORE_GROW]=(int64_t(*)(void*))rt_buf_store_grow;
        R.fn[RT_ARG]=(int64_t(*)(void*))rt_arg;
        R.fn[RT_STRBUF]=(int64_t(*)(void*))rt_strbuf;
        R.fn[RT_STRBUF_F]=(int64_t(*)(void*))rt_strbuf_f;
        R.fn[RT_MKSTR]=(int64_t(*)(void*))rt_mkstr;
        R.fn[RT_SLICE]=(int64_t(*)(void*))rt_slice;
        R.fn[RT_LOAD]=(int64_t(*)(void*))rt_load;
        R.fn[RT_SAVE]=(int64_t(*)(void*))rt_save;
        R.fn[RT_FNV1A]=(int64_t(*)(void*))rt_fnv1a;
        R.fn[RT_SYS_MS]=(int64_t(*)(void*))rt_sys_ms;
        R.fn[RT_SYS_RAND]=(int64_t(*)(void*))rt_sys_rand;
        R.fn[RT_COS]=(int64_t(*)(void*))rt_math_cos;
        R.fn[RT_SIN]=(int64_t(*)(void*))rt_math_sin;
        R.fn[RT_EXP]=(int64_t(*)(void*))rt_math_exp;
        R.fn[RT_LOG]=(int64_t(*)(void*))rt_math_log;
        R.fn[RT_FMOD]=(int64_t(*)(void*))rt_math_fmod;
        R.strtab=strvals;
        R.pargv=argv+3; R.pargc=argc-3; if(R.pargc<0) R.pargc=0;
        if(ver>=2) for(int64_t i=0;i<ng;i++){
            if(gkinds[i]==2) glob[i]=(int64_t)jobj_new(gsizes[i], JK_BUF);  /* buf */
            else if(gkinds[i]==3) glob[i]=(int64_t)jobj_new(0, JK_STR);      /* str */
        }
        glob[ng]=(int64_t)&R;                 /* shim table entry point */
        jitfn fn=(jitfn)mem;
        fn(stack, out, &outn, glob, flags);
        for(int64_t i=0;i<outn;i++){
            JObj *o = flags[i] ? NULL : jobj_of(out[i]);
            if(flags[i]) printf("%.6g\n", (double)*(double*)(&out[i]));
            else if(o && o->kind==JK_STR){ putchar(34); if(o->len>0) fwrite(o->bytes,1,(size_t)o->len,stdout); putchar(34); putchar(10); }
            else if(o){ /* buf[1, 2, ...]: vm fmt exactly (48-byte cap) */
                int64_t n = o->len < 48 ? o->len : 48;
                fputs("buf[", stdout);
                for(int64_t k=0;k<n;k++){ if(k) fputs(", ", stdout); printf("%u", o->bytes[k]); }
                if(o->len > n) fputs("\xE2\x80\xA6", stdout);
                puts("]"); }
            else printf("%lld\n",(long long)out[i]);
        }
        munmap(mem, code_len);
        return 0;
    }
    if(!load_tbc(argv[1])) return 1;
    EBuf code={0};
    if(!jit_compile(&code)){ fprintf(stderr,"techbin: JIT rejected program\n"); return 1; }
    FILE *f=fopen(argv[2],"wb"); if(!f){ fprintf(stderr,"techbin: cannot write %s\n",argv[2]); return 1; }
    fwrite("TECHBIN\0",1,8,f);
    uint8_t hdr[24]={0};
    hdr[8]=2; hdr[9]=0;            /* version 2: native section carries per-symbol meta (L1) */
    hdr[10]=1; hdr[11]=0;          /* arch 1 = x86-64 */
    hdr[16]=3; hdr[17]=0;          /* section count 3 */
    fwrite(hdr,1,24,f);
    uint64_t z=0;
    fwrite(&z,8,1,f);              /* meta len */
    fwrite(&z,8,1,f);              /* tbc len */
    int64_t nstr=0; for(int i=0;i<ncp;i++) if(cp_t[i]==2) nstr++;
    uint64_t strbytes=0; for(int i=0;i<ncp;i++) if(cp_t[i]==2) strbytes+=16+(uint64_t)cp_sn[i];
    uint64_t nc=code.n+8+(uint64_t)nsym*16+8+strbytes;
    fwrite(&nc,8,1,f);
    int64_t g=nsym;
    fwrite(&g,8,1,f);
    for(int i=0;i<nsym;i++){ int64_t kd=sym_kind[i], sz=sym_bsz[i];
        fwrite(&kd,8,1,f); fwrite(&sz,8,1,f); }
    fwrite(&nstr,8,1,f);
    for(int i=0;i<ncp;i++) if(cp_t[i]==2){
        int64_t ix=i, l=cp_sn[i]; fwrite(&ix,8,1,f); fwrite(&l,8,1,f);
        if(l>0) fwrite(cp_sb[i],1,(size_t)l,f);
    }
    fwrite(code.b,1,code.n,f);
    fclose(f);
    fprintf(stderr,"techbin: %s -> %s (%zu bytes of native code)\n", argv[1], argv[2], code.n);
    return 0;
}
