#include "ps2_runtime.h"
#include "ps2_hle.h"
#include "ps2_capture.h"
#include "ps2_mc_import.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/file.h>
#include <fcntl.h>
#endif

static pthread_mutex_t g_mc_lock = PTHREAD_MUTEX_INITIALIZER;

#define MC_ENTRIES 256
#define MC_BYTES (8u*1024u*1024u)
#define MC_HANDLES 32
typedef struct { char path[256]; u8 info[64]; u8 *data; u32 size; } mc_entry;
typedef struct {
    mc_entry e[MC_ENTRIES];
    int loaded, failed, formatted, dirty, cursor;
    char cwd[256], pattern[256], file[1024];
} mc_card;
static mc_card cards[2];
static struct { int used, card, entry; u32 pos, mode; } handles[MC_HANDLES];
static const char magic[8] = "AC5MC01";
static u16 rd16(const u8 *p) { return p[0] | ((u16)p[1]<<8); }
static void wr16(u8 *p, u16 n) { p[0]=(u8)n; p[1]=(u8)(n>>8); }
static void wr32(u8 *p, u32 n) { for(int i=0;i<4;i++) p[i]=(u8)(n>>(8*i)); }
static u32 rd32(const u8 *p) { return (u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16)|((u32)p[3]<<24); }
static int directory(const mc_entry *e) { return (rd16(e->info+20)&32)!=0; }
static void stamp(u8 *p) {
    time_t now=time(NULL); struct tm *t=localtime(&now);
    memset(p,0,8); if(!t) return;
    p[1]=t->tm_sec; p[2]=t->tm_min; p[3]=t->tm_hour;
    p[4]=t->tm_mday; p[5]=t->tm_mon+1; wr16(p+6,(u16)(t->tm_year+1900));
}
static int find(mc_card *c,const char *path) {
    for(int i=0;i<MC_ENTRIES;i++) if(c->e[i].path[0]&&!strcmp(c->e[i].path,path)) return i;
    return -1;
}
static u32 used_clusters(mc_card *c) {
    u32 n=16;
    for(int i=0;i<MC_ENTRIES;i++) if(c->e[i].path[0]) n+=1+(c->e[i].size+1023)/1024;
    return n;
}
static void clear_card(mc_card *c) {
    for(int i=0;i<MC_ENTRIES;i++) { free(c->e[i].data); memset(&c->e[i],0,sizeof(c->e[i])); }
    strcpy(c->cwd,"/"); c->cursor=0; c->pattern[0]=0; c->dirty=1;
}
static void make_entry(mc_entry *e,const char *p,int dir) {
    memset(e,0,sizeof(*e)); strcpy(e->path,p);
    wr16(e->info+20,dir?0x8027:0x8097);
    stamp(e->info); memcpy(e->info+8,e->info,8);
}
static int commit(mc_card *c) {
    if(c->failed) return -5;
    if(!c->dirty) return 0;
    char temp[1060]; snprintf(temp,sizeof temp,"%s.tmp",c->file);
    FILE *f=fopen(temp,"wb"); if(!f) return -5;
    u8 h[16]={0}; memcpy(h,magic,8);
    u32 count=0; for(int i=0;i<MC_ENTRIES;i++) count+=c->e[i].path[0]!=0;
    wr32(h+8,count); wr32(h+12,c->formatted);
    int ok=fwrite(h,1,16,f)==16;
    for(int i=0;i<MC_ENTRIES&&ok;i++) if(c->e[i].path[0]) {
        mc_entry *e=&c->e[i]; wr32(e->info+16,e->size);
        ok=fwrite(e->path,1,256,f)==256 && fwrite(e->info,1,64,f)==64;
        if(ok&&e->size) ok=fwrite(e->data,1,e->size,f)==e->size;
    }
    if(fflush(f)) ok=0;
#ifdef _WIN32
    if(ok&&_commit(_fileno(f))) ok=0;
#else
    if(ok&&fsync(fileno(f))) ok=0;
#endif
    if(fclose(f)) ok=0;
#ifdef _WIN32
    if(ok&&!MoveFileExA(temp,c->file,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)) ok=0;
#else
    if(ok&&rename(temp,c->file)) ok=0;
#endif
    if(!ok) { ps2_log("memcard: could not commit '%s'; previous card preserved",c->file); return -5; }
    c->dirty=0; return 0;
}
static int load_card(int port) {
    mc_card *c=&cards[port];
    if(c->loaded) return c->failed?-5:0;
    c->loaded=1; strcpy(c->cwd,"/");
    const char *root=getenv("PS2_SAVE_DIR"); if(!root||!*root) root="saves";
    if(strlen(root)>900) { c->failed=1; return -5; }
    ps2_mkdir_p(root);
    snprintf(c->file,sizeof c->file,"%s/card%d.ps2mc",root,port);
    char lockpath[1060]; snprintf(lockpath,sizeof lockpath,"%s.lock",c->file);
#ifdef _WIN32
    HANDLE lock=CreateFileA(lockpath,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL);
    if(lock==INVALID_HANDLE_VALUE) { c->failed=1; return -5; }
#else
    int lock=open(lockpath,O_CREAT|O_RDWR,0600);
    if(lock<0||flock(lock,LOCK_EX|LOCK_NB)) { if(lock>=0) close(lock); c->failed=1; return -5; }
#endif
    FILE *f=fopen(c->file,"rb");
    if(!f) {
        if(errno!=ENOENT) { c->failed=1; return -5; }
        c->formatted=1; make_entry(&c->e[0],"/",1); c->dirty=1;
        if(commit(c)) { c->failed=1; return -5; }
        ps2_log("memcard: created '%s'",c->file); return 0;
    }
    u8 h[16]; int ok=fread(h,1,16,f)==16&&!memcmp(h,magic,8);
    u32 count=ok?rd32(h+8):0, total=0;
    if(!ok||count>MC_ENTRIES||rd32(h+12)>1) ok=0;
    if(ok) c->formatted=rd32(h+12);
    for(u32 i=0;i<count&&ok;i++) {
        mc_entry *e=&c->e[i];
        ok=fread(e->path,1,256,f)==256&&fread(e->info,1,64,f)==64;
        if(!ok||!memchr(e->path,0,256)||e->path[0]!='/') { ok=0; break; }
        for(u32 j=0;j<i;j++) if(!strcmp(c->e[j].path,e->path)) ok=0;
        e->size=rd32(e->info+16);
        if(e->size>MC_BYTES-total||(directory(e)&&e->size)) { ok=0; break; }
        total+=e->size;
        if(e->size) { e->data=malloc(e->size); if(!e->data||fread(e->data,1,e->size,f)!=e->size) ok=0; }
    }
    if(fgetc(f)!=EOF||ferror(f)) ok=0;
    fclose(f);
    int rootidx=find(c,"/");
    if(c->formatted&&(rootidx<0||!directory(&c->e[rootidx]))) ok=0;
    if(!ok||used_clusters(c)>8192) {
        clear_card(c); c->failed=1;
        ps2_log("memcard: invalid card '%s'; refusing to overwrite it",c->file); return -5;
    }
    ps2_log("memcard: loaded '%s'",c->file); return 0;
}
static int ram_ok(u32 a,u32 n) { a&=0x1fffffff; return a<PS2_RAM_SIZE&&n<=PS2_RAM_SIZE-a; }
static void to_guest(u32 a,const void *data,u32 n) { const u8 *p=data; for(u32 i=0;i<n;i++) ps2_w8(a+i,p[i]); }
static void from_guest(void *data,u32 a,u32 n) { u8 *p=data; for(u32 i=0;i<n;i++) p[i]=ps2_r8(a+i); }
static int path_name(mc_card *c,u32 a,char *out) {
    char in[1024],joined[1280]; unsigned i;
    for(i=0;i<sizeof(in)-1;i++) { in[i]=(char)ps2_r8(a+i); if(!in[i]) break; }
    if(i==sizeof(in)-1) return -5;
    snprintf(joined,sizeof joined,"%s%s%s",in[0]=='/'?"":c->cwd,in[0]=='/'?"":"/",in);
    strcpy(out,"/"); char *p=joined;
    while(*p) {
        while(*p=='/'||*p=='\\') p++;
        if(!*p) break;
        char part[33]; unsigned n=0;
        while(*p&&*p!='/'&&*p!='\\') { if(n==32) return -5; part[n++]=*p++; }
        part[n]=0;
        if(!strcmp(part,".")) continue;
        if(!strcmp(part,"..")) { char *q=strrchr(out,'/'); if(q!=out) *q=0; else out[1]=0; continue; }
        if(strchr(part,':')||strlen(out)+n+2>=256) return -5;
        if(strcmp(out,"/")) strcat(out,"/");
        strcat(out,part);
    }
    return 0;
}
static int parent(mc_card *c,const char *path) {
    char p[256]; strcpy(p,path); char *q=strrchr(p,'/'); if(q==p) p[1]=0; else *q=0;
    int i=find(c,p); return i>=0&&directory(&c->e[i]);
}
static int child(const char *dir,const char *p) {
    size_t n=strlen(dir); return strcmp(dir,"/")? !strncmp(dir,p,n)&&p[n]=='/' : p[0]=='/'&&p[1];
}
static int match(const char *pat,const char *s) {
    const char *star=NULL,*retry=NULL;
    while(*s) {
        if(*pat=='?'||*pat==*s) { pat++;s++; }
        else if(*pat=='*') { star=pat++;retry=s; }
        else if(star) { pat=star+1;s=++retry; }
        else return 0;
    }
    while(*pat=='*') pat++;
    return !*pat;
}
static int entry_open(int port,int e) {
    for(int i=0;i<MC_HANDLES;i++) if(handles[i].used&&handles[i].card==port&&handles[i].entry==e) return 1;
    return 0;
}
static int operation(u32 f,u32 s,int ssize) {
    int named=f==2||f==12||f==13||f==14||f==15||f==18;
    if(ssize<(named?1044:48)||!ram_ok(s,(u32)ssize)) return -5;
    int port=(int)ps2_r32(s+(named?0:4)), slot=(int)ps2_r32(s+(named?4:8));
    u32 fd=ps2_r32(s);
    if(f==3||f==4||f==5||f==6||f==10) {
        if(fd>=MC_HANDLES||!handles[fd].used) return -5;
        port=handles[fd].card; slot=0;
    }
    if(f==20) return 0;
    if(f==21) return port>=0&&port<2?1:-5;
    if(port<0||port>1||slot!=0) return -1;
    int rc=load_card(port); if(rc) return rc;
    mc_card *c=&cards[port];
    if(f==1) {
        u32 a=ps2_r32(s+28); if(!ram_ok(a,192)) return -5;
        u8 info[192]={0}; wr32(info,2); wr32(info+4,8192-used_clusters(c)); wr32(info+144,c->formatted);
        to_guest(a,info,sizeof info); return c->formatted?0:-2;
    }
    if(f==16||f==17) {
        for(int i=0;i<MC_HANDLES;i++) if(handles[i].used&&handles[i].card==port) return -5;
        clear_card(c); c->formatted=f==16;
        if(c->formatted) make_entry(&c->e[0],"/",1);
        return commit(c);
    }
    if(!c->formatted) return -2;
    if(f==3||f==10) { rc=commit(c); if(!rc&&f==3) handles[fd].used=0; return rc; }
    if(f==4||f==5||f==6) {
        mc_entry *e=&c->e[handles[fd].entry];
        u32 pos=handles[fd].pos, n=ps2_r32(s+12), buf=ps2_r32(s+24);
        if(f==4) {
            u32 whence=ps2_r32(s+20); if(whence>2) return -5;
            s64 p=(s32)ps2_r32(s+16)+(s64)(whence==0?0:whence==1?pos:e->size);
            if(p<0||p>MC_BYTES) return -5;
            handles[fd].pos=(u32)p; return (int)p;
        }
        if(f==5) {
            if(!(handles[fd].mode&1)||n>MC_BYTES||!ram_ok(buf,n)) return -5;
            u32 fix=ps2_r32(s+28); if(!ram_ok(fix,192)) return -5;
            u8 zero[192]={0}; to_guest(fix,zero,192);
            if(pos>=e->size) n=0; else if(n>e->size-pos) n=e->size-pos;
            if(n) to_guest(buf,e->data+pos,n);
            handles[fd].pos=pos+n; return n;
        }
        u32 lead=ps2_r32(s+20);
        if(!(handles[fd].mode&2)||lead>16||n>MC_BYTES-lead||(n&&!ram_ok(buf,n))) return -5;
        if(handles[fd].mode&0x100) pos=e->size;
        u32 total=n+lead; if(total>MC_BYTES-pos) return -3;
        u32 end=pos+total;
        if(end>e->size) {
            if(used_clusters(c)-(e->size+1023)/1024+(end+1023)/1024>8192) return -3;
            u8 *p=realloc(e->data,end); if(!p) return -3;
            memset(p+e->size,0,end-e->size); e->data=p; e->size=end;
        }
        if(lead) from_guest(e->data+pos,s+32,lead);
        if(n) from_guest(e->data+pos+lead,buf,n);
        handles[fd].pos=end; stamp(e->info+8); c->dirty=1; return total;
    }
    if(!named) return -5;
    char path[256]; if(path_name(c,s+20,path)) return -5;
    int idx=find(c,path); u32 flags=ps2_r32(s+8), dest=ps2_r32(s+16);
    if(f==2) {
        if(strchr(path,'*')||strchr(path,'?')) return -5;
        if(flags&64) {
            if(idx>=0) return -5;
            if(!parent(c,path)) return -4;
            if(used_clusters(c)>=8192) return -3;
            for(idx=0;idx<MC_ENTRIES&&c->e[idx].path[0];idx++);
            if(idx==MC_ENTRIES) return -3;
            make_entry(&c->e[idx],path,1); c->dirty=1; return commit(c);
        }
        if(!(flags&3)||((flags&0x400)&&!(flags&2))) return -5;
        int h; for(h=0;h<MC_HANDLES&&handles[h].used;h++);
        if(h==MC_HANDLES) return -7;
        if(idx<0) {
            if(!(flags&0x200)) return -4;
            if(!parent(c,path)) return -4;
            if(used_clusters(c)>=8192) return -3;
            for(idx=0;idx<MC_ENTRIES&&c->e[idx].path[0];idx++);
            if(idx==MC_ENTRIES) return -3;
            make_entry(&c->e[idx],path,0); c->dirty=1;
        }
        mc_entry *e=&c->e[idx];
        if(directory(e)||entry_open(port,idx)) return -5;
        if(((flags&1)&&!(rd16(e->info+20)&1))||((flags&2)&&!(rd16(e->info+20)&2))) return -5;
        if(flags&0x400) { free(e->data); e->data=NULL; e->size=0; c->dirty=1; }
        handles[h].used=1; handles[h].card=port; handles[h].entry=idx;
        handles[h].mode=flags; handles[h].pos=(flags&0x100)?e->size:0; return h;
    }
    if(f==13) {
        s32 max=(s32)ps2_r32(s+12); if(max<-1||max>MC_ENTRIES+2) return -5;
        if(!flags) { strcpy(c->pattern,path); c->cursor=0; }
        else if(strcmp(c->pattern,path)) return -5;
        if(max>0&&!ram_ok(dest,(u32)max*64)) return -5;
        char dir[256]; strcpy(dir,path); *strrchr(dir,'/')=0;
        if(!dir[0]) strcpy(dir,"/");
        const char *pattern=strrchr(path,'/')+1;
        int parentidx=find(c,dir); if(parentidx<0||!directory(&c->e[parentidx])) return -4;
        int found=0, start=max==-1?0:c->cursor;
        for(int i=start;i<MC_ENTRIES+2;i++) {
            if(max>=0&&found==max) { c->cursor=i; return found; }
            mc_entry *item;
            const char *name;
            if(i<2) {
                name=i?"..":".";
                char p[256]; strcpy(p,dir);
                if(i&&strcmp(p,"/")) { char *q=strrchr(p,'/'); if(q==p) p[1]=0; else *q=0; }
                int pi=find(c,p); if(pi<0) continue;
                item=&c->e[pi];
            } else {
                item=&c->e[i-2];
                if(!item->path[0]||!strcmp(item->path,"/")) continue;
                name=strrchr(item->path,'/')+1;
                size_t plen=(size_t)(name-item->path-1);
                if(strcmp(dir,"/")?(strlen(dir)!=plen||strncmp(dir,item->path,plen)):plen!=0) continue;
            }
            if(!match(pattern,name)) continue;
            if(max>=0) { u8 row[64]; memcpy(row,item->info,64); wr32(row+16,item->size); memset(row+32,0,32); memcpy(row+32,name,strlen(name)); to_guest(dest+found*64,row,64); }
            found++;
        }
        if(max>=0) c->cursor=MC_ENTRIES+2;
        return found;
    }
    if(idx<0) return -4;
    mc_entry *e=&c->e[idx];
    if(f==12) {
        if(!directory(e)||!ram_ok(dest,1024)) return -5;
        u8 old[1024]={0}; strcpy((char*)old,c->cwd); to_guest(dest,old,1024); strcpy(c->cwd,path); return 0;
    }
    if(f==18) {
        if(!directory(e)) return -4;
        int free_entries=0;
        for(int i=0;i<MC_ENTRIES;i++) free_entries+=!c->e[i].path[0];
        return free_entries;
    }
    if(f==15) {
        if(!strcmp(path,"/")||entry_open(port,idx)) return -5;
        for(int i=0;i<MC_ENTRIES;i++) if(c->e[i].path[0]&&child(path,c->e[i].path)) return -6;
        free(e->data); memset(e,0,sizeof(*e)); c->dirty=1; return commit(c);
    }
    if(f==14) {
        if(!ram_ok(dest,64)) return -5;
        u8 info[64]; from_guest(info,dest,64);
        if(flags&16) {
            if(!strcmp(path,"/")||entry_open(port,idx)||!memchr(info+32,0,32)) return -5;
            const char *name=(const char*)info+32;
            if(!*name||strpbrk(name,"/\\:*?")||!strcmp(name,".")||!strcmp(name,"..")) return -5;
            char renamed[256]; strcpy(renamed,path); *(strrchr(renamed,'/')+1)=0;
            if(strlen(renamed)+strlen(name)>=256) return -5;
            strcat(renamed,name);
            if(find(c,renamed)>=0) return -5;
            size_t oldlen=strlen(path),newlen=strlen(renamed);
            for(int i=0;i<MC_ENTRIES;i++) if(c->e[i].path[0]&&child(path,c->e[i].path)) {
                if(entry_open(port,i)||newlen+strlen(c->e[i].path+oldlen)>=256) return -5;
            }
            for(int i=0;i<MC_ENTRIES;i++) if(c->e[i].path[0]&&child(path,c->e[i].path)) {
                char p[256]; strcpy(p,renamed); strcat(p,c->e[i].path+oldlen); strcpy(c->e[i].path,p);
            }
            if(!strcmp(c->cwd,path)||child(path,c->cwd)) { char p[256]; snprintf(p,sizeof p,"%s%s",renamed,c->cwd+oldlen); strcpy(c->cwd,p); }
            strcpy(e->path,renamed);
        }
        if(flags&1) memcpy(e->info,info,8);
        if(flags&2) memcpy(e->info+8,info+8,8);
        if(flags&4) wr16(e->info+20,(rd16(info+20)&~0x30u)|(rd16(e->info+20)&0x30u)|0x8000);
        c->dirty=1; return commit(c);
    }
    return -5;
}
int ps2_memcard_rpc(ps2_ctx *ctx,u32 f,u32 send,int ssize,u32 recv,int rsize) {
    (void)ctx;
    if(!recv||rsize<4||!ram_ok(recv,(u32)rsize)) return 0;
    for(int i=0;i<rsize;i++) ps2_w8(recv+i,0);
    if(f==254) {
        if(rsize>=12) { ps2_w32(recv+4,522); ps2_w32(recv+8,526); }
    } else {
        pthread_mutex_lock(&g_mc_lock);
        int rc = operation(f,send,ssize);
        pthread_mutex_unlock(&g_mc_lock);
        ps2_w32(recv,(u32)rc);
    }
    return 0;
}

static const char *mc_save_root(void) {
    const char *root = getenv("PS2_SAVE_DIR");
    return (root && *root) ? root : "saves";
}

static int mc_is_safe_name(const char *name) {
    if (!name || !name[0]) return 0;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return 0;
    size_t n = strlen(name);
    if (n == 0 || n >= PS2_MC_IMP_NAME_MAX) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (ch < 0x20u || ch == '/' || ch == '\\' || ch == ':'
            || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|')
            return 0;
    }
    return 1;
}

static int mc_tod_is_zero(const u8 t[8]) {
    for (int i = 0; i < 8; i++) if (t[i] != 0) return 0;
    return 1;
}

static int count_backup_files(const char *save_root) {
#ifdef _WIN32
    (void)save_root;
    return 0;
#else
    char bdir[1100];
    snprintf(bdir, sizeof(bdir), "%s/backups", save_root);
    DIR *d = opendir(bdir);
    if (!d) return 0;
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if (len > 6 && strcasecmp(de->d_name + len - 6, ".ps2mc") == 0) count++;
    }
    closedir(d);
    return count;
#endif
}

static int backup_card_locked(mc_card *c, char *out_path, size_t out_cap,
                              char *err_out, size_t err_cap) {
    if (out_path && out_cap) out_path[0] = 0;
    if (c->failed) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Memory card is in failed state.");
        return -1;
    }
    if (c->dirty && commit(c) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not flush current card before backup.");
        return -1;
    }
    FILE *src = fopen(c->file, "rb");
    if (!src) {
        if (errno == ENOENT) return 0; /* Nothing on disk yet */
        if (err_out && err_cap) snprintf(err_out, err_cap, "Cannot open card for backup: %s", strerror(errno));
        return -1;
    }

    const char *root = mc_save_root();
    char bdir[1100];
    snprintf(bdir, sizeof(bdir), "%s/backups", root);
    ps2_mkdir_p(bdir);

    time_t now = time(NULL);
    struct tm *t = localtime(&now);
    char dst_path[1200], tmp_path[1216];
    int found = 0;
    for (int seq = 0; seq < 10; seq++) {
        if (t) {
            if (seq == 0)
                snprintf(dst_path, sizeof(dst_path), "%s/card0_%04d%02d%02d_%02d%02d%02d.ps2mc",
                         bdir, t->tm_year + 1900, t->tm_mon + 1, t->tm_mday,
                         t->tm_hour, t->tm_min, t->tm_sec);
            else
                snprintf(dst_path, sizeof(dst_path), "%s/card0_%04d%02d%02d_%02d%02d%02d_%d.ps2mc",
                         bdir, t->tm_year + 1900, t->tm_mon + 1, t->tm_mday,
                         t->tm_hour, t->tm_min, t->tm_sec, seq);
        } else {
            snprintf(dst_path, sizeof(dst_path), "%s/card0_backup_%d.ps2mc", bdir, seq);
        }
        FILE *probe = fopen(dst_path, "rb");
        if (!probe) { found = 1; break; }
        fclose(probe);
    }
    if (!found) {
        fclose(src);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not allocate backup filename.");
        return -1;
    }

    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", dst_path);
    FILE *dst = fopen(tmp_path, "wb");
    if (!dst) {
        fclose(src);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Cannot create backup file: %s", strerror(errno));
        return -1;
    }

    u8 buf[16384];
    int ok = 1;
    for (;;) {
        size_t n = fread(buf, 1, sizeof(buf), src);
        if (n > 0) {
            if (fwrite(buf, 1, n, dst) != n) { ok = 0; break; }
        }
        if (n < sizeof(buf)) {
            if (ferror(src)) ok = 0;
            break;
        }
    }
    fclose(src);
    if (fflush(dst)) ok = 0;
#ifdef _WIN32
    if (ok && _commit(_fileno(dst))) ok = 0;
#else
    if (ok && fsync(fileno(dst))) ok = 0;
#endif
    if (fclose(dst)) ok = 0;
    if (!ok) {
        remove(tmp_path);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed writing backup file.");
        return -1;
    }
#ifdef _WIN32
    if (!MoveFileExA(tmp_path, dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) ok = 0;
#else
    if (rename(tmp_path, dst_path) != 0) ok = 0;
#endif
    if (!ok) {
        remove(tmp_path);
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed finalizing backup file.");
        return -1;
    }

    if (out_path && out_cap) snprintf(out_path, out_cap, "%s", dst_path);
    ps2_log("memcard: backed up '%s' -> '%s'", c->file, dst_path);
    return 0;
}

void ps2_mc_free_dir_payload(ps2_mc_dir_payload *dir) {
    if (!dir) return;
    if (dir->files) {
        for (int i = 0; i < dir->file_count; i++) {
            free(dir->files[i].data);
        }
        free(dir->files);
    }
    memset(dir, 0, sizeof(*dir));
}

int ps2_memcard_list_dirs(int port, ps2_mc_slot_dir_info *out, int max_out, int *out_backup_count) {
    if (port < 0 || port > 1) return -1;
    pthread_mutex_lock(&g_mc_lock);
    if (out_backup_count) *out_backup_count = count_backup_files(mc_save_root());
    if (load_card(port) != 0) {
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }

    mc_card *c = &cards[port];
    int count = 0;
    for (int i = 0; i < MC_ENTRIES; i++) {
        const mc_entry *e = &c->e[i];
        if (!e->path[0] || !strcmp(e->path, "/") || !directory(e)) continue;
        if (e->path[0] != '/' || strchr(e->path + 1, '/') != NULL) continue;

        if (out && count < max_out) {
            ps2_mc_slot_dir_info *info = &out[count];
            memset(info, 0, sizeof(*info));
            snprintf(info->dir_name, sizeof(info->dir_name), "%s", e->path + 1);
            info->is_ac5_ntscu = (strncmp(info->dir_name, "BASLUS-20851", 12) == 0) ? 1 : 0;

            for (int j = 0; j < MC_ENTRIES; j++) {
                const mc_entry *fe = &c->e[j];
                if (!fe->path[0] || directory(fe) || !child(e->path, fe->path)) continue;
                info->file_count++;
                info->total_bytes += fe->size;
                const char *fname = strrchr(fe->path, '/');
                fname = fname ? fname + 1 : fe->path;
                if (strcasecmp(fname, "icon.sys") == 0 && fe->data) {
                    ps2_mc_decode_icon_title(fe->data, fe->size, info->title, sizeof(info->title));
                }
            }
        }
        count++;
    }

    pthread_mutex_unlock(&g_mc_lock);
    return count;
}

int ps2_memcard_backup_now(int port, char *out_path, size_t out_cap,
                           char *err_out, size_t err_cap) {
    if (port < 0 || port > 1) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid memory card slot.");
        return -1;
    }
    pthread_mutex_lock(&g_mc_lock);
    if (load_card(port) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed to load memory card.");
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }
    int rc = backup_card_locked(&cards[port], out_path, out_cap, err_out, err_cap);
    pthread_mutex_unlock(&g_mc_lock);
    return rc;
}

int ps2_memcard_import_dir(int port, const ps2_mc_dir_payload *dir,
                           char *backup_path, size_t backup_cap,
                           char *err_out, size_t err_cap) {
    if (backup_path && backup_cap) backup_path[0] = 0;
    if (port < 0 || port > 1 || !dir || !mc_is_safe_name(dir->dir_name)
        || dir->file_count < 0 || dir->file_count > PS2_MC_IMP_MAX_FILES) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid save payload.");
        return -1;
    }
    for (int i = 0; i < dir->file_count; i++) {
        if (!mc_is_safe_name(dir->files[i].name)) {
            if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid filename inside save payload.");
            return -1;
        }
    }

    pthread_mutex_lock(&g_mc_lock);
    if (load_card(port) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not load Slot %d memory card.", port + 1);
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }
    mc_card *c = &cards[port];
    for (int h = 0; h < MC_HANDLES; h++) {
        if (handles[h].used && handles[h].card == port) {
            if (err_out && err_cap) {
                snprintf(err_out, err_cap,
                         "Memory card is busy (game is saving/loading). Try again in a moment.");
            }
            pthread_mutex_unlock(&g_mc_lock);
            return -2;
        }
    }

    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "/%s", dir->dir_name);

    /* Calculate projected entry and cluster usage after replacing dir_path */
    int kept_entries = 0;
    u32 kept_clusters = 16;
    for (int i = 0; i < MC_ENTRIES; i++) {
        const mc_entry *e = &c->e[i];
        if (!e->path[0]) continue;
        if (!strcmp(e->path, dir_path) || child(dir_path, e->path)) continue;
        kept_entries++;
        kept_clusters += 1 + (e->size + 1023u) / 1024u;
    }
    int need_root = (find(c, "/") < 0) ? 1 : 0;
    int need_entries = 1 + dir->file_count + need_root;
    u32 need_clusters = 1u + (u32)need_root;
    for (int i = 0; i < dir->file_count; i++) {
        need_clusters += 1u + (dir->files[i].size + 1023u) / 1024u;
    }
    if (kept_entries + need_entries > MC_ENTRIES) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Memory card entry table is full.");
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }
    if (kept_clusters + need_clusters > 8192u) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Not enough free space on Slot %d memory card.", port + 1);
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }

    /* Always create a backup copy before mutating card0.ps2mc */
    if (backup_card_locked(c, backup_path, backup_cap, err_out, err_cap) != 0) {
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }

    if (!c->formatted) c->formatted = 1;
    if (find(c, "/") < 0) {
        for (int i = 0; i < MC_ENTRIES; i++) {
            if (!c->e[i].path[0]) { make_entry(&c->e[i], "/", 1); break; }
        }
    }

    /* Remove existing folder and its children */
    for (int i = 0; i < MC_ENTRIES; i++) {
        if (!c->e[i].path[0]) continue;
        if (!strcmp(c->e[i].path, dir_path) || child(dir_path, c->e[i].path)) {
            free(c->e[i].data);
            memset(&c->e[i], 0, sizeof(c->e[i]));
        }
    }

    /* Insert directory entry */
    int didx = -1;
    for (int i = 0; i < MC_ENTRIES; i++) {
        if (!c->e[i].path[0]) { didx = i; break; }
    }
    if (didx >= 0) {
        mc_entry *de = &c->e[didx];
        make_entry(de, dir_path, 1);
        if (!mc_tod_is_zero(dir->created)) memcpy(de->info, dir->created, 8);
        if (!mc_tod_is_zero(dir->modified)) memcpy(de->info + 8, dir->modified, 8);
    }

    /* Insert child files */
    for (int i = 0; i < dir->file_count; i++) {
        const ps2_mc_file_blob *fb = &dir->files[i];
        int fidx = -1;
        for (int s = 0; s < MC_ENTRIES; s++) {
            if (!c->e[s].path[0]) { fidx = s; break; }
        }
        if (fidx < 0) break;
        char fpath[256];
        snprintf(fpath, sizeof(fpath), "%s/%s", dir_path, fb->name);
        mc_entry *fe = &c->e[fidx];
        make_entry(fe, fpath, 0);
        if (!mc_tod_is_zero(fb->created)) memcpy(fe->info, fb->created, 8);
        if (!mc_tod_is_zero(fb->modified)) memcpy(fe->info + 8, fb->modified, 8);
        fe->size = fb->size;
        wr32(fe->info + 16, fb->size);
        if (fb->size > 0u) {
            fe->data = (u8 *)malloc(fb->size);
            if (!fe->data) {
                if (err_out && err_cap) snprintf(err_out, err_cap, "Out of memory storing '%s'.", fb->name);
                c->dirty = 1;
                pthread_mutex_unlock(&g_mc_lock);
                return -1;
            }
            if (fb->data) memcpy(fe->data, fb->data, fb->size);
            else memset(fe->data, 0, fb->size);
        }
    }

    c->dirty = 1;
    if (commit(c) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Failed committing imported save to disk.");
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }

    pthread_mutex_unlock(&g_mc_lock);
    ps2_log("memcard: imported '%s' (%d file(s)) to slot %d", dir->dir_name, dir->file_count, port + 1);
    return 0;
}

int ps2_memcard_read_dir(int port, const char *dir_name, ps2_mc_dir_payload *out,
                         char *err_out, size_t err_cap) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (port < 0 || port > 1 || !mc_is_safe_name(dir_name)) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Invalid save directory name.");
        return -1;
    }

    pthread_mutex_lock(&g_mc_lock);
    if (load_card(port) != 0) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Could not load Slot %d memory card.", port + 1);
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }
    mc_card *c = &cards[port];
    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "/%s", dir_name);
    int didx = find(c, dir_path);
    if (didx < 0 || !directory(&c->e[didx])) {
        if (err_out && err_cap) snprintf(err_out, err_cap, "Save '%s' not found on Slot %d.", dir_name, port + 1);
        pthread_mutex_unlock(&g_mc_lock);
        return -1;
    }

    const mc_entry *de = &c->e[didx];
    snprintf(out->dir_name, sizeof(out->dir_name), "%s", dir_name);
    memcpy(out->created, de->info, 8);
    memcpy(out->modified, de->info + 8, 8);
    out->mode = rd16(de->info + 20);

    int nfiles = 0;
    for (int i = 0; i < MC_ENTRIES; i++) {
        const mc_entry *fe = &c->e[i];
        if (!fe->path[0] || directory(fe) || !child(dir_path, fe->path)) continue;
        nfiles++;
    }
    if (nfiles > PS2_MC_IMP_MAX_FILES) nfiles = PS2_MC_IMP_MAX_FILES;
    if (nfiles > 0) {
        out->files = (ps2_mc_file_blob *)calloc((size_t)nfiles, sizeof(ps2_mc_file_blob));
        if (!out->files) {
            pthread_mutex_unlock(&g_mc_lock);
            if (err_out && err_cap) snprintf(err_out, err_cap, "Out of memory reading save.");
            return -1;
        }
    }

    for (int i = 0; i < MC_ENTRIES && out->file_count < nfiles; i++) {
        const mc_entry *fe = &c->e[i];
        if (!fe->path[0] || directory(fe) || !child(dir_path, fe->path)) continue;
        const char *fname = strrchr(fe->path, '/');
        fname = fname ? fname + 1 : fe->path;
        ps2_mc_file_blob *fb = &out->files[out->file_count];
        snprintf(fb->name, sizeof(fb->name), "%s", fname);
        memcpy(fb->created, fe->info, 8);
        memcpy(fb->modified, fe->info + 8, 8);
        fb->mode = rd16(fe->info + 20);
        fb->size = fe->size;
        if (fe->size > 0u) {
            fb->data = (uint8_t *)malloc(fe->size);
            if (!fb->data) {
                ps2_mc_free_dir_payload(out);
                pthread_mutex_unlock(&g_mc_lock);
                if (err_out && err_cap) snprintf(err_out, err_cap, "Out of memory copying save data.");
                return -1;
            }
            if (fe->data) memcpy(fb->data, fe->data, fe->size);
            else memset(fb->data, 0, fe->size);
        }
        out->file_count++;
    }

    pthread_mutex_unlock(&g_mc_lock);
    return 0;
}

void ps2_memcard_flush_all(void) {
    pthread_mutex_lock(&g_mc_lock);
    for (int port = 0; port < 2; port++) {
        if (cards[port].loaded && !cards[port].failed && cards[port].dirty) {
            commit(&cards[port]);
        }
    }
    pthread_mutex_unlock(&g_mc_lock);
}
