// Writable driver products are separate from portable shader assets. Validate
// our envelope and Vulkan's version-one header before handing bytes to a driver.
// https://docs.vulkan.org/refpages/latest/refpages/source/VkPipelineCacheHeaderVersionOne.html
#include <CommonCrypto/CommonDigest.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <errno.h>
#include <stddef.h>
#include <fcntl.h>
#include <time.h>

enum { PCACHE_ABI=1, PCACHE_MAX_BYTES=256<<20 };
typedef struct {
    char magic[8];
    uint32_t schema,abi,vendor,device,driver,api;
    uint8_t uuid[VK_UUID_SIZE],device_uuid[VK_UUID_SIZE],driver_uuid[VK_UUID_SIZE];
    char chain[16];
    uint64_t bytes;
    uint8_t digest[32];
} pcache_header;
_Static_assert(sizeof(pcache_header)==136,"pipeline cache envelope layout changed");
static VkPhysicalDeviceIDProperties g_pcache_ids={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
static char g_pcache_path[1024];
static _Atomic uint64_t g_pcache_generation;
static uint64_t g_pcache_saved;
static size_t g_pcache_bytes;
static uint8_t g_pcache_digest[32];
static int g_pcache_digest_valid,g_pcache_migrate;
static pthread_mutex_t g_pcache_io=PTHREAD_MUTEX_INITIALIZER;
// Saved also after a burst of new pipelines, besides gfx_vk_present.c's timer (every 1800 presents: 60-90 s at Ocarina of Time's 20-30 fps, where the first scene
// builds most of its pipelines): once PCACHE_BURST more have been made since the last save began and the gap has passed since it, a save runs on a thread of
// its own (vk_pipeline_cache_changed, which each pipeline built calls), so a force-kill soon after a scene's first load keeps them. The rule is droidplay-core c3c723280's.
// Each save rewrites the whole file (vkGetPipelineCacheData, SHA-256, write and fsync), so the gap grows with the cache: 15 s for each whole PCACHE_GAP_MB of the
// last loaded or saved cache, at least once and at most PCACHE_GAP_STEPS times (120 s), so the burst saves write about 2 MB/s at most. Caches seen on an Odin 3: 12 to 138 MB
enum { PCACHE_BURST=64, PCACHE_GAP_MB=16, PCACHE_GAP_STEPS=8 };
static int64_t g_pcache_gap_ns=15000000000ll;   // the gap's step (a variable: the unit test shortens it)
static _Atomic size_t g_pcache_size;           // the cache's size at the last load or save
static int64_t pcache_gap(void) {
    int64_t steps=(int64_t)((atomic_load_explicit(&g_pcache_size,memory_order_relaxed)>>20)/PCACHE_GAP_MB);
    return g_pcache_gap_ns*(steps<1 ? 1 : steps>PCACHE_GAP_STEPS ? PCACHE_GAP_STEPS : steps);
}
static _Atomic uint64_t g_pcache_kick_gen;      // the generation the last save began at
static _Atomic int64_t g_pcache_kick_ns;        // and when (CLOCK_MONOTONIC; 0: none yet)
static int64_t pcache_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (int64_t)t.tv_sec*1000000000ll+t.tv_nsec; }
void vk_pipeline_cache_save(void);
static void *pcache_save_main(void *unused) { (void)unused; vk_pipeline_cache_save(); return NULL; }
static void pcache_burst(uint64_t generation) {
    uint64_t base=atomic_load_explicit(&g_pcache_kick_gen,memory_order_relaxed);
    if (generation<base+PCACHE_BURST || !V.pcache || !g_pcache_path[0]) return;
    int64_t now=pcache_now(),last=atomic_load_explicit(&g_pcache_kick_ns,memory_order_relaxed);
    if (last && now-last<pcache_gap()) return;
    if (!atomic_compare_exchange_strong(&g_pcache_kick_gen,&base,generation)) return;   // one builder starts it
    atomic_store_explicit(&g_pcache_kick_ns,now,memory_order_relaxed);
    pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a,PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th,&a,pcache_save_main,NULL)) VKLOG("vk: pipeline-cache save after %d new pipelines: no thread",PCACHE_BURST);
    pthread_attr_destroy(&a);
}

static pcache_header pcache_identity(void) {
    pcache_header h={.magic="DMVKPC1",.schema=1,.abi=PCACHE_ABI,.vendor=V.props.vendorID,
        .device=V.props.deviceID,.driver=V.props.driverVersion,.api=V.props.apiVersion};
    memcpy(h.uuid,V.props.pipelineCacheUUID,sizeof h.uuid);
    memcpy(h.device_uuid,g_pcache_ids.deviceUUID,sizeof h.device_uuid);
    memcpy(h.driver_uuid,g_pcache_ids.driverUUID,sizeof h.driver_uuid);
    snprintf(h.chain,sizeof h.chain,"%s","nx2android");
    return h;
}
static uint32_t pcache_u32(const uint8_t *p) {
    return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;
}
static int pcache_driver_header(const void *data,size_t bytes) {
    const uint8_t *p=data;
    return bytes>=32 && pcache_u32(p)==32 && pcache_u32(p+4)==VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
        pcache_u32(p+8)==V.props.vendorID && pcache_u32(p+12)==V.props.deviceID && !memcmp(p+16,V.props.pipelineCacheUUID,VK_UUID_SIZE);
}
static void pcache_path(void) {
    const char *root=getenv("DM_ROOT");g_pcache_path[0]=0;
    if (!root || !*root) return;
    int n=snprintf(g_pcache_path,sizeof g_pcache_path,"%s/vk_pipeline_cache.bin",root);
    if (n<0 || (size_t)n>=sizeof g_pcache_path) g_pcache_path[0]=0;
}
static size_t pcache_load(void) {
    VkPhysicalDeviceProperties2 props={VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&g_pcache_ids};
    vkGetPhysicalDeviceProperties2(V.pd,&props);
    pcache_path();pcache_header identity=pcache_identity(),header;size_t bytes=0;void *data=NULL;
    int legacy=0;uint8_t digest[32];
    g_pcache_digest_valid=0;g_pcache_migrate=0;
    FILE *file=g_pcache_path[0] && !getenv("DM_VK_NOPCACHE") ? fopen(g_pcache_path,"rb") : NULL;
    if (file) {
        struct stat st;uint8_t prefix[32];size_t payload=0;
        int valid=!fstat(fileno(file),&st) && S_ISREG(st.st_mode) &&
            st.st_size>=32 && (uint64_t)st.st_size<=sizeof header+PCACHE_MAX_BYTES &&
            fread(prefix,1,sizeof prefix,file)==sizeof prefix;
        if (valid && !memcmp(prefix,identity.magic,sizeof identity.magic)) {
            rewind(file);
            if (fread(&header,1,sizeof header,file)==sizeof header &&
                !memcmp(&header,&identity,offsetof(pcache_header,bytes)) &&
                header.bytes>=32 && header.bytes<=PCACHE_MAX_BYTES &&
                (uint64_t)st.st_size==sizeof header+header.bytes) payload=header.bytes;
        } else if (valid && st.st_size<=PCACHE_MAX_BYTES && pcache_driver_header(prefix,sizeof prefix)) {
            // Pre-envelope files carry only Vulkan's device/UUID header. Preserve
            // that compatibility check, then upgrade on the next successful save.
            legacy=1;payload=(size_t)st.st_size;rewind(file);
        }
        if (payload) {
            data=malloc(payload);
            if (data && fread(data,1,payload,file)==payload && pcache_driver_header(data,payload)) {
                CC_SHA256(data,(CC_LONG)payload,digest);
                if (legacy || !memcmp(digest,header.digest,sizeof digest)) bytes=payload;
            }
        }
        fclose(file);
        if (!bytes) { free(data);data=NULL;VKLOG("vk: ignored incompatible or corrupt pipeline cache"); }
    }
    VkPipelineCacheCreateInfo info={VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,NULL,0,bytes,data};
    VkResult result=vkCreatePipelineCache(V.dev,&info,NULL,&V.pcache);
    if (result!=VK_SUCCESS) {
        V.pcache=VK_NULL_HANDLE;
        if (bytes) {
            info.initialDataSize=0;info.pInitialData=NULL;
            VKLOG("vk: driver rejected saved pipeline cache (%d); creating an empty cache",result);
            result=vkCreatePipelineCache(V.dev,&info,NULL,&V.pcache);
            if (result!=VK_SUCCESS) V.pcache=VK_NULL_HANDLE;
        }
        if (result!=VK_SUCCESS) LOG("[RED] [vk] could not create an empty pipeline cache (%d)",result);
        bytes=0;
    }
    if (bytes) {
        memcpy(g_pcache_digest,digest,sizeof digest);g_pcache_bytes=bytes;g_pcache_digest_valid=1;g_pcache_migrate=legacy;
        atomic_store_explicit(&g_pcache_size,bytes,memory_order_relaxed);
    }
    if (bytes) VKLOG("vk: loaded %zu pipeline-cache bytes for this device, driver and shader chain",bytes);
    free(data);return bytes;
}
// DM_VK_PROGRAM_PREP's note (gfx_vk_exec_pipelines.inc): the pipeline cache's identity (device, driver) and the program list's hash. The preparation is done when the note
// fits and the cache itself was loaded; a new driver, a new port or a deleted cache makes it run again
static int prep_note_path(char *p,size_t cap) { int n=g_pcache_path[0] ? snprintf(p,cap,"%s.prepared",g_pcache_path) : -1;return n>0 && (size_t)n<cap; }
int vk_prep_noted(const uint8_t list[32]) {
    char path[1100];uint8_t have[sizeof(pcache_header)+32]={0};pcache_header id=pcache_identity();
    FILE *f=g_pcache_digest_valid && prep_note_path(path,sizeof path) ? fopen(path,"rb") : NULL;if (!f) return 0;
    size_t n=fread(have,1,sizeof have,f);fclose(f);
    return n==sizeof have && !memcmp(have,&id,sizeof id) && !memcmp(have+sizeof id,list,32);
}
void vk_prep_note(const uint8_t list[32]) {
    char path[1100];pcache_header id=pcache_identity();FILE *f=prep_note_path(path,sizeof path) ? fopen(path,"wb") : NULL;if (!f) return;
    fwrite(&id,1,sizeof id,f);fwrite(list,1,32,f);fclose(f);
}
// The mark of a preparation that has not ended: the note's identity and hash, the number of runs so far, then a byte a pair: 0, PREP_IN_WORK while a thread compiles it, PREP_SKIP. It is a shared
// mapping, so it outlives a crash in the driver's compiler (issue #64). The next run leaves out the pairs that were in work, a few at most (their first draw compiles them), instead of meeting the
// same one at every start. After PREP_RUNS_MAX runs that did not end it is given up for this driver. NULL: given up; without a file the marks are only in memory
#define PREP_IN_WORK 1
#define PREP_SKIP 2
#define PREP_RUNS_MAX 5
typedef struct { pcache_header id;uint8_t list[32];uint32_t runs,pairs; } prep_mark_header;
static int prep_mark_path(char *p,size_t cap) { int n=g_pcache_path[0] ? snprintf(p,cap,"%s.preparing",g_pcache_path) : -1;return n>0 && (size_t)n<cap; }
uint8_t *vk_prep_begin(const uint8_t list[32],size_t pairs,size_t *skipped) {
    char path[1100];prep_mark_header want,*h=NULL;memset(&want,0,sizeof want);want.id=pcache_identity();memcpy(want.list,list,32);want.pairs=(uint32_t)pairs;*skipped=0;
    size_t size=sizeof want+pairs;int fd=prep_mark_path(path,sizeof path) ? open(path,O_RDWR|O_CREAT|O_CLOEXEC,0600) : -1;struct stat st;
    if (fd>=0 && !fstat(fd,&st) && ((size_t)st.st_size==size || (!ftruncate(fd,0) && !ftruncate(fd,(off_t)size)))) {
        h=mmap(NULL,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);if (h==MAP_FAILED) h=NULL;
    }
    if (fd>=0) close(fd);
    if (!h) { h=calloc(1,size);if (!h) return NULL; }
    uint8_t *mark=(uint8_t *)(h+1);
    if (memcmp(&h->id,&want.id,sizeof want.id) || memcmp(h->list,list,32) || h->pairs!=want.pairs) { memset(h,0,size);*h=want; }
    if (h->runs>=PREP_RUNS_MAX) return NULL;
    h->runs++;
    for (size_t i=0;i<pairs;i++) if (mark[i]) { mark[i]=PREP_SKIP;++*skipped; }
    return mark;
}
void vk_prep_end(void) { char path[1100];if (prep_mark_path(path,sizeof path)) unlink(path); }
void vk_pipeline_cache_changed(void) { pcache_burst(atomic_fetch_add_explicit(&g_pcache_generation,1,memory_order_relaxed)+1); }
void vk_pipeline_cache_save(void) {
    if (!V.pcache || !g_pcache_path[0]) return;
    pthread_mutex_lock(&g_pcache_io);
    uint64_t generation=atomic_load_explicit(&g_pcache_generation,memory_order_relaxed);
    if (generation==g_pcache_saved && !g_pcache_migrate) { pthread_mutex_unlock(&g_pcache_io);return; }
    { uint64_t k=atomic_load_explicit(&g_pcache_kick_gen,memory_order_relaxed);   // (any save, the timer's too, starts the burst count and the gap again)
      while (k<generation && !atomic_compare_exchange_weak(&g_pcache_kick_gen,&k,generation)) {}
      atomic_store_explicit(&g_pcache_kick_ns,pcache_now(),memory_order_relaxed); }
    size_t bytes=0;void *data=NULL;char temporary[1100]={0};FILE *file=NULL;
    if (vkGetPipelineCacheData(V.dev,V.pcache,&bytes,NULL)!=VK_SUCCESS || bytes<32 || bytes>PCACHE_MAX_BYTES) goto done;
    size_t capacity=bytes;data=malloc(bytes);if (!data) goto done;
    // A concurrent pipeline build can grow the cache between calls. A partial
    // snapshot is valid Vulkan data, but leave it dirty for the next save.
    if (vkGetPipelineCacheData(V.dev,V.pcache,&bytes,data)!=VK_SUCCESS || bytes>capacity || !pcache_driver_header(data,bytes)) goto done;
    pcache_header header=pcache_identity();header.bytes=bytes;CC_SHA256(data,(CC_LONG)bytes,header.digest);
    if (!g_pcache_migrate && g_pcache_digest_valid && bytes==g_pcache_bytes &&
        !memcmp(header.digest,g_pcache_digest,sizeof header.digest)) { g_pcache_saved=generation;goto done; }
    // One process owns DM_ROOT; the I/O lock serializes saves. Reuse the same
    // staging name so an interrupted write cannot accumulate cache-sized files.
    int length=snprintf(temporary,sizeof temporary,"%s.tmp",g_pcache_path);
    if (length<0 || (size_t)length>=sizeof temporary) goto done;
    int fd=open(temporary,O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);if (fd<0) goto done;
    file=fdopen(fd,"wb");if (!file) { close(fd);goto done; }
    int ok=fwrite(&header,1,sizeof header,file)==sizeof header && fwrite(data,1,bytes,file)==bytes;
    if (ok) ok=fflush(file)==0 && fsync(fileno(file))==0;
    if (fclose(file)) ok=0;
    file=NULL;
    if (ok && !rename(temporary,g_pcache_path)) {
        temporary[0]=0;g_pcache_saved=generation;g_pcache_bytes=bytes;atomic_store_explicit(&g_pcache_size,bytes,memory_order_relaxed);
        memcpy(g_pcache_digest,header.digest,sizeof header.digest);g_pcache_digest_valid=1;g_pcache_migrate=0;
    }
    else VKLOG("vk: pipeline-cache write was not published: %s",strerror(errno));
done:
    if (file) fclose(file);
    if (temporary[0]) unlink(temporary);
    free(data);pthread_mutex_unlock(&g_pcache_io);
}
