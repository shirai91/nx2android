// Compile the real writer and uploader. Page stamps model 4K and 16K hosts, and
// vkCmdCopyBufferToImage applies tight BC/ASTC copies to a persistent linear image.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvn_bl_tiles.h"
#define DM_ANDROID 1
enum { NVN_TEXTURE_TARGET_2D=1, NVN_TEXTURE_FLAGS_IMAGE=4, NVN_TEXTURE_FLAGS_LINEAR=16,
       NVN_TEXTURE_FLAGS_SPARSE=32, NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET=64,
       VK_IMAGE_LAYOUT_GENERAL=1, VK_IMAGE_ASPECT_COLOR_BIT=1, VK_IMAGE_ASPECT_DEPTH_BIT=2 };
typedef struct { nvn_texdesc d; nvn_texlayout L; uint8_t *mem; uint64_t serial; void *pool; } tex_t;
typedef struct { int xoffset,yoffset,zoffset,width,height,depth; } NVNcopyRegion;
typedef struct { unsigned bw,bh,bpb,dec,dbpp; int vk; } vkfmt_t;
typedef struct {
    unsigned w,h,d,levels,layers,aspect;
    int layout,packaged,pkg_sparse,pkg_nohash,pkg_released,gpu_w;
    uint64_t pkg_stamp,pkg_seen,pkg_hash,pkg_vgen,pkg_len;
    const void *pkg_span,*pkg_mem;
} vkimg_t;
typedef int VkCommandBuffer, VkBuffer;
typedef size_t VkDeviceSize;
typedef struct { size_t offset,row,height; unsigned sub[4],pos[3],extent[3]; } VkBufferImageCopy;
static tex_t t;
static vkfmt_t fmt;
static unsigned page;
static uint64_t gen, stamps[8192], g_pkg_raced;
static uint8_t *scratch, *image[16];
static size_t allocated, prepared;
static const char *pkg_part_env;
#define getenv(name) (!strcmp(name, "DM_VK_PKG_PART") ? pkg_part_env : NULL)
static void dm_guest_write_prepare(void *ptr, size_t size) {
    size_t off = (uint8_t *)ptr - t.mem;
    assert(size && off + size <= t.L.size);
    prepared += size;
    for (size_t i = off / page; i <= (off + size - 1) / page; i++) stamps[i] = ++gen;
}
static int nvn_dirty_since_span(const void *span, const void *ptr, size_t size, uint64_t stamp) {
    size_t off = (const uint8_t *)ptr - t.mem;
    assert(span == t.mem && off + size <= t.L.size);
    for (size_t i = off / page; i <= (off + size - 1) / page; i++) if (stamps[i] > stamp) return 1;
    return 0;
}
#define nvn_dirty_now() gen
#define nvn_dirty_span(p,n) (p)
#define nvn_dirty_protect(p,n) ((void)0)
#define sparse_tex(t) 0
#define nvn_sparse_gen() 0
#define nvn_sparse_protect(...) abort()
#define nvn_sparse_copy(...) 0
#define VKLOG(...) ((void)fprintf(stderr, __VA_ARGS__))
#define VKRED_ONCE(...) abort()
#define vk_upload_cmd() 0
#define vk_tex_prepare(...) abort()
#define bc_decode(...) abort()
#define vkCmdCopyBufferToImage(cb,buf,img,layout,num,region) sink(cb,region)
static uint8_t *vk_scratch(size_t n, size_t align, VkBuffer *buf, VkDeviceSize *off) {
    assert(n <= t.L.size); allocated = n; *buf = 0; *off = 0; return scratch;
}
static void sink(int cb, const VkBufferImageCopy *r) {
    unsigned lv = r->sub[1], x = r->pos[0], y = r->pos[1], w = r->extent[0], h = r->extent[1];
    unsigned W = t.d.width >> lv, H = t.d.height >> lv, bw = fmt.bw, bh = fmt.bh;
    assert(!r->row && !r->height && r->extent[2] == 1 && !r->sub[2] && r->sub[3] == 1);
    assert(x % bw == 0 && y % bh == 0 && w && h && x+w <= W && y+h <= H);
    assert((w % bw == 0 || x+w == W) && (h % bh == 0 || y+h == H));
    size_t pitch = (W+bw-1)/bw*fmt.bpb, bytes = (w+bw-1)/bw*fmt.bpb;
    assert(bytes*((h+bh-1)/bh) == allocated);
    for (unsigned j=0; j<(h+bh-1)/bh; j++)
        memcpy(image[lv]+(y/bh+j)*pitch+x/bw*fmt.bpb, scratch+j*bytes, bytes);
}
/* INSERT */
static void write_box(unsigned lv, NVNcopyRegion r, int value) {
    size_t row = (r.width+fmt.bw-1)/fmt.bw*fmt.bpb+16;
    memset(scratch, value, row*((r.height+fmt.bh-1)/fmt.bh));
    prepared = 0;
    prepare_region(&t,lv,0,1,&r,fmt.bw,fmt.bh,fmt.bpb);
    assert(!write_region_bl(&t,lv,0,&r,scratch,row,fmt.bw,fmt.bh,fmt.bpb));
}
static void check(vkimg_t *im) {
    for (unsigned lv=0; lv<im->levels; lv++) {
        size_t pitch = ((im->w>>lv)+fmt.bw-1)/fmt.bw*fmt.bpb;
        assert(!nvn_deswizzle(&t.d,lv,0,t.mem,scratch,pitch));
        assert(!memcmp(image[lv],scratch,pitch*(((im->h>>lv)+fmt.bh-1)/fmt.bh)));
    }
}
static void run(int format, unsigned w, unsigned h, int block_height) {
    int bw,bh,bpb=nvn_fmt_bpb(format,&bw,&bh);
    fmt=(vkfmt_t){bw,bh,bpb,0,0,0};
    t.d=(nvn_texdesc){1,format,0,0,w,h,1,7,0,block_height};
    nvn_tex_layout(&t.d,&t.L);
    assert(t.L.size <= page * sizeof stamps / sizeof *stamps);
    t.mem=calloc(1,t.L.size); scratch=malloc(t.L.size);
    vkimg_t im={.w=w,.h=h,.d=1,.levels=7,.layers=1,.aspect=1,.layout=1,.packaged=1};
    for (unsigned i=0;i<7;i++) image[i]=malloc(((w>>i)+bw-1)/bw*bpb*(((h>>i)+bh-1)/bh));
    assert(pkg_upload_(&im,&t,&fmt,1,NULL)==t.L.size);
    NVNcopyRegion box={32*bw,128*bh,0,3*bw,2*bh,1};
    uint64_t off,len;
    assert(nvn_tex_level_slice(&t.d,&t.L,0,0,&off,&len));
    // The default and explicit opt-out prepare the level once and refresh the whole image hash.
    for (int i=0;i<2;i++) {
        pkg_part_env=i ? "0" : NULL;
        write_box(0,box,10+i);
        assert(prepared==len);
        assert(pkg_upload_(&im,&t,&fmt,1,NULL)==t.L.size);
        assert(!im.pkg_nohash && im.pkg_hash==pkg_hash(t.mem,t.L.size));
        check(&im);
    }
    pkg_part_env="1";
    write_box(0,box,1);
    assert(prepared && prepared<len/4);
    uint64_t old=im.pkg_stamp;
    size_t partial = pkg_upload_(&im,&t,&fmt,1,&old);
    assert(partial && partial<t.L.size/4 && im.pkg_nohash);
    check(&im);
    // A lone update at the edge must clip a partial compression block to the actual mip extent.
    write_box(0,(NVNcopyRegion){(w-1)/bw*bw,(h-1)/bh*bh,0,(w-1)%bw+1,(h-1)%bh+1,1},5);
    old=im.pkg_stamp;
    partial = pkg_upload_(&im,&t,&fmt,1,&old);
    assert(partial && partial<t.L.size/4); check(&im);
    // Overlapping writes, a different mip and a direct pool write.
    write_box(0,(NVNcopyRegion){7*bw,7*bh,0,23*bw,19*bh,1},2);
    write_box(0,(NVNcopyRegion){9*bw,13*bh,0,5*bw,7*bh,1},3);
    write_box(1,(NVNcopyRegion){0,0,0,2*bw,2*bh,1},4);
    uint8_t *p=t.mem+nvn_tex_level_offset(&t.d,4);
    dm_guest_write_prepare(p,1); *p=6;
    old=im.pkg_stamp;
    pkg_upload_(&im,&t,&fmt,1,&old); check(&im);
    // Disabling partial updates live restores a current hash on the next upload.
    pkg_part_env="0";
    write_box(0,box,8);
    assert(prepared==len && pkg_upload_(&im,&t,&fmt,1,NULL)==t.L.size);
    assert(!im.pkg_nohash && im.pkg_hash==pkg_hash(t.mem,t.L.size));
    check(&im);
    pkg_part_env="1";
    im.pkg_released=1;
    assert(pkg_upload_(&im,&t,&fmt,1,NULL)==t.L.size && !im.pkg_nohash);
    im.gpu_w=1;
    write_box(0,(NVNcopyRegion){0,0,0,bw,bh,1},7);
    assert(pkg_upload_(&im,&t,&fmt,1,NULL)==t.L.size && !im.pkg_nohash); check(&im);
    for (unsigned i=0;i<7;i++) free(image[i]);
    free(t.mem); free(scratch);
}
int main(void) {
    for (page=4096;page<=16384;page*=4) {
        run(0x49,5120,5120,0); run(0x4f,1027,1041,4); run(0x7d,1501,1661,2);
    }
}
