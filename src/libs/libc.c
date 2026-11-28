/* Minimal freestanding C library for IPSOS and the embedded TinyCC linker. */
#include "../include/stddef.h"
#include "../include/stdint.h"
#include "../include/string.h"
#include "../include/stdlib.h"
#include "../include/ctype.h"
#include "../include/errno.h"
#include "../include/math.h"

int errno;

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}
void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) for (size_t i = 0; i < n; ++i) d[i] = s[i];
    else if (d > s) for (size_t i = n; i; --i) d[i - 1] = s[i - 1];
    return dst;
}
void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    for (size_t i = 0; i < n; ++i) d[i] = (unsigned char)c;
    return dst;
}
int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (size_t i = 0; i < n; ++i) if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}
void *memchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    for (size_t i = 0; i < n; ++i) if (p[i] == (unsigned char)c) return (void *)(p + i);
    return NULL;
}
size_t strlen(const char *s) { size_t n = 0; if (s) while (s[n]) ++n; return n; }
size_t strnlen(const char *s, size_t n) { size_t i = 0; if (s) while (i < n && s[i]) ++i; return i; }
char *strcpy(char *d, const char *s) { char *r=d; if (!d || !s) return r; while ((*d++ = *s++)); return r; }
char *strncpy(char *d, const char *s, size_t n) { size_t i=0; if (!d || !s) return d; for (; i<n && s[i]; ++i) d[i]=s[i]; for (; i<n; ++i) d[i]=0; return d; }
char *strcat(char *d, const char *s) { if (!d || !s) return d; return strcpy(d + strlen(d), s); }
char *strncat(char *d, const char *s, size_t n) { size_t k; if (!d || !s) return d; k=strlen(d); size_t i=0; while (i<n && s[i]) { d[k+i]=s[i]; ++i; } d[k+i]=0; return d; }
int strcmp(const char *a, const char *b) { unsigned char x,y; if (!a || !b) return a ? 1 : (b ? -1 : 0); do { x=(unsigned char)*a++; y=(unsigned char)*b++; if(x!=y) return x<y?-1:1; } while(x); return 0; }
int strncmp(const char *a, const char *b, size_t n) { if (!n) return 0; if (!a || !b) return a ? 1 : (b ? -1 : 0); while(n--) { unsigned char x=*a++, y=*b++; if(x!=y) return x<y?-1:1; if(!x) break; } return 0; }
int strcasecmp(const char *a, const char *b) { while (*a && *b) { int x=tolower((unsigned char)*a++), y=tolower((unsigned char)*b++); if(x!=y) return x-y; } return (unsigned char)*a-(unsigned char)*b; }
int strncasecmp(const char *a, const char *b, size_t n) { while(n-- && *a && *b) { int x=tolower((unsigned char)*a++), y=tolower((unsigned char)*b++); if(x!=y) return x-y; } if (!n) return 0; return (unsigned char)*a-(unsigned char)*b; }
char *strchr(const char *s, int c) { if (!s) return NULL; do { if (*s==(char)c) return (char *)s; } while(*s++); return NULL; }
char *strrchr(const char *s, int c) { const char *last=NULL; if (!s) return NULL; do { if (*s==(char)c) last=s; } while(*s++); return (char *)last; }
char *strstr(const char *h, const char *n) { size_t l; if(!h||!n) return NULL; if(!*n) return (char *)h; l=strlen(n); for(;*h;++h) if(*h==*n && !strncmp(h,n,l)) return (char *)h; return NULL; }
char *strdup(const char *s) { size_t n=strlen(s); char *p=(char *)malloc(n+1); if(p) memcpy(p,s,n+1); return p; }
char *strndup(const char *s, size_t n) { size_t l=strnlen(s,n); char *p=(char *)malloc(l+1); if(p) { memcpy(p,s,l); p[l]=0; } return p; }
size_t strspn(const char *s, const char *a) { size_t n=0; while(s && *s && strchr(a,*s)) { ++s; ++n; } return n; }
size_t strcspn(const char *s, const char *r) { size_t n=0; while(s && *s && !strchr(r,*s)) { ++s; ++n; } return n; }
char *strpbrk(const char *s, const char *a) { if(!s||!a) return NULL; while(*s) { if(strchr(a,*s)) return (char *)s; ++s; } return NULL; }
char *strtok(char *s, const char *delim) { static char *next; char *start; if(s) next=s; if(!next) return NULL; while(*next && strchr(delim,*next)) ++next; if(!*next) { next=NULL; return NULL; } start=next; while(*next && !strchr(delim,*next)) ++next; if(*next) *next++=0; else next=NULL; return start; }
char *strerror(int e) { static char unknown[]="unknown error"; static char invalid[]="invalid argument"; static char missing[]="not found"; static char memory[]="out of memory"; if(e==EINVAL) return invalid; if(e==ENOENT) return missing; if(e==ENOMEM) return memory; return unknown; }

int isascii(int c) { return (unsigned)c < 128u; }
int isdigit(int c) { return c>='0' && c<='9'; }
int islower(int c) { return c>='a' && c<='z'; }
int isupper(int c) { return c>='A' && c<='Z'; }
int isalpha(int c) { return islower(c)||isupper(c); }
int isalnum(int c) { return isalpha(c)||isdigit(c); }
int isblank(int c) { return c==' ' || c=='\t'; }
int isspace(int c) { return c==' ' || (c>='\t' && c<='\r'); }
int iscntrl(int c) { return (c>=0 && c<32) || c==127; }
int isprint(int c) { return c>=32 && c<=126; }
int isgraph(int c) { return c>=33 && c<=126; }
int ispunct(int c) { return isgraph(c) && !isalnum(c); }
int isxdigit(int c) { return isdigit(c)||(c>='a'&&c<='f')||(c>='A'&&c<='F'); }
int tolower(int c) { return isupper(c) ? c+('a'-'A') : c; }
int toupper(int c) { return islower(c) ? c-('a'-'A') : c; }

static int digit_value(int c) { if(c>='0'&&c<='9') return c-'0'; c=tolower(c); if(c>='a'&&c<='z') return c-'a'+10; return -1; }
unsigned long long strtoull(const char *s, char **end, int base)
{
    unsigned long long v=0; int d, any=0; const char *p=s;
    while(isspace((unsigned char)*p)) ++p;
    if(*p=='+') ++p; else if(*p=='-') ++p;
    if((base==0||base==16) && p[0]=='0' && tolower(p[1])=='x') { base=16; p+=2; }
    else if(base==0 && p[0]=='0') { base=8; /* Let the digit loop consume the leading zero. */ }
    if(base==0) base=10;
    if(base<2||base>36) { errno=EINVAL; if(end) *end=(char *)s; return 0; }
    while((d=digit_value((unsigned char)*p))>=0 && d<base) { any=1; v=v*(unsigned)base+(unsigned)d; ++p; }
    if(end) *end=(char *)(any?p:s);
    return v;
}
unsigned long strtoul(const char *s, char **e, int b) { return (unsigned long)strtoull(s,e,b); }
long long strtoll(const char *s, char **e, int b) { const char *p=s; int neg=0; while(isspace((unsigned char)*p))++p; if(*p=='-'||*p=='+'){neg=*p=='-';++p;} unsigned long long u=strtoull(p,e,b); return neg?-(long long)u:(long long)u; }
long strtol(const char *s, char **e, int b) { return (long)strtoll(s,e,b); }
int atoi(const char *s) { return (int)strtol(s,NULL,10); }
long atol(const char *s) { return strtol(s,NULL,10); }

static double pow10i(int e) { double p=1.0; while(e>0){p*=10.0;--e;} while(e<0){p/=10.0;++e;} return p; }
double strtod(const char *s, char **end)
{
    const char *p=s; int sign=1, exp=0, exp_sign=1, digits=0; double v=0.0, frac=0.1;
    while(isspace((unsigned char)*p)) ++p;
    if(*p=='-'||*p=='+'){if(*p=='-')sign=-1;++p;}
    while(isdigit((unsigned char)*p)){v=v*10.0+(*p-'0');++p;++digits;}
    if(*p=='.'){++p;while(isdigit((unsigned char)*p)){v+=(*p-'0')*frac;frac*=0.1;++p;++digits;}}
    if(!digits){if(end)*end=(char *)s;return 0.0;}
    if(*p=='e'||*p=='E'){const char *mark=p++;if(*p=='-'||*p=='+'){if(*p=='-')exp_sign=-1;++p;}if(!isdigit((unsigned char)*p)){p=mark;}else{while(isdigit((unsigned char)*p)){if(exp<1000)exp=exp*10+(*p-'0');++p;}v*=pow10i(exp*exp_sign);}}
    if(end)*end=(char *)p; return sign*v;
}
float strtof(const char *s, char **e) { return (float)strtod(s,e); }
long double strtold(const char *s, char **e) { return (long double)strtod(s,e); }
long double ldexpl(long double v, int e) { while(e>0){v*=2.0L;--e;} while(e<0){v*=0.5L;++e;} return v; }
int isinf(double v) { union { double d; uint64_t u; } x; x.d=v; return (x.u & 0x7fffffffffffffffULL)==0x7ff0000000000000ULL; }
int isnan(double v) { union { double d; uint64_t u; } x; x.d=v; return (x.u & 0x7ff0000000000000ULL)==0x7ff0000000000000ULL && (x.u & 0xfffffffffffffULL)!=0; }

void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{
    unsigned char *b=(unsigned char *)base;
    unsigned char *tmp;
    if (!base || !cmp || !size || n < 2 || n > ((size_t)-1) / size) return;
    tmp=(unsigned char *)malloc(size);
    if (!tmp) return;
    for (size_t i=1; i<n; ++i) {
        size_t j=i;
        memcpy(tmp,b+i*size,size);
        while (j && cmp(b+(j-1)*size,tmp)>0) {
            memcpy(b+j*size,b+(j-1)*size,size);
            --j;
        }
        memcpy(b+j*size,tmp,size);
    }
    free(tmp);
}
void *bsearch(const void *key, const void *base, size_t n, size_t size, int (*cmp)(const void *, const void *))
{ const unsigned char *b=(const unsigned char *)base; size_t lo=0,hi=n; if(!key||!base||!cmp||!size)return NULL; while(lo<hi){size_t m=lo+(hi-lo)/2; int c=cmp(key,b+m*size); if(c<0)hi=m;else if(c>0)lo=m+1;else return (void *)(b+m*size);} return NULL; }
char *getenv(const char *name) { (void)name; return NULL; }
char *realpath(const char *path, char *out) { if(!path||!out)return NULL; if(path[0]!='/') { errno=EINVAL; return NULL; } strcpy(out,path); return out; }
static unsigned long g_rand=1;
int rand(void) { g_rand=g_rand*1103515245u+12345u; return (int)((g_rand>>16)&32767u); }
void srand(unsigned int seed) { g_rand=seed?seed:1; }
int abs(int v) { return v<0?-v:v; }
long labs(long v) { return v<0?-v:v; }
void abort(void) { for(;;) __asm__ volatile("cli; hlt"); }
void exit(int status) { (void)status; abort(); }
void _Exit(int status) { exit(status); }
int atexit(void (*fn)(void)) { (void)fn; return 0; }
