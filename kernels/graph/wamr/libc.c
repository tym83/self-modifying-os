/* Minimal freestanding C support for WAMR; allocation belongs to Lisp. */
#include "platform_api_vmcore.h"
void *memset(void *p, int c, size_t n) { unsigned char *s=p; while(n--) *s++=(unsigned char)c; return p; }
void *memcpy(void *d, const void *s, size_t n) { unsigned char *a=d; const unsigned char *b=s; while(n--) *a++=*b++; return d; }
void *memmove(void *d, const void *s, size_t n)
{ unsigned char *a=d; const unsigned char *b=s; if(a<b) return memcpy(d,s,n); while(n) { n--; a[n]=b[n]; } return d; }
int memcmp(const void *a, const void *b, size_t n)
{ const unsigned char *x=a,*y=b; while(n--) { if(*x!=*y) return *x-*y; x++;y++; } return 0; }
size_t strlen(const char *s) { const char *p=s; while(*p) p++; return (size_t)(p-s); }
int strcmp(const char *a,const char *b) { while(*a && *a==*b) { a++;b++; } return (unsigned char)*a-(unsigned char)*b; }
int strncmp(const char *a,const char *b,size_t n)
{ while(n && *a && *a==*b) { n--;a++;b++; } return n ? (unsigned char)*a-(unsigned char)*b : 0; }
char *strcpy(char *d,const char *s) { char *p=d; while((*p++=*s++)); return d; }
char *strncpy(char *d,const char *s,size_t n) { size_t i=0; while(i<n && s[i]) { d[i]=s[i]; i++; } while(i<n) d[i++]=0; return d; }
char *strchr(const char *s,int c) { do { if(*s==(char)c) return (char*)s; } while(*s++); return NULL; }
void *memchr(const void *s,int c,size_t n) { const unsigned char *p=s; while(n--) { if(*p==(unsigned char)c) return (void*)p; p++; } return NULL; }
void qsort(void *base,size_t n,size_t size,int (*cmp)(const void*,const void*))
{
    unsigned char *p=base;
    for(size_t i=1;i<n;i++) for(size_t j=i;j && cmp(p+(j-1)*size,p+j*size)>0;j--)
        for(size_t k=0;k<size;k++) { unsigned char t=p[(j-1)*size+k]; p[(j-1)*size+k]=p[j*size+k]; p[j*size+k]=t; }
}
__attribute__((noreturn)) void abort(void)
{ const char *s = graph_host->kernel == 1 ? "PANIC kernel=graph WAMR abort\n" : "PANIC kernel=graph-b WAMR abort\n"; graph_host->write(s,strlen(s)); for(;;) __asm__ volatile("cli; hlt"); }

static void emit_char(char *s,size_t cap,size_t *at,char c) { if(*at+1<cap) s[*at]=c; (*at)++; }
int vsnprintf(char *s,size_t cap,const char *format,va_list ap)
{
    size_t at=0;
    while(*format) {
        if(*format!='%') { emit_char(s,cap,&at,*format++); continue; }
        format++;
        char padding=' '; if(*format=='0') { padding='0';format++; }
        unsigned width=0; while(*format>='0' && *format<='9') width=width*10+*format++-'0';
        int precision=-1;
        if(*format=='.') { format++; if(*format=='*') { precision=va_arg(ap,int);format++; }
            else { precision=0;while(*format>='0' && *format<='9') precision=precision*10+*format++-'0'; } }
        int wide=0; while(*format=='l'||*format=='z') { wide=1;format++; }
        char c=*format++;
        if(c=='%') { emit_char(s,cap,&at,c);continue; }
        if(c=='s') { const char *p=va_arg(ap,const char*);if(!p)p="(null)";
            for(int i=0;p[i] && (precision<0||i<precision);i++) { emit_char(s,cap,&at,p[i]); }
            continue; }
        if(c=='c') { emit_char(s,cap,&at,(char)va_arg(ap,int));continue; }
        uint64_t v; int sign=0;
        if(c=='d'||c=='i') { int64_t t=wide?va_arg(ap,int64_t):va_arg(ap,int);sign=t<0;v=sign?0-(uint64_t)t:(uint64_t)t; }
        else if(c=='p') v=(uintptr_t)va_arg(ap,void*);
        else if(c=='u'||c=='x'||c=='X') v=wide?va_arg(ap,uint64_t):va_arg(ap,unsigned);
        else abort();
        unsigned radix=(c=='x'||c=='X'||c=='p')?16:10;
        char digits[32];unsigned n=0;
        do { unsigned d=v%radix;digits[n++]=(char)(d<10?'0'+d:(c=='X'?'A':'a')+d-10);v/=radix; } while(v);
        if(sign) emit_char(s,cap,&at,'-');
        if(width>256)width=256;
        while(width>n+(unsigned)sign) { emit_char(s,cap,&at,padding);width--; }
        while(n) emit_char(s,cap,&at,digits[--n]);
    }
    if(cap)s[at<cap?at:cap-1]=0;
    return (int)at;
}
int snprintf(char *s,size_t n,const char *f,...) { va_list a;va_start(a,f);int r=vsnprintf(s,n,f,a);va_end(a);return r; }
int printf(const char *f,...) { va_list a;va_start(a,f);int r=os_vprintf(f,a);va_end(a);return r; }

/* Integer masking preserves the complete IEEE payload, including NaNs. */
double copysign(double x,double y) { union {double f;uint64_t u;} a={x},b={y};a.u=(a.u&UINT64_C(0x7fffffffffffffff))|(b.u&UINT64_C(0x8000000000000000));return a.f; }
float copysignf(float x,float y) { union {float f;uint32_t u;} a={x},b={y};a.u=(a.u&0x7fffffff)|(b.u&0x80000000);return a.f; }
double fabs(double x) { return copysign(x,0); }
float fabsf(float x) { return copysignf(x,0); }
double trunc(double x) { union {double f;uint64_t u;} a={x};int e=(int)((a.u>>52)&2047)-1023;if(e<0)a.u&=UINT64_C(0x8000000000000000);else if(e<52)a.u&=~((UINT64_C(1)<<(52-e))-1);return a.f; }
float truncf(float x) { return (float)trunc((double)x); }
double floor(double x) { double t=trunc(x);return t>x?t-1:t; }
double ceil(double x) { double t=trunc(x);return t<x?t+1:t; }
float floorf(float x) { return (float)floor(x); }
float ceilf(float x) { return (float)ceil(x); }
double rint(double x) { double y;__asm__("fldl %1; frndint; fstpl %0":"=m"(y):"m"(x));return y; }
float rintf(float x) { return (float)rint(x); }
double sqrt(double x) { double y;__asm__("sqrtsd %1,%0":"=x"(y):"x"(x));return y; }
float sqrtf(float x) { float y;__asm__("sqrtss %1,%0":"=x"(y):"x"(x));return y; }
int __popcountdi2(uint64_t x) { int n=0;while(x){x&=x-1;n++;}return n; }
