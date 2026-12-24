/* Guest file system: PS4 mount points mapped onto host directories.
 *   /app0, /hostapp  -> game package root (read-only by convention)
 *   /temp0, /download0, /data, and mounts added by SaveData -> user directory
 * Guest descriptors are small integers in our own table; stdio 0-2 pass through.
 * Paths containing ".." components are rejected rather than normalized.
 *
 * Supports OCTR file-layer features (all host-native C, ARM64-safe):
 *   - BB_ARCHIVE_PATCHES: BBPAK001 .bbpatch overlays (online playlist, item rules, Golden Wumpa odds, mods)
 *   - BB_MOD_FILE_MAP:    BBFILE01 virtual file redirections & directory listing merges (built-in content pack, mods)
 *   - BB_CONTENT_FILES:   track content files served ahead of mods, with optional OCTRENC1 ChaCha20 decryption
 *   - BB_GRAPHICS_TAB_ARCHIVE / BB_GRAPHICS_TAB_SLOT: port's extra updateN.pak (new tracks & game fixes) */
#define _GNU_SOURCE
#include "runtime.h"
#include "runtime_content_crypt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
/* 64-bit sizes and times; directories are never opened as CRT descriptors. */
typedef struct _stat64 HostStat;
#define host_stat(path,s) _stat64(path,s)
#define host_fstat(fd,s) _fstat64(fd,s)
#define host_lseek _lseeki64
#define O_DIRECTORY 0x40000000 /* bbport marker, removed before _open */
#else
typedef struct stat HostStat;
#define host_stat(path,s) stat(path,s)
#define host_fstat(fd,s) fstat(fd,s)
#define host_lseek lseek
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define ERR(n) ((int32_t)(UINT32_C(0x80020000)|(n)))
#define MAX_FILES 1024
#define MAX_MOUNTS 16
#define MAX_ARCHIVE_PATCHES 128
#define MAX_PATCH_RANGES 65536
#define PATCH_RANGE_IN_MEMORY 4096

typedef struct { int64_t sec, nsec; } GuestTimespec;
typedef struct {
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    GuestTimespec atime, mtime, ctime;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t lspare;
    GuestTimespec birthtime;
} GuestStat;
_Static_assert(sizeof(GuestStat)==120,"FreeBSD stat layout");

typedef struct { char *names; size_t count, *offsets; unsigned char *types; } Listing;

/* Archive patches (scripts/archive_patch.py; BB_ARCHIVE_PATCHES lists their files, separated by
 * '|'): a game archive as the game should read it, the archive itself unchanged. Ranges below the
 * archive's size replace those bytes; ranges past it are added after its end (zeros between), and
 * the game sees the archive that much longer. A patch applies only to an archive of the size it was
 * made for. */
typedef struct { uint64_t offset, file_at; uint32_t length; const uint8_t *data; } PatchRange;
typedef struct ArchivePatch {
    char guest[256];
    uint64_t size, virtual_size;
    int count, slot, fd, in_order;
    PatchRange *ranges;
} ArchivePatch;

/* commit: a save file opened for writing is written to a temporary copy (temp), which replaces
 * the file (commit) in one rename when closed: a crash or a kill mid-save leaves the old file.
 * patch: BBPAK001 overlay active on this open file.
 * crypt: OCTRENC1 encrypted content file state (trailer hidden from guest). */
typedef struct {
    int used, host, dirty, save_logged;
    Listing *dir;
    size_t position;
    char path[512];
    char *commit, *temp;
    const ArchivePatch *patch;
    ContentCrypt crypt;
} File;
typedef struct { char guest[64]; char host[512]; } Mount;
static File files[MAX_FILES];
static Mount mounts[MAX_MOUNTS];
static size_t mount_count, opens, reads, writes, missing;
static uint64_t bytes_read;
static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;

static uint64_t le64(const uint8_t *p) { uint64_t v=0; for (int i=7;i>=0;--i) v=(v<<8)|p[i]; return v; }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24; }

static int save_path(const char *p) { return p && !strncmp(p,"/savedata",9); }
static int temp_name(const char *name) {
    size_t n=strlen(name);
    return n>6 && !strcmp(name+n-6,".bbtmp");
}
/* Copies left by a crash (none of them open): removed when their directory is mounted. */
static void remove_stale_temps(const char *dir,int depth) {
    DIR *d=opendir(dir);
    if (!d) return;
    for (struct dirent *e; (e=readdir(d));) {
        if (e->d_name[0]=='.') continue;
        char path[1024];
        if ((size_t)snprintf(path,sizeof(path),"%s/%s",dir,e->d_name)>=sizeof(path)) continue;
        if (temp_name(e->d_name)) {
            int open_now=0;
            for (int i=3;i<MAX_FILES;++i) if (files[i].used && files[i].temp && !strcmp(files[i].temp,path)) open_now=1;
            if (!open_now && !unlink(path)) printf("Runtime: removed %s (a save interrupted earlier; the file it would have replaced is intact)\n",path);
        } else if (depth<4) {
#ifdef _WIN32
            HostStat st; /* MinGW's dirent has no d_type */
            if (!host_stat(path,&st) && S_ISDIR(st.st_mode)) remove_stale_temps(path,depth+1);
#else
            if (e->d_type==DT_DIR) remove_stale_temps(path,depth+1);
#endif
        }
    }
    closedir(d);
}

int runtime_file_mount(const char *guest,const char *host) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        snprintf(mounts[i].host,sizeof(mounts[i].host),"%s",host);
        pthread_mutex_unlock(&lock); return 0;
    }
    if (mount_count==MAX_MOUNTS || strlen(guest)>=64 || strlen(host)>=512) { pthread_mutex_unlock(&lock); return -1; }
    snprintf(mounts[mount_count].guest,64,"%s",guest);
    snprintf(mounts[mount_count].host,512,"%s",host);
    ++mount_count;
    if (save_path(guest)) remove_stale_temps(host,0);
    pthread_mutex_unlock(&lock);
    return 0;
}
void runtime_file_unmount(const char *guest) {
    pthread_mutex_lock(&lock);
    for (size_t i=0;i<mount_count;++i) if (!strcmp(mounts[i].guest,guest)) {
        mounts[i]=mounts[--mount_count]; break;
    }
    pthread_mutex_unlock(&lock);
}
static char user_root[512]="user";
const char *runtime_file_user_dir(void) { return user_root; }
const char *runtime_file_progress_dir(void) {
    const char *dir=getenv("BB_PROGRESS_DIR");
    return dir && *dir ? dir : user_root;
}
void runtime_file_configure(const char *app0,const char *user) {
    char path[600];
    snprintf(user_root,sizeof(user_root),"%s",user);
    runtime_file_mount("/app0",app0);
    runtime_file_mount("/hostapp",app0);
    const char *writable[]={"temp0","download0","data"};
    mkdir(user,0755);
    for (int i=0;i<3;++i) {
        snprintf(path,sizeof(path),"%s/%s",user,writable[i]);
        mkdir(path,0755);
        char guest[32]; snprintf(guest,sizeof(guest),"/%s",writable[i]);
        runtime_file_mount(guest,path);
    }
}

/* ---- Relative path helpers for /app0 & /hostapp overlays ---- */
static int mod_safe_relative(const char *p) {
    if (!p || !*p || p[0]=='/' || p[0]=='\\' || strchr(p,'\\') || strchr(p,':')) return 0;
    for (const char *s=p; *s;) {
        const char *slash=strchr(s,'/');
        size_t len=slash ? (size_t)(slash-s) : strlen(s);
        if (len==0 || (len==1 && s[0]=='.') || (len==2 && s[0]=='.' && s[1]=='.')) return 0;
        if (!slash) break;
        s=slash+1;
    }
    return 1;
}
/* Returns the path relative to /app0 or /hostapp ("" for the root itself), or NULL for other mounts. */
static const char *mod_relative(const char *guest) {
    if (!guest || !*guest) return NULL;
    if (guest[0]!='/') return guest;
    if (!strncmp(guest,"/app0",5)) {
        if (!guest[5]) return "";
        if (guest[5]=='/') { const char *p=guest+6; while (*p=='/') ++p; return p; }
    }
    if (!strncmp(guest,"/hostapp",8)) {
        if (!guest[8]) return "";
        if (guest[8]=='/') { const char *p=guest+9; while (*p=='/') ++p; return p; }
    }
    return NULL;
}

/* ---- BB_MOD_FILE_MAP (BBFILE01): virtual game file overrides without copying the dump ---- */
typedef struct { char *guest, *host; } ModFileEntry;
static ModFileEntry *mod_files;
static uint32_t mod_file_count;
static pthread_once_t mod_files_once=PTHREAD_ONCE_INIT;

static void load_mod_files(void) {
    const char *path=getenv("BB_MOD_FILE_MAP");
    if (!path || !*path) return;
    FILE *f=fopen(path,"rb");
    if (!f) { printf("Runtime: mod file map %s not readable\n",path); return; }
    uint8_t head[12];
    if (fread(head,1,sizeof(head),f)!=sizeof(head) || memcmp(head,"BBFILE01",8)) {
        printf("Runtime: mod file map %s is invalid\n",path);
        fclose(f); return;
    }
    uint32_t count=le32(head+8);
    if (count==0 || count>65536) { fclose(f); return; }
    mod_files=calloc(count,sizeof(*mod_files));
    if (!mod_files) { fclose(f); return; }
    uint32_t loaded=0;
    for (uint32_t i=0;i<count;++i) {
        uint8_t lens[8];
        if (fread(lens,1,8,f)!=8) break;
        uint32_t a=le32(lens), b=le32(lens+4);
        if (!a || a>=1024 || !b || b>=4096) break;
        char *rel=malloc(a+1), *host=malloc(b+1);
        if (!rel || !host) { free(rel); free(host); break; }
        if (fread(rel,1,a,f)!=a || fread(host,1,b,f)!=b) { free(rel); free(host); break; }
        rel[a]=0; host[b]=0;
        if (!mod_safe_relative(rel) || strlen(rel)!=a || strlen(host)!=b) { free(rel); free(host); continue; }
        mod_files[loaded].guest=rel;
        mod_files[loaded].host=host;
        ++loaded;
    }
    fclose(f);
    mod_file_count=loaded;
    if (mod_file_count) printf("Runtime: mod file map loaded (%u file redirection(s))\n",mod_file_count);
}

static int mod_file_translate(const char *guest,char *out,size_t size) {
    const char *relative=mod_relative(guest);
    if (!relative || !*relative) return 0;
    pthread_once(&mod_files_once,load_mod_files);
    for (uint32_t i=0;i<mod_file_count;++i) {
        if (!strcasecmp(relative,mod_files[i].guest)) {
            if ((size_t)snprintf(out,size,"%s",mod_files[i].host)>=size) return -ENAMETOOLONG;
            return 1;
        }
    }
    return 0;
}

/* ---- BB_CONTENT_FILES: port/custom tracks served ahead of mods, with optional OCTRENC1 decrypt ---- */
typedef struct { char *guest, *host; } ContentFile;
static ContentFile *content_files;
static int content_file_count, content_files_missing, content_files_encrypted;
static pthread_once_t content_files_once=PTHREAD_ONCE_INIT;

static void load_content_files(void) {
    const char *list=getenv("BB_CONTENT_FILES");
    if (!list || !*list) return;
    int cap=1;
    for (const char *p=list;*p;++p) cap+=*p=='|';
    char *copy=strdup(list), *save=NULL;
    content_files=calloc((size_t)cap,sizeof(*content_files));
    if (!copy || !content_files) { free(copy); return; }
    for (char *item=strtok_r(copy,"|",&save); item && content_file_count<cap; item=strtok_r(NULL,"|",&save)) {
        char *eq=strchr(item,'=');
        if (!eq || eq==item || !eq[1]) continue;
        *eq=0;
        if (!mod_safe_relative(item)) continue;
        HostStat st;
        if (host_stat(eq+1,&st) || !S_ISREG(st.st_mode)) {
            ++content_files_missing;
            printf("Content: %s is missing (%s)\n",item,eq+1);
            continue;
        }
        int probe=open(eq+1,O_RDONLY|O_BINARY);
        ContentCrypt crypt;
        const int encrypted=probe>=0 ? runtime_content_crypt_probe(probe,(uint64_t)st.st_size,&crypt) : 0;
        if (probe>=0) close(probe);
        if (encrypted<0) {
            ++content_files_missing;
            printf("Content: %s is encrypted and this build cannot read it (no content key, or the file is damaged)\n",item);
            continue;
        }
        if (encrypted>0) ++content_files_encrypted;
        ContentFile *f=&content_files[content_file_count];
        f->guest=strdup(item); f->host=strdup(eq+1);
        if (f->guest && f->host) ++content_file_count;
    }
    free(copy);
    if (content_file_count) printf("Content: %d file(s) of the port's tracks, served before any mod's (%d encrypted)\n",
                                   content_file_count,content_files_encrypted);
}
static int content_host_path(const char *host) {
    pthread_once(&content_files_once,load_content_files);
    for (int i=0;i<content_file_count;++i)
        if (!strcasecmp(host,content_files[i].host)) return 1;
    return 0;
}
static int content_file(const char *guest,char *out,size_t size) {
    const char *relative=mod_relative(guest);
    if (!relative || !*relative) return 0;
    pthread_once(&content_files_once,load_content_files);
    for (int i=0;i<content_file_count;++i)
        if (!strcasecmp(relative,content_files[i].guest)) {
            if ((size_t)snprintf(out,size,"%s",content_files[i].host)>=size) return -ENAMETOOLONG;
            return 1;
        }
    return 0;
}

/* ---- Port extra update archive (BB_GRAPHICS_TAB_ARCHIVE: track lists + fixes) ---- */
int runtime_graphics_tab_ready;
int runtime_port_archive_plain;
static int port_archive_slot, port_archive_served;
static pthread_once_t port_archive_once=PTHREAD_ONCE_INIT;

static int translate_base(const char *buffer,char *out,size_t size) {
    pthread_mutex_lock(&lock);
    size_t best=0; const Mount *m=NULL;
    for (size_t i=0;i<mount_count;++i) {
        size_t n=strlen(mounts[i].guest);
        if (!strncmp(buffer,mounts[i].guest,n) && (buffer[n]=='/' || !buffer[n]) && n>best) { best=n; m=&mounts[i]; }
    }
    int result=0;
    if (!m) result=ENOENT;
    else if ((size_t)snprintf(out,size,"%s%s",m->host,buffer+best)>=size) result=ENAMETOOLONG;
    pthread_mutex_unlock(&lock);
    if (!result) {
        int own=content_file(buffer,out,size);
        if (own<0) result=-own;
        else if (!own) {
            int redirected=mod_file_translate(buffer,out,size);
            if (redirected<0) result=-redirected;
        }
    }
    return result;
}

static void find_port_archive_slot(void) {
    for (int n=3;n<20;++n) {
        char guest[64], out[1024];
        HostStat st;
        snprintf(guest,sizeof(guest),"/app0/archives/update%d.pak",n);
        if (translate_base(guest,out,sizeof(out))) return;
        if (host_stat(out,&st)) { port_archive_slot=n; break; }
    }
    const char *slot=getenv("BB_GRAPHICS_TAB_SLOT");
    int wanted=slot && !strncasecmp(slot,"update",6) ? atoi(slot+6) : 3;
    if (port_archive_slot && port_archive_slot!=wanted)
        printf("Runtime: the port's archive (new tracks) goes as update%d.pak, not update%d.pak: "
               "the update archives before it are a mod's\n",port_archive_slot,wanted);
}

static void graphics_tab_archive(const char *guest,char *out,size_t size) {
    const char *archive=getenv("BB_GRAPHICS_TAB_ARCHIVE");
    if (!archive || !*archive) return;
    if (!(__atomic_load_n(&runtime_graphics_tab_ready,__ATOMIC_ACQUIRE) ||
          __atomic_load_n(&runtime_port_archive_plain,__ATOMIC_ACQUIRE))) {
        /* On macOS ARM64, the tracks-only port archive runs without x86-64 menu hooks. */
        __atomic_store_n(&runtime_port_archive_plain,1,__ATOMIC_RELEASE);
    }
    if (strncasecmp(guest,"/app0/archives/update",21)) return;
    HostStat s;
    if (host_stat(archive,&s)) return;
    pthread_once(&port_archive_once,find_port_archive_slot);
    char name[32];
    snprintf(name,sizeof(name),"update%d.pak",port_archive_slot);
    if (!port_archive_slot || strcasecmp(guest+15,name)) return;
    if ((size_t)snprintf(out,size,"%s",archive)>=size) return;
    if (!__atomic_exchange_n(&port_archive_served,1,__ATOMIC_ACQ_REL))
        printf("Runtime: port tracks archive served from %s (archives/%s)\n",archive,name);
}

int runtime_port_content_ok(void) {
    const char *required=getenv("BB_CONTENT_REQUIRED");
    if (!required || required[0]!='1') return 1;
    pthread_once(&content_files_once,load_content_files);
    return content_file_count>0 && !content_files_missing &&
           __atomic_load_n(&port_archive_served,__ATOMIC_ACQUIRE);
}

/* Resolve a guest path to a host path; returns 0 or a host errno. */
static int translate(const char *guest,char *out,size_t size) {
    if (!guest || !*guest) return ENOENT;
    char buffer[1024];
    if (guest[0]!='/') snprintf(buffer,sizeof(buffer),"/app0/%s",guest);
    else snprintf(buffer,sizeof(buffer),"%s",guest);
    for (const char *p=buffer;(p=strstr(p,".."));p+=2)
        if ((p==buffer || p[-1]=='/') && (p[2]==0 || p[2]=='/')) return EACCES;
    int result=translate_base(buffer,out,size);
    if (!result) graphics_tab_archive(buffer,out,size);
    if (result==ENOENT) fprintf(stderr,"Runtime: no mount for guest path %s\n",guest);
    /* BB_FILE_TRACE=1: every guest path the game opens, stats or checks (mods, missing files). */
    static int trace=-1;
    if (trace<0) { const char *t=getenv("BB_FILE_TRACE"); trace=t && t[0]=='1'; }
    if (trace) printf("File trace: %s -> %s\n",guest,result ? "(no mount)" : out);
    return result;
}
/* The PS4's file system ignores case, and the game asks for lower-case names
 * (adhoc/font/dbgfont14h.ccm): files from mods or dumps made elsewhere keep their own case.
 * After a miss, the host path is matched component by component ignoring case; true when it was
 * corrected (same length: only case differs). Only on misses: no cost for found files. */
static int fix_case(char *path) {
#ifdef _WIN32
    (void)path; return 0; /* the Windows file system ignores case already */
#endif
    if (path[0]!='/') return 0;
    char out[1024]="", trial[1024], part[256];
    const char *p=path;
    while (*p) {
        while (*p=='/') ++p;
        if (!*p) break;
        const char *end=strchr(p,'/');
        size_t len=end ? (size_t)(end-p) : strlen(p);
        if (len>=sizeof(part)) return 0;
        memcpy(part,p,len); part[len]=0;
        if ((size_t)snprintf(trial,sizeof(trial),"%s/%s",out,part)>=sizeof(trial)) return 0;
        if (access(trial,F_OK)) {
            DIR *d=opendir(out[0] ? out : "/");
            if (!d) return 0;
            int found=0;
            for (struct dirent *e;(e=readdir(d));)
                if (!strcasecmp(e->d_name,part)) { snprintf(trial,sizeof(trial),"%s/%s",out,e->d_name); found=1; break; }
            closedir(d);
            if (!found) return 0;
        }
        memcpy(out,trial,strlen(trial)+1);
        p+=len;
    }
    if (!strcmp(out,path) || strlen(out)!=strlen(path)) return 0;
    memcpy(path,out,strlen(out)+1);
    return 1;
}
static int host_flags(int flags) {
    int r;
    switch (flags&3) { case 0: r=O_RDONLY; break; case 1: r=O_WRONLY; break; default: r=O_RDWR; }
    if (flags&0x4) r|=O_NONBLOCK;
    if (flags&0x8) r|=O_APPEND;
    if (flags&0x80) r|=O_SYNC;
    if (flags&0x200) r|=O_CREAT;
    if (flags&0x400) r|=O_TRUNC;
    if (flags&0x800) r|=O_EXCL;
    if (flags&0x20000) r|=O_DIRECTORY;
#ifdef _WIN32
    r|=O_BINARY;
#endif
    return r|O_CLOEXEC;
}
static void free_listing(Listing *l) { if (l) { free(l->names); free(l->offsets); free(l->types); free(l); } }
static void listing_add_virtual(Listing *l,size_t *bytes,const char *relative,const char *entry_path) {
    size_t prefix=strlen(relative);
    const char *p=entry_path;
    if (prefix) {
        if (strncasecmp(p,relative,prefix) || p[prefix]!='/') return;
        p+=prefix+1;
    }
    const char *slash=strchr(p,'/');
    size_t n=slash ? (size_t)(slash-p) : strlen(p);
    if (!n) return;
    for (size_t j=0;j<l->count;++j) {
        if (strlen(l->names+l->offsets[j])==n && !strncasecmp(p,l->names+l->offsets[j],n)) {
            l->types[j]=slash ? 4 : 8;
            return;
        }
    }
    l->offsets=realloc(l->offsets,(l->count+1)*sizeof(size_t));
    l->types=realloc(l->types,l->count+1);
    l->names=realloc(l->names,*bytes+n+1);
    if (!l->offsets || !l->types || !l->names) { fputs("Out of memory listing virtual files\n",stderr); exit(1); }
    l->offsets[l->count]=*bytes;
    l->types[l->count]=slash ? 4 : 8;
    memcpy(l->names+*bytes,p,n);
    l->names[*bytes+n]=0;
    *bytes+=n+1;
    ++l->count;
}
static Listing *list_directory(const char *path,const char *guest) {
    DIR *d=opendir(path);
    if (!d) return NULL;
    Listing *l=calloc(1,sizeof(*l));
    size_t capacity=0,bytes=0,cap_names=0;
    struct dirent *e;
    while (l && (e=readdir(d))) {
        if (temp_name(e->d_name)) continue;
        size_t n=strlen(e->d_name)+1;
        if (l->count==capacity) {
            capacity=capacity ? capacity*2 : 64;
            l->offsets=realloc(l->offsets,capacity*sizeof(size_t));
            l->types=realloc(l->types,capacity);
        }
        if (bytes+n>cap_names) { cap_names=(bytes+n)*2; l->names=realloc(l->names,cap_names); }
        if (!l->offsets || !l->types || !l->names) { fputs("Out of memory listing directory\n",stderr); exit(1); }
        memcpy(l->names+bytes,e->d_name,n);
        l->offsets[l->count]=bytes;
#ifdef _WIN32
        /* MinGW's dirent has no d_type. */
        char child[1100]; HostStat entry;
        snprintf(child,sizeof(child),"%s/%s",path,e->d_name);
        l->types[l->count]=host_stat(child,&entry) ? 0 : S_ISDIR(entry.st_mode) ? 4 : S_ISREG(entry.st_mode) ? 8 : 0;
#else
        unsigned char type=e->d_type;
        if (type==DT_LNK || type==DT_UNKNOWN) {
            struct stat entry;
            if (!fstatat(dirfd(d),e->d_name,&entry,0))
                type=S_ISDIR(entry.st_mode) ? DT_DIR : S_ISREG(entry.st_mode) ? DT_REG : type;
        }
        l->types[l->count]=type==DT_DIR ? 4 : type==DT_REG ? 8 : type==DT_LNK ? 10 : 0;
#endif
        ++l->count; bytes+=n;
    }
    closedir(d);
    const char *relative=mod_relative(guest);
    if (l && relative) {
        pthread_once(&mod_files_once,load_mod_files);
        for (uint32_t i=0;i<mod_file_count;++i) listing_add_virtual(l,&bytes,relative,mod_files[i].guest);
        pthread_once(&content_files_once,load_content_files);
        for (int i=0;i<content_file_count;++i) listing_add_virtual(l,&bytes,relative,content_files[i].guest);
    }
    return l;
}
static void convert_stat(const HostStat *s,GuestStat *g) {
    memset(g,0,sizeof(*g));
    g->dev=(uint32_t)s->st_dev; g->ino=(uint32_t)s->st_ino;
    g->nlink=(uint16_t)s->st_nlink;
    g->size=s->st_size;
#ifdef _WIN32
    /* FreeBSD mode bits: directories rwxr-xr-x, files rw-r--r--. */
    g->mode=(uint16_t)(S_ISDIR(s->st_mode) ? 0040755 : 0100644);
    g->blocks=(s->st_size+511)/512; g->blksize=4096;
    g->atime=(GuestTimespec){s->st_atime,0};
    g->mtime=(GuestTimespec){s->st_mtime,0};
    g->ctime=(GuestTimespec){s->st_ctime,0};
#elif defined(__APPLE__)
    g->mode=(uint16_t)s->st_mode;
    g->blocks=s->st_blocks; g->blksize=(uint32_t)s->st_blksize;
    g->atime=(GuestTimespec){s->st_atimespec.tv_sec,s->st_atimespec.tv_nsec};
    g->mtime=(GuestTimespec){s->st_mtimespec.tv_sec,s->st_mtimespec.tv_nsec};
    g->ctime=(GuestTimespec){s->st_ctimespec.tv_sec,s->st_ctimespec.tv_nsec};
#else
    g->mode=(uint16_t)s->st_mode;
    g->blocks=s->st_blocks; g->blksize=(uint32_t)s->st_blksize;
    g->atime=(GuestTimespec){s->st_atim.tv_sec,s->st_atim.tv_nsec};
    g->mtime=(GuestTimespec){s->st_mtim.tv_sec,s->st_mtim.tv_nsec};
    g->ctime=(GuestTimespec){s->st_ctim.tv_sec,s->st_ctim.tv_nsec};
#endif
    g->birthtime=g->ctime;
}
static File *get(int fd) {
    if (fd<3 || fd>=MAX_FILES || !files[fd].used) return NULL;
    return &files[fd];
}

/* ---- Archive patches (BBPAK001, BB_ARCHIVE_PATCHES) ---- */
static ArchivePatch archive_patches[MAX_ARCHIVE_PATCHES];
static int archive_patch_count;
static pthread_once_t archive_patches_once=PTHREAD_ONCE_INIT;

static int read_exact(int fd,void *buffer,size_t size,uint64_t at) {
    for (size_t done=0; done<size;) {
        ssize_t n=pread(fd,(char *)buffer+done,size-done,(off_t)(at+done));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return 0;
        done+=(size_t)n;
    }
    return 1;
}
static void free_archive_patch(ArchivePatch *p) {
    if (p->ranges) for (int i=0;i<p->count;++i) free((void *)p->ranges[i].data);
    free(p->ranges);
    if (p->fd>=0) close(p->fd);
    memset(p,0,sizeof(*p));
    p->fd=-1;
}
static int parse_archive_patch(int fd,uint64_t len,ArchivePatch *out) {
    uint8_t head[20];
    out->fd=fd;
    if (len<24 || !read_exact(fd,head,sizeof(head),0) || memcmp(head,"BBPAK001",8)) return 0;
    out->size=le64(head+8);
    uint32_t n=le32(head+16);
    uint64_t at=20;
    if (n==0 || n>=sizeof(out->guest) || at+n+4>len || !read_exact(fd,out->guest,n,at)) return 0;
    out->guest[n]=0;
    at+=n;
    uint8_t word[12];
    if (!read_exact(fd,word,4,at)) return 0;
    uint32_t count=le32(word);
    at+=4;
    if (count==0 || count>MAX_PATCH_RANGES) return 0;
    out->ranges=calloc(count,sizeof(PatchRange));
    if (!out->ranges) return 0;
    out->virtual_size=out->size;
    out->in_order=1;
    for (uint32_t i=0;i<count;++i) {
        if (at+12>len || !read_exact(fd,word,12,at)) return 0;
        PatchRange *r=&out->ranges[i];
        r->offset=le64(word);
        r->length=le32(word+8);
        at+=12;
        if (r->length>len-at || r->offset+r->length<r->offset) return 0;
        r->file_at=at;
        if (r->length<=PATCH_RANGE_IN_MEMORY) {
            uint8_t *data=malloc(r->length ? r->length : 1);
            if (!data) return 0;
            r->data=data;
            out->count=(int)i+1;
            if (r->length && !read_exact(fd,data,r->length,at)) return 0;
        }
        at+=r->length;
        if (i && r->offset<out->ranges[i-1].offset+out->ranges[i-1].length) out->in_order=0;
        if (r->offset+r->length>out->virtual_size) out->virtual_size=r->offset+r->length;
    }
    out->count=(int)count;
    return 1;
}
static void load_archive_patches(void) {
    const char *list=getenv("BB_ARCHIVE_PATCHES");
    if (!list || !*list) return;
    char *copy=strdup(list), *save=NULL;
    if (!copy) return;
    for (char *item=strtok_r(copy,"|",&save); item && archive_patch_count<MAX_ARCHIVE_PATCHES; item=strtok_r(NULL,"|",&save)) {
        int fd=open(item,O_RDONLY|O_BINARY|O_CLOEXEC);
        HostStat st;
        if (fd<0 || host_fstat(fd,&st)) {
            printf("Runtime: archive patch %s not readable\n",item);
            if (fd>=0) close(fd);
            continue;
        }
        ArchivePatch *p=&archive_patches[archive_patch_count];
        memset(p,0,sizeof(*p));
        p->fd=-1;
        if (parse_archive_patch(fd,(uint64_t)st.st_size,p)) {
            p->slot=archive_patch_count++;
            printf("Runtime: archive patch for %s (%d ranges, the game sees %llu bytes)\n",p->guest,p->count,
                   (unsigned long long)p->virtual_size);
        } else {
            printf("Runtime: archive patch %s is damaged: not used\n",item);
            free_archive_patch(p);
        }
    }
    free(copy);
}
static const ArchivePatch *archive_patch_for(const char *guest,uint64_t size) {
    pthread_once(&archive_patches_once,load_archive_patches);
    char normalized[512];
    if (guest && guest[0]!='/') {
        snprintf(normalized,sizeof(normalized),"/app0/%s",guest);
        guest=normalized;
    }
    for (int i=0;i<archive_patch_count;++i) {
        const ArchivePatch *p=&archive_patches[i];
        if (strcasecmp(p->guest,guest)) continue;
        if (p->size==size) return p;
        static int warned;
        if (!warned) {
            warned=1;
            printf("Runtime: archive patch for %s not used: the archive changed (%llu bytes, made for %llu)\n",
                   guest,(unsigned long long)size,(unsigned long long)p->size);
        }
    }
    return NULL;
}

/* BB_AUDIO_TRACE=1: sound file opens and failed reads (missing game sounds). */
static int audio_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_AUDIO_TRACE"); v=e && e[0]=='1'; } return v; }
/* BB_SAVE_TRACE=1: every operation on save files (/savedataN). */
static int save_trace(void) { static int v=-1; if (v<0) { const char *e=getenv("BB_SAVE_TRACE"); v=e && e[0]=='1'; } return v; }
/* Game mounts (including linked mod overlays) are read-only. Saves use other mounts. */
static int game_path(const char *p) {
    if (!p || !*p) return 0;
    if (*p!='/') return 1;
    return (!strncmp(p,"/app0",5) && (!p[5] || p[5]=='/')) ||
           (!strncmp(p,"/hostapp",8) && (!p[8] || p[8]=='/'));
}
/* Saves (/savedataN): see File. The copy starts as the old file unless the open truncates. */
static unsigned temp_serial;
static int copy_contents(int from,int to) {
    char buffer[65536];
    for (;;) {
        ssize_t n=read(from,buffer,sizeof(buffer));
        if (n<0 && errno==EINTR) continue;
        if (n<=0) return n<0 ? -1 : 0;
        for (ssize_t done=0; done<n;) {
            ssize_t w=write(to,buffer+done,(size_t)(n-done));
            if (w<0 && errno==EINTR) continue;
            if (w<0) return -1;
            done+=w;
        }
    }
}
/* A save file open for writing is its copy to the operations by path too (the game stats the
 * file it is writing, which may not exist yet: it renames the old one to its backup first). */
static void current_copy(char *path,size_t size,int write) {
    pthread_mutex_lock(&lock);
    for (int i=3;i<MAX_FILES;++i)
        if (files[i].used && files[i].commit && !strcmp(files[i].commit,path)) { snprintf(path,size,"%s",files[i].temp); files[i].dirty|=write; break; }
    pthread_mutex_unlock(&lock);
}
/* Returns the descriptor of the copy, or -(errno). */
static int open_for_commit(const char *path,const char *source,int flags,int mode,char **commit,char **temp) {
    int hf=host_flags(flags);
    struct stat s;
    int exists=!stat(source,&s);
    if (exists && !S_ISREG(s.st_mode)) { int h=open(path,hf,mode ? mode : 0644); return h<0 ? -errno : h; }
    if (exists && (hf&O_CREAT) && (hf&O_EXCL)) return -EEXIST;
    if (!exists && !(hf&O_CREAT)) return -ENOENT;
    size_t n=strlen(path)+32;
    char *t=malloc(n), *c=strdup(path);
    if (!t || !c) { free(t); free(c); return -ENOMEM; }
    snprintf(t,n,"%s.%u.bbtmp",path,__atomic_add_fetch(&temp_serial,1,__ATOMIC_RELAXED));
    int out=open(t,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_BINARY,exists ? (int)(s.st_mode&07777) : mode ? mode : 0644);
    int e=out<0 ? errno : 0;
    if (!e && exists && !(hf&O_TRUNC)) {
        int in=open(source,O_RDONLY|O_CLOEXEC|O_BINARY);
        if (in<0 || copy_contents(in,out)) e=errno ? errno : EIO;
        if (in>=0) close(in);
    }
    if (out>=0) close(out);
    int host=e ? -1 : open(t,hf&~(O_CREAT|O_EXCL|O_TRUNC));
    if (host<0) {
        if (!e) e=errno;
        unlink(t); free(t); free(c);
        return -e;
    }
    *commit=c; *temp=t;
    return host;
}
static void sync_directory(const char *file) {
#ifdef _WIN32
    (void)file; return; /* NTFS: the rename is journaled; directories cannot be opened by the CRT */
#endif
    char dir[1024];
    snprintf(dir,sizeof(dir),"%s",file);
    char *slash=strrchr(dir,'/');
    if (!slash) return;
    *slash=0;
    int d=open(dir,O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (d>=0) { fsync(d); close(d); }
}
static int commit_file(const File *f) {
    if (!f->dirty) { close(f->host); unlink(f->temp); return 0; } /* opened for writing, not written */
    int e=fsync(f->host) ? errno : 0;
    close(f->host);
#ifdef _WIN32
    /* POSIX rename replaces the old save; the CRT's would fail. */
    if (!e && !MoveFileExA(f->temp,f->commit,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) e=compat_errno_from_win32(GetLastError());
#else
    if (!e && rename(f->temp,f->commit)) e=errno;
#endif
    if (e) {
        fprintf(stderr,"Runtime: save file %s not replaced (%s); the old one is kept\n",f->path,strerror(e));
        unlink(f->temp);
        return -e;
    }
    sync_directory(f->commit);
    return 0;
}

static int skip_intro(void) {
    static int v=-1;
    if (v>=0) return v;
    v=0;
    const char *config=getenv("BB_CONFIG");
    FILE *f=config && *config ? fopen(config,"r") : NULL;
    char line[256];
    while (f && fgets(line,sizeof(line),f)) {
        const char *p=line;
        while (*p==' '||*p=='\t') ++p;
        if (!strncmp(p,"skip_intro",10)) {
            p+=10;
            while (*p==' '||*p=='\t') ++p;
            if (*p=='=') { ++p; while (*p==' '||*p=='\t') ++p; v=*p=='1'; }
        }
    }
    if (f) fclose(f);
    return v;
}
static int intro_video(const char *guest) {
    static const char *const names[]={"octane_intro_logo_atvi.bk2","openinglogo.bk2"};
    size_t n=strlen(guest);
    for (size_t i=0;i<sizeof(names)/sizeof(*names);++i) {
        size_t k=strlen(names[i]);
        if (n>=k && !strcasecmp(guest+n-k,names[i]) && (n==k || guest[n-k-1]=='/')) return 1;
    }
    return 0;
}

/* All operations return >=0 or -(host errno); wrappers adapt the convention. */
static int64_t do_open(const char *guest,int flags,int mode) {
    if (intro_video(guest) && skip_intro()) {
        printf("Runtime: open(%s) -> skipped (skip_intro)\n",guest);
        return -ENOENT;
    }
    if (game_path(guest) && (flags & (3|0x8|0x200|0x400|0x800))) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    char *commit=NULL, *temp=NULL, current[1024];
    snprintf(current,sizeof(current),"%s",path);
    if (save_path(guest)) current_copy(current,sizeof(current),0);
#ifdef _WIN32
    /* Windows cannot open a directory as a CRT descriptor: directories are listings only.
     * The file system ignores case, so fix_case is not needed. */
    HostStat s;
    Listing *dir=NULL;
    int host=-1;
    if (!host_stat(current,&s) && S_ISDIR(s.st_mode)) {
        if (flags&3) return -EISDIR;
        if (!(dir=list_directory(current,guest))) return -EACCES;
    } else if (flags&0x20000) {
        e=errno==ENOENT ? ENOENT : ENOTDIR;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
        return -e;
    } else {
        if (save_path(guest) && (flags&3)) {
            host=open_for_commit(path,current,flags,mode,&commit,&temp);
            if (host<0) { errno=-host; host=-1; }
        } else {
            host=open(current,host_flags(flags)&~O_DIRECTORY,_S_IREAD|_S_IWRITE);
        }
        if (save_trace() && save_path(guest))
            printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
        if (host<0) {
            e=errno;
            if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
            return -e;
        }
        if (host_fstat(host,&s)) memset(&s,0,sizeof(s));
    }
#else
    int host;
    if (save_path(guest) && (flags&3)) {
        host=open_for_commit(path,current,flags,mode,&commit,&temp);
        if (host<0) { errno=-host; host=-1; }
    } else {
        host=open(current,host_flags(flags),mode ? mode : 0644);
        if (host<0 && errno==ENOENT && !(flags&0x200) && !save_path(guest) && fix_case(current)) {
            host=open(current,host_flags(flags),mode ? mode : 0644);
            snprintf(path,sizeof(path),"%s",current);
        }
    }
    if (save_trace() && save_path(guest))
        printf("Save trace: open(%s, flags 0x%x) -> host %d%s%s\n",guest,flags,host,temp ? ", copy " : "",temp ? temp : "");
    if (host<0) {
        e=errno;
        if (e==ENOENT) { ++missing; printf("Runtime: open(%s) -> not found\n",guest); }
        return -e;
    }
    struct stat s;
    Listing *dir=NULL;
    if (!fstat(host,&s) && S_ISDIR(s.st_mode)) dir=list_directory(path,guest);
#endif
    ContentCrypt crypt={0};
    if (host>=0 && !dir && !(flags&3) && content_host_path(current)) {
        const int encrypted=runtime_content_crypt_probe(host,(uint64_t)s.st_size,&crypt);
        if (encrypted<0) {
            close(host);
            printf("Runtime: open(%s) -> encrypted, this build cannot read it\n",guest);
            return -EACCES;
        }
        if (encrypted>0) s.st_size=(off_t)crypt.size;
    }
    pthread_mutex_lock(&lock);
    int fd=-1;
    for (int i=3;i<MAX_FILES;++i) if (!files[i].used) { fd=i; break; }
    if (fd<0) {
        pthread_mutex_unlock(&lock); if (host>=0) close(host); free_listing(dir);
        if (temp) unlink(temp);
        free(commit); free(temp); return -EMFILE;
    }
    files[fd]=(File){.used=1,.host=host,.dir=dir,.commit=commit,.temp=temp,.crypt=crypt};
    snprintf(files[fd].path,sizeof(files[fd].path),"%s",guest);
    if (host>=0 && !dir && !(flags&3)) files[fd].patch=archive_patch_for(guest,(uint64_t)s.st_size);
    ++opens;
    pthread_mutex_unlock(&lock);
    if (audio_trace() && strstr(guest,"sound/")) printf("Audio trace: open(%s) -> fd %d, %lld bytes\n",guest,fd,(long long)s.st_size);
    const char *mod_trace=getenv("BB_MOD_TRACE"), *mod_root=getenv("BB_MODS_DIR");
    if (mod_trace && mod_trace[0]=='1' && mod_root) {
        char actual[PATH_MAX],root[PATH_MAX];
        static unsigned traced;
        if (realpath(path,actual) && realpath(mod_root,root)) {
            size_t n=strlen(root);
            if (!strncmp(actual,root,n) && (actual[n]=='/' || actual[n]=='\\') &&
                __atomic_fetch_add(&traced,1,__ATOMIC_RELAXED)<32)
                printf("Mods: open %s -> %s\n",guest,actual);
        }
    }
    if (save_trace() && save_path(guest)) printf("Save trace: open(%s) -> fd %d\n",guest,fd);
    return fd;
}
static int64_t do_close(int fd) {
    if (fd>=0 && fd<3) return 0;
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    if (!f) { pthread_mutex_unlock(&lock); return -EBADF; }
    File closed=*f;
    *f=(File){0};
    pthread_mutex_unlock(&lock);
    free_listing(closed.dir);
    int result=0;
    if (closed.temp) result=commit_file(&closed);
    else if (closed.host>=0) close(closed.host);
    if (save_trace() && save_path(closed.path))
        printf("Save trace: close(fd %d, %s)%s -> %d\n",fd,closed.path,closed.temp ? closed.dirty ? " commit" : " unwritten" : "",result);
    free(closed.commit); free(closed.temp);
    return result;
}
static int host_fd(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    return f ? f->host : -1;
}
static int host_fd_written(int fd) {
    if (fd>=0 && fd<3) return fd;
    File *f=get(fd);
    if (!f) return -1;
    if (!f->dirty && save_trace() && save_path(f->path)) printf("Save trace: first write to fd %d (%s)\n",fd,f->path);
    f->dirty=1;
    return f->host;
}
#ifdef _WIN32
static ssize_t host_read(int h,void *buffer,uint64_t size) { return read(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
static ssize_t host_write(int h,const void *buffer,uint64_t size) { return write(h,buffer,(unsigned)(size>0x7ffff000 ? 0x7ffff000 : size)); }
#else
#define host_read read
#define host_write write
#endif
static void touch_for_write(void *buffer,uint64_t size) {
    if (!size) return;
    uintptr_t p=(uintptr_t)buffer & ~(uintptr_t)4095, end=(uintptr_t)buffer+size;
    for (; p<end; p+=4096) {
        volatile unsigned char *b=(volatile unsigned char *)(p<(uintptr_t)buffer ? (uintptr_t)buffer : p);
        *b=*b;
    }
}
static ssize_t read_retrying(int h,void *buffer,uint64_t size,int64_t offset,int positional) {
    ssize_t n=-1;
    for (int attempt=0; attempt<8; ++attempt) {
        n=positional ? pread(h,buffer,size,offset) : host_read(h,buffer,size);
        if (n>=0 || errno!=EFAULT) break;
        touch_for_write(buffer,size);
    }
    return n;
}
static int64_t crypt_read(const ContentCrypt *c,int h,void *buffer,uint64_t size,int64_t offset) {
    if (offset<0) return -EINVAL;
    if ((uint64_t)offset>=c->size || !size) return 0;
    if (size>c->size-(uint64_t)offset) size=c->size-(uint64_t)offset;
    ssize_t n=read_retrying(h,buffer,size,offset,1);
    if (n<0) return -errno;
    runtime_content_crypt_apply(c,(uint64_t)offset,buffer,(size_t)n);
    return n;
}
static int64_t patched_read(const ArchivePatch *p,const ContentCrypt *c,int h,void *buffer,uint64_t size,int64_t offset) {
    if (offset<0) return -EINVAL;
    uint64_t off=(uint64_t)offset;
    if (off>=p->virtual_size || !size) return 0;
    uint64_t total=size<p->virtual_size-off ? size : p->virtual_size-off;
    uint64_t from_archive=off<p->size ? (total<p->size-off ? total : p->size-off) : 0;
    if (from_archive) {
        int64_t n=c && c->on ? crypt_read(c,h,buffer,from_archive,offset) : (int64_t)read_retrying(h,buffer,from_archive,offset,1);
        if (n<0) return c && c->on ? n : -errno;
        if ((uint64_t)n<from_archive) total=from_archive=(uint64_t)n;
    }
    if (total>from_archive) memset((char *)buffer+from_archive,0,total-from_archive);
    int first=0;
    if (p->in_order) {
        int hi_index=p->count;
        while (first<hi_index) {
            int mid=first+(hi_index-first)/2;
            if (p->ranges[mid].offset+p->ranges[mid].length<=off) first=mid+1; else hi_index=mid;
        }
    }
    for (int i=first;i<p->count;++i) {
        const PatchRange *r=&p->ranges[i];
        if (p->in_order && r->offset>=off+total) break;
        uint64_t lo=r->offset>off ? r->offset : off;
        uint64_t hi=r->offset+r->length<off+total ? r->offset+r->length : off+total;
        if (lo<hi) {
            if (r->data) memcpy((char *)buffer+(lo-off),r->data+(lo-r->offset),(size_t)(hi-lo));
            else if (!read_exact(p->fd,(char *)buffer+(lo-off),(size_t)(hi-lo),r->file_at+(lo-r->offset))) return -EIO;
            static unsigned char seen[MAX_ARCHIVE_PATCHES];
            const int k=p->slot;
            if (k>=0 && k<MAX_ARCHIVE_PATCHES && !seen[k]) {
                seen[k]=1;
                printf("Runtime: archive patch %s in use (range %d, %u bytes at %llu)\n",
                       p->guest,i,r->length,(unsigned long long)r->offset);
            }
        }
    }
    return (int64_t)total;
}
static int64_t do_read(int fd,void *buffer,uint64_t size) {
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    runtime_memory_note_write((uintptr_t)buffer,size);
    touch_for_write(buffer,size);
    File *pf=get(fd);
    if (pf && pf->patch) {
        int64_t at=host_lseek(h,0,SEEK_CUR);
        int64_t got=at<0 ? -errno : patched_read(pf->patch,&pf->crypt,h,buffer,size,at);
        if (got>0) {
            host_lseek(h,at+got,SEEK_SET);
            runtime_memory_note_write((uintptr_t)buffer,(uint64_t)got);
            __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED);
            __atomic_add_fetch(&bytes_read,(uint64_t)got,__ATOMIC_RELAXED);
        }
        return got;
    }
    if (pf && pf->crypt.on) {
        int64_t at=host_lseek(h,0,SEEK_CUR);
        int64_t got=at<0 ? -errno : crypt_read(&pf->crypt,h,buffer,size,at);
        if (got>0) {
            host_lseek(h,at+got,SEEK_SET);
            runtime_memory_note_write((uintptr_t)buffer,(uint64_t)got);
            __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED);
            __atomic_add_fetch(&bytes_read,(uint64_t)got,__ATOMIC_RELAXED);
        }
        return got;
    }
    ssize_t n=read_retrying(h,buffer,size,0,0);
    if (n<0) { if (audio_trace()) printf("Audio trace: read(fd %d, %llu) failed, errno %d\n",fd,(unsigned long long)size,errno); return -errno; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n);
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_pread(int fd,void *buffer,uint64_t size,int64_t offset) {
    int h=host_fd(fd);
    if (h<0) return -EBADF;
    runtime_memory_note_write((uintptr_t)buffer,size);
    touch_for_write(buffer,size);
    File *pf=get(fd);
    if (pf && pf->patch) {
        int64_t got=patched_read(pf->patch,&pf->crypt,h,buffer,size,offset);
        if (got>0) {
            runtime_memory_note_write((uintptr_t)buffer,(uint64_t)got);
            __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED);
            __atomic_add_fetch(&bytes_read,(uint64_t)got,__ATOMIC_RELAXED);
        }
        return got;
    }
    if (pf && pf->crypt.on) {
        int64_t got=crypt_read(&pf->crypt,h,buffer,size,offset);
        if (got>0) {
            runtime_memory_note_write((uintptr_t)buffer,(uint64_t)got);
            __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED);
            __atomic_add_fetch(&bytes_read,(uint64_t)got,__ATOMIC_RELAXED);
        }
        return got;
    }
    ssize_t n=read_retrying(h,buffer,size,offset,1);
    if (n<0) { if (audio_trace()) printf("Audio trace: pread(fd %d, %llu @%lld) failed, errno %d\n",fd,(unsigned long long)size,(long long)offset,errno); return -errno; }
    if (n>0) runtime_memory_note_write((uintptr_t)buffer,(uint64_t)n);
    __atomic_add_fetch(&reads,1,__ATOMIC_RELAXED); __atomic_add_fetch(&bytes_read,(uint64_t)n,__ATOMIC_RELAXED);
    return n;
}
static void touch_for_read(const void *buffer,uint64_t size) {
    if (!size) return;
    uintptr_t p=(uintptr_t)buffer & ~(uintptr_t)4095, end=(uintptr_t)buffer+size;
    for (; p<end; p+=4096)
        (void)*(volatile const unsigned char *)(p<(uintptr_t)buffer ? (uintptr_t)buffer : p);
}
static int64_t do_write(int fd,const void *buffer,uint64_t size) {
    { File *sf=get(fd); if (sf && !sf->save_logged && !strncmp(sf->path,"/savedata",9)) { sf->save_logged=1; printf("Runtime: save write: %s (%llu bytes)\n",sf->path,(unsigned long long)size); } }
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    touch_for_read(buffer,size);
    ssize_t n=host_write(h,buffer,size);
    if (n<0) return -errno;
    __atomic_add_fetch(&writes,1,__ATOMIC_RELAXED);
    return n;
}
static int64_t do_pwrite(int fd,const void *buffer,uint64_t size,int64_t offset) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
    touch_for_read(buffer,size);
    ssize_t n=pwrite(h,buffer,size,offset);
    return n<0 ? -errno : n;
}
static int64_t do_lseek(int fd,int64_t offset,int whence) {
    if (save_trace()) { File *t=get(fd); if (t && save_path(t->path)) printf("Save trace: lseek(fd %d, %lld, %d)\n",fd,(long long)offset,whence); }
    File *f=get(fd);
    if (!f) return -EBADF;
    if (whence<0 || whence>2) return -EINVAL;
    if (f->dir) {
        if (whence==0 && offset>=0) { f->position=(size_t)offset; return offset; }
        return -EINVAL;
    }
    int64_t r=f->patch && whence==2 ? host_lseek(f->host,(int64_t)f->patch->virtual_size+offset,SEEK_SET)
            : f->crypt.on && whence==2 ? host_lseek(f->host,(int64_t)f->crypt.size+offset,SEEK_SET)
                                       : host_lseek(f->host,offset,whence);
    return r<0 ? -errno : r;
}
static int64_t do_fstat(int fd,GuestStat *out) {
    if (save_trace()) { File *t=get(fd); if (t && save_path(t->path)) printf("Save trace: fstat(fd %d)\n",fd); }
    int h=host_fd(fd);
    HostStat s;
#ifdef _WIN32
    if (h<0) {
        File *f=get(fd); char path[1024];
        if (!f || !f->dir) return -EBADF;
        if (!out) return -EFAULT;
        if (translate(f->path,path,sizeof(path)) || host_stat(path,&s)) return -EBADF;
        convert_stat(&s,out); return 0;
    }
#else
    if (h<0) return -EBADF;
#endif
    if (!out) return -EFAULT;
    if (host_fstat(h,&s)) return -errno;
    convert_stat(&s,out);
    File *pf=get(fd);
    if (pf && pf->patch) { out->size=(int64_t)pf->patch->virtual_size; out->blocks=(out->size+511)/512; }
    else if (pf && pf->crypt.on) { out->size=(int64_t)pf->crypt.size; out->blocks=(out->size+511)/512; }
    return 0;
}
static int64_t do_stat(const char *guest,GuestStat *out) {
    char path[1024]; HostStat s;
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    if (save_path(guest)) current_copy(path,sizeof(path),0);
    if (!out) return -EFAULT;
    int r=host_stat(path,&s) ? -errno : 0;
    if (r==-ENOENT && !save_path(guest) && fix_case(path)) r=host_stat(path,&s) ? -errno : 0;
    if (save_trace() && save_path(guest)) printf("Save trace: stat(%s) -> %d, %lld bytes\n",guest,r,r ? -1LL : (long long)s.st_size);
    if (r) return r;
    if (S_ISREG(s.st_mode) && content_host_path(path)) {
        int h=open(path,O_RDONLY|O_BINARY);
        ContentCrypt crypt;
        if (h>=0 && runtime_content_crypt_probe(h,(uint64_t)s.st_size,&crypt)>0) s.st_size=(off_t)crypt.size;
        if (h>=0) close(h);
    }
    convert_stat(&s,out);
    const ArchivePatch *patch=S_ISREG(s.st_mode) ? archive_patch_for(guest,(uint64_t)s.st_size) : NULL;
    if (patch) { out->size=(int64_t)patch->virtual_size; out->blocks=(out->size+511)/512; }
    return 0;
}
static int64_t do_getdents(int fd,char *buffer,uint64_t size,int64_t *basep) {
    pthread_mutex_lock(&lock);
    File *f=get(fd);
    int64_t result=0;
    if (!f) result=-EBADF;
    else if (!f->dir) result=-EINVAL;
    else if (!buffer) result=-EFAULT;
    else if (size<512) result=-EINVAL;
    else {
        if (basep) *basep=(int64_t)f->position;
        uint64_t written=0;
        while (f->position<f->dir->count) {
            const char *name=f->dir->names+f->dir->offsets[f->position];
            size_t n=strlen(name); if (n>255) n=255;
            uint16_t reclen=(uint16_t)((8+n+1+7)&~(size_t)7);
            if (written+reclen>size) break;
            char *p=buffer+written;
            memset(p,0,reclen);
            uint32_t ino=(uint32_t)f->position+1;
            memcpy(p,&ino,4); memcpy(p+4,&reclen,2);
            p[6]=(char)f->dir->types[f->position]; p[7]=(char)n;
            memcpy(p+8,name,n);
            written+=reclen; ++f->position;
        }
        result=(int64_t)written;
    }
    pthread_mutex_unlock(&lock);
    return result;
}
static int64_t path_op(const char *guest,int op,int mode) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    int r= op==0 ? mkdir(path,mode ? mode : 0755) : op==1 ? rmdir(path) : unlink(path);
    r=r ? -errno : 0;
    if (save_trace() && save_path(guest)) printf("Save trace: %s(%s) -> %d\n",op==0 ? "mkdir" : op==1 ? "rmdir" : "unlink",guest,r);
    return r;
}
static int64_t do_rename(const char *from,const char *to) {
    if (game_path(from) || game_path(to)) return -EROFS;
    char a[1024],b[1024];
    int e=translate(from,a,sizeof(a));
    if (!e) e=translate(to,b,sizeof(b));
    if (e) return -e;
#ifdef _WIN32
    int r=MoveFileExA(a,b,MOVEFILE_REPLACE_EXISTING) ? 0 : -compat_errno_from_win32(GetLastError());
#else
    int r=rename(a,b) ? -errno : 0;
#endif
    if (save_trace() && (save_path(from) || save_path(to))) printf("Save trace: rename(%s, %s) -> %d\n",from,to,r);
    return r;
}
static int64_t do_ftruncate(int fd,int64_t length) {
    int h=host_fd_written(fd);
    if (h<0) return -EBADF;
#ifdef _WIN32
    return _chsize_s(h,length) ? -errno : 0;
#else
    return ftruncate(h,length) ? -errno : 0;
#endif
}
static int64_t do_truncate(const char *guest,int64_t length) {
    if (game_path(guest)) return -EROFS;
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    if (save_path(guest)) current_copy(path,sizeof(path),1);
    if (save_trace() && save_path(guest)) printf("Save trace: truncate(%s, %lld)\n",guest,(long long)length);
#ifdef _WIN32
    int h=open(path,O_RDWR|O_BINARY);
    if (h<0) return -errno;
    int r=_chsize_s(h,length) ? -errno : 0;
    close(h);
    return r;
#else
    return truncate(path,length) ? -errno : 0;
#endif
}
static int64_t do_fsync(int fd) { int h=host_fd(fd); if (h<0) return -EBADF; return fsync(h) ? -errno : 0; }
static int64_t do_access(const char *guest,int mode) {
    char path[1024];
    int e=translate(guest,path,sizeof(path));
    if (e) return -e;
    if (save_path(guest)) current_copy(path,sizeof(path),0);
#ifdef _WIN32
    return access(path,mode&6) ? -errno : 0;
#else
    int r=access(path,mode&7) ? -errno : 0;
    if (r==-ENOENT && !save_path(guest) && fix_case(path)) r=access(path,mode&7) ? -errno : 0;
    return r;
#endif
}

/* Convention adapters: sceKernel* -> Orbis error codes, POSIX -> -1 + errno. */
static int64_t sce(int64_t r) { return r<0 ? ERR(runtime_guest_errno((int)-r)) : r; }
static int64_t posix(int64_t r) { if (r<0) { *runtime_errno()=runtime_guest_errno((int)-r); return -1; } return r; }
#define PAIR(name,params,args) \
    static ABI int64_t sce_##name params { return sce(do_##name args); } \
    static ABI int64_t posix_##name params { return posix(do_##name args); }
PAIR(open,(const char *p,int f,int m),(p,f,m))
PAIR(close,(int fd),(fd))
PAIR(read,(int fd,void *b,uint64_t n),(fd,b,n))
PAIR(pread,(int fd,void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(write,(int fd,const void *b,uint64_t n),(fd,b,n))
PAIR(pwrite,(int fd,const void *b,uint64_t n,int64_t o),(fd,b,n,o))
PAIR(lseek,(int fd,int64_t o,int w),(fd,o,w))
PAIR(fstat,(int fd,GuestStat *s),(fd,s))
PAIR(stat,(const char *p,GuestStat *s),(p,s))
PAIR(getdents,(int fd,char *b,uint64_t n,int64_t *base),(fd,b,n,base))
PAIR(rename,(const char *a,const char *b),(a,b))
PAIR(ftruncate,(int fd,int64_t l),(fd,l))
PAIR(truncate,(const char *p,int64_t l),(p,l))
PAIR(fsync,(int fd),(fd))
static ABI int64_t posix_access(const char *p,int m) { return posix(do_access(p,m)); }
static ABI int64_t sce_mkdir(const char *p,int m) { return sce(path_op(p,0,m)); }
static ABI int64_t posix_mkdir(const char *p,int m) { return posix(path_op(p,0,m)); }
static ABI int64_t sce_rmdir(const char *p) { return sce(path_op(p,1,0)); }
static ABI int64_t posix_rmdir(const char *p) { return posix(path_op(p,1,0)); }
static ABI int64_t sce_unlink(const char *p) { return sce(path_op(p,2,0)); }
static ABI int64_t posix_unlink(const char *p) { return posix(path_op(p,2,0)); }
static ABI int64_t sce_getdents_nobase(int fd,char *b,uint64_t n) { int64_t base=0; return sce(do_getdents(fd,b,n,&base)); }
static ABI int32_t sce_check_reachability(const char *p) {
    GuestStat s; return (int32_t)sce(do_stat(p,&s));
}

static const RuntimeExport exports[]={
    {"sceKernelOpen",sce_open}, {"open",posix_open}, {"_open",posix_open},
    {"sceKernelClose",sce_close}, {"close",posix_close}, {"_close",posix_close},
    {"sceKernelRead",sce_read}, {"read",posix_read}, {"_read",posix_read},
    {"sceKernelPread",sce_pread}, {"pread",posix_pread},
    {"sceKernelWrite",sce_write}, {"write",posix_write}, {"_write",posix_write},
    {"sceKernelPwrite",sce_pwrite}, {"pwrite",posix_pwrite},
    {"sceKernelLseek",sce_lseek}, {"lseek",posix_lseek},
    {"sceKernelFstat",sce_fstat}, {"fstat",posix_fstat},
    {"sceKernelStat",sce_stat}, {"stat",posix_stat},
    {"sceKernelGetdirentries",sce_getdents}, {"getdirentries",posix_getdents},
    {"sceKernelGetdents",sce_getdents_nobase},
    {"sceKernelRename",sce_rename}, {"rename",posix_rename},
    {"sceKernelFtruncate",sce_ftruncate}, {"ftruncate",posix_ftruncate},
    {"sceKernelTruncate",sce_truncate}, {"truncate",posix_truncate},
    {"sceKernelFsync",sce_fsync}, {"fsync",posix_fsync},
    {"access",posix_access}, {"sceKernelCheckReachability",sce_check_reachability},
    {"sceKernelMkdir",sce_mkdir}, {"mkdir",posix_mkdir},
    {"sceKernelRmdir",sce_rmdir}, {"rmdir",posix_rmdir},
    {"sceKernelUnlink",sce_unlink}, {"unlink",posix_unlink},
};
uintptr_t runtime_file_resolve(const char *name) { return RUNTIME_LOOKUP(exports,name); }
/* Host-side helpers for other modules (e.g. SaveData, Fios). */
int64_t runtime_file_open(const char *p,int f,int m) { return do_open(p,f,m); }
int64_t runtime_file_close(int fd) { return do_close(fd); }
int64_t runtime_file_read(int fd,void *b,uint64_t n) { return do_read(fd,b,n); }
int64_t runtime_file_pread(int fd,void *b,uint64_t n,int64_t o) { return do_pread(fd,b,n,o); }
int64_t runtime_file_write(int fd,const void *b,uint64_t n) { return do_write(fd,b,n); }
int64_t runtime_file_lseek(int fd,int64_t o,int w) { return do_lseek(fd,o,w); }
int64_t runtime_file_stat(const char *p,void *s) { return do_stat(p,s); }
int64_t runtime_file_fstat(int fd,void *s) { return do_fstat(fd,s); }
int64_t runtime_file_getdents(int fd,char *b,uint64_t n,int64_t *base) { return do_getdents(fd,b,n,base); }
int runtime_file_translate(const char *guest,char *out,size_t size) { return translate(guest,out,size); }
uint64_t runtime_file_bytes_read(void) { return __atomic_load_n(&bytes_read, __ATOMIC_RELAXED); }
void runtime_file_report(void) {
    printf("Runtime: files opened=%zu, reads=%zu (%llu bytes), writes=%zu, not found=%zu\n",
           opens,reads,(unsigned long long)bytes_read,writes,missing);
}
