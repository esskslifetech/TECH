/* vm.c — the TECH machine.
 *
 * A single C program that interprets .tbc bytecode (TECH's own format).
 * This is the only non-.tech component: it plays the role of the CPU.
 * The compiler (bootstrap/stage1/compiler.tech) and the VM
 * (bootstrap/stage1/vm.tech) are written in TECH and run on this machine.
 *
 * Supports the full bytecode ISA + builtin library (print, set/buf/field
 * ops, len/abs/min/max/clamp/sqrt/pow, save/load, strbuf, fnv1a, f64bits,
 * arg, slice, kernels, image helpers).
 *
 * Build:  cc -O2 -o vm vm.c
 * Usage:  vm <program.tbc> [arg0 arg1 ...]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <time.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <pthread.h>

/* SHA-256 (FIPS 180-4) — machine-level builtin (Phase B / C2) */
static void sha256(const unsigned char *msg, size_t len, unsigned char out[32]) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    static const uint32_t H0[8] = {
        0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    uint32_t h[8]; memcpy(h, H0, sizeof(h));
    size_t total = ((len + 8) / 64 + 1) * 64;
    unsigned char *buf = malloc(total ? total : 1);
    memcpy(buf, msg, len);
    buf[len] = 0x80;
    memset(buf + len + 1, 0, total - len - 1);
    uint64_t bits = (uint64_t)len * 8;
    for (int i = 0; i < 8; i++) buf[total - 1 - i] = (unsigned char)(bits >> (8 * i));
    for (size_t off = 0; off < total; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)buf[off+i*4]<<24)|((uint32_t)buf[off+i*4+1]<<16)|((uint32_t)buf[off+i*4+2]<<8)|buf[off+i*4+3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ((w[i-15]>>7)|(w[i-15]<<25)) ^ ((w[i-15]>>18)|(w[i-15]<<14)) ^ (w[i-15]>>3);
            uint32_t s1 = ((w[i-2]>>17)|(w[i-2]<<15)) ^ ((w[i-2]>>19)|(w[i-2]<<13)) ^ (w[i-2]>>10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = ((e>>6)|(e<<26)) ^ ((e>>11)|(e<<21)) ^ ((e>>25)|(e<<7));
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = ((a>>2)|(a<<30)) ^ ((a>>13)|(a<<19)) ^ ((a>>22)|(a<<10));
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    free(buf);
    for (int i = 0; i < 8; i++) {
        out[i*4] = (unsigned char)(h[i]>>24); out[i*4+1] = (unsigned char)(h[i]>>16);
        out[i*4+2] = (unsigned char)(h[i]>>8); out[i*4+3] = (unsigned char)h[i];
    }
}

/* ------------------------------------------------------------------ */
/* tagged values                                                       */
/* ------------------------------------------------------------------ */
enum { T_INT, T_FLT, T_OBJ, T_NULL };

typedef struct {
    int tag;
    int64_t i;
    double f;
    void *p;
} V;

/* objects: kind 0 = byte buffer (buf), 1 = set (growable list),
   2 = string, 3 = data (named fields) */
enum { K_BUF, K_SET, K_STR, K_DATA };

typedef struct {
    int kind;
    size_t len, cap;
    uint8_t *bytes;      /* K_BUF / K_STR */
    V *items;            /* K_SET */
    /* K_DATA */
    char **fnames;
    V *fvals;
    int nfields;
} Obj;

static V v_int(int64_t i) { V v = {T_INT, i, 0, NULL}; return v; }
static V v_flt(double f) { V v = {T_FLT, 0, f, NULL}; return v; }
static V v_obj(Obj *o) { V v = {T_OBJ, 0, 0, o}; return v; }
static V v_null(void) { V v = {T_NULL, 0, 0, NULL}; return v; }

static Obj *obj_new(int kind) {
    Obj *o = calloc(1, sizeof(Obj));
    o->kind = kind;
    return o;
}

static void obj_grow_bytes(Obj *o, size_t need) {
    if (need <= o->cap) return;
    size_t nc = o->cap ? o->cap : 16;
    while (nc < need) nc *= 2;
    o->bytes = realloc(o->bytes, nc);
    memset(o->bytes + o->cap, 0, nc - o->cap);
    o->cap = nc;
}

static void obj_set_bytes(Obj *o, size_t need) {
    obj_grow_bytes(o, need);
    if (o->len < need) o->len = need;
}

static void str_terminate(Obj *o) {
    if (o->kind == K_STR) {
        obj_grow_bytes(o, o->len + 1);
        o->bytes[o->len] = 0;
    }
}

static void set_grow(Obj *o, size_t idx) {
    if (idx < o->len) return;
    size_t nc = o->cap ? o->cap : 8;
    while (nc <= idx) nc *= 2;
    o->items = realloc(o->items, nc * sizeof(V));
    while (o->cap < nc) { o->items[o->cap] = v_int(0); o->cap++; }
    while (o->len <= idx) o->len++;
}

/* ------------------------------------------------------------------ */
/* decode .tbc                                                         */
/* ------------------------------------------------------------------ */
static uint8_t *data; static size_t dlen;
static size_t rp;

static uint8_t r8(void) { return data[rp++]; }

static uint64_t rvar(void) {
    uint64_t v = 0; int sh = 0;
    for (;;) {
        uint8_t b = r8();
        v |= (uint64_t)(b & 0x7F) << sh;
        if (!(b & 0x80)) return v;
        sh += 7;
    }
}

static int64_t rzig(void) {
    uint64_t v = rvar();
    return (int64_t)((v >> 1) ^ -(int64_t)(v & 1));
}

static uint32_t ru32(void) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= (uint32_t)r8() << (8 * i);
    return v;
}

static Obj *rbytes(void) {
    size_t n = rvar();
    Obj *o = obj_new(K_BUF);
    obj_set_bytes(o, n);
    memcpy(o->bytes, data + rp, n);
    rp += n;
    return o;
}

/* constant pool */
static int *cp_t; static int64_t *cp_i; static double *cp_f; static Obj **cp_s;
static int ncp;

/* symbols */
#define MAXADDR 65536
static int sym_kind[MAXADDR];       /* 0 numeric, 1 object */
static V num_slot[MAXADDR];
static Obj *obj_slot[MAXADDR];

/* functions */
static int *fn_ac, *fn_nl, *fn_cs; static int nfunc;
static char **fn_names;   /* S2: function names for fn_id/interrupt_register (fwd) */

/* code */
static int *co_op, *co_a, *co_b; static int ninstr;
static void **co_th;   /* L0: direct-threaded targets (built lazily in run) */

/* program args */
static char **pargv; static int pargc;

static int type_is_float(const char *t) {
    return strncmp(t, "float", 5) == 0;
}

static size_t parse_buf_size(const uint8_t *t, size_t tl) {
    /* type like buf<3136, int<8>> or buf<> — read digits after "buf<" */
    size_t sz = 0;
    size_t j = 4;
    while (j < tl && t[j] >= '0' && t[j] <= '9') {
        sz = sz * 10 + (t[j] - '0');
        j++;
    }
    return sz;
}

static int starts_with(const uint8_t *t, size_t tl, const char *w);   /* fwd */

/* A2: build a K_DATA object from a type string "data<name:type, ...>" */
static Obj *data_from_type(const uint8_t *t, size_t tl) {
    Obj *o = obj_new(K_DATA);
    int nf = 0, cap = 4;
    o->fnames = malloc(cap * sizeof(char *));
    o->fvals = malloc(cap * sizeof(V));
    size_t i = 5;  /* after "data<" */
    while (i < tl && t[i] != '>') {
        while (i < tl && (t[i] == ' ' || t[i] == '\t')) i++;   /* skip ws */
        size_t ns = i;
        while (i < tl && t[i] != ':') i++;
        size_t nlen = i - ns;
        if (i < tl) i++;  /* ':' */
        while (i < tl && (t[i] == ' ' || t[i] == '\t')) i++;   /* skip ws */
        /* scan the field type: ends at a top-level ',' or '>' (nested
           '<'/'>' inside e.g. int<64> or buf<64, int<64>> are balanced).
           The field's own closing '>' is consumed (for the last field it
           is the data's final '>'). */
        size_t ts = i;
        int fdepth = 0;
        while (i < tl) {
            if (t[i] == '<') { fdepth++; i++; }
            else if (t[i] == '>') {
                if (fdepth == 0) { i++; break; }
                fdepth--; i++;
            }
            else if (t[i] == ',' && fdepth == 0) break;
            else i++;
        }
        size_t tlen = i - ts;
        if (nf >= cap) {
            cap *= 2;
            o->fnames = realloc(o->fnames, (size_t)cap * sizeof(char *));
            o->fvals = realloc(o->fvals, (size_t)cap * sizeof(V));
        }
        char *nm = malloc(nlen + 1);
        memcpy(nm, t + ns, nlen); nm[nlen] = 0;
        o->fnames[nf] = nm;
        if (starts_with(t + ts, tlen, "int") || starts_with(t + ts, tlen, "bool") ||
            starts_with(t + ts, tlen, "null"))
            o->fvals[nf] = v_int(0);
        else if (starts_with(t + ts, tlen, "float")) o->fvals[nf] = v_flt(0.0);
        else if (starts_with(t + ts, tlen, "str")) {
            Obj *s = obj_new(K_STR); obj_set_bytes(s, 0); str_terminate(s);
            o->fvals[nf] = v_obj(s);
        } else if (starts_with(t + ts, tlen, "set")) o->fvals[nf] = v_obj(obj_new(K_SET));
        else if (starts_with(t + ts, tlen, "data")) o->fvals[nf] = v_obj(data_from_type(t + ts, tlen));
        else { Obj *b = obj_new(K_BUF); obj_set_bytes(b, parse_buf_size(t + ts, tlen)); o->fvals[nf] = v_obj(b); }
        nf++;
        if (i < tl && t[i] == ',') i++;
    }
    o->nfields = nf;
    return o;
}

static int starts_with(const uint8_t *t, size_t tl, const char *w) {
    size_t l = strlen(w);
    return tl >= l && memcmp(t, w, l) == 0;
}

static void fuse_code(void);   /* L0 (defined below, after VMState helpers) */

static void decode_tbc(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "vm: cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    dlen = ftell(f);
    fseek(f, 0, SEEK_SET);
    /* TECHPKG self-contained binary (plan C3/C4):
       [runtime][.tbc][tbc_len u64]["TECHPKG\0"] — if the trailer magic is
       present, load the embedded .tbc section instead of the whole file. */
    if (dlen >= 16) {
        unsigned char tail[16];
        fseek(f, -16, SEEK_END);
        if (fread(tail, 1, 16, f) == 16 && memcmp(tail + 8, "TECHPKG\0", 8) == 0) {
            uint64_t tn = 0;
            for (int i = 0; i < 8; i++) tn |= ((uint64_t)tail[i]) << (8 * i);
            if ((uint64_t)dlen >= 16 + tn) {
                uint64_t off = (uint64_t)dlen - 16 - tn;
                data = malloc((size_t)tn);
                fseek(f, (long)off, SEEK_SET);
                if (fread(data, 1, (size_t)tn, f) != tn) { fprintf(stderr, "vm: short pkg read\n"); exit(2); }
                fclose(f);
                dlen = (long)tn;
                rp = 16;
                goto sections;
            }
        }
        fseek(f, 0, SEEK_SET);
    }
    data = malloc(dlen);
    if (fread(data, 1, dlen, f) != dlen) { fprintf(stderr, "vm: short read\n"); exit(2); }
    fclose(f);
    rp = 16;  /* skip header */
sections:

    /* 6 sections: meta, consts, syms, code, patterns, funcs */
    size_t sec_off[6], sec_len[6];
    for (int i = 0; i < 6; i++) {
        sec_len[i] = rvar();
        sec_off[i] = rp;
        rp += sec_len[i];
    }

    /* constants */
    rp = sec_off[1];
    int cnt = rvar();
    cp_t = malloc(cnt * sizeof(int)); cp_i = malloc(cnt * 8);
    cp_f = malloc(cnt * 8); cp_s = malloc(cnt * sizeof(Obj *));
    ncp = cnt;
    for (int i = 0; i < cnt; i++) {
        int tag = r8();
        cp_t[i] = tag;
        if (tag == 0) { cp_i[i] = rzig(); cp_f[i] = 0; cp_s[i] = NULL; }
        else if (tag == 1) {
            uint64_t bits = 0;
            for (int k = 0; k < 8; k++) bits |= (uint64_t)r8() << (8 * k);
            double d; memcpy(&d, &bits, 8);
            cp_f[i] = d; cp_i[i] = 0; cp_s[i] = NULL;
        } else if (tag == 2) {
            cp_s[i] = rbytes(); cp_s[i]->kind = K_STR;
            str_terminate(cp_s[i]);
            cp_i[i] = 0; cp_f[i] = 0;
            if (getenv("VMDBG")) fprintf(stderr, "str const %d len=%zu bytes=%c%c\n", i, cp_s[i]->len, cp_s[i]->len>0?cp_s[i]->bytes[0]:'?', cp_s[i]->len>1?cp_s[i]->bytes[1]:'?');
        } else if (tag == 3) { cp_i[i] = 0; cp_f[i] = 0; cp_s[i] = NULL; }
        else { cp_i[i] = r8(); cp_f[i] = 0; cp_s[i] = NULL; }
    }

    /* symbols: name(ignored) addr type */
    rp = sec_off[2];
    int s2 = rvar();
    for (int i = 0; i < s2; i++) {
        size_t nlen = rvar(); rp += nlen;
        int64_t addr = rvar();
        size_t tlen = rvar();
        uint8_t *tp = data + rp;
        rp += tlen;
        if (addr >= MAXADDR) { fprintf(stderr, "vm: addr too large\n"); exit(2); }
        if (starts_with(tp, tlen, "int") || starts_with(tp, tlen, "float") ||
            starts_with(tp, tlen, "bool") || starts_with(tp, tlen, "null")) {
            sym_kind[addr] = 0;
            num_slot[addr] = starts_with(tp, tlen, "float") ? v_flt(0.0) : v_int(0);
        } else {
            sym_kind[addr] = 1;
            if (starts_with(tp, tlen, "set")) {
                obj_slot[addr] = obj_new(K_SET);
            } else if (starts_with(tp, tlen, "str")) {
                obj_slot[addr] = obj_new(K_STR);
                obj_set_bytes(obj_slot[addr], 0);
            } else if (starts_with(tp, tlen, "data")) {  /* A2 */
                obj_slot[addr] = data_from_type(tp, tlen);
            } else {  /* buf<N, ...> */
                size_t sz = parse_buf_size(tp, tlen);
                Obj *o = obj_new(K_BUF);
                obj_set_bytes(o, sz);
                obj_slot[addr] = o;
            }
        }
    }

    /* functions */
    rp = sec_off[5];
    int f2 = rvar();
    fn_ac = malloc(f2 * sizeof(int)); fn_nl = malloc(f2 * sizeof(int));
    fn_cs = malloc(f2 * sizeof(int)); nfunc = f2;
    fn_names = calloc((size_t)f2, sizeof(char *));   /* S2: fn_id/interrupt by name */
    for (int i = 0; i < f2; i++) {
        size_t nlen = rvar();
        fn_names[i] = malloc(nlen + 1); if (nlen) memcpy(fn_names[i], data + rp, nlen); fn_names[i][nlen] = 0;
        rp += nlen;
        fn_ac[i] = rvar();
        fn_nl[i] = rvar();
        fn_cs[i] = rvar();
    }

    /* code */
    rp = sec_off[3];
    int c2 = rvar();
    co_op = malloc(c2 * sizeof(int)); co_a = malloc(c2 * sizeof(int));
    co_b = malloc(c2 * sizeof(int)); ninstr = c2;
    for (int i = 0; i < c2; i++) {
        int op = r8();
        int a1 = 0, a2 = 0;
        if (op >= 240) { a1 = op & 15; op = 240; }
        else if (op == 32 || op == 33 || op == 34 || op == 37 || op == 38 || op == 39) {
            a1 = (int)ru32();
        } else if (op == 0 || op == 35 || op == 40 || op == 41 || op == 42 || op == 43 ||
                   op == 44 || op == 45 || op == 46 || op == 49 || op == 54 || op == 59 || op == 60) {
            a1 = (int)rvar();
        } else if (op == 47 || op == 48) {
            a1 = (int)rvar(); a2 = (int)rvar();
        }
        co_op[i] = op; co_a[i] = a1; co_b[i] = a2;
    }

    fuse_code();   /* L0: superinstruction pass (in-memory only; file format
                      unchanged).  Compiled out under -DTECH_NOFUSE. */
}

static V arith(int op, V a, V b);   /* fwd: defined in the helpers section */

/* ------------------------------------------------------------------ */
/* L0 interpreter fast path (Code Generation Optimization Plan)       */
/* ------------------------------------------------------------------ */
/* Three cooperating pieces, all load-time / dispatch-time only:
 *
 *  1) Computed-goto direct threading (GNU C): a per-instruction target
 *     table co_th[i] = &&label_of(co_op[i]), built once on first entry
 *     (the main thread always enters run() before any THREAD body can
 *     be spawned, so the lazy build is race-free).  Non-GNU compilers
 *     build the original switch dispatch (TECH_SWITCH_ONLY forces it).
 *
 *  2) Registerized operand stack: inside run() the stack pointer/base/
 *     capacity live in locals (FPUSH/FPOP).  Helpers that operate on
 *     VMState (builtins, CALL, patterns, threads, OUT) are bracketed by
 *     SYNC_SP/LOAD_SP.
 *
 *  3) Superinstructions (fused op pairs 73+), fused at load time by
 *     fuse_code() below.  The fused set is PROFILE-DRIVEN: chosen from
 *     `make op-profile` data over the repo corpus (see docs/
 *     OPTIMIZATION.md).  Invariants that keep fusion invisible:
 *      - the .tbc file format is untouched (fusion is in-memory only);
 *      - instruction addresses are unchanged (fused op at i performs
 *        the work of i and i+1, then skips i+1; i+1 is fused only when
 *        it is NOT a jump target, call/return entry, or thread-body
 *        boundary, so the skip is unobservable);
 *      - THREAD scanning (thread_fork_join) still sees ops 61..72
 *        pristine: fusion leaders/members are whitelisted pure ops, so
 *        thread boundaries are never absorbed;
 *      - -DTECH_NOFUSE (or a non-GNU build) disables fusion entirely.
 */
#if defined(__GNUC__) && !defined(TECH_SWITCH_ONLY)
#define HAVE_CGOTO 1
#else
#define HAVE_CGOTO 0
#endif

#if defined(TECH_NOFUSE) || !HAVE_CGOTO
#define TECH_FUSE 0
#else
#define TECH_FUSE 1
#endif

/* fused superinstruction ids (73+; 0..72 + 240 are the architectural ISA).
   Member ops that are control-flow (JMP/LOOP inside F_ST2) set S->ip
   themselves; value members are consumed with an S->ip++ skip. */
enum {
    F_PARITH = 73,  /* PUSHI(a);  ARITH[co_b]                 */
    F_CARITH,       /* CONSTi(a); ARITH[co_b]  (int consts)   */
    F_GVARITH,      /* GVLOAD(a); ARITH[co_b]                 */
    F_LDLARITH,     /* LDLOCAL(a);ARITH[co_b]                 */
    F_ILARITH,      /* ILOAD(a);  ARITH[co_b]                 */
    F_AA = 79,      /* ARITH[co_b]; ARITH[co_op[i+1]]         */
    F_CB,           /* CMP[co_b];  JZ/JNZ[co_a=33|34]         */
    F_AST,          /* ARITH[co_b]; GVSTORE[co_a[i+1]]        */
    F_GV2,          /* GVLOAD(a); LOAD[co_b]                  */
    F_ST2,          /* GVSTORE(a); LOAD/JMP/LOOP[co_b]        */
    F_JZLD,         /* JZ(a);   LOAD[co_b]  (fall-through ld) */
    F_JNZLD         /* JNZ(a);  LOAD[co_b]                    */
};

static inline V gv_load(int a) {   /* op 40 semantics */
    if (sym_kind[a] == 1) return obj_slot[a] ? v_obj(obj_slot[a]) : v_null();
    return num_slot[a];
}
static inline void gv_store(int a, V v) {   /* op 41 semantics */
    if (sym_kind[a] == 1) obj_slot[a] = v.p;
    else num_slot[a] = v;
}
/* int fast paths for the hot dyadic ops; EXACTLY the arith() outcomes
   when both operands are ints (see the case-by-case notes in arith). */
static inline V arith_fast(int op, V a, V b) {
    if ((a.tag | b.tag) == T_INT) {
        switch (op) {
            case 8:  return v_int(a.i + b.i);
            case 9:  return v_int(a.i - b.i);
            case 10: return v_int(a.i * b.i);
            case 12: return b.i ? v_int(a.i % b.i) : v_int(0);
            case 18: return v_int(a.i & b.i);
            case 28: return v_int(a.i < b.i);
            case 29: return v_int(a.i > b.i);
            case 30: return v_int(a.i <= b.i);
            case 31: return v_int(a.i >= b.i);
        }
    }
    return arith(op, a, b);
}

#if TECH_FUSE
static int fuse_arith_ok(int op) {  /* dyadic members with fast paths */
    return op == 8 || op == 9 || op == 10 || op == 12 || op == 18 ||
           op == 28 || op == 29 || op == 30 || op == 31;
}
static int fuse_load_ok(int op) {   /* value-producing load members */
    return op == 40 || op == 54 || op == 59 || op == 240;
}
static int fuse_consti(int i) {     /* co_op[i]==0 with an int constant */
    return co_op[i] == 0 && cp_t[co_a[i]] == 0;
}
static void fuse_code(void) {
    uint8_t *prot = calloc((size_t)ninstr + 1, 1);
    /* protected entry points: fusion never lets instruction i+1 (the
       member) be one of these */
    for (int i = 0; i < ninstr; i++) {
        int op = co_op[i];
        if (op == 32 || op == 33 || op == 34 || op == 37 || op == 38 || op == 39) {
            if (co_a[i] >= 0 && co_a[i] < ninstr) prot[co_a[i]] = 1;
        } else if (op == 35 || op == 66) {   /* CALL/builtin: i+1 is a return
                                                address; THREAD: i+1 is a body
                                                entry */
            if (i + 1 < ninstr) prot[i + 1] = 1;
        }
    }
    for (int f = 0; f < nfunc; f++)
        if (fn_cs[f] >= 0 && fn_cs[f] < ninstr) prot[fn_cs[f]] = 1;

    int nfused = 0;
    for (int i = 0; i + 1 < ninstr; i++) {
        int l = co_op[i], m = co_op[i + 1], lid = -1;
        switch (l) {
            case 240: if (fuse_arith_ok(m)) lid = F_PARITH; break;
            case 0:   if (cp_t[co_a[i]] == 0 && fuse_arith_ok(m)) lid = F_CARITH; break;
            case 40:
                if (fuse_arith_ok(m)) lid = F_GVARITH;
                else if (fuse_load_ok(m) || fuse_consti(i + 1)) lid = F_GV2;
                break;
            case 59: if (fuse_arith_ok(m)) lid = F_LDLARITH; break;
            case 54: if (fuse_arith_ok(m)) lid = F_ILARITH; break;
            case 8: case 9: case 10: case 12: case 18:
                if (m == 41) lid = F_AST;
                else if (fuse_arith_ok(m)) lid = F_AA;
                break;
            case 28: case 29: case 30: case 31:
                if (m == 41) lid = F_AST;
                else if (fuse_arith_ok(m)) lid = F_AA;
                else if (m == 33 || m == 34) lid = F_CB;   /* co_a[i] <- branch kind */
                break;
            case 41:
                if (fuse_load_ok(m) || fuse_consti(i + 1) || m == 32 || m == 37) lid = F_ST2;
                break;
            case 33: case 34:
                if (fuse_load_ok(m) || fuse_consti(i + 1)) lid = (l == 33 ? F_JZLD : F_JNZLD);
                break;
        }
        if (lid < 0 || prot[i + 1]) continue;
        if (lid == F_CB) co_a[i] = m;    /* cmp has no operand: stash branch */
        if (lid == F_AA || lid == F_AST || lid == F_CB) co_b[i] = l;   /* stash leader */
        else co_b[i] = m;                /* stash member kind */
        co_op[i] = lid;
        nfused++;
        i++;                             /* member cannot lead another pair */
    }
    free(prot);
    if (getenv("VMDBG")) fprintf(stderr, "fuse: %d sites fused\n", nfused);
}
#else
static void fuse_code(void) {}
#endif

/* ------------------------------------------------------------------ */
/* VM state                                                            */
/* ------------------------------------------------------------------ */
/* S1 (threads): the interpreter runs against a VMState so THREAD bodies
   can execute on private per-thread state while sharing the globals
   (num_slot/obj_slot) and the read-only code/constant/function tables. */
typedef struct {
    V *stk; size_t sp, scap;
    V **frames; int nframes, fcap; int fp;
    int *cr_ip, *cr_fp; int ncr, crcap;
    int *lp_c, *lp_i; int nlp, lpcap;
    int ip, halt;
    V *bout; int bnout, boutcap;
    char **output; int nout, outcap;
    int tid;        /* -1 = main, 0..n-1 inside a THREAD body */
    int end_ip;     /* thread bodies stop at end_ip (>= 0) */
} VMState;

static void push(VMState *S, V v) {
    if (S->sp >= S->scap) { S->scap = S->scap ? S->scap * 2 : 256; S->stk = realloc(S->stk, S->scap * sizeof(V)); }
    S->stk[S->sp++] = v;
}
static V pop(VMState *S) { return S->stk[--S->sp]; }

static void cr_push(VMState *S, int a, int b) {
    if (S->ncr >= S->crcap) { S->crcap = S->crcap ? S->crcap * 2 : 64; S->cr_ip = realloc(S->cr_ip, S->crcap * 4); S->cr_fp = realloc(S->cr_fp, S->crcap * 4); }
    S->cr_ip[S->ncr] = a; S->cr_fp[S->ncr] = b; S->ncr++;
}
static void lp_push(VMState *S, int c, int i) {
    if (S->nlp >= S->lpcap) { S->lpcap = S->lpcap ? S->lpcap * 2 : 64; S->lp_c = realloc(S->lp_c, S->lpcap * 4); S->lp_i = realloc(S->lp_i, S->lpcap * 4); }
    S->lp_c[S->nlp] = c; S->lp_i[S->nlp] = i; S->nlp++;
}
/* S1: spinlock table for LOCK/UNLOCK (keyed by global address) */
static volatile int lock_tab[MAXADDR];

/* S2: raw I/O — memory-mapped files, I/O ports, a DMA engine, interrupts.
   mmap returns a slot index; mmap_buf(slot) gives the buffer handle.
   I/O port map (documented):
     0  STATUS   (read: bit0 dma busy, bit1 dma done; read clears done)
     4  CMD      (write 0x01 start DMA, 0x02 raise IRQ 7)
     8  DMA_SRC slot   12 DMA_DST slot   16 DMA_LEN bytes   20 DMA_ERR
   Interrupt handlers are user functions registered by NAME; interrupt_raise
   invokes them synchronously (handler(irq)) and returns the result. */
static Obj *mmap_bufs[16]; static char *mmap_paths[16]; static int mmap_modes[16];
static uint64_t ioports[256];
static int dma_src, dma_dst, dma_len, dma_busy, dma_done, dma_err;
static int intr_handlers[256];
/* S5: raw memory/port access. The interpreter models them on a fake RAM
   array and a fake port array (deterministic, safe); the JIT emits real
   loads/stores/in/out for the bare-metal TECH OS kernel. */
static uint8_t fake_ram[65536];
static uint8_t fake_ports[256];

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */
static double v_num(V v) { return v.tag == T_FLT ? v.f : (double)v.i; }
static int v_isnum(V v) { return v.tag == T_INT || v.tag == T_FLT; }
static int v_isnull(V v) { return v.tag == T_NULL || (v.tag == T_OBJ && v.p == NULL); }

static V arith(int op, V a, V b) {
    if (op == 8 || op == 9 || op == 10) {
        if (a.tag == T_FLT || b.tag == T_FLT) {
            double x = v_num(a), y = v_num(b);
            if (op == 8) return v_flt(x + y);
            if (op == 9) return v_flt(x - y);
            return v_flt(x * y);
        }
        int64_t x = a.i, y = b.i;
        if (op == 8) return v_int(x + y);
        if (op == 9) return v_int(x - y);
        return v_int(x * y);
    }
    if (op == 11) return v_flt(v_num(a) / (b.tag == T_INT && b.i == 0 ? 1.0 : v_num(b)));
    if (op == 12) {
        if (b.tag == T_INT && b.i == 0) return v_int(0);
        if (a.tag == T_FLT || b.tag == T_FLT) return v_flt(fmod(v_num(a), v_num(b)));
        return v_int(a.i % b.i);
    }
    if (op == 13) return v_flt(pow(v_num(a), v_num(b)));
    if (op == 18 || op == 19 || op == 20 || op == 22 || op == 23 ||
        op == 24 || op == 25 || op == 56) {
        /* Python VM semantics: operands are converted to int first
           (int() truncates toward zero), even when a float leaks in.
           IMPORTANT: read ints directly — v_num() routes through double
           and rounds int64 values > 2^53 (e.g. 461168601842738790). */
        int64_t x = a.tag == T_FLT ? (int64_t)a.f : a.i;
        int64_t y = b.tag == T_FLT ? (int64_t)b.f : b.i;
        if (op == 18) return v_int(x & y);
        if (op == 19) return v_int(x | y);
        if (op == 20) return v_int(x ^ y);
        if (op == 22) return v_int(x << (y & 63));
        if (op == 23) return v_int((int64_t)((uint64_t)x >> (y & 63)));
        if (op == 24) return v_int(x >> (y & 63));
        if (op == 25) {
            uint64_t u = (uint64_t)x, sh = (uint64_t)(y & 63);
            return v_int((int64_t)((u << sh) | (u >> (64 - sh))));
        }
        if (op == 56) return y == 0 ? v_int(0) : v_int(x / y);
    }
    /* comparisons must handle objects (e.g. x == null): Python VM does
       value equality; objects compare by identity, null only equals null */
    if (op == 26) {
        int eq;
        if (v_isnull(a) || v_isnull(b)) eq = (v_isnull(a) && v_isnull(b));
        else if (a.tag == T_OBJ || b.tag == T_OBJ) eq = (a.p == b.p);
        else if (a.tag == T_FLT || b.tag == T_FLT) eq = (v_num(a) == v_num(b));
        else eq = (a.i == b.i);   /* exact int64 compare (no double rounding) */
        return v_int(eq);
    }
    if (op == 27) {
        int ne;
        if (v_isnull(a) || v_isnull(b)) ne = !(v_isnull(a) && v_isnull(b));
        else if (a.tag == T_OBJ || b.tag == T_OBJ) ne = (a.p != b.p);
        else if (a.tag == T_FLT || b.tag == T_FLT) ne = (v_num(a) != v_num(b));
        else ne = (a.i != b.i);
        return v_int(ne);
    }
    if (op == 28) return v_int(a.tag == T_FLT || b.tag == T_FLT ? v_num(a) < v_num(b) : a.i < b.i);
    if (op == 29) return v_int(a.tag == T_FLT || b.tag == T_FLT ? v_num(a) > v_num(b) : a.i > b.i);
    if (op == 30) return v_int(a.tag == T_FLT || b.tag == T_FLT ? v_num(a) <= v_num(b) : a.i <= b.i);
    if (op == 31) return v_int(a.tag == T_FLT || b.tag == T_FLT ? v_num(a) >= v_num(b) : a.i >= b.i);
    if (op == 57) {
        int ta = v_isnull(a) ? 0 : (a.tag == T_OBJ || v_num(a) != 0);
        int tb = v_isnull(b) ? 0 : (b.tag == T_OBJ || v_num(b) != 0);
        return v_int(ta && tb);
    }
    if (op == 58) {
        int ta = v_isnull(a) ? 0 : (a.tag == T_OBJ || v_num(a) != 0);
        int tb = v_isnull(b) ? 0 : (b.tag == T_OBJ || v_num(b) != 0);
        return v_int(ta || tb);
    }
    return v_int(0);
}

static V unary_op(int op, V a) {
    if (op == 15) { if (a.tag == T_FLT) return v_flt(-a.f); return v_int(-a.i); }
    if (op == 16) return v_int(a.i + 1);
    if (op == 17) return v_int(a.i - 1);
    if (op == 21) return v_int(v_isnull(a) || v_num(a) == 0 ? 1 : 0);
    if (op == 55) return v_int(~a.i);
    if (op == 14) return v_flt(sqrt(v_num(a)));
    return v_int(0);
}

/* format a value the way YIELD/print prints it */
static void fmt(V v, char *buf, size_t cap) {
    switch (v.tag) {
        case T_INT: snprintf(buf, cap, "%lld", (long long)v.i); break;
        case T_FLT: snprintf(buf, cap, "%.6g", v.f); break;
        case T_NULL: snprintf(buf, cap, "null"); break;
        case T_OBJ: {
            Obj *o = v.p;
            if (!o) { snprintf(buf, cap, "null"); break; }
            if (o->kind == K_STR) {
                snprintf(buf, cap, "\"%.*s\"", (int)o->len, o->bytes);
            } else if (o->kind == K_BUF) {
                size_t n = o->len < 48 ? o->len : 48;
                size_t at = 0;
                at += snprintf(buf + at, cap - at, "buf[");
                for (size_t i = 0; i < n; i++) {
                    if (i) at += snprintf(buf + at, cap - at, ", ");
                    at += snprintf(buf + at, cap - at, "%u", o->bytes[i]);
                }
                if (o->len > n) at += snprintf(buf + at, cap - at, "\xE2\x80\xA6");
                snprintf(buf + at, cap - at, "]");
            } else if (o->kind == K_SET) {
                size_t n = o->len < 48 ? o->len : 48;
                size_t at = 0;
                at += snprintf(buf + at, cap - at, "set[");
                for (size_t i = 0; i < n; i++) {
                    if (i) at += snprintf(buf + at, cap - at, ", ");
                    char t[64]; fmt(o->items[i], t, sizeof(t));
                    at += snprintf(buf + at, cap - at, "%s", t);
                }
                if (o->len > n) at += snprintf(buf + at, cap - at, "\xE2\x80\xA6");
                snprintf(buf + at, cap - at, "]");
            } else {
                snprintf(buf, cap, "data<%d>", o->nfields);
            }
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* builtins (ids must match runtime/vm.py order)                       */

/* ------------------------------------------------------------------ */
/* S1: THREAD fork/join (parallel bodies on pthreads)                 */
/* ------------------------------------------------------------------ */
static void run(VMState *S);   /* fwd decl for S1 threads */

static void *thread_entry(void *p) {
    VMState *T = (VMState *)p;
    run(T);
    return NULL;
}

/* OP_THREAD: count was popped; run the body [bstart, bend) in `count`
   parallel pthreads, each with private state but shared globals, then
   merge the per-thread OUT streams in thread-id order. */
static void thread_fork_join(VMState *S) {
    int64_t count = pop(S).i;
    int bstart = S->ip;
    int depth = 0, bend = -1;
    for (int i = bstart; i < ninstr; i++) {
        if (co_op[i] == 66) depth++;
        else if (co_op[i] == 67) {
            if (depth == 0) { bend = i; break; }
            depth--;
        }
    }
    if (bend < 0) { fprintf(stderr, "vm: THREAD without THREAD_END\n"); S->halt = 1; return; }

    if (count < 1) count = 1;
    if (count > 256) count = 256;
    VMState *states = calloc((size_t)count, sizeof(VMState));
    pthread_t *th = calloc((size_t)count, sizeof(pthread_t));
    for (int64_t t = 0; t < count; t++) {
        VMState *T = &states[t];
        memset(T, 0, sizeof(VMState));
        T->scap = (size_t)1 << 20;
        T->stk = calloc(T->scap, sizeof(V));
        T->fcap = 64;
        T->frames = calloc((size_t)T->fcap, sizeof(V *));
        T->frames[0] = calloc(512, sizeof(V));
        T->outcap = 16;
        T->output = calloc((size_t)T->outcap, sizeof(char *));
        T->ip = bstart;
        T->tid = (int)t;
        T->end_ip = bend;

        pthread_create(&th[t], NULL, thread_entry, T);
    }
    for (int64_t t = 0; t < count; t++) pthread_join(th[t], NULL);
    for (int64_t t = 0; t < count; t++) {
        VMState *T = &states[t];
        for (int k = 0; k < T->nout; k++) {
            if (S->nout >= S->outcap) {
                S->outcap = S->outcap ? S->outcap * 2 : 16;
                S->output = realloc(S->output, (size_t)S->outcap * sizeof(char *));
            }
            S->output[S->nout++] = T->output[k];
        }
        free(T->output); free(T->stk); free(T->frames[0]); free(T->frames);
        free(T->cr_ip); free(T->cr_fp); free(T->lp_c); free(T->lp_i); free(T->bout);
    }
    free(states); free(th);
    S->ip = bend + 1;
}

/* ------------------------------------------------------------------ */
static V *bout; static int bnout, boutcap;

/* S2: invoke user function fid with one argument (handler / dynamic call) */
static void call_user(VMState *S, int fid, int64_t arg) {
    int nloc = fn_nl[fid];
    if (S->fp + 1 >= S->fcap) {
        int nf = S->fcap ? S->fcap * 2 : 64;
        S->frames = realloc(S->frames, (size_t)nf * sizeof(V *));
        memset(S->frames + S->fcap, 0, (size_t)(nf - S->fcap) * sizeof(V *));
        S->fcap = nf;
    }
    V *fr = malloc((size_t)(nloc ? nloc : 1) * sizeof(V));
    for (int i = 0; i < nloc; i++) fr[i] = v_int(0);
    fr[0] = v_int(arg);
    cr_push(S, S->ip, S->fp);
    if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
    S->frames[S->fp + 1] = fr;
    S->fp++;
    S->ip = fn_cs[fid];
}

static void builtin(int bid, VMState *S) {
    if (getenv("VMDBG")) fprintf(stderr, "builtin(%d)\n", bid);
    /* helpers with the operand stack */
    if (bid == 0) {  /* print */
        V v = pop(S);
        char b[4096]; fmt(v, b, sizeof(b));
        if (S->bnout >= S->boutcap) { S->boutcap = S->boutcap ? S->boutcap * 2 : 64; S->bout = realloc(S->bout, S->boutcap * sizeof(V)); }
        S->bout[S->bnout++] = v;
        (void)b;
        return;
    }
    if (bid == 1) {  /* set_load */
        int64_t idx = pop(S).i; V h = pop(S);
        if (h.tag == T_NULL) { push(S, v_int(0)); return; }
        Obj *o = h.p;
        if (o && o->kind == K_SET && idx < (int64_t)o->len) push(S, o->items[idx]);
        else push(S, v_int(0));
        return;
    }
    if (bid == 2) {  /* set_store */
        V val = pop(S); int64_t idx = pop(S).i; V h = pop(S);
        if (h.tag != T_NULL) {
            Obj *o = h.p;
            if (o->kind != K_SET) { o = obj_new(K_SET); h.p = o; }
            set_grow(o, (size_t)idx);
            o->items[idx] = val;
        }
        return;
    }
    if (bid == 3) {  /* buf_load */
        int64_t stride = pop(S).i; int64_t idx = pop(S).i; V h = pop(S);
        if (getenv("VMDBG")) fprintf(stderr, "buf_load stride=%lld idx=%lld h.tag=%d\n", (long long)stride, (long long)idx, h.tag);
        if (h.tag == T_NULL) { push(S, v_int(0)); return; }
        Obj *o = h.p; int64_t off = idx * stride;
        if ((o->kind != K_BUF && o->kind != K_STR) || off < 0 || off + stride > (int64_t)o->len) { push(S, v_int(0)); return; }
        int64_t val = 0;
        if (stride == 1) val = o->bytes[off];
        else if (stride == 2) { int16_t x; memcpy(&x, o->bytes + off, 2); val = x; }
        else if (stride == 4) { int32_t x; memcpy(&x, o->bytes + off, 4); val = x; }
        else { memcpy(&val, o->bytes + off, 8); }
        push(S, v_int(val));
        return;
    }
    if (bid == 4) {  /* buf_store */
        V val = pop(S); int64_t stride = pop(S).i; int64_t idx = pop(S).i; V h = pop(S);
        if (h.tag == T_NULL) return;
        Obj *o = h.p;
        if (o->kind != K_BUF && o->kind != K_STR) return;
        int64_t off = idx * stride;
        if (off < 0) return;
        obj_set_bytes(o, (size_t)(off + stride));
        int64_t v = val.tag == T_FLT ? (int64_t)val.f : val.i;
        if (stride == 1) o->bytes[off] = (uint8_t)(v & 0xFF);
        else if (stride == 2) { int16_t x = (int16_t)v; memcpy(o->bytes + off, &x, 2); }
        else if (stride == 4) { int32_t x = (int32_t)v; memcpy(o->bytes + off, &x, 4); }
        else memcpy(o->bytes + off, &v, 8);
        return;
    }
    if (bid == 5) {  /* buf_load_f */
        int64_t stride = pop(S).i; int64_t idx = pop(S).i; V h = pop(S);
        if (h.tag == T_NULL) { push(S, v_flt(0.0)); return; }
        Obj *o = h.p; int64_t off = idx * stride;
        if (o->kind != K_BUF || off < 0 || off + stride > (int64_t)o->len) { push(S, v_flt(0.0)); return; }
        double d = 0.0;
        if (stride == 4) { float x; memcpy(&x, o->bytes + off, 4); d = x; }
        else memcpy(&d, o->bytes + off, 8);
        push(S, v_flt(d));
        return;
    }
    if (bid == 6) {  /* buf_store_f */
        V val = pop(S); int64_t stride = pop(S).i; int64_t idx = pop(S).i; V h = pop(S);
        if (h.tag == T_NULL) return;
        Obj *o = h.p;
        if (o->kind != K_BUF && o->kind != K_STR) return;
        int64_t off = idx * stride;
        if (off < 0) return;
        obj_set_bytes(o, (size_t)(off + stride));
        double d = val.tag == T_FLT ? val.f : (double)val.i;
        if (stride == 4) { float x = (float)d; memcpy(o->bytes + off, &x, 4); }
        else memcpy(o->bytes + off, &d, 8);
        return;
    }
    if (bid == 7 || bid == 8 || bid == 9) {  /* field ops (A2: real) */
        if (bid == 7) {  /* field_load(obj, name) */
            V nm = pop(S); V h = pop(S);
            if (h.tag == T_OBJ && h.p && nm.tag == T_OBJ) {
                Obj *o = h.p, *n = nm.p;
                if (o->kind == K_DATA) {
                    for (int i = 0; i < o->nfields; i++)
                        if (strlen(o->fnames[i]) == n->len && memcmp(o->fnames[i], n->bytes, n->len) == 0) {
                            push(S, o->fvals[i]); return;
                        }
                }
            }
            push(S, v_int(0));
            return;
        }
        if (bid == 8) {  /* field_store(obj, name, val) */
            V val = pop(S); V nm = pop(S); V h = pop(S);
            if (h.tag == T_OBJ && h.p && nm.tag == T_OBJ) {
                Obj *o = h.p, *n = nm.p;
                if (o->kind == K_DATA) {
                    for (int i = 0; i < o->nfields; i++)
                        if (strlen(o->fnames[i]) == n->len && memcmp(o->fnames[i], n->bytes, n->len) == 0) {
                            o->fvals[i] = val; return;
                        }
                }
            }
            return;
        }
        {  /* bid 9: field_buf(obj, name) -> the field's buffer handle */
            V nm = pop(S); V h = pop(S);
            if (h.tag == T_OBJ && h.p && nm.tag == T_OBJ) {
                Obj *o = h.p, *n = nm.p;
                if (o->kind == K_DATA) {
                    for (int i = 0; i < o->nfields; i++)
                        if (strlen(o->fnames[i]) == n->len && memcmp(o->fnames[i], n->bytes, n->len) == 0) {
                            V fv = o->fvals[i];
                            if (fv.tag == T_OBJ && fv.p && ((Obj *)fv.p)->kind == K_BUF) { push(S, fv); return; }
                            push(S, v_null()); return;
                        }
                }
            }
            push(S, v_null());
            return;
        }
    }
    if (bid == 10) {  /* len */
        V v = pop(S);
        if (v_isnull(v)) push(S, v_int(0));
        else { Obj *o = v.p; push(S, v_int((int64_t)o->len)); }
        return;
    }
    if (bid == 11) { V v = pop(S); if (v.tag == T_FLT) push(S, v_flt(fabs(v.f))); else push(S, v_int(v.i < 0 ? -v.i : v.i)); return; }
    if (bid == 12) { V b = pop(S), a = pop(S); push(S, v_num(a) < v_num(b) ? a : b); return; }
    if (bid == 13) { V b = pop(S), a = pop(S); push(S, v_num(a) > v_num(b) ? a : b); return; }
    if (bid == 14) {  /* clamp */
        double hi = v_num(pop(S)), lo = v_num(pop(S)); V v = pop(S);
        double x = v_num(v);
        push(S, v.tag == T_FLT ? v_flt(x < lo ? lo : (x > hi ? hi : x))
                            : v_int((int64_t)(x < lo ? lo : (x > hi ? hi : x))));
        return;
    }
    if (bid == 15) { push(S, v_flt(sqrt(v_num(pop(S))))); return; }
    if (bid == 16) { double b = v_num(pop(S)), a = v_num(pop(S)); push(S, v_flt(pow(a, b))); return; }
    if (bid == 17) return;  /* transform: identity */
    if (bid == 18) {  /* make_image(w,h) */
        int64_t h = pop(S).i, w = pop(S).i;
        Obj *o = obj_new(K_DATA);
        o->nfields = 3;
        o->fnames = malloc(3 * sizeof(char *));
        o->fvals = malloc(3 * sizeof(V));
        o->fnames[0] = strdup("w"); o->fvals[0] = v_int(w);
        o->fnames[1] = strdup("h"); o->fvals[1] = v_int(h);
        o->fnames[2] = strdup("px");
        Obj *px = obj_new(K_BUF);
        obj_set_bytes(px, (size_t)(w * h));
        for (int64_t y = 0; y < h; y++)
            for (int64_t x = 0; x < w; x++)
                px->bytes[y * w + x] = (uint8_t)((x * 3 + y * 5 + (x * y) % 7) % 256);
        o->fvals[2] = v_obj(px);
        push(S, v_obj(o));
        return;
    }
    if (bid == 19) { int64_t j = pop(S).i, i = pop(S).i; push(S, v_int((i * 7 + j * 3) % 251)); return; }
    if (bid == 20) { int64_t j = pop(S).i, i = pop(S).i; push(S, v_int((i * 3 + j * 5 + 1) % 251)); return; }
    if (bid == 21) {  /* save(path, buf) */
        V b = pop(S); V p = pop(S);
        if (b.tag == T_OBJ && p.tag == T_OBJ) {
            Obj *bo = b.p, *po = p.p;
            if ((po->kind == K_STR || po->kind == K_BUF) && bo->kind == K_BUF) {
                char *path = malloc(po->len + 1);
                memcpy(path, po->bytes, po->len); path[po->len] = 0;
                FILE *f = fopen(path, "wb");
                if (f) { fwrite(bo->bytes, 1, bo->len, f); fclose(f); }
                free(path);
            }
        }
        return;
    }
    if (bid == 22) {  /* load(path) */
        V p = pop(S);
        if (getenv("VMDBG")) { fprintf(stderr, "load: tag=%d\n", p.tag);
            if (p.tag == T_OBJ) { Obj *po = p.p; fprintf(stderr, "  kind=%d len=%zu bytes=%.*s\n", po->kind, po->len, (int)(po->len<40?po->len:40), po->bytes); } }
        if (p.tag == T_OBJ) {
            Obj *po = p.p;
            char *path = malloc(po->len + 1);
            memcpy(path, po->bytes, po->len); path[po->len] = 0;
            FILE *f = fopen(path, "rb");
            if (getenv("VMDBG")) fprintf(stderr, "  fopen(path)=%s\n", f ? "OK" : "NULL");
            free(path);
            if (f) {
                fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
                if (getenv("VMDBG")) fprintf(stderr, "  file size=%ld\n", n);
                Obj *o = obj_new(K_BUF);
                obj_set_bytes(o, (size_t)n);
                if (fread(o->bytes, 1, (size_t)n, f) != (size_t)n) { }
                fclose(f);
                push(S, v_obj(o));
                return;
            }
        }
        push(S, v_null());
        return;
    }
    if (bid == 23 || bid == 24) {  /* kernel3 / sobelx */
        int vals[9];
        if (bid == 23) { int t[9] = {1, 2, 1, 2, 4, 2, 1, 2, 1}; memcpy(vals, t, sizeof(t)); }
        else { int t[9] = {-1, 0, 1, -2, 0, 2, -1, 0, 1}; memcpy(vals, t, sizeof(t)); }
        Obj *o = obj_new(K_BUF);
        obj_set_bytes(o, 36);
        memcpy(o->bytes, vals, 36);
        push(S, v_obj(o));
        return;
    }
    if (bid == 25) {  /* fnv1a */
        V b = pop(S);
        uint32_t h = 2166136261u;
        if (b.tag == T_OBJ) {
            Obj *o = b.p;
            for (size_t i = 0; i < o->len; i++) { h ^= o->bytes[i]; h *= 16777619u; }
        }
        push(S, v_int(h));
        return;
    }
    if (bid == 26) {  /* f64bits — pure bit reinterpret (no numeric conversion) */
        V v = pop(S);
        if (v.tag == T_FLT) {
            uint64_t bits; memcpy(&bits, &v.f, 8);
            push(S, v_int((int64_t)bits));
        } else {
            double d; uint64_t bits = (uint64_t)v.i;
            memcpy(&d, &bits, 8);
            push(S, v_flt(d));
        }
        return;
    }
    if (bid == 27) {  /* strbuf */
        V v = pop(S);
        if (getenv("VMDBG")) fprintf(stderr, "strbuf v.tag=%d\n", v.tag);
        if (v.tag == T_OBJ) {
            Obj *o = v.p;
            if (o->kind == K_STR || o->kind == K_BUF) {
                Obj *n = obj_new(K_BUF);
                obj_set_bytes(n, o->len);
                memcpy(n->bytes, o->bytes, o->len);
                push(S, v_obj(n));
                return;
            }
        }
        Obj *n = obj_new(K_BUF);
        char b[64];
        if (v.tag == T_INT) snprintf(b, sizeof(b), "%lld", (long long)v.i);
        else if (v.tag == T_FLT) snprintf(b, sizeof(b), "%.6g", v.f);
        else b[0] = 0;
        obj_set_bytes(n, strlen(b));
        memcpy(n->bytes, b, strlen(b));
        push(S, v_obj(n));
        return;
    }
    if (bid == 28) {  /* arg */
        int64_t i = pop(S).i;
        if (getenv("VMDBG")) fprintf(stderr, "arg(%lld) pargc=%d\n", (long long)i, pargc);
        if (i >= 0 && i < pargc) {
            Obj *o = obj_new(K_STR);
            obj_set_bytes(o, strlen(pargv[i]));
            memcpy(o->bytes, pargv[i], strlen(pargv[i]));
            str_terminate(o);
            push(S, v_obj(o));
        } else {
            Obj *o = obj_new(K_STR);
            str_terminate(o);
            push(S, v_obj(o));
        }
        return;
    }
    if (bid == 29) {  /* slice */
        int64_t ln = pop(S).i, st = pop(S).i; V h = pop(S);
        if (h.tag == T_OBJ && st >= 0 && ln >= 0) {
            Obj *o = h.p;
            Obj *n = obj_new(K_BUF);
            if (st + ln <= (int64_t)o->len) {
                obj_set_bytes(n, (size_t)ln);
                memcpy(n->bytes, o->bytes + st, (size_t)ln);
            }
            push(S, v_obj(n));
        } else push(S, v_null());
        return;
    }
    if (bid == 30) {  /* mkstr: bytes -> string object */
        V b = pop(S);
        if (b.tag == T_OBJ) {
            Obj *o = b.p;
            Obj *n = obj_new(K_STR);
            obj_set_bytes(n, o->len);
            memcpy(n->bytes, o->bytes, o->len);
            str_terminate(n);
            push(S, v_obj(n));
            return;
        }
        push(S, v_null());
        return;
    }
    if (bid == 31) {  /* sha256(buf) -> 32-byte digest buffer */
        V b = pop(S);
        Obj *o = obj_new(K_BUF);
        obj_set_bytes(o, 32);
        if (b.tag == T_OBJ) { Obj *bo = b.p; sha256(bo->bytes, bo->len, o->bytes); }
        else sha256((const unsigned char *)"", 0, o->bytes);
        push(S, v_obj(o));
        return;
    }
    if (bid == 32) {  /* sys_ms() -> monotonic milliseconds */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        push(S, v_int((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000));
        return;
    }
    if (bid == 34) {  /* cos */
        push(S, v_flt(cos(v_num(pop(S)))));
        return;
    }
    if (bid == 35) {  /* sin */
        push(S, v_flt(sin(v_num(pop(S)))));
        return;
    }
    if (bid == 42) {  /* exp */
        push(S, v_flt(exp(v_num(pop(S)))));
        return;
    }
    if (bid == 43) {  /* log (natural) */
        double x = v_num(pop(S));
        push(S, v_flt(x > 0 ? log(x) : -1e300));
        return;
    }
    /* ---------------- S2: raw I/O ---------------- */
    if (bid == 44) {  /* mmap(path, mode) -> slot (0..15) or -1 */
        int64_t mode = pop(S).i;
        V p = pop(S);
        if (p.tag != T_OBJ || !p.p) { push(S, v_int(-1)); return; }
        Obj *po = p.p;
        char *path = malloc(po->len + 1);
        memcpy(path, po->bytes, po->len); path[po->len] = 0;
        Obj *o = NULL;
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            o = obj_new(K_BUF); obj_set_bytes(o, (size_t)n);
            if (n && fread(o->bytes, 1, (size_t)n, f) != (size_t)n) {}
            fclose(f);
        } else if (mode > 0) {
            o = obj_new(K_BUF); obj_set_bytes(o, 0);
        }
        free(path);
        if (!o) { push(S, v_int(-1)); return; }
        int slot = -1;
        for (int i = 0; i < 16; i++) if (!mmap_bufs[i]) { slot = i; break; }
        if (slot < 0) { push(S, v_int(-1)); return; }
        mmap_bufs[slot] = o; mmap_modes[slot] = (int)mode;
        mmap_paths[slot] = malloc(po->len + 1);
        memcpy(mmap_paths[slot], po->bytes, po->len); mmap_paths[slot][po->len] = 0;
        push(S, v_int(slot));
        return;
    }
    if (bid == 45) {  /* mmap_buf(slot) -> buf<> handle (or null) */
        int64_t slot = pop(S).i;
        if (slot >= 0 && slot < 16 && mmap_bufs[slot]) push(S, v_obj(mmap_bufs[slot]));
        else push(S, v_null());
        return;
    }
    if (bid == 46) {  /* msync(slot) -> 0 ok, -1 error (flush to path) */
        int64_t slot = pop(S).i;
        if (slot >= 0 && slot < 16 && mmap_bufs[slot] && mmap_paths[slot] && mmap_modes[slot] != 0) {
            FILE *f = fopen(mmap_paths[slot], "wb");
            if (f) { fwrite(mmap_bufs[slot]->bytes, 1, mmap_bufs[slot]->len, f); fclose(f); push(S, v_int(0)); return; }
        }
        push(S, v_int(-1));
        return;
    }
    if (bid == 47) {  /* dma_transfer(src_slot, dst_slot, n) -> bytes copied */
        int64_t n = pop(S).i, dst = pop(S).i, src = pop(S).i;
        if (src < 0 || src >= 16 || dst < 0 || dst >= 16 || !mmap_bufs[src] || !mmap_bufs[dst] || n < 0) {
            push(S, v_int(0)); return;
        }
        Obj *s = mmap_bufs[src], *d = mmap_bufs[dst];
        int64_t cnt = n < (int64_t)s->len ? n : (int64_t)s->len;
        if ((int64_t)d->len < cnt) obj_set_bytes(d, (size_t)cnt);
        if (cnt) memcpy(d->bytes, s->bytes, (size_t)cnt);
        push(S, v_int(cnt));
        return;
    }
    if (bid == 48) {  /* ioport_read(port) */
        int64_t port = pop(S).i;
        if (port == 0) { uint64_t st = (uint64_t)((dma_busy ? 1 : 0) | (dma_done ? 2 : 0)); dma_done = 0; push(S, v_int((int64_t)st)); }
        else if (port == 20) push(S, v_int(dma_err));
        else if (port >= 0 && port < 256) push(S, v_int((int64_t)ioports[port]));
        else push(S, v_int(0));
        return;
    }
    if (bid == 49) {  /* ioport_write(port, val) -> 0 */
        int64_t val = pop(S).i, port = pop(S).i;
        if (port == 4) {
            if (val & 1) {  /* start DMA */
                if (dma_src >= 0 && dma_src < 16 && dma_dst >= 0 && dma_dst < 16 &&
                    mmap_bufs[dma_src] && mmap_bufs[dma_dst] && dma_len >= 0) {
                    Obj *s = mmap_bufs[dma_src], *d = mmap_bufs[dma_dst];
                    int64_t cnt = dma_len < (int64_t)s->len ? dma_len : (int64_t)s->len;
                    if ((int64_t)d->len < cnt) obj_set_bytes(d, (size_t)cnt);
                    if (cnt) memcpy(d->bytes, s->bytes, (size_t)cnt);
                    dma_done = 1; dma_err = 0;
                } else { dma_done = 0; dma_err = 1; }
            }
            if (val & 2) {  /* raise IRQ 7 (discard handler result) */
                int fid = intr_handlers[7];
                if (fid >= 0) { push(S, v_int(7)); call_user(S, fid, 7); pop(S); }
            }
        } else if (port == 8) dma_src = (int)val;
        else if (port == 12) dma_dst = (int)val;
        else if (port == 16) dma_len = (int)val;
        else if (port >= 0 && port < 256) ioports[port] = (uint64_t)val;
        push(S, v_int(0));
        return;
    }
    if (bid == 50) {  /* interrupt_register(irq, name) -> 1 ok, 0 bad */
        V name = pop(S);
        int64_t irq = pop(S).i;
        if (irq < 0 || irq >= 256 || name.tag != T_OBJ || !name.p) { push(S, v_int(0)); return; }
        Obj *po = name.p;
        char *nm = malloc(po->len + 1);
        memcpy(nm, po->bytes, po->len); nm[po->len] = 0;
        int fid = -1;
        for (int i = 0; i < nfunc; i++) if (fn_names[i] && !strcmp(fn_names[i], nm)) { fid = i; break; }
        free(nm);
        if (fid < 0) { push(S, v_int(0)); return; }
        intr_handlers[irq] = fid;
        push(S, v_int(1));
        return;
    }
    if (bid == 51) {  /* interrupt_raise(irq) -> handler result (0 if none) */
        int64_t irq = pop(S).i;
        int fid = (irq >= 0 && irq < 256) ? intr_handlers[irq] : -1;
        if (fid < 0) { push(S, v_int(0)); return; }
        push(S, v_int(irq));
        call_user(S, fid, irq);
        return;
    }
    if (bid == 52) {  /* fn_id(name) -> runtime function id or -1 */
        V p = pop(S);
        if (p.tag != T_OBJ || !p.p) { push(S, v_int(-1)); return; }
        Obj *po = p.p;
        char *nm = malloc(po->len + 1);
        memcpy(nm, po->bytes, po->len); nm[po->len] = 0;
        int fid = -1;
        for (int i = 0; i < nfunc; i++) if (fn_names[i] && !strcmp(fn_names[i], nm)) { fid = i; break; }
        free(nm);
        push(S, v_int(fid));
        return;
    }
    if (bid == 36) {  /* sys_rand() -> host random (0..2^31-1) */
        push(S, v_int((int64_t)(rand() & 0x7FFFFFFF)));
        return;
    }
    if (bid == 37) {  /* net_connect(host, port) -> fd */
        int64_t port = pop(S).i;
        V h = pop(S);
        int fd = -1;
        if (h.tag == T_OBJ && h.p) {
            Obj *ho = h.p;
            char host[256];
            size_t hl = ho->len < 255 ? ho->len : 255;
            memcpy(host, ho->bytes, hl); host[hl] = 0;
            struct addrinfo hints, *res = NULL;
            memset(&hints, 0, sizeof hints);
            hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
            char pstr[16]; snprintf(pstr, sizeof pstr, "%lld", (long long)port);
            if (getaddrinfo(host, pstr, &hints, &res) == 0) {
                for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
                    fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
                    if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
                    if (fd >= 0) { close(fd); fd = -1; }
                }
                freeaddrinfo(res);
            }
        }
        push(S, v_int(fd));
        return;
    }
    if (bid == 38) {  /* net_send(fd, data) -> bytes sent */
        V b = pop(S); int64_t fd = pop(S).i;
        if (b.tag == T_OBJ && b.p) {
            Obj *bo = b.p;
            ssize_t n = send((int)fd, bo->bytes, bo->len, 0);
            push(S, v_int(n < 0 ? -1 : (int64_t)n));
            return;
        }
        push(S, v_int(-1));
        return;
    }
    if (bid == 39) {  /* net_recv(fd, max) -> buf of received bytes */
        int64_t max = pop(S).i; int64_t fd = pop(S).i;
        if (max > 65536) max = 65536;
        Obj *o = obj_new(K_BUF);
        obj_set_bytes(o, (size_t)max);
        ssize_t n = recv((int)fd, o->bytes, (size_t)max, 0);
        if (n > 0) o->len = (size_t)n; else o->len = 0;
        push(S, v_obj(o));
        return;
    }
    if (bid == 40) {  /* net_close(fd) */
        int64_t fd = pop(S).i;
        close((int)fd);
        push(S, v_int(0));
        return;
    }
    if (bid == 41) {  /* call_fn(id, arg): dynamic user-function call (1 arg) */
        V a1 = pop(S); long long fid = pop(S).i;
        if (fid < 0 || fid >= nfunc) { push(S, v_int(0)); return; }
        int nloc = fn_nl[(int)fid];
        if (S->fp + 1 >= S->fcap) {
            int nf = S->fcap ? S->fcap * 2 : 64;
            S->frames = realloc(S->frames, nf * sizeof(V *));
            memset(S->frames + S->fcap, 0, (nf - S->fcap) * sizeof(V *));
            S->fcap = nf;
        }
        V *fr = malloc((size_t)(nloc ? nloc : 1) * sizeof(V));
        for (int i = 0; i < nloc; i++) fr[i] = v_int(0);
        fr[0] = a1;
        cr_push(S, S->ip, S->fp);
        if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
        S->frames[S->fp + 1] = fr;
        S->fp++;
        S->ip = fn_cs[(int)fid];
        return;
    }
    if (bid == 33) {  /* data_new(typebuf) -> K_DATA object from a type string */
        V t = pop(S);
        if (t.tag == T_OBJ && t.p) {
            Obj *to = t.p;
            push(S, v_obj(data_from_type(to->bytes, to->len)));
            return;
        }
        push(S, v_null());
        return;
    }
    push(S, v_int(0));
}

/* ------------------------------------------------------------------ */
/* interpreter                                                         */
/* ------------------------------------------------------------------ */
static char **output; static int nout, outcap;

/* L0 profiling build (-DTECH_PROFILE): count dynamic op frequencies and
   dynamic opcode-pair transitions; dumped at exit so superinstructions are
   chosen from measured data, not guesses.  Compiled out in production. */
#ifdef TECH_PROFILE
static uint64_t prof_op[256], prof_pair[256 * 256];
#endif

#if HAVE_CGOTO
/* member-load shared by the fused "second op is a load" families;
   EXACTLY the semantics of ops 40/54/59/240 or an int CONST */
static inline V fuse_ld(int mop, int mo, VMState *S) {
    if (mop == 40) return gv_load(mo);
    if (mop == 54) return v_int(S->nlp > 0 ? S->lp_i[S->nlp - 1 - mo] : 0);
    if (mop == 59) return S->frames[S->fp][mo];
    if (mop == 240) return v_int(mo);
    return v_int(cp_i[mo]);               /* CONST int member (fuse_consti) */
}

static void run(VMState *S) {
    if (S->tid < 0) S->ip = 0;   /* thread states keep their entry ip */
    static void *g_lab[256];
    static int g_ready = 0;
    if (!g_ready) {
        for (int i = 0; i < 256; i++) g_lab[i] = &&l_bad;
        g_lab[0]=&&l_const;
        g_lab[1]=&&l_drop;  g_lab[6]=&&l_drop;
        g_lab[2]=&&l_dup;   g_lab[3]=&&l_swap;  g_lab[4]=&&l_rot;
        g_lab[5]=&&l_over;  g_lab[7]=&&l_nip;
        g_lab[8]=&&l_add;   g_lab[9]=&&l_sub;   g_lab[10]=&&l_mul;
        g_lab[12]=&&l_mod;
        g_lab[28]=&&l_lt;   g_lab[29]=&&l_gt;   g_lab[30]=&&l_le;  g_lab[31]=&&l_ge;
        g_lab[11]=&&l_arith; g_lab[13]=&&l_arith; g_lab[18]=&&l_arith;
        g_lab[19]=&&l_arith; g_lab[20]=&&l_arith; g_lab[22]=&&l_arith;
        g_lab[23]=&&l_arith; g_lab[24]=&&l_arith; g_lab[25]=&&l_arith;
        g_lab[26]=&&l_arith; g_lab[27]=&&l_arith;
        g_lab[56]=&&l_arith; g_lab[57]=&&l_arith; g_lab[58]=&&l_arith;
        g_lab[14]=&&l_unary; g_lab[15]=&&l_unary; g_lab[16]=&&l_unary;
        g_lab[17]=&&l_unary; g_lab[21]=&&l_unary; g_lab[55]=&&l_unary;
        g_lab[32]=&&l_jmp;   g_lab[33]=&&l_jz;    g_lab[34]=&&l_jnz;
        g_lab[35]=&&l_call;  g_lab[36]=&&l_ret;   g_lab[37]=&&l_loop;
        g_lab[38]=&&l_lbreak; g_lab[39]=&&l_jmp;
        g_lab[40]=&&l_gvload; g_lab[41]=&&l_gvstore;
        g_lab[42]=&&l_42;    g_lab[43]=&&l_drop; g_lab[44]=&&l_44;
        g_lab[45]=&&l_drop;  g_lab[46]=&&l_nop;
        g_lab[47]=&&l_pattern; g_lab[48]=&&l_defpattern; g_lab[49]=&&l_44;
        g_lab[50]=&&l_out;   g_lab[51]=&&l_nop;  g_lab[52]=&&l_halt;
        g_lab[53]=&&l_loopinit; g_lab[54]=&&l_iload;
        g_lab[59]=&&l_ldlocal; g_lab[60]=&&l_stlocal;
        g_lab[61]=&&l_atomic_add; g_lab[62]=&&l_atomic_cas; g_lab[63]=&&l_fence;
        g_lab[64]=&&l_lock;   g_lab[65]=&&l_unlock;  g_lab[66]=&&l_thread;
        g_lab[67]=&&l_nop;    g_lab[68]=&&l_thread_id;
        g_lab[69]=&&l_peek;   g_lab[70]=&&l_poke;
        g_lab[71]=&&l_port_in; g_lab[72]=&&l_port_out;
        g_lab[240]=&&l_pushi;
        g_lab[73]=&&l_parith;  g_lab[74]=&&l_carith;  g_lab[75]=&&l_gvarith;
        g_lab[76]=&&l_ldlarith; g_lab[77]=&&l_ilarith;
        g_lab[79]=&&l_aa;   g_lab[80]=&&l_cb;   g_lab[81]=&&l_ast;
        g_lab[82]=&&l_gv2;  g_lab[83]=&&l_st2;  g_lab[84]=&&l_jzld;
        g_lab[85]=&&l_jnzld;
        g_ready = 1;
    }
    if (!co_th) {
        /* built once, by the main thread: threads can only be spawned by
           an already-running interpreter (THREAD op), so the lazy build
           is race-free */
        co_th = malloc((size_t)ninstr * sizeof(void *));
        for (int i = 0; i < ninstr; i++) co_th[i] = g_lab[co_op[i] & 255];
    }
    V *stk = S->stk; size_t sp = S->sp, scap = S->scap;
    int a = 0, b = 0;
#ifdef TECH_PROFILE
    int prof_prev = -1;
#endif

#define FPUSH(v) do { V _v = (v); \
        if (sp >= scap) { S->sp = sp; push(S, _v); sp = S->sp; stk = S->stk; scap = S->scap; } \
        else stk[sp++] = _v; } while (0)
#define FPOP() (stk[--sp])
#define SYNC_SP() (S->sp = sp)
#define LOAD_SP() do { sp = S->sp; stk = S->stk; scap = S->scap; } while (0)
#ifdef TECH_PROFILE
#define PROF_TICK(o) do { prof_op[(o) & 255]++; \
        if (prof_prev >= 0) prof_pair[((prof_prev & 255) << 8) | ((o) & 255)]++; \
        prof_prev = (o); } while (0)
#else
#define PROF_TICK(o) ((void)0)
#endif
#define NEXT() do { \
        if (S->halt) goto l_end; \
        int _ip = S->ip; \
        if (_ip >= ninstr) { S->halt = 1; goto l_end; } \
        if (S->tid >= 0 && _ip >= S->end_ip) goto l_end; \
        a = co_a[_ip]; b = co_b[_ip]; S->ip = _ip + 1; \
        PROF_TICK(co_op[_ip]); \
        goto *co_th[_ip]; } while (0)

    NEXT();

l_pushi:  FPUSH(v_int(a)); NEXT();
l_const:
    if (cp_t[a] == 1) FPUSH(v_flt(cp_f[a]));
    else if (cp_t[a] == 2) FPUSH(v_obj(cp_s[a]));
    else if (cp_t[a] == 3) FPUSH(v_null());
    else FPUSH(v_int(cp_i[a]));
    NEXT();
l_drop:  (void)FPOP(); NEXT();
l_dup:   FPUSH(stk[sp - 1]); NEXT();
l_swap:  { V t = stk[sp-1]; stk[sp-1] = stk[sp-2]; stk[sp-2] = t; NEXT(); }
l_rot:   { V x = stk[sp-3], y = stk[sp-2], z = stk[sp-1];
           stk[sp-3] = y; stk[sp-2] = z; stk[sp-1] = x; NEXT(); }
l_over:  FPUSH(stk[sp - 2]); NEXT();
l_nip:   { stk[sp-2] = stk[sp-1]; sp--; NEXT(); }
l_add:   { V bv = FPOP(), av = FPOP();
           if ((av.tag | bv.tag) == T_INT) FPUSH(v_int(av.i + bv.i));
           else FPUSH(arith(8, av, bv));
           NEXT(); }
l_sub:   { V bv = FPOP(), av = FPOP();
           if ((av.tag | bv.tag) == T_INT) FPUSH(v_int(av.i - bv.i));
           else FPUSH(arith(9, av, bv));
           NEXT(); }
l_mul:   { V bv = FPOP(), av = FPOP();
           if ((av.tag | bv.tag) == T_INT) FPUSH(v_int(av.i * bv.i));
           else FPUSH(arith(10, av, bv));
           NEXT(); }
l_mod:   { V bv = FPOP(), av = FPOP(); FPUSH(arith_fast(12, av, bv)); NEXT(); }
l_lt:    { V bv = FPOP(), av = FPOP(); FPUSH(arith_fast(28, av, bv)); NEXT(); }
l_gt:    { V bv = FPOP(), av = FPOP(); FPUSH(arith_fast(29, av, bv)); NEXT(); }
l_le:    { V bv = FPOP(), av = FPOP(); FPUSH(arith_fast(30, av, bv)); NEXT(); }
l_ge:    { V bv = FPOP(), av = FPOP(); FPUSH(arith_fast(31, av, bv)); NEXT(); }
l_arith: { int op = co_op[S->ip - 1]; V bv = FPOP(), av = FPOP();
           FPUSH(arith(op, av, bv)); NEXT(); }
l_unary: { int op = co_op[S->ip - 1]; FPUSH(unary_op(op, FPOP())); NEXT(); }
l_jmp:   S->ip = a; NEXT();
l_jz:    { if (FPOP().i == 0) S->ip = a; NEXT(); }
l_jnz:   { if (FPOP().i != 0) S->ip = a; NEXT(); }
l_call:
    SYNC_SP();
    if (a < 53) builtin(a, S);
    else {
        int fid = a - 53;
        int argc = fn_ac[fid], nloc = fn_nl[fid];
        int t0 = (int)S->sp - argc;
        if (S->fp + 1 >= S->fcap) {
            int nf = S->fcap ? S->fcap * 2 : 64;
            S->frames = realloc(S->frames, (size_t)nf * sizeof(V *));
            memset(S->frames + S->fcap, 0, (size_t)(nf - S->fcap) * sizeof(V *));
            S->fcap = nf;
        }
        V *fr = malloc((size_t)(nloc ? nloc : 1) * sizeof(V));
        for (int i = 0; i < nloc; i++) fr[i] = v_int(0);
        for (int i = 0; i < argc; i++) fr[i] = S->stk[t0 + i];
        S->sp = (size_t)t0;
        cr_push(S, S->ip, S->fp);
        if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
        S->frames[S->fp + 1] = fr;
        S->fp++;
        S->ip = fn_cs[fid];
    }
    LOAD_SP();
    NEXT();
l_ret:
    if (S->ncr > 0) {
        S->ncr--;
        S->ip = S->cr_ip[S->ncr];
        S->fp = S->cr_fp[S->ncr];
        /* free the frame of the function we just returned from
           (its frame lives at caller_fp + 1) */
        if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
    }
    NEXT();
l_loop:
    if (S->nlp > 0) {
        S->lp_c[S->nlp - 1]--;
        if (S->lp_c[S->nlp - 1] > 0) { S->lp_i[S->nlp - 1]++; S->ip = a; }
        else S->nlp--;
    }
    NEXT();
l_lbreak: if (S->nlp > 0) S->nlp--; S->ip = a; NEXT();
l_gvload:  FPUSH(gv_load(a)); NEXT();
l_gvstore: gv_store(a, FPOP()); NEXT();
l_42:  (void)FPOP(); FPUSH(v_int(0)); NEXT();
l_44:  FPUSH(v_int(0)); NEXT();
l_nop: NEXT();
l_pattern:
    SYNC_SP();
    if (a == 0 && b == 4) {  /* matmul: C += A*B, all N x N int64 */
        int64_t N = pop(S).i;
        Obj *BB = S->stk[S->sp - 1].p; S->sp--;
        Obj *AA = S->stk[S->sp - 1].p; S->sp--;
        Obj *CC = S->stk[S->sp - 1].p; S->sp--;
        for (int64_t i = 0; i < N && AA && BB && CC &&
             AA->kind == K_BUF && BB->kind == K_BUF && CC->kind == K_BUF; i++) {
            for (int64_t j = 0; j < N; j++) {
                int64_t acc = 0;
                for (int64_t k = 0; k < N; k++) {
                    int64_t av = 0, bv = 0;
                    if ((i * N + k) * 8 + 8 <= (int64_t)AA->len) memcpy(&av, AA->bytes + (i * N + k) * 8, 8);
                    if ((k * N + j) * 8 + 8 <= (int64_t)BB->len) memcpy(&bv, BB->bytes + (k * N + j) * 8, 8);
                    acc += av * bv;
                }
                int64_t off = (i * N + j) * 8;
                obj_set_bytes(CC, (size_t)(off + 8));
                int64_t old = 0;
                if (off + 8 <= (int64_t)CC->len) memcpy(&old, CC->bytes + off, 8);
                int64_t nv = old + acc;
                memcpy(CC->bytes + off, &nv, 8);
            }
        }
    } else if (a == 1 && b == 7) {  /* conv: out += in * kern */
        int64_t IW = pop(S).i; int64_t K = pop(S).i;
        int64_t OW = pop(S).i; int64_t OH = pop(S).i;
        Obj *KN = S->stk[S->sp - 1].p; S->sp--;
        Obj *IN = S->stk[S->sp - 1].p; S->sp--;
        Obj *OUT = S->stk[S->sp - 1].p; S->sp--;
        if (IN && KN && OUT && IN->kind == K_BUF && KN->kind == K_BUF && OUT->kind == K_BUF) {
            for (int64_t i = 0; i < OH; i++)
                for (int64_t j = 0; j < OW; j++) {
                    int64_t acc = 0;
                    for (int64_t k = 0; k < K; k++)
                        for (int64_t l = 0; l < K; l++) {
                            int64_t iv = 0, kv = 0;
                            if (((i + k) * IW + (j + l)) * 8 + 8 <= (int64_t)IN->len)
                                memcpy(&iv, IN->bytes + ((i + k) * IW + (j + l)) * 8, 8);
                            if ((k * K + l) * 8 + 8 <= (int64_t)KN->len)
                                memcpy(&kv, KN->bytes + (k * K + l) * 8, 8);
                            acc += iv * kv;
                        }
                    int64_t off = (i * OW + j) * 8;
                    obj_set_bytes(OUT, (size_t)(off + 8));
                    int64_t old = 0;
                    if (off + 8 <= (int64_t)OUT->len) memcpy(&old, OUT->bytes + off, 8);
                    int64_t nv = old + acc;
                    memcpy(OUT->bytes + off, &nv, 8);
                }
        }
    } else {
        for (int i = 0; i < b; i++) pop(S);
    }
    LOAD_SP();
    NEXT();
l_defpattern: for (int k = 0; k < b; k++) (void)FPOP(); NEXT();
l_out:
    SYNC_SP();
    {
        V v = pop(S);
        char buf[4096]; fmt(v, buf, sizeof(buf));
        if (S->nout >= S->outcap) { S->outcap = S->outcap ? S->outcap * 2 : 16; S->output = realloc(S->output, (size_t)S->outcap * sizeof(char *)); }
        S->output[S->nout++] = strdup(buf);
    }
    LOAD_SP();
    NEXT();
l_halt: S->halt = 1; NEXT();
l_loopinit: { int64_t c = FPOP().i; lp_push(S, (int)c, 0); NEXT(); }
l_iload:   FPUSH(v_int(S->nlp > 0 ? S->lp_i[S->nlp - 1 - a] : 0)); NEXT();
l_ldlocal: FPUSH(S->frames[S->fp][a]); NEXT();
l_stlocal: S->frames[S->fp][a] = FPOP(); NEXT();
l_atomic_add: {
    int64_t delta = FPOP().i, addr = FPOP().i;
    if (addr >= 0 && addr < MAXADDR) {
        int64_t old = __atomic_fetch_add(&num_slot[addr].i, delta, __ATOMIC_SEQ_CST);
        FPUSH(v_int(old));
    } else FPUSH(v_int(0));
    NEXT(); }
l_atomic_cas: {
    int64_t nw = FPOP().i, exp = FPOP().i, addr = FPOP().i;
    if (addr >= 0 && addr < MAXADDR) {
        int64_t old = num_slot[addr].i;
        __atomic_compare_exchange_n(&num_slot[addr].i, &old, nw, 0,
                                    __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        FPUSH(v_int(old));
    } else FPUSH(v_int(0));
    NEXT(); }
l_fence: __atomic_thread_fence(__ATOMIC_SEQ_CST); NEXT();
l_lock: {
    int64_t addr = FPOP().i;
    if (addr >= 0 && addr < MAXADDR)
        while (__atomic_exchange_n(&lock_tab[addr], 1, __ATOMIC_ACQUIRE)) {}
    NEXT(); }
l_unlock: {
    int64_t addr = FPOP().i;
    if (addr >= 0 && addr < MAXADDR)
        __atomic_store_n(&lock_tab[addr], 0, __ATOMIC_RELEASE);
    NEXT(); }
l_thread: SYNC_SP(); thread_fork_join(S); LOAD_SP(); NEXT();
l_thread_id: FPUSH(v_int(S->tid >= 0 ? S->tid : 0)); NEXT();
l_peek: {
    int64_t ad = FPOP().i;
    if (ad >= 0 && ad <= 65528) {
        uint64_t v = 0;
        for (int k = 0; k < 8; k++) v |= (uint64_t)fake_ram[ad + k] << (8 * k);
        FPUSH(v_int((int64_t)v));
    } else FPUSH(v_int(0));
    NEXT(); }
l_poke: {
    int64_t v = FPOP().i, ad = FPOP().i;
    if (ad >= 0 && ad <= 65528)
        for (int k = 0; k < 8; k++) fake_ram[ad + k] = (uint8_t)((uint64_t)v >> (8 * k));
    NEXT(); }
l_port_in:  { int64_t p = FPOP().i; FPUSH(v_int(p >= 0 && p < 256 ? fake_ports[p] : 0)); NEXT(); }
l_port_out: { int64_t v = FPOP().i, p = FPOP().i; if (p >= 0 && p < 256) fake_ports[p] = (uint8_t)v; NEXT(); }

/* ---- L0 superinstructions (fused pairs; see fuse_code for the encodings) */
l_parith:   { V lv = v_int(a);        V av = FPOP();
              FPUSH(arith_fast(b, av, lv)); S->ip++; NEXT(); }
l_carith:   { V lv = v_int(cp_i[a]);  V av = FPOP();
              FPUSH(arith_fast(b, av, lv)); S->ip++; NEXT(); }
l_gvarith:  { V lv = gv_load(a);      V av = FPOP();
              FPUSH(arith_fast(b, av, lv)); S->ip++; NEXT(); }
l_ldlarith: { V lv = S->frames[S->fp][a]; V av = FPOP();
              FPUSH(arith_fast(b, av, lv)); S->ip++; NEXT(); }
l_ilarith:  { V lv = v_int(S->nlp > 0 ? S->lp_i[S->nlp - 1 - a] : 0); V av = FPOP();
              FPUSH(arith_fast(b, av, lv)); S->ip++; NEXT(); }
l_aa:       { V b1 = FPOP(), a1 = FPOP(); V r1 = arith_fast(b, a1, b1);
              V a2 = FPOP(); V r2 = arith_fast(co_op[S->ip], a2, r1);
              FPUSH(r2); S->ip++; NEXT(); }
l_cb:       { V bv = FPOP(), av = FPOP(); int cond = arith_fast(b, av, bv).i != 0;
              int taken = (a == 33) ? !cond : cond;
              if (taken) S->ip = co_a[S->ip]; else S->ip++;
              NEXT(); }
l_ast:      { V bv = FPOP(), av = FPOP(); V r = arith_fast(b, av, bv);
              gv_store(co_a[S->ip], r); S->ip++; NEXT(); }
l_gv2:      { V lv = gv_load(a); V mv = fuse_ld(b, co_a[S->ip], S);
              FPUSH(lv); FPUSH(mv); S->ip++; NEXT(); }
l_st2:      gv_store(a, FPOP());
            if (b == 32) { S->ip = co_a[S->ip]; NEXT(); }
            if (b == 37) {
                if (S->nlp > 0) {
                    S->lp_c[S->nlp - 1]--;
                    if (S->lp_c[S->nlp - 1] > 0) { S->lp_i[S->nlp - 1]++; S->ip = co_a[S->ip]; }
                    else { S->nlp--; S->ip++; }
                } else S->ip++;
                NEXT();
            }
            { V mv = fuse_ld(b, co_a[S->ip], S); S->ip++; FPUSH(mv); NEXT(); }
l_jzld:     { V cv = FPOP();
              if (cv.i == 0) { S->ip = a; NEXT(); }
              V mv = fuse_ld(b, co_a[S->ip], S); S->ip++; FPUSH(mv); NEXT(); }
l_jnzld:    { V cv = FPOP();
              if (cv.i != 0) { S->ip = a; NEXT(); }
              V mv = fuse_ld(b, co_a[S->ip], S); S->ip++; FPUSH(mv); NEXT(); }

l_bad: S->halt = 1; NEXT();

l_end:
    SYNC_SP();
#undef FPUSH
#undef FPOP
#undef SYNC_SP
#undef LOAD_SP
#undef PROF_TICK
#undef NEXT
}
#else
/* portable switch-dispatch interpreter (reference / non-GNU builds);
   byte-for-byte identical semantics to the computed-goto path */
static void run(VMState *S) {
    if (S->tid < 0) S->ip = 0;   /* thread states keep their entry ip */
#ifdef TECH_PROFILE
    int prof_prev = -1;
#endif
    while (!S->halt) {
        if (S->ip >= ninstr) { S->halt = 1; break; }
        if (S->tid >= 0 && S->ip >= S->end_ip) break;
        int op = co_op[S->ip], a = co_a[S->ip], b = co_b[S->ip];
        S->ip++;
#ifdef TECH_PROFILE
        prof_op[op & 255]++;
        if (prof_prev >= 0) prof_pair[((prof_prev & 255) << 8) | (op & 255)]++;
        prof_prev = op;
#endif
        switch (op) {
            case 240: push(S, v_int(a)); break;
            case 0:
                if (cp_t[a] == 1) push(S, v_flt(cp_f[a]));
                else if (cp_t[a] == 2) push(S, v_obj(cp_s[a]));
                else if (cp_t[a] == 3) push(S, v_null());
                else push(S, v_int(cp_i[a]));
                break;
            case 1: case 6: pop(S); break;
            case 2: push(S, S->stk[S->sp - 1]); break;
            case 3: { V t = S->stk[S->sp - 1]; S->stk[S->sp - 1] = S->stk[S->sp - 2]; S->stk[S->sp - 2] = t; break; }
            case 4: { V x = S->stk[S->sp - 3], y = S->stk[S->sp - 2], z = S->stk[S->sp - 1];
                      S->stk[S->sp - 3] = y; S->stk[S->sp - 2] = z; S->stk[S->sp - 1] = x; break; }
            case 5: push(S, S->stk[S->sp - 2]); break;
            case 7: { S->stk[S->sp - 2] = S->stk[S->sp - 1]; S->sp--; break; }
            case 8: case 9: case 10: case 11: case 12: case 13: case 18: case 19:
            case 20: case 22: case 23: case 24: case 25: case 26: case 27:
            case 28: case 29: case 30: case 31: case 56: case 57: case 58: {
                V bv = pop(S), av = pop(S);
                push(S, arith(op, av, bv));
                break;
            }
            case 14: case 15: case 16: case 17: case 21: case 55: {
                push(S, unary_op(op, pop(S)));
                break;
            }
            case 32: S->ip = a; break;
            case 33: if (pop(S).i == 0) S->ip = a; break;
            case 34: if (pop(S).i != 0) S->ip = a; break;
            case 35:
                if (a < 53) builtin(a, S);
                else {
                    int fid = a - 53;
                    int argc = fn_ac[fid], nloc = fn_nl[fid];
                    int t0 = (int)S->sp - argc;
                    if (S->fp + 1 >= S->fcap) {
                        int nf = S->fcap ? S->fcap * 2 : 64;
                        S->frames = realloc(S->frames, nf * sizeof(V *));
                        memset(S->frames + S->fcap, 0, (nf - S->fcap) * sizeof(V *));
                        S->fcap = nf;
                    }
                    V *fr = malloc((size_t)(nloc ? nloc : 1) * sizeof(V));
                    for (int i = 0; i < nloc; i++) fr[i] = v_int(0);
                    for (int i = 0; i < argc; i++) fr[i] = S->stk[t0 + i];
                    S->sp = t0;
                    cr_push(S, S->ip, S->fp);
                    if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
                    S->frames[S->fp + 1] = fr;
                    S->fp++;
                    S->ip = fn_cs[fid];
                }
                break;
            case 36:
                if (S->ncr > 0) {
                    S->ncr--;
                    S->ip = S->cr_ip[S->ncr];
                    S->fp = S->cr_fp[S->ncr];
                    /* free the frame of the function we just returned from
                       (its frame lives at caller_fp + 1) */
                    if (S->frames[S->fp + 1]) { free(S->frames[S->fp + 1]); S->frames[S->fp + 1] = NULL; }
                }
                break;
            case 37:
                if (S->nlp > 0) {
                    S->lp_c[S->nlp - 1]--;
                    if (S->lp_c[S->nlp - 1] > 0) { S->lp_i[S->nlp - 1]++; S->ip = a; }
                    else S->nlp--;
                }
                break;
            case 38: if (S->nlp > 0) S->nlp--; S->ip = a; break;
            case 39: S->ip = a; break;
            case 40: {
                if (sym_kind[a] == 1) push(S, obj_slot[a] ? v_obj(obj_slot[a]) : v_null());
                else push(S, num_slot[a]);
                break;
            }
            case 41: {
                V v = pop(S);
                if (sym_kind[a] == 1) obj_slot[a] = v.p;
                else num_slot[a] = v;
                break;
            }
            case 42: { int64_t w = a; int64_t idx = pop(S).i; (void)w; (void)idx; push(S, v_int(0)); break; }
            case 43: { pop(S); break; }
            case 44: push(S, v_int(0)); break;
            case 45: pop(S); break;
            case 46: break;
            case 47: {  /* CALL_PATTERN */
                if (a == 0 && b == 4) {  /* matmul: C += A*B, all N x N int64 */
                    int64_t N = pop(S).i;
                    Obj *BB = S->stk[S->sp - 1].p; S->sp--;
                    Obj *AA = S->stk[S->sp - 1].p; S->sp--;
                    Obj *CC = S->stk[S->sp - 1].p; S->sp--;
                    for (int64_t i = 0; i < N && AA && BB && CC &&
                         AA->kind == K_BUF && BB->kind == K_BUF && CC->kind == K_BUF; i++) {
                        for (int64_t j = 0; j < N; j++) {
                            int64_t acc = 0;
                            for (int64_t k = 0; k < N; k++) {
                                int64_t av = 0, bv = 0;
                                if ((i * N + k) * 8 + 8 <= (int64_t)AA->len) memcpy(&av, AA->bytes + (i * N + k) * 8, 8);
                                if ((k * N + j) * 8 + 8 <= (int64_t)BB->len) memcpy(&bv, BB->bytes + (k * N + j) * 8, 8);
                                acc += av * bv;
                            }
                            int64_t off = (i * N + j) * 8;
                            obj_set_bytes(CC, (size_t)(off + 8));
                            int64_t old = 0;
                            if (off + 8 <= (int64_t)CC->len) memcpy(&old, CC->bytes + off, 8);
                            int64_t nv = old + acc;
                            memcpy(CC->bytes + off, &nv, 8);
                        }
                    }
                } else if (a == 1 && b == 7) {  /* conv: out += in * kern */
                    int64_t IW = pop(S).i; int64_t K = pop(S).i;
                    int64_t OW = pop(S).i; int64_t OH = pop(S).i;
                    Obj *KN = S->stk[S->sp - 1].p; S->sp--;
                    Obj *IN = S->stk[S->sp - 1].p; S->sp--;
                    Obj *OUT = S->stk[S->sp - 1].p; S->sp--;
                    if (IN && KN && OUT && IN->kind == K_BUF && KN->kind == K_BUF && OUT->kind == K_BUF) {
                        for (int64_t i = 0; i < OH; i++)
                            for (int64_t j = 0; j < OW; j++) {
                                int64_t acc = 0;
                                for (int64_t k = 0; k < K; k++)
                                    for (int64_t l = 0; l < K; l++) {
                                        int64_t iv = 0, kv = 0;
                                        if (((i + k) * IW + (j + l)) * 8 + 8 <= (int64_t)IN->len)
                                            memcpy(&iv, IN->bytes + ((i + k) * IW + (j + l)) * 8, 8);
                                        if ((k * K + l) * 8 + 8 <= (int64_t)KN->len)
                                            memcpy(&kv, KN->bytes + (k * K + l) * 8, 8);
                                        acc += iv * kv;
                                    }
                                int64_t off = (i * OW + j) * 8;
                                obj_set_bytes(OUT, (size_t)(off + 8));
                                int64_t old = 0;
                                if (off + 8 <= (int64_t)OUT->len) memcpy(&old, OUT->bytes + off, 8);
                                int64_t nv = old + acc;
                                memcpy(OUT->bytes + off, &nv, 8);
                            }
                    }
                } else {
                    for (int i = 0; i < b; i++) pop(S);
                }
                break;
            }
            case 48: {  /* DEF_PATTERN: defined at compile time; no-op */
                for (int i = 0; i < b; i++) pop(S);
                break;
            }
            case 49: { int64_t port = a; push(S, v_int(port == 0 ? 0 : 0)); break; }
            case 50: {  /* OUT */
                V v = pop(S);
                char buf[4096]; fmt(v, buf, sizeof(buf));
                if (S->nout >= S->outcap) { S->outcap = S->outcap ? S->outcap * 2 : 16; S->output = realloc(S->output, S->outcap * sizeof(char *)); }
                S->output[S->nout++] = strdup(buf);
                break;
            }
            case 51: break;
            case 52: S->halt = 1; break;
            case 53: { int64_t c = pop(S).i; lp_push(S, (int)c, 0); break; }
            case 54: push(S, v_int(S->nlp > 0 ? S->lp_i[S->nlp - 1 - a] : 0)); break;
            case 59: push(S, S->frames[S->fp][a]); break;
            case 60: S->frames[S->fp][a] = pop(S); break;
            case 61: { /* ATOMIC_ADD(addr, delta) -> old value */
                int64_t delta = pop(S).i, addr = pop(S).i;
                if (addr >= 0 && addr < MAXADDR) {
                    int64_t old = __atomic_fetch_add(&num_slot[addr].i, delta, __ATOMIC_SEQ_CST);
                    push(S, v_int(old));
                } else push(S, v_int(0));
                break; }
            case 62: { /* ATOMIC_CAS(addr, expected, new) -> old value */
                int64_t nw = pop(S).i, exp = pop(S).i, addr = pop(S).i;
                if (addr >= 0 && addr < MAXADDR) {
                    int64_t old = num_slot[addr].i;
                    __atomic_compare_exchange_n(&num_slot[addr].i, &old, nw, 0,
                                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
                    push(S, v_int(old));
                } else push(S, v_int(0));
                break; }
            case 63: __atomic_thread_fence(__ATOMIC_SEQ_CST); break;
            case 64: { /* LOCK(addr): acquire spinlock */
                int64_t addr = pop(S).i;
                if (addr >= 0 && addr < MAXADDR)
                    while (__atomic_exchange_n(&lock_tab[addr], 1, __ATOMIC_ACQUIRE)) {}
                break; }
            case 65: { /* UNLOCK(addr) */
                int64_t addr = pop(S).i;
                if (addr >= 0 && addr < MAXADDR)
                    __atomic_store_n(&lock_tab[addr], 0, __ATOMIC_RELEASE);
                break; }
            case 66: thread_fork_join(S); break;   /* THREAD(count) */
            case 67: break;                        /* THREAD_END boundary */
            case 68: push(S, v_int(S->tid >= 0 ? S->tid : 0)); break; /* THREAD_ID */
            case 69: { /* PEEK(addr) -> 8-byte load from fake RAM */
                int64_t a = pop(S).i;
                if (a >= 0 && a <= 65528) {
                    uint64_t v = 0;
                    for (int k = 0; k < 8; k++) v |= (uint64_t)fake_ram[a + k] << (8 * k);
                    push(S, v_int((int64_t)v));
                } else push(S, v_int(0));
                break; }
            case 70: { /* POKE(addr, val) -> 8-byte store to fake RAM */
                int64_t v = pop(S).i, a = pop(S).i;
                if (a >= 0 && a <= 65528)
                    for (int k = 0; k < 8; k++) fake_ram[a + k] = (uint8_t)((uint64_t)v >> (8 * k));
                break; }
            case 71: { /* PORT_IN(port) -> byte from fake port array */
                int64_t p = pop(S).i;
                push(S, v_int(p >= 0 && p < 256 ? fake_ports[p] : 0));
                break; }
            case 72: { /* PORT_OUT(port, byte) */
                int64_t v = pop(S).i, p = pop(S).i;
                if (p >= 0 && p < 256) fake_ports[p] = (uint8_t)v;
                break; }
            default: S->halt = 1; break;
        }
    }
}
#endif /* HAVE_CGOTO */

int main(int argc, char **argv) {
    int selfpkg = 0;
    if (argc < 2) {
        /* TECHPKG: with no program argument, run self only if the package
           trailer magic is present (plan C3/C4). */
        FILE *tf = fopen(argv[0], "rb");
        unsigned char tail[16];
        int ispkg = 0;
        if (tf) {
            fseek(tf, 0, SEEK_END);
            if (ftell(tf) >= 16) {
                fseek(tf, -16, SEEK_END);
                if (fread(tail, 1, 16, tf) == 16 && memcmp(tail + 8, "TECHPKG\0", 8) == 0)
                    ispkg = 1;
            }
            fclose(tf);
        }
        if (!ispkg) {
            fprintf(stderr, "usage: vm <program.tbc> [arg0 ...]\n");
            return 2;
        }
        decode_tbc(argv[0]);
        selfpkg = 1;
    } else {
        decode_tbc(argv[1]);
    }
    (void)selfpkg;
    for (int k = 0; k < 256; k++) intr_handlers[k] = -1;   /* S2 init */
    /* top-level frame: compound-assignment temps (STL/LDL) are allocated
       as locals even at top level, so frame 0 must exist (512 slots, the
       same per-frame size vm.tech uses) */
    VMState S;
    memset(&S, 0, sizeof(S));
    S.fcap = 64;
    S.frames = calloc((size_t)S.fcap, sizeof(V *));
    S.frames[0] = calloc(512, sizeof(V));
    S.outcap = 16;
    S.output = calloc((size_t)S.outcap, sizeof(char *));
    S.tid = -1;
    S.end_ip = -1;
    pargc = argc - 2; if (pargc < 0) pargc = 0;
    pargv = argv + 2;
    run(&S);
#ifdef TECH_PROFILE
    {   /* machine-readable dump (summed across runs by tools/bench scripts) */
        for (int i = 0; i < 256; i++)
            if (prof_op[i]) fprintf(stderr, "OP %d %llu\n", i, (unsigned long long)prof_op[i]);
        for (int i = 0; i < 256 * 256; i++)
            if (prof_pair[i]) fprintf(stderr, "PAIR %d %d %llu\n", i >> 8, i & 255, (unsigned long long)prof_pair[i]);
    }
#endif
    for (int i = 0; i < S.nout; i++) printf("%s\n", S.output[i]);
    return 0;
}
