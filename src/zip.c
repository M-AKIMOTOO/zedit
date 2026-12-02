#define _FILE_OFFSET_BITS 64
#define _POSIX_C_SOURCE 200809L
#include "zip.h"
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#endif
static int fail(char *e,size_t n,const char *fmt,...) {
    if(e&&n) {va_list ap;va_start(ap,fmt);vsnprintf(e,n,fmt,ap);va_end(ap);} return 0;
}
static uint16_t u16(const unsigned char *p) {return (uint16_t)(p[0]|p[1]<<8);}
static uint32_t u32(const unsigned char *p) {return (uint32_t)u16(p)|(uint32_t)u16(p+2)<<16;}
static void p16(unsigned char *p,uint16_t v) {p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);}
static void p32(unsigned char *p,uint32_t v) {p16(p,(uint16_t)v);p16(p+2,(uint16_t)(v>>16));}
static char *copy_string(const char *s) {size_t n=strlen(s)+1;char *p=malloc(n);if(p)memcpy(p,s,n);return p;}
#include "crc32_table.h"
static uint32_t extend_crc(uint32_t previous,const unsigned char *p,size_t n) {
    uint32_t c=~previous;
    while(n>=8) {
        c^=u32(p);
        c=crc_table[7][c&255]^crc_table[6][(c>>8)&255]^
          crc_table[5][(c>>16)&255]^crc_table[4][c>>24]^
          crc_table[3][p[4]]^crc_table[2][p[5]]^crc_table[1][p[6]]^crc_table[0][p[7]];
        p+=8;n-=8;
    }
    while(n--)c=crc_table[0][(c^*p++)&255]^(c>>8);
    return ~c;
}
static uint32_t crc32(const unsigned char *p,size_t n) {return extend_crc(0,p,n);}
int ze_utf8(const unsigned char *s,size_t n) {
    size_t i=0;
    while(i<n) {
        while(n-i>=8) {
            uint64_t ascii;memcpy(&ascii,s+i,8);
            if(ascii&UINT64_C(0x8080808080808080))break;
            i+=8;
        }
        if(i==n)return 1;
        uint32_t c=s[i++],min;unsigned more;
        if(c<128)continue;
        if(c>=0xc2&&c<=0xdf) {c&=31;more=1;min=0x80;}
        else if(c>=0xe0&&c<=0xef) {c&=15;more=2;min=0x800;}
        else if(c>=0xf0&&c<=0xf4) {c&=7;more=3;min=0x10000;}
        else return 0;
        if(n-i<more)return 0;
        while(more--) {unsigned b=s[i++];if((b&0xc0)!=0x80)return 0;c=(c<<6)|(b&63);}
        if(c<min||c>0x10ffff||(c>=0xd800&&c<=0xdfff))return 0;
    }
    return 1;
}
#ifdef _WIN32
static wchar_t *wide(const char *s) {
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,s,-1,NULL,0);
    wchar_t *w=n?malloc((size_t)n*sizeof(*w)):NULL;
    if(w)MultiByteToWideChar(CP_UTF8,0,s,-1,w,n);
    return w;
}
static FILE *handle_file(HANDLE h, int flags, const char *mode) {
    if (h == INVALID_HANDLE_VALUE) return NULL;
    int fd = _open_osfhandle((intptr_t)h, flags | _O_BINARY);
    if (fd < 0) { CloseHandle(h); return NULL; }
    FILE *file = _fdopen(fd, mode);
    if (!file) _close(fd);
    return file;
}
#endif

static FILE *open_read(const char *path) {
#ifdef _WIN32
    wchar_t *w = wide(path);
    if (!w) return NULL;
    HANDLE h = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    return handle_file(h, _O_RDONLY, "rb");
#else
    return fopen(path, "rb");
#endif
}

static int file_version(FILE *file, ze_version *v) {
#ifdef _WIN32
    HANDLE h = (HANDLE)_get_osfhandle(_fileno(file));
    BY_HANDLE_FILE_INFORMATION info;
    FILE_BASIC_INFO basic;
    if (!GetFileInformationByHandle(h, &info) ||
        !GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic))) return 0;
    v->device = info.dwVolumeSerialNumber;
    v->inode = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
    v->size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    v->modified = (uint64_t)basic.LastWriteTime.QuadPart;
    v->changed = (uint64_t)basic.ChangeTime.QuadPart;
#else
    struct stat st;
    if (fstat(fileno(file), &st) || !S_ISREG(st.st_mode) || st.st_size < 0) return 0;
    v->device = st.st_dev;
    v->inode = st.st_ino;
    v->size = (uint64_t)st.st_size;
#ifdef __APPLE__
    struct timespec m = st.st_mtimespec, c = st.st_ctimespec;
#else
    struct timespec m = st.st_mtim, c = st.st_ctim;
#endif
    v->modified = (uint64_t)m.tv_sec * UINT64_C(1000000000) + m.tv_nsec;
    v->changed = (uint64_t)c.tv_sec * UINT64_C(1000000000) + c.tv_nsec;
#endif
    return 1;
}

int ze_same_version(const ze_version *a, const ze_version *b) {
    return a->device == b->device && a->inode == b->inode && a->size == b->size &&
           a->modified == b->modified && a->changed == b->changed;
}

struct ze_source {
    FILE *file;
    uint64_t position;
    unsigned char *header;
    size_t capacity;
};

static int read_at(ze_source *s, uint64_t pos, void *out, size_t length) {
    if (!length) return 1;
    if (s->position != pos) {
        if (pos > INT64_MAX) return 0;
#ifdef _WIN32
        if (_fseeki64(s->file, (int64_t)pos, SEEK_SET)) return 0;
#else
        if (fseeko(s->file, (off_t)pos, SEEK_SET)) return 0;
#endif
    }
    if (fread(out, 1, length, s->file) != length) {
        s->position = UINT64_MAX;
        return 0;
    }
    s->position = pos + length;
    return 1;
}

static int checksum_range(ze_source *source, uint64_t pos, uint64_t length, uint32_t *crc) {
    unsigned char chunk[16384];
    while (length) {
        size_t n = length < sizeof(chunk) ? (size_t)length : sizeof(chunk);
        if (!read_at(source, pos, chunk, n)) return 0;
        *crc = extend_crc(*crc, chunk, n);
        pos += n;
        length -= n;
    }
    return 1;
}

/* Local and central records share one growable scratch buffer per open file. */
static unsigned char *header_space(ze_source *s, size_t size) {
    if (size > s->capacity) {
        unsigned char *p = realloc(s->header, size);
        if (!p) return NULL;
        s->header = p;
        s->capacity = size;
    }
    return s->header;
}

static uint64_t u64(const unsigned char *p) {
    return u32(p) | ((uint64_t)u32(p + 4) << 32);
}
static void p64(unsigned char *p, uint64_t v) {
    p32(p, (uint32_t)v);
    p32(p + 4, (uint32_t)(v >> 32));
}

/* RFC 1951, bounded output, canonical Huffman decoding. */
typedef struct {
    ze_source *source;
    uint64_t next, remaining;
    const unsigned char *p, *end;
    uint32_t hold;
    int bits, bad;
    unsigned char input[16384];
} bits;
static int refill(bits *b) {
    size_t n = b->remaining < sizeof(b->input) ? (size_t)b->remaining : sizeof(b->input);
    if (!n || !read_at(b->source, b->next, b->input, n)) return 0;
    b->p = b->input;
    b->end = b->input + n;
    b->next += n;
    b->remaining -= n;
    return 1;
}
static unsigned take(bits *b,int n) {
    while(b->bits<n) {
        if(b->p==b->end && !refill(b)) {b->bad=1;return 0;}
        b->hold|=(uint32_t)*b->p++<<b->bits;b->bits+=8;
    }
    unsigned v=b->hold&((1u<<n)-1);b->hold>>=n;b->bits-=n;return v;
}
typedef struct {unsigned short count[16],symbol[288],fast[512];} huff;
static int tree(huff *h,const unsigned char *length,unsigned n) {
    unsigned off[16]={0};int left=1;memset(h,0,sizeof(*h));
    for(unsigned i=0;i<n;i++) {if(length[i]>15)return 0;h->count[length[i]]++;}
    for(int i=1;i<=15;i++) {left=left*2-h->count[i];if(left<0)return 0;}
    for(int i=1;i<15;i++)off[i+1]=off[i]+h->count[i];
    for(unsigned i=0;i<n;i++)if(length[i])h->symbol[off[length[i]]++]=(unsigned short)i;
    unsigned next[16]={0};
    for(int i=2;i<=15;i++)next[i]=(next[i-1]+h->count[i-1])<<1;
    for(unsigned i=0;i<n;i++) {
        unsigned len=length[i];if(!len)continue;
        unsigned canonical=next[len]++;
        if(len>9)continue;
        unsigned reverse=0;
        for(unsigned bit=0;bit<len;bit++){reverse=(reverse<<1)|(canonical&1);canonical>>=1;}
        for(unsigned j=reverse;j<512;j+=1u<<len)h->fast[j]=(unsigned short)((len<<9)|i);
    }
    return 1;
}
static int decode(bits *b,const huff *h) {
    while(b->bits<9 && (b->p!=b->end || refill(b))){b->hold|=(uint32_t)*b->p++<<b->bits;b->bits+=8;}
    unsigned entry=h->fast[b->hold&511],len=entry>>9;
    if(len&&b->bits>=(int)len){b->hold>>=len;b->bits-=(int)len;return (int)(entry&511);}
    unsigned code=0,first=0,index=0;
    for(int len=1;len<=15;len++) {
        code|=take(b,1);unsigned count=h->count[len];if(b->bad)return -1;
        if(code>=first&&code-first<count)return h->symbol[index+code-first];
        index+=count;first=(first+count)<<1;code<<=1;
    }
    b->bad=1;return -1;
}
static int inflate_raw(ze_source *source,uint64_t pos_in,uint64_t ni,unsigned char *out,size_t no) {
    static const unsigned short lb[29]={3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const unsigned char le[29]={0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const unsigned short db[30]={1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const unsigned char de[30]={0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    static const unsigned char order[19]={16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
    bits b;
    b.source=source;b.next=pos_in;b.remaining=ni;b.p=b.end=b.input;
    b.hold=0;b.bits=0;b.bad=0;size_t pos=0;unsigned final;
    do {
        final=take(&b,1);unsigned type=take(&b,2);
        if(b.bad||type==3)return 0;
        if(type==0) {
            unsigned padding=(unsigned)b.bits&7u;b.hold>>=padding;b.bits-=(int)padding;
            unsigned n=take(&b,16),inv=take(&b,16);
            if(b.bad||(n^inv)!=65535||n>no-pos)return 0;
            while (n) {
                if (b.p == b.end && !refill(&b)) return 0;
                size_t chunk = (size_t)(b.end - b.p);
                if (chunk > n) chunk = n;
                memcpy(out + pos, b.p, chunk);
                b.p += chunk; pos += chunk; n -= (unsigned)chunk;
            }
            continue;
        }
        huff lit,dist;unsigned char lengths[320]={0};
        if(type==1) {
            for(int i=0;i<288;i++)lengths[i]=(unsigned char)(i<144?8:i<256?9:i<280?7:8);
            if(!tree(&lit,lengths,288))return 0;
            memset(lengths,5,32);if(!tree(&dist,lengths,32))return 0;
        } else {
            unsigned nl=take(&b,5)+257,nd=take(&b,5)+1,nc=take(&b,4)+4;
            if(b.bad||nl>286||nd>32)return 0;
            unsigned char cl[19]={0};
            for(unsigned i=0;i<nc;i++)cl[order[i]]=(unsigned char)take(&b,3);
            huff ct;if(b.bad||!tree(&ct,cl,19))return 0;
            for(unsigned i=0;i<nl+nd;) {
                int v=decode(&b,&ct);if(v<0)return 0;
                if(v<16)lengths[i++]=(unsigned char)v;
                else {
                    unsigned repeat,value=0;
                    if(v==16) {if(!i)return 0;value=lengths[i-1];repeat=take(&b,2)+3;}
                    else if(v==17)repeat=take(&b,3)+3;
                    else repeat=take(&b,7)+11;
                    if(b.bad||repeat>nl+nd-i)return 0;
                    while(repeat--)lengths[i++]=(unsigned char)value;
                }
            }
            if(!lengths[256]||!tree(&lit,lengths,nl)||!tree(&dist,lengths+nl,nd))return 0;
        }
        for(;;) {
            int s=decode(&b,&lit);if(s<0)return 0;
            if(s<256) {if(pos==no)return 0;out[pos++]=(unsigned char)s;}
            else if(s==256)break;
            else {
                if(s>285)return 0;
                size_t len=lb[s-257]+take(&b,le[s-257]);int d=decode(&b,&dist);
                if(d<0||d>=30)return 0;
                size_t distance=db[d]+take(&b,de[d]);
                if(b.bad||distance>pos||len>no-pos)return 0;
                if(distance>=len){memcpy(out+pos,out+pos-distance,len);pos+=len;}
                else if(distance==1){memset(out+pos,out[pos-1],len);pos+=len;}
                else if(len<32) {
                    while(len--) {out[pos]=out[pos-distance];pos++;}
                } else {
                    unsigned char *match=out+pos;
                    memcpy(match,match-distance,distance);
                    size_t copied=distance;
                    while(copied<len) {
                        size_t chunk=len-copied<copied?len-copied:copied;
                        memcpy(match+copied,match,chunk);
                        copied+=chunk;
                    }
                    pos+=len;
                }
            }
        }
    } while(!final);
    return !b.bad&&pos==no;
}
/* UTF-8 names, with CP437 fallback. Raw filename bytes are always retained. */
static char *display_name(const unsigned char *p,size_t n,unsigned char **raw) {
    static const uint16_t cp[128]={
    0xc7,0xfc,0xe9,0xe2,0xe4,0xe0,0xe5,0xe7,0xea,0xeb,0xe8,0xef,0xee,0xec,0xc4,0xc5,
    0xc9,0xe6,0xc6,0xf4,0xf6,0xf2,0xfb,0xf9,0xff,0xd6,0xdc,0xa2,0xa3,0xa5,0x20a7,0x192,
    0xe1,0xed,0xf3,0xfa,0xf1,0xd1,0xaa,0xba,0xbf,0x2310,0xac,0xbd,0xbc,0xa1,0xab,0xbb,
    0x2591,0x2592,0x2593,0x2502,0x2524,0x2561,0x2562,0x2556,0x2555,0x2563,0x2551,0x2557,0x255d,0x255c,0x255b,0x2510,
    0x2514,0x2534,0x252c,0x251c,0x2500,0x253c,0x255e,0x255f,0x255a,0x2554,0x2569,0x2566,0x2560,0x2550,0x256c,0x2567,
    0x2568,0x2564,0x2565,0x2559,0x2558,0x2552,0x2553,0x256b,0x256a,0x2518,0x250c,0x2588,0x2584,0x258c,0x2590,0x2580,
    0x3b1,0xdf,0x393,0x3c0,0x3a3,0x3c3,0xb5,0x3c4,0x3a6,0x398,0x3a9,0x3b4,0x221e,0x3c6,0x3b5,0x2229,
    0x2261,0xb1,0x2265,0x2264,0x2320,0x2321,0xf7,0x2248,0xb0,0x2219,0xb7,0x221a,0x207f,0xb2,0x25a0,0xa0};
    if (ze_utf8(p, n)) {
        char *s = malloc(n + 1);
        if (s) { memcpy(s, p, n); s[n] = 0; }
        return s;
    }
    *raw = malloc(n);
    if (!*raw) return NULL;
    memcpy(*raw, p, n);
    char *s=malloc(n*3+1);if(!s)return NULL;
    size_t k=0;
    for(size_t i=0;i<n;i++) {
        unsigned c=p[i]<128?p[i]:cp[p[i]-128];
        if(c<128)s[k++]=(char)(c?c:'?');
        else if(c<2048) {s[k++]=(char)(0xc0|(c>>6));s[k++]=(char)(0x80|(c&63));}
        else {s[k++]=(char)(0xe0|(c>>12));s[k++]=(char)(0x80|((c>>6)&63));s[k++]=(char)(0x80|(c&63));}
    }
    s[k]=0;return s;
}
typedef struct {
    unsigned char *field, *size, *compressed, *offset, *disk;
} zip64_fields;

enum { Z_SIZE = 1, Z_COMPRESSED = 2, Z_OFFSET = 4, Z_DISK = 8 };

static int extra_fields(unsigned char *p, size_t n, unsigned mask, zip64_fields *z) {
    *z = (zip64_fields){0};
    while (n) {
        if (n < 4 || u16(p + 2) > n - 4) return 0;
        size_t length = u16(p + 2);
        if (u16(p) == 1) {
            size_t needed = ((mask & Z_SIZE) != 0) * 8u + ((mask & Z_COMPRESSED) != 0) * 8u +
                            ((mask & Z_OFFSET) != 0) * 8u + ((mask & Z_DISK) != 0) * 4u;
            if (z->field || length < needed) return 0;
            z->field = p;
            unsigned char *v = p + 4;
            if (mask & Z_SIZE) { z->size = v; v += 8; }
            if (mask & Z_COMPRESSED) { z->compressed = v; v += 8; }
            if (mask & Z_OFFSET) { z->offset = v; v += 8; }
            if (mask & Z_DISK) z->disk = v;
        }
        p += 4 + length;
        n -= 4 + length;
    }
    return !mask || z->field;
}

static unsigned size_mask(uint32_t size, uint32_t compressed) {
    return (size == UINT32_MAX ? Z_SIZE : 0) | (compressed == UINT32_MAX ? Z_COMPRESSED : 0);
}

static unsigned central_mask(const unsigned char *h) {
    return size_mask(u32(h + 24), u32(h + 20)) |
           (u32(h + 42) == UINT32_MAX ? Z_OFFSET : 0) | (u16(h + 34) == UINT16_MAX ? Z_DISK : 0);
}

static int read_directory_end(ze_archive *a, uint64_t *count, uint64_t *length) {
    uint64_t size = a->version.size;
    unsigned char end[22];
    if (size < sizeof(end) || !read_at(a->source, size - sizeof(end), end, sizeof(end))) return 0;
    a->eocd = size - sizeof(end);
    if (u32(end) != 0x06054b50 || u16(end + 20)) {
        size_t n = size < 65557 ? (size_t)size : 65557;
        unsigned char *tail = header_space(a->source, n);
        if (!tail || !read_at(a->source, size - n, tail, n)) return 0;
        size_t pos = n - sizeof(end);
        for (;;) {
            if (u32(tail + pos) == 0x06054b50 && u16(tail + pos + 20) == n - pos - 22) break;
            if (!pos) return 0;
            pos--;
        }
        a->eocd = size - n + pos;
        memcpy(end, tail + pos, sizeof(end));
    }
    *count = u16(end + 10);
    *length = u32(end + 12);
    a->central = u32(end + 16);
    a->zip64_end = UINT64_MAX;
    uint64_t boundary = a->eocd;
    unsigned char locator[20];
    if ((a->central + *length != boundary || a->central == UINT32_MAX || *length == UINT32_MAX) &&
        boundary >= sizeof(locator) &&
        read_at(a->source, boundary - sizeof(locator), locator, sizeof(locator)) &&
        u32(locator) == 0x07064b50) {
        uint64_t pos = u64(locator + 8), loc = boundary - sizeof(locator);
        unsigned char z[56];
        if (u32(locator + 4) || u32(locator + 16) != 1 || pos > loc || loc - pos < sizeof(z) ||
            !read_at(a->source, pos, z, sizeof(z)) || u32(z) != 0x06064b50 ||
            u64(z + 4) != loc - pos - 12 || u32(z + 16) || u32(z + 20) ||
            u64(z + 24) != u64(z + 32)) return 0;
        if ((u16(end + 4) && u16(end + 4) != UINT16_MAX) ||
            (u16(end + 6) && u16(end + 6) != UINT16_MAX) ||
            (u16(end + 8) != UINT16_MAX && u16(end + 8) != u64(z + 24)) ||
            (*count != UINT16_MAX && *count != u64(z + 32)) ||
            (*length != UINT32_MAX && *length != u64(z + 40)) ||
            (a->central != UINT32_MAX && a->central != u64(z + 48))) return 0;
        *count = u64(z + 32);
        *length = u64(z + 40);
        a->central = u64(z + 48);
        boundary = a->zip64_end = pos;
    } else if (u16(end + 4) || u16(end + 6) || u16(end + 8) != *count) return 0;
    return a->central <= boundary && *length <= boundary - a->central && *count <= *length / 46;
}

static int read_index(ze_archive *a, char *e, size_t en) {
    uint64_t count, length;
    if (!read_directory_end(a, &count, &length)) goto invalid;
    if (count > INT_MAX || count > SIZE_MAX / sizeof(ze_entry))
        return fail(e, en, "Too many ZIP entries for this editor.");
    a->entries = calloc(count ? (size_t)count : 1, sizeof(*a->entries));
    if (!a->entries) goto memory;
    uint64_t pos = a->central, end = pos + length;
    a->central_size = length;
    a->prefix = pos;
    for (size_t i = 0; i < (size_t)count; i++) {
        unsigned char h[46];
        if (end - pos < sizeof(h) || !read_at(a->source, pos, h, sizeof(h)) ||
            u32(h) != 0x02014b50) goto invalid;
        uint16_t nl = u16(h + 28), el = u16(h + 30);
        size_t record = sizeof(h) + nl + el + u16(h + 32);
        if (record > end - pos) goto invalid;
        size_t variable = record - sizeof(h);
        unsigned char *name = header_space(a->source, variable + 1);
        if (!name) goto memory;
        if (!read_at(a->source, pos + sizeof(h), name, variable) || memchr(name, 0, nl)) goto invalid;
        a->directory_crc = extend_crc(a->directory_crc, h, sizeof(h));
        a->directory_crc = extend_crc(a->directory_crc, name, variable);
        zip64_fields z;
        if (!extra_fields(name + nl, el, central_mask(h), &z) ||
            (z.disk ? u32(z.disk) : u16(h + 34))) goto invalid;
        ze_entry *f = &a->entries[i];
        f->local = z.offset ? u64(z.offset) : u32(h + 42);
        f->size = z.size ? u64(z.size) : u32(h + 24);
        f->compressed_size = z.compressed ? u64(z.compressed) : u32(h + 20);
        if (f->local > a->central || a->central - f->local < 30u + nl ||
            f->compressed_size > a->central - f->local - 30 - nl) goto invalid;
        a->count = i + 1;
        f->wide_sizes = z.size || z.compressed;
        f->name = display_name(name, nl, &f->raw_name);
        if (!f->name) goto memory;
        f->name_size = nl;
        f->directory = nl && name[nl - 1] == '/';
        f->flags = u16(h + 8);
        f->method = u16(h + 10);
        f->crc = u32(h + 16);
        f->central = pos;
        f->central_size = (uint32_t)record;
        if (f->local < a->prefix) a->prefix = f->local;
        pos += record;
    }
    if (pos != end || !checksum_range(a->source, a->eocd, a->version.size - a->eocd, &a->directory_crc)) goto invalid;
    return 1;
memory:
    return fail(e, en, "Out of memory.");
invalid:
    return fail(e, en, "Invalid or unsupported ZIP structure (single-disk ZIP required).");
}

ze_archive *ze_open(const char *path, char *e, size_t en) {
    ze_archive *a = calloc(1, sizeof(*a));
    if (!a || !(a->source = calloc(1, sizeof(*a->source))) || !(a->path = copy_string(path))) {
        fail(e, en, "Out of memory.");
    } else if (!(a->source->file = open_read(path))) {
#ifdef _WIN32
        fail(e, en, "Cannot open ZIP (Windows error %lu).", (unsigned long)GetLastError());
#else
        fail(e, en, "Cannot open ZIP: %s", strerror(errno));
#endif
    } else if (!file_version(a->source->file, &a->version)) {
        fail(e, en, "Cannot read ZIP file information.");
    } else if (read_index(a, e, en)) {
        ze_version after;
        if (file_version(a->source->file, &after) && ze_same_version(&a->version, &after)) return a;
        fail(e, en, "The source ZIP changed while opening.");
    }
    ze_close(a);
    return NULL;
}

void ze_close(ze_archive *a) {
    if (!a) return;
    for (size_t i = 0; i < a->count; i++) {
        free(a->entries[i].name);
        free(a->entries[i].raw_name);
        free(a->entries[i].replacement);
    }
    if (a->source) {
        if (a->source->file) fclose(a->source->file);
        free(a->source->header);
        free(a->source);
    }
    free(a->entries);
    free(a->path);
    free(a);
}

/* A Windows replace can require releasing the destination handle. A failed save
   can reopen the original for a retry, checking its identity before doing any I/O. */
static int ensure_source(ze_archive *a, char *e, size_t en) {
    if (a->source->file) return 1;
    FILE *file = open_read(a->path);
    ze_version current;
    if (!file || !file_version(file, &current) || !ze_same_version(&a->version, &current)) {
        if (file) fclose(file);
        return fail(e, en, "The source ZIP changed outside zedit. Reopen it before saving.");
    }
    a->source->file = file;
    a->source->position = 0;
    return 1;
}

typedef struct {
    size_t header, descriptor;
    uint64_t data;
    zip64_fields z;
} local_info;

static int descriptor_matches(const unsigned char *p, const ze_entry *f, int wide_sizes) {
    if (u32(p) != f->crc) return 0;
    if (wide_sizes) return u64(p + 4) == f->compressed_size && u64(p + 12) == f->size;
    return u32(p + 4) == f->compressed_size && u32(p + 8) == f->size;
}

/* Defer local headers until their member is read or copied. */
static int read_local(ze_archive *a, const ze_entry *f, local_info *info, char *e, size_t en) {
    unsigned char fixed[30];
    if (!ensure_source(a, e, en)) return 0;
    if (!read_at(a->source, f->local, fixed, sizeof(fixed)) || u32(fixed) != 0x04034b50 ||
        u16(fixed + 6) != f->flags || u16(fixed + 8) != f->method ||
        u16(fixed + 26) != f->name_size) goto invalid;
    size_t extra = u16(fixed + 28);
    info->header = sizeof(fixed) + f->name_size + extra;
    if (info->header > a->central - f->local) goto invalid;
    info->data = f->local + info->header;
    if (f->compressed_size > a->central - info->data) goto invalid;
    unsigned char *h = header_space(a->source, info->header);
    if (!h) return fail(e, en, "Out of memory.");
    memcpy(h, fixed, sizeof(fixed));
    if (!read_at(a->source, f->local + 30, h + 30, info->header - 30) ||
        memcmp(h + 30, f->raw_name ? f->raw_name : (const unsigned char *)f->name, f->name_size) ||
        !extra_fields(h + 30 + f->name_size, extra, size_mask(u32(h + 22), u32(h + 18)), &info->z))
        goto invalid;
    info->descriptor = 0;
    if (f->flags & 8) {
        unsigned char dd[24];
        uint64_t pos = info->data + f->compressed_size, available = a->central - pos;
        size_t n = available < sizeof(dd) ? (size_t)available : sizeof(dd);
        int wide_sizes = info->z.field != NULL || f->wide_sizes || f->size >= UINT32_MAX || f->compressed_size >= UINT32_MAX;
        size_t width = wide_sizes ? 20 : 12;
        if (n < width || !read_at(a->source, pos, dd, n)) goto invalid;
        if (descriptor_matches(dd, f, wide_sizes)) info->descriptor = width;
        else if (n >= width + 4 && u32(dd) == 0x08074b50 && descriptor_matches(dd + 4, f, wide_sizes))
            info->descriptor = width + 4;
        else goto invalid;
    } else if (u32(h + 14) != f->crc ||
               (info->z.size ? u64(info->z.size) : u32(h + 22)) != f->size ||
               (info->z.compressed ? u64(info->z.compressed) : u32(h + 18)) != f->compressed_size) goto invalid;
    return 1;
invalid:
    return fail(e, en, "Invalid local ZIP header or data descriptor.");
}

static int text_entry(const ze_entry *f,char *e,size_t en) {
    if(f->directory)return fail(e,en,"Directory.");
    if(f->flags&1)return fail(e,en,"Encrypted entries cannot be edited.");
    if(f->method!=0&&f->method!=8)return fail(e,en,"Only Store and Deflate text entries can be edited.");
    if(f->size>ZE_TEXT_LIMIT)return fail(e,en,"Text entries are limited to 32 MiB.");
    return 1;
}
/* The caller owns the decoded buffer. Stored text is normalized in that same buffer. */
static unsigned char *original_text(ze_archive *a, ze_entry *f, char *e, size_t en) {
    local_info info;
    if (!read_local(a, f, &info, e, en)) return NULL;
    size_t n = (size_t)f->size;
    unsigned char prefix[4096];
    size_t peek = 0;
    if (f->method == 0) {
        if (f->compressed_size != n) goto damaged;
        if (n >= 65536) {
            peek = sizeof(prefix);
            if (!read_at(a->source, info.data, prefix, peek)) goto damaged;
            if (memchr(prefix, 0, peek)) { fail(e, en, "This entry contains binary data."); return NULL; }
        }
    }
    unsigned char *out = malloc(n + 1);
    if (!out) { fail(e, en, "Out of memory."); return NULL; }
    if (f->method == 0) {
        if (peek) memcpy(out, prefix, peek);
        if (read_at(a->source, info.data + peek, out + peek, n - peek)) return out;
    } else if (inflate_raw(a->source, info.data, f->compressed_size, out, n)) return out;
    free(out);
damaged:
    fail(e, en, "Damaged entry (decompression or CRC failed).");
    return NULL;
}
static int validate_text(ze_entry *f,const unsigned char *data,char *e,size_t en) {
    if(crc32(data,f->size)!=f->crc)return fail(e,en,"Damaged entry (decompression or CRC failed).");
    if(f->loaded)return 1;
    if(!ze_utf8(data,(size_t)f->size))return fail(e,en,"This entry is not UTF-8 text.");
    size_t k=0;
    while(k<f->size) {
        if(f->size-k>=8) {
            uint64_t bytes;
            memcpy(&bytes,data+k,8);
            /* Every byte with bit 5, 6 or 7 set is outside the control range. */
            const uint64_t high=UINT64_C(0x2020202020202020);
            if(((bytes|(bytes>>1)|(bytes>>2))&high)==high) {k+=8;continue;}
        }
        unsigned c=data[k++];
        if(c<32&&c!='\t'&&c!='\n'&&c!='\r'&&c!='\f')
            return fail(e,en,"This entry contains binary data.");
    }
    f->loaded=1;f->bom=f->size>=3&&!memcmp(data,"\xef\xbb\xbf",3);
    for(size_t k=0;k<f->size;k++) {
        if(data[k]=='\r') {f->newline=(k+1<f->size&&data[k+1]=='\n')?1:2;break;}
        if(data[k]=='\n')break;
    }
    return 1;
}
char *ze_text(ze_archive *a,size_t i,char *e,size_t en) {
    if(i>=a->count) {fail(e,en,"No entry selected.");return NULL;}
    ze_entry *f=&a->entries[i];
    if(!text_entry(f,e,en))return NULL;
    unsigned char *scratch=NULL;
    const unsigned char *p=f->dirty?f->replacement:(scratch=original_text(a,f,e,en));
    if(!p||(!f->dirty&&!validate_text(f,p,e,en))) {free(scratch);return NULL;}
    size_t n=f->dirty?f->replacement_size:f->size,k=0,start=f->bom?3:0;
    char *out=scratch?(char *)scratch:malloc(n-start+1);
    if(!out) {fail(e,en,"Out of memory.");return NULL;}
    if(!memchr(p+start,'\r',n-start)) {
        if(!scratch||start)memmove(out,p+start,n-start);
        out[n-start]=0;return out;
    }
    for(size_t j=start;j<n;j++) {
        if(p[j]=='\r') {out[k++]='\n';if(j+1<n&&p[j+1]=='\n')j++;}
        else out[k++]=(char)p[j];
    }
    out[k]=0;return out;
}
int ze_prepare_text(ze_archive *a,size_t i,const char *text,ze_replacement *result,char *e,size_t en) {
    *result=(ze_replacement){0};
    if(i>=a->count)return fail(e,en,"No entry selected.");
    ze_entry *f=&a->entries[i];size_t n=strlen(text),k=0;
    if(!text_entry(f,e,en))return 0;
    if(!f->loaded) {
        unsigned char *original=original_text(a,f,e,en);
        int ok=original&&validate_text(f,original,e,en);
        free(original);
        if(!ok)return 0;
    }
    if(n>ZE_TEXT_LIMIT||!ze_utf8((const unsigned char *)text,n))return fail(e,en,"Invalid or oversized UTF-8 text.");
    size_t capacity=n+(f->bom?3u:0u);
    if(f->newline==1) {
        for(size_t j=0;j<n;j++)capacity+=text[j]=='\n'||(text[j]=='\r'&&(j+1==n||text[j+1]!='\n'));
        if(capacity>ZE_TEXT_LIMIT)return fail(e,en,"Text entries are limited to 32 MiB.");
    }
    unsigned char *out=malloc(capacity?capacity:1);if(!out)return fail(e,en,"Out of memory.");
    if(f->bom) {memcpy(out,"\xef\xbb\xbf",3);k=3;}
    if(!f->newline&&!memchr(text,'\r',n)) {memcpy(out+k,text,n);k+=n;}
    else for(size_t j=0;j<n;j++) {
        unsigned char c=(unsigned char)text[j];
        if(c=='\r') {if(j+1<n&&text[j+1]=='\n')j++;c='\n';}
        if(c=='\n'&&f->newline==1)out[k++]='\r';
        out[k++]=(c=='\n'&&f->newline==2)?'\r':c;
    }
    if(k>ZE_TEXT_LIMIT) {free(out);return fail(e,en,"Text entries are limited to 32 MiB.");}
    int same=0;
    if(k==f->size&&crc32(out,k)==f->crc) {
        unsigned char *p=original_text(a,f,e,en);
        if(!p) {free(out);return 0;}
        same=!memcmp(out,p,k);
        free(p);
    }
    if(!same)*result=(ze_replacement){out,k};
    else free(out);
    return 1;
}

void ze_install_text(ze_archive *a, size_t i, ze_replacement result) {
    ze_entry *f = &a->entries[i];
    if (f->dirty) a->dirty_count--;
    free(f->replacement);
    f->replacement = result.data;
    f->replacement_size = result.size;
    f->dirty = result.data != NULL;
    a->dirty_count += f->dirty;
}

int ze_set_text(ze_archive *a, size_t i, const char *text, char *e, size_t en) {
    ze_replacement result;
    if (!ze_prepare_text(a, i, text, &result, e, en)) return 0;
    ze_install_text(a, i, result);
    return 1;
}
int ze_dirty(const ze_archive *a) { return a && a->dirty_count != 0; }

typedef struct {
    FILE *file;
    uint64_t pos;
    unsigned char chunk[65536];
} writer;

static int put(writer *w, const void *data, size_t n) {
    if (n > INT64_MAX - w->pos || fwrite(data, 1, n, w->file) != n) return 0;
    w->pos += n;
    return 1;
}

static int copy_range(writer *w, ze_source *source, uint64_t pos, uint64_t length) {
    while (length) {
        size_t n = length < sizeof(w->chunk) ? (size_t)length : sizeof(w->chunk);
        if (!read_at(source, pos, w->chunk, n) || !put(w, w->chunk, n)) return 0;
        pos += n;
        length -= n;
    }
    return 1;
}

typedef struct { uint64_t local; uint32_t crc, size; int edited; } saved_entry;

static void set_size(unsigned char *field, unsigned char *large, size_t value) {
    if (large) p64(large, value);
    else p32(field, (uint32_t)value);
}

static int write_member(writer *w, ze_archive *a, const ze_entry *f, ze_replacement edit,
                        saved_entry *saved, char *e, size_t en) {
    local_info info;
    if (!read_local(a, f, &info, e, en)) return 0;
    saved->local = w->pos;
    unsigned char *h = a->source->header;
    if (edit.data) {
        saved->edited = 1;
        saved->size = (uint32_t)edit.size;
        saved->crc = crc32(edit.data, edit.size);
        p16(h + 6, (uint16_t)(f->flags & ~14));
        p16(h + 8, 0);
        p32(h + 14, saved->crc);
        set_size(h + 18, info.z.compressed, edit.size);
        set_size(h + 22, info.z.size, edit.size);
        return put(w, h, info.header) && put(w, edit.data, edit.size);
    }
    return put(w, h, info.header) && copy_range(w, a->source, info.data, f->compressed_size + info.descriptor);
}

static int write_central(writer *w, ze_archive *a, const ze_entry *f, const saved_entry *saved) {
    size_t length = f->central_size;
    unsigned char *h = header_space(a->source, length + 12);
    if (!h || !read_at(a->source, f->central, h, length)) return 0;
    /* Recheck lengths before using a directory record from a live file. */
    size_t nl = u16(h + 28), el = u16(h + 30);
    if (u32(h) != 0x02014b50 || 46 + nl + el + u16(h + 32) != length) return 0;
    unsigned char *extra = h + 46 + nl;
    zip64_fields z;
    if (!extra_fields(extra, el, central_mask(h), &z)) return 0;
    if (saved->edited) {
        p16(h + 8, (uint16_t)(f->flags & ~14));
        p16(h + 10, 0);
        p32(h + 16, saved->crc);
        set_size(h + 20, z.compressed, saved->size);
        set_size(h + 24, z.size, saved->size);
    }
    if (!z.offset && saved->local >= UINT32_MAX) {
        size_t added = z.field ? 8 : 12;
        if (el + added > UINT16_MAX) return 0;
        /* ZIP64 offset follows both sizes and precedes the optional disk number. */
        unsigned char *at = z.field ? z.field + 4 + 8 * (!!z.size + !!z.compressed) : extra + el;
        memmove(at + added, at, (size_t)(h + length - at));
        if (z.field) {
            p16(z.field + 2, (uint16_t)(u16(z.field + 2) + 8));
            z.offset = at;
        } else {
            p16(at, 1);
            p16(at + 2, 8);
            z.offset = at + 4;
        }
        length += added;
        p16(h + 30, (uint16_t)(el + added));
        p32(h + 42, UINT32_MAX);
        if (h[4] < 45) h[4] = 45;
        if (u16(h + 6) < 45) p16(h + 6, 45);
    }
    if (z.offset) p64(z.offset, saved->local);
    else p32(h + 42, (uint32_t)saved->local);
    return put(w, h, length);
}

static int write_end(writer *w, ze_archive *a, uint64_t cd, uint64_t cds) {
    if (a->zip64_end != UINT64_MAX || a->count >= UINT16_MAX || cd >= UINT32_MAX || cds >= UINT32_MAX) {
        uint64_t pos = w->pos, extension = 0;
        unsigned char z[56] = {0}, locator[20] = {0};
        if (a->zip64_end != UINT64_MAX) {
            extension = a->eocd - sizeof(locator) - a->zip64_end - sizeof(z);
            if (!read_at(a->source, a->zip64_end, z, sizeof(z))) return 0;
        } else {
            p32(z, 0x06064b50);
            p64(z + 4, 44);
            p16(z + 12, 45);
            p16(z + 14, 45);
        }
        p64(z + 24, a->count);
        p64(z + 32, a->count);
        p64(z + 40, cds);
        p64(z + 48, cd);
        if (!put(w, z, sizeof(z))) return 0;
        if (extension && !copy_range(w, a->source, a->zip64_end + sizeof(z), extension)) return 0;
        p32(locator, 0x07064b50);
        p64(locator + 8, pos);
        p32(locator + 16, 1);
        if (!put(w, locator, sizeof(locator))) return 0;
    }
    unsigned char end[22];
    if (!read_at(a->source, a->eocd, end, sizeof(end))) return 0;
    uint16_t count = a->count < UINT16_MAX ? (uint16_t)a->count : UINT16_MAX;
    p16(end + 8, count);
    p16(end + 10, count);
    p32(end + 12, cds < UINT32_MAX ? (uint32_t)cds : UINT32_MAX);
    p32(end + 16, cd < UINT32_MAX ? (uint32_t)cd : UINT32_MAX);
    return put(w, end, sizeof(end)) && copy_range(w, a->source, a->eocd + sizeof(end), u16(end + 20));
}

static int write_archive(FILE *file, ze_archive *a, ze_transform transform, void *context, char *e, size_t en) {
    writer w;
    w.file = file;
    w.pos = 0;
    saved_entry *saved = calloc(a->count ? a->count : 1, sizeof(*saved));
    if (!saved) return fail(e, en, "Out of memory.");
    int ok = copy_range(&w, a->source, 0, a->prefix);
    for (size_t i = 0; ok && i < a->count; i++) {
        ze_entry *f = &a->entries[i];
        ze_replacement edit = {f->replacement, f->replacement_size};
        if (transform) {
            edit = (ze_replacement){0};
            ok = transform(a, i, &edit, context, e, en);
        }
        if (ok) ok = write_member(&w, a, f, edit, &saved[i], e, en);
        if (transform) free(edit.data);
    }
    uint64_t cd = w.pos;
    for (size_t i = 0; ok && i < a->count; i++) ok = write_central(&w, a, &a->entries[i], &saved[i]);
    free(saved);
    return ok && write_end(&w, a, cd, w.pos - cd);
}

static int source_unchanged(ze_archive *a, char *e, size_t en) {
    FILE *current = open_read(a->path);
    ze_version version;
    int ok = current && file_version(current, &version) && ze_same_version(&a->version, &version);
    if (ok) {
        ze_source source = {.file=current};
        uint32_t crc = 0;
        ok = checksum_range(&source, a->central, a->central_size, &crc) &&
             checksum_range(&source, a->eocd, a->version.size - a->eocd, &crc) && crc == a->directory_crc;
    }
    if (current) fclose(current);
    return ok || fail(e, en, "The source ZIP changed outside zedit. Reopen it before saving.");
}

static FILE *create_temp(const char *path, char *temp, size_t cap) {
#ifdef _WIN32
    for (unsigned i = 0; i < 100; i++) {
        snprintf(temp, cap, "%s.zedit-%lu-%u.tmp", path, (unsigned long)GetCurrentProcessId(), i);
        wchar_t *w = wide(temp);
        if (!w) break;
        HANDLE h = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD error = GetLastError();
        if (h != INVALID_HANDLE_VALUE) {
            FILE *file = handle_file(h, _O_WRONLY, "wb");
            if (!file) DeleteFileW(w);
            free(w);
            return file;
        }
        free(w);
        if (error != ERROR_FILE_EXISTS) break;
    }
#else
    snprintf(temp, cap, "%s.zedit-XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd >= 0) {
        struct stat st;
        if (stat(path, &st) == 0) fchmod(fd, st.st_mode & 0777);
        FILE *file = fdopen(fd, "wb");
        if (!file) { close(fd); unlink(temp); }
        return file;
    }
#endif
    return NULL;
}

static int install_temp(const char *temp, const char *path) {
#ifdef _WIN32
    wchar_t *from = wide(temp), *to = wide(path);
    int ok = from && to && MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    free(from);
    free(to);
    return ok;
#else
    return rename(temp, path) == 0;
#endif
}

static void remove_temp(const char *temp) {
#ifdef _WIN32
    wchar_t *w = wide(temp);
    if (w) DeleteFileW(w);
    free(w);
#else
    unlink(temp);
#endif
}

static int save(ze_archive *a, const char *path, ze_transform transform, void *context, char *e, size_t en) {
    if (!source_unchanged(a, e, en) || !ensure_source(a, e, en)) return 0;
    if (!transform && !ze_dirty(a) && !strcmp(a->path, path)) return 1;
    size_t cap = strlen(path) + 64;
    char *temp = malloc(cap), *new_path = copy_string(path);
    if (!temp || !new_path) {
        free(temp); free(new_path);
        return fail(e, en, "Out of memory.");
    }
    if (e && en) *e = 0;
    FILE *file = create_temp(path, temp, cap);
    int ok = 0;
    if (file) {
        ok = write_archive(file, a, transform, context, e, en) && fflush(file) == 0;
#ifdef _WIN32
        if (ok) ok = _commit(_fileno(file)) == 0;
#else
        if (ok) ok = fsync(fileno(file)) == 0;
#endif
        if (fclose(file)) ok = 0;
        ze_archive *fresh = ok ? ze_open(temp, e, en) : NULL;
#ifdef _WIN32
        if (fresh) {
            fclose(a->source->file);
            a->source->file = NULL;
        }
#endif
        ok = fresh && source_unchanged(a, e, en) && install_temp(temp, path);
        if (ok) {
            free(fresh->path);
            fresh->path = new_path;
            new_path = NULL;
            /* Renaming may update the inode change time. Keep the open handle to the installed file. */
            file_version(fresh->source->file, &fresh->version);
            ze_archive old = *a;
            *a = *fresh;
            *fresh = old;
        }
        ze_close(fresh);
        if (!ok) remove_temp(temp);
    }
    free(temp);
    free(new_path);
    if (!ok && e && en && !*e) fail(e, en, "Cannot save ZIP. Check file permissions and free space.");
    return ok;
}

int ze_save(ze_archive *a, const char *path, char *e, size_t en) {
    return save(a, path, NULL, NULL, e, en);
}

int ze_rewrite(ze_archive *a, ze_transform transform, void *context, char *e, size_t en) {
    return save(a, a->path, transform, context, e, en);
}
