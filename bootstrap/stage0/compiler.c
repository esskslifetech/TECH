/* stage0/compiler.c — the bootstrap seed.
 *
 * A minimal TECH compiler written in C, supporting the S1 subset:
 *   statements: DECL, assignment, FLOW ... [ranges], WHILE, IF/ELSE,
 *               FUNC/RETURN, YIELD, META (ignored)
 *   types:      int<N>, float<N>, bool, str<utf8>, buf<N>[, elem], set<T>, null
 *   expressions: literals, vars, $meta, unary, binops, indexing, calls
 *
 * Emits .tbc files in the TECH bytecode container format (byte-compatible
 * with compiler/codegen/bytecode.py). No optimizer, no patterns: every
 * FLOW becomes a runtime counted loop. Correctness over cleverness — this
 * is the seed that compiles the self-hosted stage1 compiler
 * (../stage1/compiler.tech).
 *
 * Build:  cc -O2 -o stage0 compiler.c
 * Usage:  stage0 <input.tech> <output.tbc>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>

/* ================================================================== */
/* byte buffer                                                         */
/* ================================================================== */
typedef struct { unsigned char *b; size_t n, cap; } Buf;
static void bneed(Buf *b, size_t x) {
    if (b->n + x > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        while (b->n + x > b->cap) b->cap *= 2;
        b->b = realloc(b->b, b->cap);
    }
}
static void bput(Buf *b, unsigned char c) { bneed(b, 1); b->b[b->n++] = c; }
static void braw(Buf *b, const void *p, size_t n) { bneed(b, n); memcpy(b->b + b->n, p, n); b->n += n; }
static void bvarint(Buf *b, uint64_t v) {
    while (v >= 0x80) { bput(b, (unsigned char)(v & 0x7F) | 0x80); v >>= 7; }
    bput(b, (unsigned char)v);
}
static void bzig(Buf *b, int64_t v) {
    uint64_t u = (v < 0) ? ((~((uint64_t)v) << 1) | 1) : ((uint64_t)v << 1);
    bvarint(b, u);
}
static void bu32(Buf *b, uint32_t v) {
    bput(b, v & 0xFF); bput(b, (v >> 8) & 0xFF); bput(b, (v >> 16) & 0xFF); bput(b, (v >> 24) & 0xFF);
}
/* LZSS metadata compression — must stay byte-identical with the .tech
   implementation in bootstrap/stage1/compiler.tech (token format:
   0x00..0x7F literal; 0x80|(len-3) match + 1-byte distance; 0x90 escape).
   window 255, greedy longest match, earliest position wins ties. */
static size_t lz_compress_c(const unsigned char *p, size_t n, Buf *out) {
    size_t i = 0;
    size_t ostart = out->n;
    while (i < n) {
        size_t best = 0, bestpos = 0;
        size_t wstart = (i > 255) ? (i - 255) : 0;
        for (size_t q = wstart; q < i; q++) {
            size_t l = 0;
            while (l < 18 && i + l < n && p[q + l] == p[i + l]) l++;
            if (l > best) { best = l; bestpos = q; }
        }
        if (best >= 3) {
            bput(out, (unsigned char)(128 + (best - 3)));
            bput(out, (unsigned char)(i - bestpos));
            i += best;
        } else {
            unsigned char c = p[i];
            if (c < 128) bput(out, c);
            else { bput(out, 144); bput(out, c); }
            i++;
        }
    }
    return out->n - ostart;
}

static void meta_itoa(long long v, Buf *out) {
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    braw(out, tmp, strlen(tmp));
}

static uint32_t crc32_of(const unsigned char *p, size_t n) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

/* ================================================================== */
/* source + lexer                                                      */
/* ================================================================== */
static unsigned char *src; static size_t src_n;
static unsigned char *msrc0;                 /* original source (D2 macros) */
static long long *mc_s, *mc_l, *mc_ps, *mc_pl, *mc_bs, *mc_bl;
static int nmac, nmac_cap;
static long long coro_ns, coro_ts, coro_ad;   /* D2 ASYNC suspension flag */

enum { T_EOF, T_KW, T_IDENT, T_INT, T_FLOAT, T_STR, T_OP, T_DELIM, T_META, T_DOLLAR, T_LIT };
typedef struct { int kind; long long a, b; double f; } Tok;
/* INT: a=value | FLOAT: f=value | STR: a=strbuf off, b=len |
   IDENT/OP/META/DOLLAR: a=src off, b=len | DELIM: a=char | LIT: a=0/1/2 */
static Tok *toks; static int nt, ntok_cap;
static unsigned char *strbuf; static size_t sbn, sbcap;
static int err_flag;
static int elim_mode = 1;   /* dead-code elimination: 0 none, 1 safe, 2 strict */
static int call_type(long long s, long long l);   /* A3 */
static void fn_ret_set(long long s, long long l, int t);   /* A3 */
static int local_lookup(long long s, long long l);   /* A1 const-eval scoping */
static int mut_has(long long s, long long l);        /* mutated globals not const */

static long long line_of(long long off) {
    long long line = 1;
    for (long long i = 0; i < off && i < (long long)src_n; i++)
        if (src[i] == '\n') line++;
    return line;
}

static void addtok(int k, long long a, long long b, double f) {
    if (nt >= ntok_cap) { ntok_cap = ntok_cap ? ntok_cap * 2 : 4096; toks = realloc(toks, (size_t)ntok_cap * sizeof(Tok)); }
    toks[nt].kind = k; toks[nt].a = a; toks[nt].b = b; toks[nt].f = f; nt++;
}
static void sbputc(unsigned char c) {
    if (sbn + 1 > sbcap) { sbcap = sbcap ? sbcap * 2 : 256; strbuf = realloc(strbuf, sbcap); }
    strbuf[sbn++] = c;
}
static int is_alpha(unsigned char c){ return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_'; }
static int is_digit(unsigned char c){ return c>='0'&&c<='9'; }
static int is_alnum(unsigned char c){ return is_alpha(c)||is_digit(c); }

/* D2 macro system: identifier test + cross-buffer name/param equality.
   Expansion reads line content from src (assembled buffer) and macro
   definitions from msrc0 (the original source). */
static int mc_is_idc(unsigned char c){ return is_alnum(c); }
static void mc_record(long long ns, long long nl, long long ps, long long pl,
                      long long bs, long long bl) {
    if (nmac >= nmac_cap) {
        nmac_cap = nmac_cap ? nmac_cap * 2 : 64;
        mc_s = realloc(mc_s, (size_t)nmac_cap * 8); mc_l = realloc(mc_l, (size_t)nmac_cap * 8);
        mc_ps = realloc(mc_ps, (size_t)nmac_cap * 8); mc_pl = realloc(mc_pl, (size_t)nmac_cap * 8);
        mc_bs = realloc(mc_bs, (size_t)nmac_cap * 8); mc_bl = realloc(mc_bl, (size_t)nmac_cap * 8);
    }
    mc_s[nmac] = ns; mc_l[nmac] = nl; mc_ps[nmac] = ps; mc_pl[nmac] = pl;
    mc_bs[nmac] = bs; mc_bl[nmac] = bl;
    nmac++;
}
static int mc_name_eq(size_t ids, size_t idl, int mxi) {
    if (mc_l[mxi] != (long long)idl) return 0;
    for (size_t qq = 0; qq < idl; qq++)
        if (src[ids+qq] != msrc0[mc_s[mxi]+qq]) return 0;
    return 1;
}
static int mc_param_eq(size_t pns, size_t pnl, size_t bis, size_t bil) {
    if (pnl != bil) return 0;
    for (size_t qq = 0; qq < bil; qq++)
        if (msrc0[pns+qq] != msrc0[bis+qq]) return 0;
    return 1;
}

static const char *KEYWORDS[] = {"DECL","FLOW","FILTER","BIND","YIELD","META",
                                 "FUNC","WHILE","IF","ELSE","RETURN","PARALLEL",
                                 "ASYNC","AWAIT","THREAD",NULL};

static void lex(void) {
    size_t i = 0;
    while (i < src_n) {
        unsigned char c = src[i];
        if (c==' '||c=='\t'||c=='\n'||c=='\r') { i++; continue; }
        if (c=='#') { while (i<src_n && src[i]!='\n') i++; continue; }
        if (c=='/' && i+1<src_n && src[i+1]=='*') {
            i += 2;
            while (i+1<src_n && !(src[i]=='*'&&src[i+1]=='/')) i++;
            i = (i+1<src_n) ? i+2 : src_n;
            continue;
        }
        if (is_alpha(c)) {
            size_t s = i;
            while (i<src_n && is_alnum(src[i])) i++;
            size_t l = i - s;
            int kw = 0;
            for (int k=0; KEYWORDS[k]; k++) {
                size_t L = strlen(KEYWORDS[k]);
                if (l==L && memcmp(src+s, KEYWORDS[k], L)==0) { kw=1; break; }
            }
            if (!kw && l==4 && !memcmp(src+s,"null",4)) { addtok(T_LIT, 0, 0, 0); continue; }
            if (!kw && l==4 && !memcmp(src+s,"true",4))  { addtok(T_LIT, 1, 0, 0); continue; }
            if (!kw && l==5 && !memcmp(src+s,"false",5)) { addtok(T_LIT, 2, 0, 0); continue; }
            addtok(kw?T_KW:T_IDENT, (long long)s, (long long)l, 0);
            continue;
        }
        if (is_digit(c)) {
            long long iv = 0;
            while (i<src_n && is_digit(src[i])) { iv = iv*10 + (src[i]-'0'); i++; }
            if (i<src_n && src[i]=='.' && i+1<src_n && is_digit(src[i+1])) {
                /* mirror compiler.tech: fv = (iv*sc + fp) / sc, computed
                   in int64 then one double division — same rounding, so
                   the C seed and the .tech compiler emit identical bits */
                i++; long long fp = 0, sc = 1;
                while (i<src_n && is_digit(src[i])) { fp = fp*10 + (src[i]-'0'); sc *= 10; i++; }
                double f = (double)(iv*sc + fp) / (double)sc;
                addtok(T_FLOAT, 0, 0, f);
            } else addtok(T_INT, iv, 0, 0);
            continue;
        }
        if (c=='"') {
            i++; size_t s = sbn;
            while (i<src_n && src[i]!='"') {
                if (src[i]=='\\' && i+1<src_n) {
                    char e = (char)src[i+1];
                    if (e=='n') sbputc('\n'); else if (e=='t') sbputc('\t'); else sbputc((unsigned char)e);
                    i += 2;
                } else sbputc(src[i++]);
            }
            if (i<src_n) i++;
            addtok(T_STR, (long long)s, (long long)(sbn-s), 0);
            continue;
        }
        if (c=='$') { size_t s=++i; while (i<src_n && is_alnum(src[i])) i++; addtok(T_DOLLAR,(long long)s,(long long)(i-s),0); continue; }
        if (c=='@') { size_t s=++i; while (i<src_n && is_alnum(src[i])) i++; addtok(T_META,(long long)s,(long long)(i-s),0); continue; }
        if (c=='{'||c=='}'||c=='('||c==')'||c=='['||c==']'||c==',') { addtok(T_DELIM, c, 0, 0); i++; continue; }
        {
            static const char *MULTI[] = {"////","<<=",">>=",">>>","...","..","|>","=>","::",
                "&&","||","==","!=","<=",">=","<<",">>","->","**","+=","-=","*=","/=","%=",
                "&=","|=","^=",NULL};
            int matched = 0;
            for (int k=0; MULTI[k] && !matched; k++) {
                size_t l = strlen(MULTI[k]);
                if (i+l<=src_n && memcmp(src+i, MULTI[k], l)==0) { addtok(T_OP,(long long)i,(long long)l,0); i+=l; matched=1; }
            }
            if (matched) continue;
        }
        if (strchr("+-*/%&|^~<>=.:@$!", c)) { addtok(T_OP, (long long)i, 1, 0); i++; continue; }
        fprintf(stderr, "stage0: unexpected char %c\n", c); err_flag = 1; i++;
    }
    addtok(T_EOF, 0, 0, 0);
}

/* ================================================================== */
/* AST                                                                 */
/* ================================================================== */
enum { N_LIT, N_VAR, N_META, N_BIN, N_UN, N_CALL, N_INDEX, N_FIELD };
static long long *nk,*na,*nb,*nc,*nd; static double *nf; static int nn, ncap;
static long long *cargs; static int ncargs, ncarg_cap;
static int newnode(int k, long long a, long long b, long long c, long long d) {
    if (nn>=ncap) { ncap=ncap?ncap*2:8192;
        nk=realloc(nk,(size_t)ncap*8); na=realloc(na,(size_t)ncap*8); nb=realloc(nb,(size_t)ncap*8);
        nc=realloc(nc,(size_t)ncap*8); nd=realloc(nd,(size_t)ncap*8); nf=realloc(nf,(size_t)ncap*sizeof(double)); }
    int id=nn++; nk[id]=k; na[id]=a; nb[id]=b; nc[id]=c; nd[id]=d; nf[id]=0; return id;
}
static int newcarg(long long v) {
    if (ncargs>=ncarg_cap) { ncarg_cap=ncarg_cap?ncarg_cap*2:512; cargs=realloc(cargs,(size_t)ncarg_cap*8); }
    return (int)(cargs[ncargs++]=v);
}

enum { S_DECL, S_ASSIGN, S_FLOW, S_WHILE, S_IF, S_FUNC, S_RETURN, S_YIELD, S_META, S_EXPR, S_BIND, S_THREAD };
typedef struct { int kind; long long a,b,c,d,e,f,g; int *k0,*k1; int n0,n1; } Stmt;
static Stmt *stmts; static int ns, ns_cap;
static int addstmt(void) {
    if (ns>=ns_cap) { ns_cap=ns_cap?ns_cap*2:8192; stmts=realloc(stmts,(size_t)ns_cap*sizeof(Stmt)); }
    memset(&stmts[ns],0,sizeof(Stmt)); stmts[ns].kind=-1; return ns++;
}

enum { TK_UNK=0, TK_NUM=1, TK_BUF=2, TK_SET=3, TK_STR=4, TK_NULL=5, TK_DATA=6 };
typedef struct { int kind; int numeric; int stride; int elem_float; int ss, sl; } TyRec;
static TyRec *ty; static int nty, nty_cap;
static int addty(int kind, int num, int stride, int efl, int ss, int sl) {
    if (nty>=nty_cap) { nty_cap=nty_cap?nty_cap*2:128; ty=realloc(ty,(size_t)nty_cap*sizeof(TyRec)); }
    ty[nty].kind=kind; ty[nty].numeric=num; ty[nty].stride=stride; ty[nty].elem_float=efl; ty[nty].ss=ss; ty[nty].sl=sl;
    return nty++;
}

static long long *pns,*pnl,*pt; static int np, npcap;
static int addparam(long long s, long long l, int t) {
    if (np>=npcap) { npcap=npcap?npcap*2:128; pns=realloc(pns,(size_t)npcap*8); pnl=realloc(pnl,(size_t)npcap*8); pt=realloc(pt,(size_t)npcap*8); }
    pns[np]=s; pnl[np]=l; pt[np]=t; return np++;
}

static long long *dim_s,*dim_e; static int ndims_total, ndims_cap;
static void adddim(long long s, long long e) {
    if (ndims_total>=ndims_cap) { ndims_cap=ndims_cap?ndims_cap*2:64; dim_s=realloc(dim_s,(size_t)ndims_cap*8); dim_e=realloc(dim_e,(size_t)ndims_cap*8); }
    dim_s[ndims_total]=s; dim_e[ndims_total]=e; ndims_total++;
}

static long long *cs_,*cl_,*cv_; static int ncv, ncvcap;
static int *kids; static int nkids, kids_cap;
static int kid_add(int idx) {
    if (nkids>=kids_cap) { kids_cap=kids_cap?kids_cap*2:8192; kids=realloc(kids,(size_t)kids_cap*sizeof(int)); }
    return kids[nkids++]=idx;
}
static int const_lookup(long long s, long long l) {
    for (int i=0;i<ncv;i++) if (cl_[i]==l && memcmp(src+cs_[i], src+s, (size_t)l)==0) return i;
    return -1;
}

/* ================================================================== */
/* parser                                                              */
/* ================================================================== */
static int tp;
static Tok *peek(void){ return &toks[tp]; }
static Tok *next_tok(void){ Tok *t=&toks[tp]; if (t->kind!=T_EOF) tp++; return t; }
static int isop(const char *op){ Tok *t=peek(); size_t l=strlen(op); return t->kind==T_OP && (size_t)t->b==l && memcmp(src+t->a,op,l)==0; }
static int isdel(char d){ Tok *t=peek(); return t->kind==T_DELIM && t->a==d; }
static int iskw(const char *kw){ Tok *t=peek(); size_t l=strlen(kw); return t->kind==T_KW && (size_t)t->b==l && memcmp(src+t->a,kw,l)==0; }
static void expect_del(char d){ if(!isdel(d)){ fprintf(stderr,"stage0: expected '%c' at line %lld (tok kind=%d)\n",d, line_of(peek()->a), peek()->kind); err_flag=1; } else next_tok(); }
static void expect_op_lt(void){ Tok *t=peek(); if(t->kind==T_OP && t->b==1 && src[t->a]=='<') next_tok(); else { fprintf(stderr,"stage0: expected '<'\n"); err_flag=1; } }
static void expect_gt(void){
    Tok *t=peek();
    if (t->kind==T_OP && t->b>=1 && src[t->a]=='>') { t->a++; t->b--; if (t->b==0) next_tok(); return; }
    fprintf(stderr,"stage0: expected '>' at line %lld\n", line_of(peek()->a)); err_flag=1;
}

static int expr(int minp);
static int expect_int_n(void) { Tok *t=peek(); if (t->kind==T_INT){ int v=(int)t->a; next_tok(); return v; }
    fprintf(stderr,"stage0: expected int\n"); err_flag=1; return 32; }

static int primary(void) {
    Tok *t = next_tok();
    switch (t->kind) {
        case T_INT: return newnode(N_LIT, 0, t->a, 0, 0);
        case T_FLOAT: { int n=newnode(N_LIT,1,0,0,0); nf[n]=t->f; return n; }
        case T_STR: return newnode(N_LIT, 2, t->a, t->b, 0);
        case T_LIT:
            if (t->a==0) return newnode(N_LIT, 3, 0, 0, 0);       /* null */
            return newnode(N_LIT, 4, t->a==1?1:0, 0, 0);          /* true/false */
        case T_IDENT: return newnode(N_VAR, t->a, t->b, 0, 0);
        case T_DOLLAR: return newnode(N_META, t->a, t->b, 0, 0);
        case T_DELIM:
            if (t->a=='(') { int e=expr(0); expect_del(')'); return e; }
            break;
        default: break;
    }
    fprintf(stderr,"stage0: unexpected token in expression (kind=%d a=%lld b=%lld) at src offset %lld\n", t->kind, t->a, t->b, (long long)(t->kind==T_OP||t->kind==T_IDENT||t->kind==T_KW||t->kind==T_STR||t->kind==T_DOLLAR||t->kind==T_META ? t->a : (t->kind==T_DELIM ? t->a : 0))); err_flag=1; return 0;
}
static int postfix(int e);
static int unary(void) {
    Tok *t=peek();
    if (t->kind==T_OP && t->b==1 && (src[t->a]=='-'||src[t->a]=='!'||src[t->a]=='~')) {
        int op = src[t->a]=='-'?15 : (src[t->a]=='!'?21:55);
        next_tok();
        return newnode(N_UN, postfix(unary()), 0, op, 0);
    }
    return primary();
}
static int postfix(int e) {
    for (;;) {
        Tok *t=peek();
        if (t->kind==T_DELIM && t->a=='[') {
            next_tok(); int ix=expr(0); expect_del(']');
            e = newnode(N_INDEX, e, ix, 0, 0);
        } else if (t->kind==T_OP && t->b==1 && src[t->a]=='.') {
            /* A2: field access  obj.name  (name copied into the string pool) */
            next_tok(); Tok *fn=peek();
            long long fso = sbn;
            for (long long k=0;k<fn->b;k++) sbputc(src[fn->a+k]);
            e = newnode(N_FIELD, e, fso, fn->b, 0);
            next_tok();
        } else if (t->kind==T_DELIM && t->a=='(' && nk[e]==N_VAR) {
            /* collect args into a local scratch list first: nested calls also
               append to the shared cargs array, so a contiguous copy is
               required for the (first, argc) scheme to stay correct */
            next_tok();
            long long tmp[256]; int argc=0;
            if (!isdel(')')) for (;;) {
                tmp[argc++] = expr(0);
                if (isdel(',')) { next_tok(); continue; }
                break;
            }
            expect_del(')');
            int first = ncargs;
            for (int i=0;i<argc;i++) newcarg(tmp[i]);
            e = newnode(N_CALL, na[e], nb[e], argc, first);
        } else break;
    }
    return e;
}
static int binop_of(void) {
    Tok *t=peek(); if (t->kind!=T_OP) return -1;
    size_t l=(size_t)t->b; const unsigned char *p=src+t->a;
    if (l==1) switch(p[0]) {
        case '+':return 8; case '-':return 9; case '*':return 10; case '/':return 11;
        case '%':return 12; case '&':return 18; case '|':return 19; case '^':return 20;
        case '<':return 28; case '>':return 29;
    }
    if (l==2) {
        if(!memcmp(p,"**",2))return 13; if(!memcmp(p,"<<",2))return 22; if(!memcmp(p,">>",2))return 24;
        if(!memcmp(p,"&&",2))return 57; if(!memcmp(p,"||",2))return 58; if(!memcmp(p,"==",2))return 26;
        if(!memcmp(p,"!=",2))return 27; if(!memcmp(p,"<=",2))return 30; if(!memcmp(p,">=",2))return 31;
    }
    if (l==3 && !memcmp(p,">>>",3)) return 23;
    if (l==4 && !memcmp(p,"////",4)) return 56;
    return -1;
}
static int pr_of(int op) {
    switch (op) {
        case 57: case 58: return 1;
        case 26: case 27: case 28: case 29: case 30: case 31: return 6;
        case 18: return 5; case 19: return 3; case 20: return 4;
        case 22: case 23: case 24: return 7;
        case 8: case 9: return 8;
        case 10: case 11: case 12: case 56: return 9;
        case 13: return 10;
    }
    return 0;
}
static int expr(int minp) {
    int left = postfix(unary());
    for (;;) {
        int op = binop_of();
        if (op<0 || pr_of(op)<minp) break;
        next_tok();
        int p = pr_of(op);
        int right = expr(op==13 ? p : p+1);
        left = newnode(N_BIN, left, right, op, 0);
    }
    return left;
}

static int parse_type(void) {
    Tok *t = peek();
    int start = (int)((t->kind==T_IDENT || t->kind==T_LIT) ? t->a : 0);
    if (t->kind==T_LIT && t->a==0) { next_tok(); return addty(TK_NULL, 0, 8, 0, start, 4); }
    if (t->kind!=T_IDENT) { fprintf(stderr,"stage0: expected type\n"); err_flag=1; return addty(TK_UNK,0,8,0,start,1); }
    long long s=t->a, l=t->b; next_tok();
    int end = start;
    if (l==3 && !memcmp(src+s,"int",3)) {
        expect_op_lt(); int bits=expect_int_n(); expect_gt();
        Tok *last=&toks[tp-1]; end = (int)(last->a + last->b);
        return addty(TK_NUM, 1, bits/8, 0, start, end-start);
    }
    if (l==5 && !memcmp(src+s,"float",5)) {
        expect_op_lt(); int bits=expect_int_n(); expect_gt();
        Tok *last=&toks[tp-1]; end = (int)(last->a + last->b);
        return addty(TK_NUM, 1, bits/8, 0, start, end-start);
    }
    if (l==4 && !memcmp(src+s,"bool",4)) return addty(TK_NUM, 1, 1, 0, start, 4);
    if (l==4 && !memcmp(src+s,"null",4)) return addty(TK_NULL, 0, 8, 0, start, 4);
    if (l==3 && !memcmp(src+s,"str",3)) { expect_op_lt(); next_tok(); expect_gt();
        Tok *last=&toks[tp-1]; end=(int)(last->a+last->b); return addty(TK_STR, 0, 8, 0, start, end-start); }
    if (l==3 && !memcmp(src+s,"buf",3)) {
        expect_op_lt();
        int stride=1, efl=0;
        Tok *t2=peek();
        if (t2->kind==T_INT) next_tok();
        if (isdel(',')) {
            next_tok();
            Tok *et=peek();
            if (et->kind==T_IDENT && et->b==3 && !memcmp(src+et->a,"int",3)) {
                next_tok(); expect_op_lt(); int bits=expect_int_n(); expect_gt(); stride=bits/8;
            } else if (et->kind==T_IDENT && et->b==5 && !memcmp(src+et->a,"float",5)) {
                next_tok(); expect_op_lt(); int bits=expect_int_n(); expect_gt(); stride=bits/8; efl=1;
            } else next_tok();
        }
        expect_gt();
        Tok *last=&toks[tp-1]; end=(int)(last->a+last->b);
        return addty(TK_BUF, 0, stride, efl, start, end-start);
    }
    if (l==3 && !memcmp(src+s,"set",3)) {
        expect_op_lt(); parse_type(); expect_gt();
        Tok *last=&toks[tp-1]; end=(int)(last->a+last->b);
        return addty(TK_SET, 0, 8, 0, start, end-start);
    }
    if (l==4 && !memcmp(src+s,"data",4)) {  /* A2: data<name:type, ...> */
        expect_op_lt();
        for (;;) {
            Tok *fn=next_tok();
            if (fn->kind==T_OP && fn->b==1 && src[fn->a]=='>') break;
            Tok *col=next_tok();
            if (col->kind==T_OP && col->b==1 && src[col->a]==':') { parse_type(); }
            Tok *sep=peek();
            if (sep->kind==T_DELIM && sep->a==',') { next_tok(); continue; }
            break;
        }
        expect_gt();
        Tok *last=&toks[tp-1]; end=(int)(last->a+last->b);
        return addty(TK_DATA, 0, 0, 0, start, end-start);
    }
    fprintf(stderr,"stage0: unknown type\n"); err_flag=1;
    return addty(TK_UNK,0,8,0,start,1);
}

/* const evaluation for FLOW bounds */
static int const_eval(int n, long long *out) {
    if (nk[n]==N_LIT && na[n]==0) { *out=nb[n]; return 1; }
    if (nk[n]==N_VAR) {
        if (local_lookup(na[n], nb[n]) >= 0) return 0;   /* local shadows global const */
        if (mut_has(na[n], nb[n])) return 0;             /* mutated global is not const */
        int ci=const_lookup(na[n],nb[n]); if (ci>=0){ *out=cv_[ci]; return 1; } return 0;
    }
    if (nk[n]==N_UN && nc[n]==15) { long long v; if (const_eval(na[n],&v)){ *out=-v; return 1; } return 0; }
    if (nk[n]==N_BIN) {
        long long l, r;
        if (!const_eval(na[n],&l) || !const_eval(nb[n],&r)) return 0;
        switch (nc[n]) {
            case 8: *out=l+r; return 1; case 9: *out=l-r; return 1; case 10: *out=l*r; return 1;
            case 11: if(r==0)return 0; *out=l/r; return 1; case 12: if(r==0)return 0; *out=l%r; return 1;
            case 13: { long long acc=1; for(long long i=0;i<r;i++)acc*=l; *out=acc; return 1; }
            case 56: if(r==0)return 0; { long long q=l/r; if(l%r!=0 && ((l<0)!=(r<0))) q--; *out=q; return 1; }
            case 18: *out=l&r; return 1; case 19: *out=l|r; return 1; case 20: *out=l^r; return 1;
            case 22: *out=l<<r; return 1; case 23: *out=(int64_t)((uint64_t)l>>r); return 1; case 24: *out=l>>r; return 1;
            case 26: *out=(l==r); return 1; case 27: *out=(l!=r); return 1;
            case 28: *out=(l<r); return 1; case 29: *out=(l>r); return 1;
            case 30: *out=(l<=r); return 1; case 31: *out=(l>=r); return 1;
            case 57: *out=(l!=0 && r!=0); return 1; case 58: *out=(l!=0 || r!=0); return 1;
        }
    }
    if (nk[n]==N_UN && nc[n]==21) { long long v; if (const_eval(na[n],&v)){ *out=(v==0); return 1; } return 0; }
    return 0;
}

static Stmt parse_stmt_local(void);
static void parse_block(Stmt *owner, int which) {
    expect_del('{');
    int cap = 8, n = 0;
    int *arr = malloc((size_t)cap * sizeof(int));
    while (!isdel('}')) {
        Stmt s = parse_stmt_local();
        int idx = addstmt();
        stmts[idx] = s;
        if (n >= cap) { cap *= 2; arr = realloc(arr, (size_t)cap * sizeof(int)); }
        arr[n++] = idx;
        if (peek()->kind==T_EOF) break;
    }
    expect_del('}');
    if (which == 0) { owner->k0 = arr; owner->n0 = n; }
    else { owner->k1 = arr; owner->n1 = n; }
}
static Stmt parse_stmt_local(void) {
    Stmt s; memset(&s,0,sizeof(s)); s.kind = S_META;
    Tok *t = peek();
    if (err_flag) fprintf(stderr,"  [parse_stmt at kind=%d '%.*s']\n", t->kind, (int)(t->b<8?t->b:8), src+t->a);
    if (t->kind==T_KW) {
        /* D2: PARALLEL FLOW — parallel semantics must equal sequential */
        if (t->b==8 && !memcmp(src+t->a,"PARALLEL",8)) { next_tok(); t = peek(); }
        if (t->b==4 && !memcmp(src+t->a,"DECL",4)) {
            next_tok(); Tok *n=next_tok(); long long ns_=n->a, nl_=n->b;
            if (peek()->kind==T_OP && peek()->b==1 && src[peek()->a]==':') next_tok();
            int tr = parse_type();
            int init=-1;
            if (isop("=")) { next_tok(); init=expr(0); }
            s.kind=S_DECL; s.a=ns_; s.b=nl_; s.c=tr; s.d=init;
            if (init>=0 && nk[init]==N_LIT && na[init]==0 && const_lookup(ns_,nl_)<0) {
                if (ncv>=ncvcap) { ncvcap=ncvcap?ncvcap*2:64; cs_=realloc(cs_,(size_t)ncvcap*8); cl_=realloc(cl_,(size_t)ncvcap*8); cv_=realloc(cv_,(size_t)ncvcap*8); }
                cs_[ncv]=ns_; cl_[ncv]=nl_; cv_[ncv]=nb[init]; ncv++;
            }
            return s;
        }
        if (t->b==4 && !memcmp(src+t->a,"FLOW",4)) {
            next_tok();
            long long ns_=-1, nl_=0;
            if (peek()->kind==T_IDENT) { Tok *n=next_tok(); ns_=n->a; nl_=n->b; }
            if (isop("...")) next_tok();
            int dstart=ndims_total, ndim=0;
            if (isdel('[')) {
                next_tok();
                for (;;) {
                    int a=expr(0);
                    if (!isop("..")) { fprintf(stderr,"stage0: expected '..'\n"); err_flag=1; }
                    next_tok();
                    int b=expr(0);
                    adddim(a,b); ndim++;
                    if (isdel(',')) { next_tok(); continue; }
                    break;
                }
                expect_del(']');
            } else if (isop("..")) {
                next_tok(); int a=expr(0);
                if (!isop("..")) { fprintf(stderr,"stage0: bad range\n"); err_flag=1; }
                next_tok(); int b=expr(0);
                adddim(a,b); ndim=1;
            }
            parse_block(&s, 0);
            s.kind=S_FLOW; s.a=ns_; s.b=nl_; s.c=dstart; s.d=ndim; return s;
        }
        /* S1: THREAD <count> { block } — parallel task statement */
        if (t->b==6 && !memcmp(src+t->a,"THREAD",6)) {
            next_tok(); int tcnt=expr(0);
            parse_block(&s, 0);
            s.kind=S_THREAD; s.a=tcnt; return s;
        }
        if (t->b==5 && !memcmp(src+t->a,"WHILE",5)) {
            next_tok(); int cond=expr(0);
            parse_block(&s, 0);
            s.kind=S_WHILE; s.a=cond; return s;
        }
        if (t->b==2 && !memcmp(src+t->a,"IF",2)) {
            next_tok(); int cond=expr(0);
            parse_block(&s, 0);
            s.k1 = NULL; s.n1 = 0;
            if (iskw("ELSE")) {
                next_tok();
                if (iskw("IF")) {
                    Stmt sub = parse_stmt_local();
                    int idx = addstmt();
                    stmts[idx] = sub;
                    s.k1 = malloc(sizeof(int)); s.k1[0] = idx; s.n1 = 1;
                } else parse_block(&s, 1);
            }
            s.kind=S_IF; s.a=cond; return s;
        }
        if (t->b==5 && !memcmp(src+t->a,"ASYNC",5)) { next_tok(); t = peek(); }
        if (t->b==4 && !memcmp(src+t->a,"FUNC",4)) {
            next_tok(); Tok *n=next_tok(); long long ns_=n->a, nl_=n->b;
            expect_del('(');
            int pstart=np;
            if (!isdel(')')) for (;;) {
                Tok *pn=next_tok();
                if (peek()->kind==T_OP && peek()->b==1 && src[peek()->a]==':') next_tok();
                int tr=parse_type(); addparam(pn->a,pn->b,tr);
                if (isdel(',')) { next_tok(); continue; } break;
            }
            expect_del(')');
            int ret=-1;
            if (peek()->kind==T_OP && peek()->b==1 && src[peek()->a]==':') { next_tok(); ret=parse_type(); }
            parse_block(&s, 0);
            s.kind=S_FUNC; s.a=ns_; s.b=nl_; s.c=pstart; s.d=np-pstart; s.e=ret;
            if (ret>=0) fn_ret_set(ns_, nl_, ret);   /* A3 */
            return s;
        }
        /* D2: AWAIT <expr> — suspend: mark __coro_susp=1, return <expr> */
        if (t->b==5 && !memcmp(src+t->a,"AWAIT",5)) { next_tok(); s.kind=S_RETURN; s.b=1; s.a=expr(0); return s; }
        if (t->b==6 && !memcmp(src+t->a,"RETURN",6)) { next_tok(); s.kind=S_RETURN; s.b=0; s.a=expr(0); return s; }
        if (t->b==5 && !memcmp(src+t->a,"YIELD",5)) { next_tok(); s.kind=S_YIELD; s.a=expr(0); return s; }
        if ((t->b==4 && !memcmp(src+t->a,"META",4)) || t->kind==T_META) {
            /* capture the directive name (@elim / @optimize / ...) */
            long long mname_s=-1; int mname_l=0;
            if (t->kind==T_META) { mname_s=t->a; mname_l=(int)t->b; next_tok(); }
            else {
                next_tok();
                if (peek()->kind==T_META) { Tok *m=peek(); mname_s=m->a; mname_l=(int)m->b; next_tok(); }
            }
            if (isdel('(')) {
                next_tok();
                long long arg_s=-1; int arg_l=0;
                if (peek()->kind==T_IDENT || peek()->kind==T_META) { arg_s=peek()->a; arg_l=(int)peek()->b; }
                int depth=0;
                for (;;) { Tok *x=next_tok();
                    if (x->kind==T_EOF) break;
                    if (x->kind==T_DELIM && x->a=='(') depth++;
                    else if (x->kind==T_DELIM && x->a==')') { if (--depth<=0) break; }
                }
                if (mname_l==4 && !memcmp(src+mname_s,"elim",4)) {
                    if (arg_l==4 && !memcmp(src+arg_s,"none",4)) elim_mode=0;
                    else if (arg_l==6 && !memcmp(src+arg_s,"strict",6)) elim_mode=2;
                    else elim_mode=1;
                }
            }
            s.kind=S_META; return s;
        }
        if (t->b==4 && !memcmp(src+t->a,"BIND",4)) {
            next_tok();
            Tok *bn=next_tok(); long long bns=bn->a, bnl=bn->b;
            if (isop("=>")) next_tok();
            Tok *bt=next_tok(); s.kind=S_BIND; s.a=bns; s.b=bnl; s.c=bt->a; s.d=bt->b; return s;
        }
        if (t->b==6 && !memcmp(src+t->a,"FILTER",6)) {
            next_tok();
            int depth=0;
            for (;;) { Tok *x=next_tok();
                if (x->kind==T_EOF) break;
                if (x->kind==T_DELIM && x->a=='{') depth++;
                else if (x->kind==T_DELIM && x->a=='}') { if (--depth<=0) break; }
            }
            s.kind=S_META; return s;
        }
    }
    /* assignment (or ignored bare expression) */
    int lhs = expr(0);
    Tok *o = peek();
    int compound = -1;
    if (o->kind==T_OP && o->b==1 && src[o->a]=='=') compound = 0;
    else if (o->kind==T_OP && o->b==2) {
        if (!memcmp(src+o->a,"+=",2)) compound=8;
        else if (!memcmp(src+o->a,"-=",2)) compound=9;
        else if (!memcmp(src+o->a,"*=",2)) compound=10;
        else if (!memcmp(src+o->a,"/=",2)) compound=11;
        else if (!memcmp(src+o->a,"%=",2)) compound=12;
    }
    if (compound>=0) { next_tok(); int rhs=expr(0); s.kind=S_ASSIGN; s.a=lhs; s.b=compound; s.c=rhs; }
    else { s.kind=S_EXPR; s.a=lhs; }
    return s;
}

/* ================================================================== */
/* codegen                                                             */
/* ================================================================== */
enum { OP_DROP=6, OP_PUSH=0, OP_ADD=8, OP_SUB=9, OP_MUL=10, OP_DIV=11, OP_MOD=12, OP_POW=13,
       OP_NEG=15, OP_AND=18, OP_OR=19, OP_XOR=20, OP_NOT=21, OP_SHL=22, OP_SHR=23,
       OP_SAR=24, OP_EQ=26, OP_NEQ=27, OP_LT=28, OP_GT=29, OP_LTE=30, OP_GTE=31,
       OP_JMP=32, OP_JZ=33, OP_JNZ=34, OP_CALL=35, OP_RET=36, OP_LOOP=37,
       OP_BREAK=38, OP_CONTINUE=39, OP_LOAD=40, OP_STORE=41, OP_OUT=50,
       OP_HALT=52, OP_LOOPINIT=53, OP_ILOAD=54, OP_BNOT=55, OP_IDIV=56,
       OP_LAND=57, OP_LOR=58, OP_LOADL=59, OP_STOREL=60, OP_PUSHIMM=0xF0,
       /* S1: threads + atomics */
       OP_ATOMIC_ADD=61, OP_ATOMIC_CAS=62, OP_FENCE=63, OP_LOCK=64,
       OP_UNLOCK=65, OP_THREAD=66, OP_THREAD_END=67, OP_THREAD_ID=68,
       /* S5: raw memory / ports */
       OP_PEEK=69, OP_POKE=70, OP_PORT_IN=71, OP_PORT_OUT=72 };

typedef struct { int op; long long a, b; } Instr;   /* b = label id for branches */
static Instr *instrs; static int ni, nicap;
static int emit(int op, long long a, long long b) {
    if (ni>=nicap) { nicap=nicap?nicap*2:16384; instrs=realloc(instrs,(size_t)nicap*sizeof(Instr)); }
    instrs[ni].op=op; instrs[ni].a=a; instrs[ni].b=b; return ni++;
}
static int nlabel;
static int label_pos[8192]; static char label_set[8192];
static int newlabel(void){ return nlabel++; }
static void mark(int lab){ label_pos[lab]=ni; label_set[lab]=1; }

typedef struct { int tag; long long iv; double fv; long long ss, sl; } CEntry;
static CEntry *cp; static int ncp, cpcap;
static int cp_lookup(int tag, long long iv, long long ss, long long sl, double fv) {
    for (int i=0;i<ncp;i++) if (cp[i].tag==tag && cp[i].iv==iv && cp[i].ss==ss && cp[i].sl==sl) return i;
    if (ncp>=cpcap) { cpcap=cpcap?cpcap*2:256; cp=realloc(cp,(size_t)cpcap*sizeof(CEntry)); }
    cp[ncp].tag=tag; cp[ncp].iv=iv; cp[ncp].fv=fv; cp[ncp].ss=ss; cp[ncp].sl=sl; return ncp++;
}
static void push_const(int tag, long long iv, long long ss, long long sl, double fv) {
    /* floats dedupe by their IEEE-754 bit pattern, stored in iv — this
       mirrors compiler.tech (f64bits(fv) -> civ) so the C seed and the
       .tech compiler emit byte-identical constants */
    if (tag == 1) { uint64_t bits; memcpy(&bits, &fv, 8); iv = (long long)bits; }
    emit(OP_PUSH, cp_lookup(tag, iv, ss, sl, fv), 0);
}
static void push_int(long long v) {
    if (v>=0 && v<=15) emit(OP_PUSHIMM, v, 0);
    else push_const(0, v, 0, 0, 0);
}

typedef struct { long long ns_, nl_; long long addr; long long ts_, tl_; } Sym;
static Sym *syms; static int nsym, nsymcap;
static long long addr_next = 0x1000;
static long long global_addr(long long s, long long l, long long ts_, long long tl_) {
    for (int i=0;i<nsym;i++) if (syms[i].nl_==l && memcmp(src+syms[i].ns_, src+s, (size_t)l)==0) return syms[i].addr;
    if (nsym>=nsymcap) { nsymcap=nsymcap?nsymcap*2:512; syms=realloc(syms,(size_t)nsymcap*sizeof(Sym)); }
    int i=nsym++; syms[i].ns_=s; syms[i].nl_=l; syms[i].addr=addr_next; addr_next+=8;
    syms[i].ts_=ts_; syms[i].tl_=tl_;
    return syms[i].addr;
}

typedef struct { long long ns_, nl_; int argc, nlocals, code_start; } Fn;
static Fn *funcs; static int nfunc, nfunccap;
static int register_func(long long s, long long l, int argc) {
    for (int i=0;i<nfunc;i++) if (funcs[i].nl_==l && memcmp(src+funcs[i].ns_, src+s, (size_t)l)==0) return i;
    if (nfunc>=nfunccap) { nfunccap=nfunccap?nfunccap*2:128; funcs=realloc(funcs,(size_t)nfunccap*sizeof(Fn)); }
    int i=nfunc++; funcs[i].ns_=s; funcs[i].nl_=l; funcs[i].argc=argc; funcs[i].nlocals=argc; funcs[i].code_start=0;
    return i;
}
static int func_lookup(long long s, long long l) {
    for (int i=0;i<nfunc;i++) if (funcs[i].nl_==l && memcmp(src+funcs[i].ns_, src+s, (size_t)l)==0) return i;
    return -1;
}

static const char *BUILTIN_NAMES[] = {
    "print","set_load","set_store","buf_load","buf_store","buf_load_f","buf_store_f",
    "field_load","field_store","field_buf","len","abs","min","max","clamp","sqrt",
    "pow","transform","make_image","source_a","source_b","save","load","kernel3",
    "sobelx","fnv1a","f64bits","strbuf","arg","slice","mkstr",
    "sha256","sys_ms","data_new","cos","sin","sys_rand","net_connect","net_send","net_recv","net_close",
    "call_fn","exp","log",
    "mmap","mmap_buf","msync","dma_transfer","ioport_read","ioport_write",
    "interrupt_register","interrupt_raise","fn_id", NULL };
#define NUM_BUILTINS 53
static int slice_is(long long s, long long l, const char *w) {
    size_t L = strlen(w);
    return (size_t)l == L && memcmp(src + s, w, L) == 0;
}
static int is_void_builtin(long long s, long long l) {
    return slice_is(s, l, "print") || slice_is(s, l, "set_store") ||
           slice_is(s, l, "buf_store") || slice_is(s, l, "buf_store_f") ||
           slice_is(s, l, "field_store") || slice_is(s, l, "save") ||
           slice_is(s, l, "fence") || slice_is(s, l, "lock") || slice_is(s, l, "unlock") ||
           slice_is(s, l, "poke") || slice_is(s, l, "port_out");
}
/* S1: special stack-builtins -> dedicated opcodes (not CALL) */
static int sp_builtin(long long s, long long l) {
    static const char *names[] = {"atomic_add","atomic_cas","fence","lock","unlock","thread_id",
                                  "peek","poke","port_in","port_out"};
    static const int ops[] = {OP_ATOMIC_ADD, OP_ATOMIC_CAS, OP_FENCE, OP_LOCK, OP_UNLOCK, OP_THREAD_ID,
                              OP_PEEK, OP_POKE, OP_PORT_IN, OP_PORT_OUT};
    for (int i = 0; i < 10; i++) {
        size_t L = strlen(names[i]);
        if ((size_t)l == L && memcmp(src + s, names[i], L) == 0) return ops[i];
    }
    return -1;
}
static int builtin_id(long long s, long long l) {
    for (int i=0; BUILTIN_NAMES[i]; i++) {
        size_t L=strlen(BUILTIN_NAMES[i]);
        if ((size_t)l==L && memcmp(src+s, BUILTIN_NAMES[i], L)==0) return i;
    }
    return -1;
}

static long long *lname_s, *lname_l; static int nlocs, nlocs_cap; static int cur_nlocals;
static int local_lookup(long long s, long long l) {
    for (int i=0;i<nlocs;i++) if (lname_l[i]==l && memcmp(src+lname_s[i], src+s, (size_t)l)==0) return i;
    return -1;
}
static int alloc_local(long long s, long long l) {
    int i=local_lookup(s,l);
    if (i<0) {
        if (nlocs>=nlocs_cap) { nlocs_cap=nlocs_cap?nlocs_cap*2:256; lname_s=realloc(lname_s,(size_t)nlocs_cap*8); lname_l=realloc(lname_l,(size_t)nlocs_cap*8); }
        lname_s[nlocs]=s; lname_l[nlocs]=l; i=nlocs++;
    }
    if (i>=cur_nlocals) cur_nlocals=i+1;
    return i;
}

static int cur_ndims;
static int meta_index(long long s, long long l) {
    if (l!=1) return -1;
    switch (src[s]) { case 'i':return 0; case 'j':return 1; case 'k':return 2; case 'l':return 3;
        case 'm':return 4; case 'n':return 5; case 'p':return 6; case 'q':return 7; }
    return -1;
}

static long long *vty_s,*vty_l; static int *vty_t,*vty_sc; static int nvty, nvtycap;
static int vscope = 0;   /* incremented per function; 0 = top level */
static void set_vtype(long long s, long long l, int t) {
    if (nvty>=nvtycap) { nvtycap=nvtycap?nvtycap*2:512; vty_s=realloc(vty_s,(size_t)nvtycap*8); vty_l=realloc(vty_l,(size_t)nvtycap*8); vty_t=realloc(vty_t,(size_t)nvtycap*sizeof(int)); vty_sc=realloc(vty_sc,(size_t)nvtycap*sizeof(int)); }
    vty_s[nvty]=s; vty_l[nvty]=l; vty_t[nvty]=t; vty_sc[nvty]=vscope; nvty++;
}
static int vtype_of(long long s, long long l) {
    int best = -1;
    for (int i=0;i<nvty;i++) if (vty_l[i]==l && memcmp(src+vty_s[i], src+s, (size_t)l)==0) {
        if (vty_sc[i]==vscope) return vty_t[i];
        if (best<0) best=i;
    }
    return best>=0 ? vty_t[best] : -1;
}

/* ---- dead-code elimination (A1) + BIND alias support ----
   Mirrors bootstrap/stage1/compiler.tech exactly so the C seed and the
   .tech compiler stay byte-identical. */
static long long *dce_used_s, *dce_used_l; static int ndce_used, dce_cap;
static long long *mut_s, *mut_l; static int nmut, mut_cap;   /* mutated globals */
static void mut_mark(long long s, long long l){
    for(int i=0;i<nmut;i++) if(mut_l[i]==l && memcmp(src+mut_s[i], src+s, (size_t)l)==0) return;
    if(nmut>=mut_cap){ mut_cap=mut_cap?mut_cap*2:64; mut_s=realloc(mut_s,(size_t)mut_cap*8); mut_l=realloc(mut_l,(size_t)mut_cap*8); }
    mut_s[nmut]=s; mut_l[nmut]=l; nmut++;
}
static int mut_has(long long s, long long l){
    for(int i=0;i<nmut;i++) if(mut_l[i]==l && memcmp(src+mut_s[i], src+s, (size_t)l)==0) return 1;
    return 0;
}

static void dce_mark(long long s, long long l) {
    for (int i=0;i<ndce_used;i++)
        if (dce_used_l[i]==l && memcmp(src+dce_used_s[i], src+s, (size_t)l)==0) return;
    if (ndce_used>=dce_cap) { dce_cap=dce_cap?dce_cap*2:256;
        dce_used_s=realloc(dce_used_s,(size_t)dce_cap*8);
        dce_used_l=realloc(dce_used_l,(size_t)dce_cap*8); }
    dce_used_s[ndce_used]=s; dce_used_l[ndce_used]=l; ndce_used++;
}
static int dce_has(long long s, long long l) {
    for (int i=0;i<ndce_used;i++)
        if (dce_used_l[i]==l && memcmp(src+dce_used_s[i], src+s, (size_t)l)==0) return 1;
    return 0;
}
static void dce_mark_expr(int e);
static void dce_collect_stmt(Stmt *s);
static void dce_walk_block(Stmt *s, int which) {
    int *arr = which ? s->k1 : s->k0;
    int n = which ? s->n1 : s->n0;
    for (int i=0;i<n;i++) dce_collect_stmt(&stmts[arr[i]]);
}
static void dce_mark_expr(int e) {
    switch (nk[e]) {
        case N_VAR: dce_mark(na[e], nb[e]); break;
        case N_BIN: case N_UN: case N_INDEX:
            dce_mark_expr((int)na[e]);
            if (nk[e]==N_BIN || nk[e]==N_INDEX) dce_mark_expr((int)nb[e]);
            break;
        case N_CALL: {
            int argc=(int)nc[e], first=(int)nd[e];
            for (int i=0;i<argc;i++) dce_mark_expr((int)cargs[first+i]);
            break;
        }
        default: break;
    }
}
static void dce_collect_stmt(Stmt *s) {
    switch (s->kind) {
        case S_DECL: if (s->d>=0) dce_mark_expr((int)s->d); break;
        case S_ASSIGN:
            if (nk[s->a]==N_VAR) mut_mark(na[s->a], nb[s->a]);
            dce_mark_expr((int)s->a); dce_mark_expr((int)s->c); break;
        case S_FLOW:
            for (int d=0;d<s->d;d++) { dce_mark_expr((int)dim_s[s->c+d]); dce_mark_expr((int)dim_e[s->c+d]); }
            dce_walk_block(s,0); break;
        case S_WHILE: dce_mark_expr((int)s->a); dce_walk_block(s,0); break;
        case S_THREAD: dce_mark_expr((int)s->a); dce_walk_block(s,0); break;
        case S_IF: dce_mark_expr((int)s->a); dce_walk_block(s,0); dce_walk_block(s,1); break;
        case S_FUNC: dce_walk_block(s,0); break;
        case S_RETURN: case S_YIELD: case S_EXPR: dce_mark_expr((int)s->a); break;
        case S_BIND: dce_mark(s->c, s->d); break;   /* target referenced via alias */
        default: break;
    }
}

/* BIND alias support */
static long long *al_name_s, *al_name_l, *al_addr; static int nalias, nalias_cap;
static long long find_addr(long long s, long long l) {
    for (int i=0;i<nsym;i++) if (syms[i].nl_==l && memcmp(src+syms[i].ns_, src+s, (size_t)l)==0) return syms[i].addr;
    return -1;
}
static long long alias_lookup(long long s, long long l) {
    for (int i=0;i<nalias;i++) if (al_name_l[i]==l && memcmp(src+al_name_s[i], src+s, (size_t)l)==0) return al_addr[i];
    return -1;
}

static void gv_load(long long s, long long l) {
    int li = local_lookup(s, l);
    if (li>=0) { emit(OP_LOADL, li, 0); return; }
    long long al = alias_lookup(s, l);
    if (al>=0) { emit(OP_LOAD, (int)al, 0); return; }
    emit(OP_LOAD, global_addr(s, l, 0, 0), 0);
}
static void gv_store(long long s, long long l, long long ts_, long long tl_) {
    int li = local_lookup(s, l);
    if (li>=0) { emit(OP_STOREL, li, 0); return; }
    long long al = alias_lookup(s, l);
    if (al>=0) { emit(OP_STORE, (int)al, 0); return; }
    emit(OP_STORE, global_addr(s, l, ts_, tl_), 0);
}

static void value(int n);
static void gen_stmt(Stmt *s);
static void gen_block(Stmt *s, int which) {
    int *k = which ? s->k1 : s->k0;
    int n = which ? s->n1 : s->n0;
    for (int i=0;i<n;i++) gen_stmt(&stmts[k[i]]);
}

static void collect_locals(Stmt *s, int which) {
    int *k = which ? s->k1 : s->k0;
    int n = which ? s->n1 : s->n0;
    for (int i=0;i<n;i++) {
        Stmt *c=&stmts[k[i]];
        if (c->kind==S_DECL) alloc_local(c->a, c->b);
        else if (c->kind==S_WHILE) collect_locals(c, 0);
        else if (c->kind==S_IF) { collect_locals(c, 0); collect_locals(c, 1); }
        else if (c->kind==S_FLOW) collect_locals(c, 0);
    }
}

static void value(int n) {
    switch (nk[n]) {
        case N_LIT:
            if (na[n]==0) push_int(nb[n]);
            else if (na[n]==1) push_const(1, 0, 0, 0, nf[n]);
            else if (na[n]==2) push_const(2, 0, nb[n], nc[n], 0);
            else if (na[n]==3) push_const(3, 0, 0, 0, 0);
            else push_const(4, nb[n], 0, 0, 0);
            return;
        case N_VAR: gv_load(na[n], nb[n]); return;
        case N_META: {
            int mi = meta_index(na[n], nb[n]);
            if (mi<0) { fprintf(stderr,"stage0: unknown metavariable\n"); err_flag=1; return; }
            emit(OP_ILOAD, cur_ndims-1-mi, 0);
            return;
        }
        case N_UN: value((int)na[n]); emit((int)nc[n], 0, 0); return;
        case N_BIN: value((int)na[n]); value((int)nb[n]); emit((int)nc[n], 0, 0); return;
        case N_INDEX: {
            int tgt=(int)na[n], ix=(int)nb[n];
            if (nk[tgt]==N_FIELD) {  /* A2: field buffer raw byte read */
                value((int)na[tgt]);
                push_const(2, 0, (int)nb[tgt], (int)nc[tgt], 0);
                emit(OP_CALL, 9, 0);
                value(ix);
                push_int(1);
                emit(OP_CALL, 3, 0);
                return;
            }
            int tr = vtype_of(na[tgt], nb[tgt]);
            if (tr<0 && nk[tgt]==N_CALL) tr = call_type(na[tgt], nb[tgt]);  /* A3 */
            if (nk[tgt]==N_CALL) value(tgt); else gv_load(na[tgt], nb[tgt]);
            value(ix);
            if (tr>=0 && ty[tr].kind==TK_BUF) {
                push_int(ty[tr].stride);
                emit(OP_CALL, ty[tr].elem_float?5:3, 0);
            } else emit(OP_CALL, 1, 0);
            return;
        }
        case N_FIELD: {  /* A2: field_load(obj, "name") */
            value((int)na[n]);
            push_const(2, 0, (int)nb[n], (int)nc[n], 0);
            emit(OP_CALL, 7, 0);
            return;
        }
        case N_CALL: {
            int argc=(int)nc[n], first=(int)nd[n];
            for (int i=0;i<argc;i++) value((int)cargs[first+i]);
            int spb = sp_builtin(na[n], nb[n]);
            if (spb >= 0) { emit(spb, 0, 0); return; }
            int bid = builtin_id(na[n], nb[n]);
            int fid = func_lookup(na[n], nb[n]);
            if (bid>=0) emit(OP_CALL, bid, 0);
            else if (fid>=0) emit(OP_CALL, NUM_BUILTINS+fid, 0);
            else { fprintf(stderr,"stage0: unknown function\n"); err_flag=1; }
            return;
        }
    }
    fprintf(stderr,"stage0: bad expression node\n"); err_flag=1;
}

/* A3: call-result type tracking — declared return types keyed by name */
static long long *fn_ret_s, *fn_ret_l; static int *fn_ret_t; static int nfret, nfret_cap;
static int ty_buf = 0;
static void fn_ret_set(long long s, long long l, int t) {
    for (int i=0;i<nfret;i++) if (fn_ret_l[i]==l && memcmp(src+fn_ret_s[i], src+s, (size_t)l)==0) { fn_ret_t[i]=t; return; }
    if (nfret>=nfret_cap) { nfret_cap=nfret_cap?nfret_cap*2:64;
        fn_ret_s=realloc(fn_ret_s,(size_t)nfret_cap*8);
        fn_ret_l=realloc(fn_ret_l,(size_t)nfret_cap*8);
        fn_ret_t=realloc(fn_ret_t,(size_t)nfret_cap*4); }
    fn_ret_s[nfret]=s; fn_ret_l[nfret]=l; fn_ret_t[nfret]=t; nfret++;
}
static int call_type(long long s, long long l) {
    if (slice_is(s, l, "strbuf") || slice_is(s, l, "load") || slice_is(s, l, "slice") || slice_is(s, l, "mkstr") ||
        slice_is(s, l, "mmap_buf")) return ty_buf;
    for (int i=0;i<nfret;i++) if (fn_ret_l[i]==l && memcmp(src+fn_ret_s[i], src+s, (size_t)l)==0) return fn_ret_t[i];
    return -1;
}

static void idx_store(int tgt, int ix, int value_node) {
    if (nk[tgt]==N_FIELD) {  /* A2: field buffer raw byte write */
        value((int)na[tgt]);
        push_const(2, 0, (int)nb[tgt], (int)nc[tgt], 0);
        emit(OP_CALL, 9, 0);
        value(ix);
        push_int(1);
        value(value_node);
        emit(OP_CALL, 4, 0);
        return;
    }
    int tr = vtype_of(na[tgt], nb[tgt]);
    if (tr<0 && nk[tgt]==N_CALL) tr = call_type(na[tgt], nb[tgt]);  /* A3 */
    if (tr>=0 && ty[tr].kind==TK_BUF) {
        if (nk[tgt]==N_CALL) value(tgt); else gv_load(na[tgt], nb[tgt]);
        value(ix);
        push_int(ty[tr].stride);
        value(value_node);
        emit(OP_CALL, ty[tr].elem_float?6:4, 0);
        return;
    }
    gv_load(na[tgt], nb[tgt]);
    value(ix);
    value(value_node);
    emit(OP_CALL, 2, 0);
}

static void gen_stmt(Stmt *s) {
    if (getenv("STAGE0_DEBUG")) fprintf(stderr, "  gen_stmt kind=%d a=%lld c=%lld d=%lld e=%lld f=%lld g=%lld\n",
        s->kind, s->a, s->c, s->d, s->e, s->f, s->g);
    switch (s->kind) {
        case S_DECL:
            set_vtype(s->a, s->b, (int)s->c);
            /* register the slot with its declared type even if the init is
               null (the VM pre-fills the default value); skip when the name
               is a function local (frame slots, not globals) to avoid
               name collisions across functions */
            if (local_lookup(s->a, s->b) < 0) {
                global_addr(s->a, s->b, (long long)ty[s->c].ss, (long long)ty[s->c].sl);
            }
            /* DCE: skip a pure-literal initializer store for an unused global */
            if (s->d>=0) {
                int dce_skip = 0;
                if (elim_mode && local_lookup(s->a, s->b) < 0 &&
                    nk[s->d]==N_LIT && na[s->d]>=0 && na[s->d]<=4 && !dce_has(s->a, s->b))
                    dce_skip = 1;
                /* null init = type default: emit nothing */
                if (!dce_skip && !(nk[s->d]==N_LIT && na[s->d]==3)) {
                    value((int)s->d);
                    gv_store(s->a, s->b, (long long)ty[s->c].ss, (long long)ty[s->c].sl);
                }
            }
            return;
        case S_ASSIGN: {
            int lhs=(int)s->a, rhs=(int)s->c, compound=(int)s->b;
            if (nk[lhs]==N_VAR) {
                if (compound) { gv_load(na[lhs], nb[lhs]); value(rhs); emit(compound, 0, 0); }
                else value(rhs);
                gv_store(na[lhs], nb[lhs], 0, 0);
            } else if (nk[lhs]==N_INDEX) {
                int tgt=(int)na[lhs], ix=(int)nb[lhs];
                if (compound) {
                    /* read cur, compute (cur op rhs), stash in a temp local,
                       then store the computed value: buf_store pops
                       (val, stride, idx, h) so the value must be on top */
                    int tr = vtype_of(na[tgt], nb[tgt]);
                    gv_load(na[tgt], nb[tgt]);
                    value(ix);
                    if (tr>=0 && ty[tr].kind==TK_BUF) { push_int(ty[tr].stride); emit(OP_CALL, ty[tr].elem_float?5:3, 0); }
                    else emit(OP_CALL, 1, 0);
                    value(rhs);
                    emit(compound, 0, 0);
                    int tsl = alloc_local(-1, 0);
                    emit(OP_STOREL, tsl, 0);
                    gv_load(na[tgt], nb[tgt]);
                    value(ix);
                    if (tr>=0 && ty[tr].kind==TK_BUF) {
                        push_int(ty[tr].stride);
                        emit(OP_LOADL, tsl, 0);
                        emit(OP_CALL, ty[tr].elem_float?6:4, 0);
                    } else {
                        emit(OP_LOADL, tsl, 0);
                        emit(OP_CALL, 2, 0);
                    }
            } else {
                idx_store(tgt, ix, rhs);
            }
        } else if (nk[lhs]==N_FIELD) {  /* A2: field assignment */
            if (compound) {
                value((int)na[lhs]);
                push_const(2, 0, (int)nb[lhs], (int)nc[lhs], 0);
                emit(OP_CALL, 7, 0);
                value(rhs);
                emit(compound, 0, 0);
                int tsl2 = alloc_local(-1, 0);
                emit(OP_STOREL, tsl2, 0);
                value((int)na[lhs]);
                push_const(2, 0, (int)nb[lhs], (int)nc[lhs], 0);
                emit(OP_LOADL, tsl2, 0);
                emit(OP_CALL, 8, 0);
            } else {
                value((int)na[lhs]);
                push_const(2, 0, (int)nb[lhs], (int)nc[lhs], 0);
                value(rhs);
                emit(OP_CALL, 8, 0);
            }
        } else { fprintf(stderr,"stage0: bad assignment target\n"); err_flag=1; }
            return;
        }
        case S_FLOW: {
            int dstart=(int)s->c, ndim=(int)s->d;
            /* nested counted loops: one label + LOOPINIT per dimension so
               inner counters are re-initialized on every outer iteration
               (mirrors the .tech compiler) */
            int lab[8];
            if (ndim > 8) ndim = 8;
            for (int k=0;k<ndim;k++) {
                long long a, b;
                if (!const_eval((int)dim_s[dstart+k], &a) || !const_eval((int)dim_e[dstart+k], &b)) {
                    fprintf(stderr,"stage0: FLOW bounds must be compile-time constants\n"); err_flag=1; return;
                }
                push_int(b-a);
                emit(OP_LOOPINIT, 0, 0);
                lab[k] = newlabel();
                mark(lab[k]);
            }
            int sav_ndims = cur_ndims;
            cur_ndims = ndim;
            gen_block(s, 0);
            cur_ndims = sav_ndims;
            for (int k=ndim-1;k>=0;k--) emit(OP_LOOP, 0, lab[k]);
            return;
        }
        case S_THREAD: {
            value((int)s->a);
            emit(OP_THREAD, 0, 0);
            vscope++;
            long long *saved_ls=lname_s, *saved_ll=lname_l; int saved_cap=nlocs_cap, saved_nlocs=nlocs;
            lname_s=NULL; lname_l=NULL; nlocs=0; nlocs_cap=0; cur_nlocals=0;
            collect_locals(s, 0);
            gen_block(s, 0);
            emit(OP_THREAD_END, 0, 0);
            lname_s=saved_ls; lname_l=saved_ll; nlocs_cap=saved_cap; nlocs=saved_nlocs; cur_nlocals=0;
            return;
        }
        case S_WHILE: {
            int lcond=newlabel(), lend=newlabel();
            mark(lcond);
            value((int)s->a);
            emit(OP_JZ, 0, lend);
            gen_block(s, 0);
            emit(OP_JMP, 0, lcond);
            mark(lend);
            return;
        }
        case S_IF: {
            /* DCE: constant-condition folding */
            long long dce_cv;
            if (elim_mode && const_eval((int)s->a, &dce_cv)) {
                if (dce_cv != 0) gen_block(s, 0);
                else if (s->n1>0) gen_block(s, 1);
                return;
            }
            value((int)s->a);
            int lelse=newlabel(), lend=-1;
            emit(OP_JZ, 0, lelse);
            gen_block(s, 0);
            if (s->n1>0) {
                lend=newlabel();
                emit(OP_JMP, 0, lend);
                mark(lelse);
                gen_block(s, 1);
                mark(lend);
            } else mark(lelse);
            return;
        }
        case S_FUNC: {
            int fid = register_func(s->a, s->b, (int)s->d);
            int lskip = newlabel();
            emit(OP_JMP, 0, lskip);
            funcs[fid].code_start = ni;
            vscope++;
            long long *saved_ls=lname_s, *saved_ll=lname_l; int saved_cap=nlocs_cap, saved_nlocs=nlocs;
            lname_s=NULL; lname_l=NULL; nlocs=0; nlocs_cap=0; cur_nlocals=0;
            for (int k=0;k<s->d;k++) {
                alloc_local(pns[s->c+k], pnl[s->c+k]);
                set_vtype(pns[s->c+k], pnl[s->c+k], (int)pt[s->c+k]);
            }
            collect_locals(s, 0);
            gen_block(s, 0);
            emit(OP_PUSHIMM, 0, 0);
            emit(OP_RET, 0, 0);
            funcs[fid].nlocals = cur_nlocals;
            mark(lskip);
            lname_s=saved_ls; lname_l=saved_ll; nlocs_cap=saved_cap; nlocs=saved_nlocs; cur_nlocals=0;
            return;
        }
        case S_RETURN:
            value((int)s->a);
            if (s->b == 1) { push_int(1); emit(OP_STORE, coro_ad, 0); }  /* AWAIT */
            emit(OP_RET, 0, 0);
            return;
        case S_YIELD: value((int)s->a); emit(OP_OUT, 0, 0); return;
        case S_EXPR: {
            int n = (int)s->a;
            value(n);
            int no_drop = (nk[n]==N_CALL && is_void_builtin(na[n], nb[n]));
            if (!no_drop) emit(OP_DROP, 0, 0);
            return;
        }
        case S_BIND: {
            /* BIND <name> => <target>: both share one storage address */
            long long taddr = find_addr(s->c, s->d);
            if (taddr>=0) {
                if (nalias>=nalias_cap) { nalias_cap=nalias_cap?nalias_cap*2:64;
                    al_name_s=realloc(al_name_s,(size_t)nalias_cap*8);
                    al_name_l=realloc(al_name_l,(size_t)nalias_cap*8);
                    al_addr=realloc(al_addr,(size_t)nalias_cap*8); }
                al_name_s[nalias]=s->a; al_name_l[nalias]=s->b; al_addr[nalias]=taddr; nalias++;
            } else err_flag=1;
            return;
        }
        default: return;
    }
}

/* ================================================================== */
/* serialization                                                       */
/* ================================================================== */
static void ser_code(Buf *out) {
    bvarint(out, (uint64_t)ni);
    for (int i=0;i<ni;i++) {
        int op = instrs[i].op;
        if (op==OP_PUSHIMM) { bput(out, (unsigned char)(0xF0 | instrs[i].a)); continue; }
        bput(out, (unsigned char)op);
        if (op==OP_JMP||op==OP_JZ||op==OP_JNZ||op==OP_LOOP||op==OP_BREAK||op==OP_CONTINUE) {
            if (!label_set[instrs[i].b]) { fprintf(stderr,"stage0: unresolved label\n"); err_flag=1; }
            bu32(out, (uint32_t)label_pos[instrs[i].b]);
        } else if (op==OP_PUSH || op==OP_CALL || op==OP_LOAD || op==OP_STORE ||
                   op==OP_LOADL || op==OP_STOREL || op==OP_ILOAD) {
            bvarint(out, (uint64_t)instrs[i].a);
        }
    }
}
static void ser_consts(Buf *out) {
    bvarint(out, (uint64_t)ncp);
    for (int i=0;i<ncp;i++) {
        CEntry *c=&cp[i];
        bput(out, (unsigned char)c->tag);
        if (c->tag==0) bzig(out, c->iv);
        else if (c->tag==1) {
            uint64_t bits; memcpy(&bits, &c->fv, 8);
            for (int k=0;k<8;k++) bput(out, (unsigned char)(bits>>(8*k)));
        } else if (c->tag==2) {
            bvarint(out, (uint64_t)c->sl);
            for (long long k=0;k<c->sl;k++) bput(out, strbuf[c->ss+k]);
        } else if (c->tag==4) bput(out, c->iv?1:0);
    }
}
static void ser_syms(Buf *out) {
    bvarint(out, (uint64_t)nsym);
    for (int i=0;i<nsym;i++) {
        bvarint(out, (uint64_t)syms[i].nl_);
        for (long long k=0;k<syms[i].nl_;k++) bput(out, src[syms[i].ns_+k]);
        bvarint(out, (uint64_t)syms[i].addr);
        bvarint(out, (uint64_t)syms[i].tl_);
        for (long long k=0;k<syms[i].tl_;k++) bput(out, src[syms[i].ts_+k]);
    }
}
static void ser_funcs(Buf *out) {
    bvarint(out, (uint64_t)nfunc);
    for (int i=0;i<nfunc;i++) {
        bvarint(out, (uint64_t)funcs[i].nl_);
        for (long long k=0;k<funcs[i].nl_;k++) bput(out, src[funcs[i].ns_+k]);
        bvarint(out, (uint64_t)funcs[i].argc);
        bvarint(out, (uint64_t)funcs[i].nlocals);
        bvarint(out, (uint64_t)funcs[i].code_start);
    }
}

static int file_read(const char *path) {
    FILE *f=fopen(path,"rb");
    if (!f) { fprintf(stderr,"stage0: cannot open %s\n", path); return 0; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    src=malloc((size_t)n+1); if (fread(src,1,(size_t)n,f)!=(size_t)n) { fclose(f); return 0; }
    src_n=(size_t)n; fclose(f); return 1;
}

int main(int argc, char **argv) {
    if (argc<3) { fprintf(stderr,"usage: stage0 <input.tech> <output.tbc>\n"); return 2; }
    if (!file_read(argv[1])) return 1;
    ty_buf = addty(TK_BUF, 0, 1, 0, 0, 0);   /* A3: canonical byte-buffer type */

    /* E: IMPORT <path> — splice library files before lexing (single level) */
    /* D2: MATCH <expr> { CASE <lit> {..} ELSE {..} }  ->  IF/ELSE IF chain */
    {
        Buf ns = {0};
        int m_active = 0, m_depth = 0;
        size_t me_s = 0, me_l = 0;
        size_t i = 0;
        while (i < src_n) {
            size_t ls = i, le = i;
            while (le < src_n && src[le] != '\n') le++;
            if (le-ls >= 7 && !memcmp(src+ls, "IMPORT", 6) && src[ls+6]==' ') {
                size_t ps = ls+7, pe = ps;
                while (pe < le && src[pe] != ' ') pe++;
                char path[512];
                size_t pl = pe-ps; if (pl > 511) pl = 511;
                memcpy(path, src+ps, pl); path[pl] = 0;
                FILE *f = fopen(path, "rb");
                if (!f && pl + 5 < 512) {  /* fall back to path + ".tech" */
                    memcpy(path+pl, ".tech", 5); path[pl+5] = 0;
                    f = fopen(path, "rb");
                }
                if (!f) { fprintf(stderr, "stage0: cannot open import %s\n", path); err_flag = 1; }
                else {
                    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
                    bneed(&ns, (size_t)n+1);
                    if (fread(ns.b+ns.n, 1, (size_t)n, f) != (size_t)n) { }
                    ns.n += (size_t)n;
                    fclose(f);
                }
                bput(&ns, '\n');
            } else {
                /* D2 MACRO definition detection (top level only) */
                int is_md = 0;
                if (m_depth == 0) {
                    size_t mdw = ls;
                    while (mdw < le && (src[mdw]==' ' || src[mdw]=='\t')) mdw++;
                    if (le-mdw >= 6 && !memcmp(src+mdw,"MACRO",5) && src[mdw+5]==' ') {
                        size_t cn_ = mdw+6;
                        while (cn_ < le && src[cn_]==' ') cn_++;
                        size_t cns = cn_, cne = cn_;
                        while (cne < le && mc_is_idc(src[cne])) cne++;
                        if (cne > cns) {
                            size_t bpos = cne;
                            while (bpos < le && (src[bpos]==' '||src[bpos]=='\t')) bpos++;
                            long long pstart = -1; size_t plen_ = 0;
                            if (bpos < le && src[bpos]=='(') {
                                size_t p1 = bpos+1, p2 = p1;
                                while (p2 < le && src[p2] != ')') p2++;
                                if (p2 < le) {
                                    pstart = (long long)p1; plen_ = p2-p1;
                                    bpos = p2+1;
                                    while (bpos < le && (src[bpos]==' '||src[bpos]=='\t')) bpos++;
                                }
                            }
                            if (bpos < le && src[bpos]=='=') {
                                size_t bstart = bpos+1;
                                while (bstart < le && (src[bstart]==' '||src[bstart]=='\t')) bstart++;
                                size_t bend = le;
                                while (bend > bstart && (src[bend-1]==' '||src[bend-1]=='\t')) bend--;
                                if (bend > bstart) {
                                    mc_record((long long)cns, (long long)(cne-cns), pstart,
                                              (long long)plen_, (long long)bstart, (long long)(bend-bstart));
                                    is_md = 1;
                                }
                            }
                        }
                    }
                }
                /* D2 MATCH rewrite — state: m_depth 1=header 2=open 3=closed */
                int is_m = 0;
                size_t ws = ls;
                while (ws < le && (src[ws]==' ' || src[ws]=='\t')) ws++;
                if (m_depth == 0) {
                    if (le-ws >= 6 && !memcmp(src+ws,"MATCH",5) && src[ws+5]==' ') {
                        size_t es = ws+6, bpos = es;
                        while (bpos < le && src[bpos] != '{') bpos++;
                        if (bpos < le) {
                            size_t ee = bpos;
                            while (ee > es && (src[ee-1]==' ' || src[ee-1]=='\t')) ee--;
                            me_s = es; me_l = ee-es;
                            m_depth = 1;
                            is_m = 1;
                        }
                    }
                } else {
                    size_t ws2 = ls;
                    while (ws2 < le && (src[ws2]==' ' || src[ws2]=='\t')) ws2++;
                    size_t tl = le;
                    while (tl > ws2 && (src[tl-1]==' ' || src[tl-1]=='\t' || src[tl-1]=='\r')) tl--;
                    if (tl-ws2 >= 6 && !memcmp(src+ws2,"CASE",4) && src[ws2+4]==' ') {
                        size_t lpos = ws2+5;
                        while (lpos < le && src[lpos] != '{') lpos++;
                        size_t lee = lpos;
                        while (lee > ws2+5 && (src[lee-1]==' ' || src[lee-1]=='\t')) lee--;
                        if (m_depth == 1) braw(&ns, "IF ", 3);
                        else braw(&ns, "} ELSE IF ", 10);
                        braw(&ns, src+me_s, me_l);
                        braw(&ns, " == ", 4);
                        braw(&ns, src+ws2+5, lee-(ws2+5));
                        bput(&ns, '{'); bput(&ns, '\n');
                        m_depth = 2;
                        is_m = 1;
                    } else if (tl-ws2 >= 5 && !memcmp(src+ws2,"ELSE",4) && src[ws2+4]==' ') {
                        braw(&ns, "} ELSE {", 8);
                        bput(&ns, '\n');
                        m_depth = 2;
                        is_m = 1;
                    } else if (tl-ws2 == 1 && src[ws2]=='}') {
                        if (m_depth == 3) { bput(&ns, '}'); bput(&ns, '\n'); m_depth = 0; }
                        else m_depth = 3;
                        is_m = 1;
                    }
                }
                if (!is_m && !is_md) {
                    bneed(&ns, le-ls);
                    memcpy(ns.b+ns.n, src+ls, le-ls);
                    ns.n += le-ls;
                    bput(&ns, '\n');
                }
            }
            i = le+1;
        }
        bput(&ns, 0);
        msrc0 = src;   /* keep the original buffer: macro definitions live there
                          (do NOT free src here — msrc0 aliases it) */
        src = ns.b;
        src_n = ns.n - 1;
    }

    /* ---- D2: macro expansion pass (pass B over the assembled source) ---- */
    {
        Buf ns2 = {0};
        size_t mi = 0;
        while (mi < src_n) {
            size_t mls2 = mi, mle2 = mi;
            while (mle2 < src_n && src[mle2] != '\n') mle2++;
            size_t ci = mls2;
            int inq = 0;
            while (ci < mle2) {
                int c = src[ci];
                if (inq) {
                    bput(&ns2, (unsigned char)c);
                    if (c == '"') inq = 0;
                    ci++;
                } else if (c == '"') {
                    bput(&ns2, (unsigned char)c); inq = 1; ci++;
                } else if (c == '#') {
                    while (ci < mle2) bput(&ns2, (unsigned char)src[ci++]);
                } else if (mc_is_idc((unsigned char)c)) {
                    size_t ids = ci, idl = 0;
                    while (ci < mle2 && mc_is_idc(src[ci])) { ci++; idl++; }
                    int mf = -1;
                    for (int mxi = 0; mxi < nmac && mf < 0; mxi++)
                        if (mc_name_eq(ids, idl, mxi)) mf = mxi;
                    int wb = 1;
                    if (ids > mls2 && mc_is_idc(src[ids-1])) wb = 0;
                    if (mf >= 0 && wb && mc_ps[mf] >= 0) {
                        size_t cj = ci;
                        while (cj < mle2 && (src[cj]==' '||src[cj]=='\t')) cj++;
                        if (cj < mle2 && src[cj]=='(') {
                            long long d = 1;
                            size_t astart = cj+1, apos = cj+1;
                            long long ae = -1;
                            while (apos < mle2 && ae < 0) {
                                int ac = src[apos];
                                if (ac=='(') d++;
                                else if (ac==')') { d--; if (d==0) ae = (long long)apos; }
                                apos++;
                            }
                            if (ae >= 0) {
                                long long pc = 0, pd = 0;
                                for (long long q1 = 0; q1 < mc_pl[mf]; q1++) {
                                    int pc_ = msrc0[mc_ps[mf]+q1];
                                    if (pc_=='(') pd++;
                                    else if (pc_==')') pd--;
                                    else if (pc_==',' && pd==0) pc++;
                                }
                                if (mc_pl[mf] > 0) pc++;
                                long long ac_ = 0;
                                if (astart < (size_t)ae) {
                                    ac_ = 1; long long ad = 0;
                                    for (size_t aq = astart; aq < (size_t)ae; aq++) {
                                        int acc = src[aq];
                                        if (acc=='(') ad++;
                                        else if (acc==')') ad--;
                                        else if (acc==',' && ad==0) ac_++;
                                    }
                                }
                                if (ac_ == pc) {
                                    for (long long bj = 0; bj < mc_bl[mf]; ) {
                                        int bc = msrc0[mc_bs[mf]+bj];
                                        if (mc_is_idc((unsigned char)bc)) {
                                            size_t bis = (size_t)(mc_bs[mf]+bj);
                                            long long bil = 0;
                                            while (bj < mc_bl[mf] && mc_is_idc(msrc0[mc_bs[mf]+bj])) { bj++; bil++; }
                                            long long pidx = -1;
                                            long long pw = mc_ps[mf], curp = 0;
                                            while (pw < mc_ps[mf]+mc_pl[mf] && pidx < 0) {
                                                int pch = msrc0[pw];
                                                if (pch==',' || pch==' ' || pch=='\t') pw++;
                                                else {
                                                    size_t pns = (size_t)pw;
                                                    long long pnl = 0;
                                                    while (pw < mc_ps[mf]+mc_pl[mf] && mc_is_idc(msrc0[pw])) { pw++; pnl++; }
                                                    if (mc_param_eq(pns, (size_t)pnl, bis, (size_t)bil)) pidx = curp;
                                                    curp++;
                                                }
                                            }
                                            if (pidx >= 0) {
                                                size_t ar = astart;
                                                long long aind = 0;
                                                long long asp = -1, aep = -1;
                                                int ascandone = 0;
                                                while (!ascandone) {
                                                    while (ar < (size_t)ae && (src[ar]==' '||src[ar]=='\t')) ar++;
                                                    if (ar >= (size_t)ae) ascandone = 1;
                                                    else {
                                                        size_t aas2 = ar;
                                                        long long ad3 = 0;
                                                        int ardone = 0;
                                                        while (!ardone) {
                                                            if (ar >= (size_t)ae) {
                                                                if (aind == pidx) { asp = (long long)aas2; aep = ae; }
                                                                ardone = 1; ascandone = 1;
                                                            } else {
                                                                int ac3 = src[ar];
                                                                if (ac3=='(') { ad3++; ar++; }
                                                                else if (ac3==')') { ad3--; ar++; }
                                                                else if (ac3==',' && ad3==0) {
                                                                    if (aind == pidx) { asp = (long long)aas2; aep = (long long)ar; }
                                                                    ar++; aind++; ardone = 1;
                                                                } else ar++;
                                                            }
                                                        }
                                                    }
                                                }
                                                if (asp >= 0) {
                                                    while (aep > asp && (src[aep-1]==' '||src[aep-1]=='\t')) aep--;
                                                    for (size_t acp = (size_t)asp; acp < (size_t)aep; acp++)
                                                        bput(&ns2, (unsigned char)src[acp]);
                                                }
                                            } else {
                                                for (long long k2 = 0; k2 < bil; k2++)
                                                    bput(&ns2, (unsigned char)msrc0[bis+k2]);
                                            }
                                        } else {
                                            bput(&ns2, (unsigned char)bc); bj++;
                                        }
                                    }
                                    ci = (size_t)ae+1;
                                } else {
                                    for (size_t k3 = 0; k3 < idl; k3++) bput(&ns2, (unsigned char)src[ids+k3]);
                                }
                            } else {
                                for (size_t k4 = 0; k4 < idl; k4++) bput(&ns2, (unsigned char)src[ids+k4]);
                            }
                        } else {
                            for (size_t k5 = 0; k5 < idl; k5++) bput(&ns2, (unsigned char)src[ids+k5]);
                        }
                    } else if (mf >= 0 && wb) {
                        for (long long bj2 = 0; bj2 < mc_bl[mf]; bj2++)
                            bput(&ns2, (unsigned char)msrc0[mc_bs[mf]+bj2]);
                    } else {
                        for (size_t k6 = 0; k6 < idl; k6++) bput(&ns2, (unsigned char)src[ids+k6]);
                    }
                } else {
                    bput(&ns2, (unsigned char)c); ci++;
                }
            }
            bput(&ns2, '\n');
            mi = mle2+1;
        }
        /* D2: ASYNC — append the reserved suspension-flag declaration and
           register the symbol NOW (global_addr keeps the first type) */
        {
            size_t coro_base = ns2.n;
            const char *coro_txt = "DECL __coro_susp : int<64> = 0";
            for (const char *qq = coro_txt; *qq; qq++) bput(&ns2, (unsigned char)*qq);
            bput(&ns2, '\n');
            coro_ns = (long long)(coro_base + 5);
            coro_ts = coro_ns + 14;
            coro_ad = global_addr(coro_ns, 11, coro_ts, 7);
        }
        bput(&ns2, 0);
        free(msrc0);
        free(src);
        src = ns2.b;
        src_n = ns2.n - 1;
    }

    lex();
    if (getenv("STAGE0_TOKDUMP")) {
        for (int i=0;i<nt && i<400;i++) {
            fprintf(stderr, "tok[%d] kind=%d a=%lld b=%lld '%.*s'\n", i, toks[i].kind, toks[i].a, toks[i].b,
                    (int)(toks[i].b<10?toks[i].b:10), src+toks[i].a);
        }
    }
    if (err_flag) return 1;
    /* pass 1: register all functions so forward calls resolve */
    int top[4096]; int ntop = 0;
    int dumpn = 0;
    while (peek()->kind!=T_EOF) {
        Stmt s = parse_stmt_local();
        int idx = addstmt();
        stmts[idx] = s;
        top[ntop++] = kid_add(idx);
        if (s.kind==S_FUNC) register_func(s.a, s.b, (int)s.d);
        if (getenv("STAGE0_STMTS") && dumpn < 300) {
            fprintf(stderr, "stmt[%d] kind=%d at line %lld '%.*s'\n", dumpn, s.kind,
                    line_of(s.a), (int)(s.b<20?s.b:20), src+s.a);
            dumpn++;
        }
    }
    if (err_flag) return 1;
    if (getenv("STAGE0_DEBUG")) {
        fprintf(stderr, "=== %d statements ===\n", ns);
        for (int i=0;i<ns;i++)
            fprintf(stderr, "  stmt[%d] kind=%d a=%lld b=%lld c=%lld d=%lld e=%lld f=%lld g=%lld\n",
                    i, stmts[i].kind, stmts[i].a, stmts[i].b, stmts[i].c, stmts[i].d,
                    stmts[i].e, stmts[i].f, stmts[i].g);
    }
    /* pass 1.5: dead-code elimination — mark every read global */
    for (int i=0;i<ntop;i++) dce_collect_stmt(&stmts[top[i]]);

    /* pass 2: codegen top-level statements only (nested ones are emitted
       by their parents' body ranges) */
    for (int i=0;i<ntop;i++) gen_stmt(&stmts[top[i]]);
    emit(OP_HALT, 0, 0);
    if (err_flag) return 1;

    Buf meta={0}, consts={0}, symtab={0}, code={0}, pat={0}, func={0}, body={0};
    /* metadata: version + a redundant symbol inventory (names and types
       repeat, so LZSS compression has redundancy to exploit) */
    braw(&meta, "TECH1|stage0-s1|", 16);
    for (int i=0;i<nsym;i++) {
        braw(&meta, src + syms[i].ns_, (size_t)syms[i].nl_);
        bput(&meta, ';');
        braw(&meta, src + syms[i].ts_, (size_t)syms[i].tl_);
        bput(&meta, ';');
    }
    braw(&meta, "|F=", 3); meta_itoa(nfunc, &meta);
    braw(&meta, "|C=", 3); meta_itoa(ncp, &meta);
    braw(&meta, "|I=", 3); meta_itoa(ni, &meta);
    int mflag = 0;
    size_t mraw = meta.n;
    Buf mcomp = {0};
    size_t mcl = lz_compress_c(meta.b, meta.n, &mcomp);
    if (mcl < meta.n) { memcpy(&meta, &mcomp, sizeof(Buf)); meta.n = mcl; mflag = 1; }
    ser_consts(&consts);
    ser_syms(&symtab);
    ser_code(&code);
    bvarint(&pat, 0);
    ser_funcs(&func);

    Buf *blobs[6] = {&meta,&consts,&symtab,&code,&pat,&func};
    for (int i=0;i<6;i++) { bvarint(&body, (uint64_t)blobs[i]->n); braw(&body, blobs[i]->b, blobs[i]->n); }

    FILE *f=fopen(argv[2], "wb");
    if (!f) { fprintf(stderr,"stage0: cannot write %s\n", argv[2]); return 1; }
    fwrite("TECH",1,4,f);
    unsigned char hdr[12];
    hdr[0]=0x00; hdr[1]=0x01; hdr[2]=(unsigned char)mflag; hdr[3]=0x00;
    uint32_t crc = crc32_of(body.b, body.n);
    hdr[4]=crc&0xFF; hdr[5]=(crc>>8)&0xFF; hdr[6]=(crc>>16)&0xFF; hdr[7]=(crc>>24)&0xFF;
    hdr[8]=hdr[9]=hdr[10]=hdr[11]=0;
    fwrite(hdr,1,12,f);
    fwrite(body.b,1,body.n,f);
    fclose(f);

    printf("stage0: %s -> %s (%zu bytes)\n", argv[1], argv[2], 16+body.n);
    return 0;
}
