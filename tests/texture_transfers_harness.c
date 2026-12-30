#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
// setenv is POSIX, not C11: -std=c11 hides it on glibc, and mingw has none (its CRT's _putenv instead)
#ifdef _WIN32
int _putenv(const char *);
static int setenv(const char *k, const char *v, int o) { (void)o; char b[256]; snprintf(b, sizeof b, "%s=%s", k, v); return _putenv(b); }
#else
int setenv(const char *, const char *, int);
#endif
/* TYPES */
#define VKCHK(x) assert((x)==VK_SUCCESS)
static int red_calls;
static int fail_alloc, dedicated, direct_allocs, pool_calls, pooled_retired, direct_retired, destroyed;
static VkDeviceSize bound_offset;
static int slot_cookie, create_calls, fail_n;
#define VKRED_ONCE(...) ((void)red_calls++)
static struct { VkDevice dev; VkPhysicalDevice pd; } V;
static uint64_t g_tex_frame;
static tex_t src, dst;
static vkimg_t images[16];
static int nimages, copies, blits, resolves, retired, barriers, same_image;
static VkImageCopy last_copy;
static VkImageResolve last_resolve;
static VkImageBlit last_blit;
static VkImage last_clear_im;
static VkClearColorValue last_clear;
static VkImage last_copy_src, last_copy_dst, last_resolve_src, last_resolve_dst;
static VkFormat blit_src_fmt, blit_dst_fmt;
static VkFilter last_blit_filter;
static vkimg_t *by_handle(VkImage h) { uintptr_t n=(uintptr_t)h; assert(n>0 && n<=(uintptr_t)nimages); return &images[n-1]; }
static const vkfmt_t *vk_fmt(int n) {
    static const vkfmt_t f[]={{.vk=VK_FORMAT_R8G8B8A8_UNORM},{.vk=VK_FORMAT_R8G8B8A8_SRGB}, {.vk=VK_FORMAT_B8G8R8A8_UNORM},{.vk=VK_FORMAT_B8G8R8A8_SRGB},{.vk=VK_FORMAT_D32_SFLOAT,.depth=1},{.vk=VK_FORMAT_D16_UNORM,.depth=1},{.vk=VK_FORMAT_D24_UNORM_S8_UINT,.depth=1,.stencil=1},{.vk=VK_FORMAT_D24_UNORM_S8_UINT,.stencil=1}};
    switch(n) {
    case NVN_FORMAT_RGBA8: case NVN_FORMAT_RGBX8:return &f[0];
    case NVN_FORMAT_RGBA8_SRGB:case NVN_FORMAT_RGBX8_SRGB:return &f[1];
    case NVN_FORMAT_BGRA8:case NVN_FORMAT_BGRX8:return &f[2];
    case NVN_FORMAT_BGRA8_SRGB:case NVN_FORMAT_BGRX8_SRGB:return &f[3];
    case NVN_FORMAT_DEPTH32F:return &f[4];
    case NVN_FORMAT_DEPTH16:return &f[5];
    case NVN_FORMAT_DEPTH24_STENCIL8:return &f[6];
    case NVN_FORMAT_STENCIL8:return &f[7];
    default:abort();
    }
}
static vkimg_t *vk_tex(const tex_t *t) { return &images[same_image || t==&src?0:1]; }
static void vk_end_pass(void) {}
static void vk_watch(const vkimg_t *im,const char *why) {(void)im;(void)why;}
static VkCommandBuffer vk_cmd(void) {return (VkCommandBuffer)(uintptr_t)1;}
static void vk_tex_prepare(VkCommandBuffer cb,vkimg_t *im) {(void)cb;(void)im;}
static void vk_img_barrier_all(VkCommandBuffer cb) {(void)cb;barriers++;}
static uint32_t vk_mem_type(uint32_t bits,VkMemoryPropertyFlags want,VkMemoryPropertyFlags avoid) {(void)bits;(void)want;(void)avoid;return 0;}
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p,VkFormat f,VkFormatProperties *o) {
    (void)p;(void)f;*o=(VkFormatProperties){.optimalTilingFeatures=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT};
}
static VkResult vkCreateImage(VkDevice dev,const VkImageCreateInfo *ci,const VkAllocationCallbacks *a,VkImage *out) {
    (void)dev;(void)a; if(++create_calls==fail_n && fail_alloc==1)return VK_ERROR_OUT_OF_DEVICE_MEMORY;assert(nimages<16);assert(ci->samples==VK_SAMPLE_COUNT_1_BIT);
    assert(ci->usage==(VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    assert(ci->imageType==VK_IMAGE_TYPE_2D && ci->arrayLayers==1 && ci->mipLevels==1);
    *out=(VkImage)(uintptr_t)(nimages+1); images[nimages++]=(vkimg_t){.img=*out,.fmt=ci->format,.w=ci->extent.width,.h=ci->extent.height,.d=1,.layers=1,.levels=1,.samples=1};return VK_SUCCESS;
}
static void vkGetImageMemoryRequirements(VkDevice d,VkImage im,VkMemoryRequirements *r) {(void)d;(void)im;*r=(VkMemoryRequirements){.size=4096,.memoryTypeBits=1};}
static VkResult vkAllocateMemory(VkDevice d,const VkMemoryAllocateInfo *a,const VkAllocationCallbacks *p,VkDeviceMemory *out) {(void)d;(void)a;(void)p;direct_allocs++;if(fail_alloc==2 && create_calls==fail_n)return VK_ERROR_OUT_OF_DEVICE_MEMORY;*out=(VkDeviceMemory)(uintptr_t)1;return VK_SUCCESS;}
static VkResult vkBindImageMemory(VkDevice d,VkImage i,VkDeviceMemory m,VkDeviceSize off) {(void)d;(void)i;(void)m;bound_offset=off;return fail_alloc==3 && create_calls==fail_n?VK_ERROR_OUT_OF_DEVICE_MEMORY:VK_SUCCESS;}
static void vkCmdPipelineBarrier(VkCommandBuffer cb,VkPipelineStageFlags srcstage,VkPipelineStageFlags dststage,VkDependencyFlags flags,uint32_t nm,const VkMemoryBarrier *mb,uint32_t nb,const VkBufferMemoryBarrier *bb,uint32_t ni,const VkImageMemoryBarrier *ib) {
    (void)cb;(void)srcstage;(void)dststage;(void)flags;(void)nm;(void)mb;(void)nb;(void)bb;assert(ni==1);assert(ib->oldLayout==VK_IMAGE_LAYOUT_UNDEFINED && ib->newLayout==VK_IMAGE_LAYOUT_GENERAL);barriers++;
}
static VkDeviceMemory vk_image_memory(const VkMemoryRequirements *r,uint32_t type,VkDeviceSize *off,void **sub) {
    (void)r;(void)type;pool_calls++;*off=0;*sub=NULL;if(fail_alloc==2 && create_calls==fail_n)return VK_NULL_HANDLE;
    if(!dedicated){*off=4096;*sub=&slot_cookie;}return (VkDeviceMemory)(uintptr_t)1;
}
static void vkDestroyImage(VkDevice dev,VkImage im,const VkAllocationCallbacks *a) {(void)dev;(void)a;assert((uintptr_t)im>2);destroyed++;}
static void vk_defer_free_image(VkImage im,VkDeviceMemory m) {assert((uintptr_t)im>2 && m);retired++;direct_retired++;}
static void vk_defer_free_image_sub(VkImage im,void *sub) {assert((uintptr_t)im>2 && sub==&slot_cookie);retired++;pooled_retired++;}
static int depth_scale(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,VkImageSubresourceLayers ss,VkImageSubresourceLayers ds,const p_copy_t2t *c) {(void)cb;(void)s;(void)d;(void)ss;(void)ds;(void)c;abort();}
static int masked_clears;   // tex_clear_masked is a draw (a pipeline and a pass): counted here, its draw is not run
static int tex_clear_masked(VkCommandBuffer cb,const p_clear_tex *c,VkImageSubresourceLayers l) {(void)cb;(void)c;(void)l;masked_clears++;return 1;}
static void vkCmdCopyImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageCopy *r) {
    (void)cb;(void)sl;(void)dl;assert(n==1);copies++;last_copy=*r;last_copy_src=s;last_copy_dst=d;
}
static void vkCmdResolveImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageResolve *r) {
    (void)cb;(void)sl;(void)dl;assert(n==1);assert(by_handle(s)->fmt==by_handle(d)->fmt);assert(by_handle(s)->samples>1 && by_handle(d)->samples==1);
    resolves++;last_resolve=*r;last_resolve_src=s;last_resolve_dst=d;
}
static void vkCmdBlitImage(VkCommandBuffer cb,VkImage s,VkImageLayout sl,VkImage d,VkImageLayout dl,uint32_t n,const VkImageBlit *r,VkFilter filter) {
    (void)cb;(void)sl;(void)dl;assert(n==1);blits++;last_blit=*r;blit_src_fmt=by_handle(s)->fmt;blit_dst_fmt=by_handle(d)->fmt;last_blit_filter=filter;
}
static void vkCmdClearColorImage(VkCommandBuffer cb,VkImage im,VkImageLayout l,const VkClearColorValue *v,uint32_t n,const VkImageSubresourceRange *r) {(void)cb;(void)l;(void)r;assert(n==1);last_clear=*v;last_clear_im=im;}
static void vkCmdClearDepthStencilImage(VkCommandBuffer cb,VkImage im,VkImageLayout l,const VkClearDepthStencilValue *v,uint32_t n,const VkImageSubresourceRange *r) {(void)cb;(void)im;(void)l;(void)v;(void)n;(void)r;abort();}
// t2t_lin_back's copy-back is off by default (DM_VK_LIN_COPY_BACK unset), so vk_buf_at and the rest are never reached (transfer_image logs the images it makes)
#define VKLOG(...) ((void)0)
static int vk_buf_at(uint64_t a,uint64_t n,VkBuffer *b,VkDeviceSize *o) {(void)a;(void)n;(void)b;(void)o;abort();}
static void vk_readback_unknown(void) {abort();}
void vk_gpu_wrote(uint64_t a,uint64_t n) {(void)a;(void)n;abort();}
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb,VkImage im,VkImageLayout l,VkBuffer b,uint32_t n,const VkBufferImageCopy *r) {(void)cb;(void)im;(void)l;(void)b;(void)n;(void)r;abort();}
// DM_VK_DEFER_CLEAR's deferred-clear forwarding is off by default (g_defer_clear == 0), so these are never reached
static int g_defer_clear, P_cleared;
static struct { int pass_open; uint32_t pass_w, pass_h; } S;
static struct { vkimg_t *im; } P_att[9];
static VkRenderingAttachmentInfo P_da, P_sa;
// blit_draw (a blit drawn instead of transfer images) is the Vulkan device's: here every blit takes the transfer path, which these cases check
static int blit_draw(VkCommandBuffer cb,vkimg_t *s,vkimg_t *d,const vkfmt_t *sf,const vkfmt_t *df,VkImageSubresourceLayers ss,VkImageSubresourceLayers ds,const p_copy_t2t *c,int mir) {(void)cb;(void)s;(void)d;(void)sf;(void)df;(void)ss;(void)ds;(void)c;(void)mir;return 0;}
/* FUNCTIONS */
static p_copy_t2t setup(int fmt,VkFormat sf,VkFormat df) {
    src=(tex_t){.d={.format=fmt}};dst=src;nimages=2;copies=blits=resolves=retired=barriers=same_image=red_calls=0;fail_alloc=dedicated=direct_allocs=pool_calls=pooled_retired=direct_retired=destroyed=0;bound_offset=0;create_calls=0;fail_n=1;
    images[0]=(vkimg_t){.img=(VkImage)(uintptr_t)1,.fmt=sf,.w=32,.h=32,.d=1,.levels=2,.layers=4,.samples=1,.aspect=VK_IMAGE_ASPECT_COLOR_BIT};
    images[1]=images[0];images[1].img=(VkImage)(uintptr_t)2;images[1].fmt=df;
    return (p_copy_t2t){.src=&src,.dst=&dst,.sr={1,2,1,4,4,1},.dr={3,4,2,4,4,1},.has_sv=1,.has_dv=1,.sv={.set_levels=1,.base_level=1},.dv={.set_levels=1,.base_level=1}};
}
int main(int argc,char **argv) {
    assert(argc==2);
    // the other cases check transfer images made and retired per copy (DM_VK_XFER_KEEP=0); "keep" checks the kept ones
    if(strcmp(argv[1],"keep"))setenv("DM_VK_XFER_KEEP","0",1);
    if(!strcmp(argv[1],"keep")) {
        setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM);
        VkImage a=transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8),b=transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8);
        assert(a && a==b && create_calls==1 && !retired && barriers==2);   // the same image again, a layout barrier before each use
        VkImage c=transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,16,8),d=transfer_image(vk_cmd(),VK_FORMAT_B8G8R8A8_SRGB,8,8);
        assert(c!=a && d!=a && d!=c && create_calls==3 && !retired);   // another size or format: an image of its own
        assert(transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,16,8)==c && create_calls==3);
    }
    if(!strcmp(argv[1],"memory")) for(int own=0;own<2;own++) {
        setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_R8G8B8A8_UNORM);dedicated=own;
        assert(transfer_image(vk_cmd(),VK_FORMAT_R8G8B8A8_SRGB,8,8));
        assert(pool_calls==1 && direct_allocs==0 && retired==1 && !destroyed);
        assert(bound_offset==(own?0:4096) && pooled_retired==!own && direct_retired==own);
    }
    if(!strcmp(argv[1],"memory_failure")) for(int failure=1;failure<=3;failure++) for(int path=0;path<3;path++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,path==1?VK_FORMAT_R8G8B8A8_UNORM:VK_FORMAT_R8G8B8A8_SRGB,path==1?VK_FORMAT_R8G8B8A8_SRGB:VK_FORMAT_R8G8B8A8_UNORM);
        fail_alloc=failure;if(path==0){images[0].samples=4;c.flags=DM_COPY_RESOLVE;c.sv.base_level=0;}else{c.dr.width=c.dr.height=8;}
        copy_t2t(&c);assert(!copies && !blits && !resolves && red_calls==1);
        assert(destroyed==(failure==2) && retired==(failure==3));
    }
    if(!strcmp(argv[1],"memory_failure")) for(int failure=1;failure<=3;failure++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_UNORM);
        fail_alloc=failure;fail_n=2;c.dr.width=c.dr.height=8;copy_t2t(&c);
        // The source staging copy may exist, but a failed second temporary must
        // not blit or write the destination; both allocated images retire safely.
        assert(copies==1 && last_copy_dst!=images[1].img && !blits && !resolves && red_calls==1);
        assert(destroyed==(failure==2) && retired==1+(failure==3));
    }
    const int fmt[]={NVN_FORMAT_RGBA8_SRGB,NVN_FORMAT_RGBX8_SRGB,NVN_FORMAT_BGRA8_SRGB,NVN_FORMAT_BGRX8_SRGB};
    const VkFormat srgb[]={VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_SRGB}, unorm[]={VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_B8G8R8A8_UNORM};
    if(!strcmp(argv[1],"resolve_invalid")) for(int invalid=0;invalid<3;invalid++) {
        p_copy_t2t c=setup(NVN_FORMAT_RGBA8_SRGB,VK_FORMAT_R8G8B8A8_SRGB,VK_FORMAT_B8G8R8A8_UNORM);
        images[0].samples=4;c.flags=DM_COPY_RESOLVE;c.sv.base_level=0;
        if(invalid==0)dst.d.format=NVN_FORMAT_BGRA8_SRGB; // different logical families
        if(invalid==2) { // a depth resolve cannot use a color temporary or a format-changing raw copy
            src.d.format=NVN_FORMAT_DEPTH32F;dst.d.format=NVN_FORMAT_DEPTH16;
            images[0].fmt=VK_FORMAT_D32_SFLOAT;images[1].fmt=VK_FORMAT_D16_UNORM;
            images[0].aspect=images[1].aspect=VK_IMAGE_ASPECT_DEPTH_BIT;
        }
        copy_t2t(&c);assert(!copies && !resolves && !blits && !retired && nimages==2 && red_calls==1);
    }
    for(int f=0;f<4;f++) {
        if(!strcmp(argv[1],"copy")) for(int reverse=0;reverse<2;reverse++) {
            p_copy_t2t c=setup(fmt[f],reverse?unorm[f/2]:srgb[f/2],reverse?srgb[f/2]:unorm[f/2]);copy_t2t(&c);
            assert(copies==1 && !blits && !resolves && !retired);assert(last_copy.srcSubresource.mipLevel==1 && last_copy.srcSubresource.baseArrayLayer==1);
            assert(last_copy.dstSubresource.mipLevel==1 && last_copy.dstSubresource.baseArrayLayer==2);assert(last_copy.extent.width==4 && last_copy.extent.height==4);
        }
        if(!strcmp(argv[1],"resolve")) for(int shared=0;shared<2;shared++) {
            p_copy_t2t c=setup(fmt[f],srgb[f/2],shared?unorm[f/2]:srgb[f/2]);images[0].samples=4;c.sv.base_level=0;c.flags=DM_COPY_RESOLVE;copy_t2t(&c);
            assert(resolves==1 && !blits && copies==shared && retired==shared);assert(last_resolve_src==images[0].img && last_resolve.srcSubresource.baseArrayLayer==1);
            if(shared) {assert(last_resolve.dstSubresource.mipLevel==0 && last_resolve.dstSubresource.baseArrayLayer==0);assert(last_copy_src==last_resolve_dst && last_copy_dst==images[1].img);assert(last_copy.dstSubresource.mipLevel==1 && last_copy.dstSubresource.baseArrayLayer==2);assert(last_copy.dstOffset.x==3 && last_copy.dstOffset.y==4);}
        }
        if(!strcmp(argv[1],"clear_view")) for(int srgb_view=0;srgb_view<2;srgb_view++) {
            setup(fmt[f],srgb[f/2],unorm[f/2]);
            int linear=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;
            dst.d.format=srgb_view?linear:fmt[f];
            p_clear_tex c={.tex=&dst,.r={0,0,0,32,32,1},.mask=0xf,.c.f={0.5f,0.25f,0.75f,0.25f},.has_view=1,.view={.set_format=1,.format=srgb_view?fmt[f]:linear}};
            clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.73535698f:0.5f))<0.00001f && last_clear.float32[3]==0.25f);
            // A dormant view format must not override the texture's format.
            c.view.set_format=0;clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.5f:0.73535698f))<0.00001f);
            c.view.set_format=1;c.has_view=0;clear_tex(&c);assert(fabsf(last_clear.float32[0]-(srgb_view?0.5f:0.73535698f))<0.00001f);
        }
        if(!strcmp(argv[1],"clear")) for(int shared=0;shared<2;shared++) {
            setup(fmt[f],srgb[f/2],shared?unorm[f/2]:srgb[f/2]);
            p_clear_tex c={.tex=&dst,.r={0,0,0,32,32,1},.mask=0xf,.c.f={0.5f,0.0031308f,1.0f,0.25f}};clear_tex(&c);
            assert(fabsf(last_clear.float32[0]-(shared?0.73535698f:0.5f))<0.00001f);
            assert(fabsf(last_clear.float32[1]-(shared?0.04044994f:0.0031308f))<0.00001f);
            assert(fabsf(last_clear.float32[2]-1.0f)<0.00001f && last_clear.float32[3]==0.25f);
        }
        if(!strcmp(argv[1],"clear_part")) {   // a region smaller than the level: a cleared image of its size is copied into each layer of it, the rest stays
            setup(fmt[f],srgb[f/2],unorm[f/2]);
            p_clear_tex c={.tex=&dst,.r={3,5,1,8,6,2},.c.f={0.5f,0.5f,0.5f,1.0f},.has_view=1,.view={.set_levels=1,.base_level=1}};clear_tex(&c);
            assert(nimages==3 && images[2].w==8 && images[2].h==6 && images[2].fmt==images[1].fmt);assert(last_clear_im==images[2].img);
            assert(copies==2 && last_copy_src==images[2].img && last_copy_dst==images[1].img);
            assert(last_copy.dstOffset.x==3 && last_copy.dstOffset.y==5 && last_copy.dstOffset.z==0 && last_copy.extent.width==8 && last_copy.extent.height==6);
            assert(last_copy.dstSubresource.mipLevel==1 && last_copy.dstSubresource.baseArrayLayer==2 && last_copy.dstSubresource.layerCount==1);
            setup(fmt[f],srgb[f/2],unorm[f/2]);c.r=(__typeof__(c.r)){0,0,0,16,16,1};clear_tex(&c);assert(!copies && last_clear_im==images[1].img && !red_calls);   // all of level 1
            // past the edge, negative offsets and too many layers: cut to the level (16x16, 4 layers)
            setup(fmt[f],srgb[f/2],unorm[f/2]);c.r=(__typeof__(c.r)){8,12,3,16,9,9};clear_tex(&c);
            assert(copies==1 && images[2].w==8 && images[2].h==4 && last_copy.dstOffset.x==8 && last_copy.dstOffset.y==12 && last_copy.extent.width==8 && last_copy.extent.height==4 && last_copy.dstSubresource.baseArrayLayer==3);
            setup(fmt[f],srgb[f/2],unorm[f/2]);c.r=(__typeof__(c.r)){-4,-2,0,10,6,1};clear_tex(&c);
            assert(copies==1 && images[2].w==6 && images[2].h==4 && !last_copy.dstOffset.x && !last_copy.dstOffset.y);
            // nothing left: no image, no copy, no clear
            const __typeof__(c.r) none[]={{16,0,0,4,4,1},{0,20,0,4,4,1},{0,0,0,0,4,1},{0,0,0,-3,4,1},{-8,0,0,8,4,1}};
            for(unsigned k=0;k<sizeof none/sizeof*none;k++) {setup(fmt[f],srgb[f/2],unorm[f/2]);last_clear_im=0;c.r=none[k];clear_tex(&c);assert(!copies && nimages==2 && !last_clear_im);}
            // a 3D texture, 8 slices deep in level 1: some slices only are a part, all of them are not
            setup(fmt[f],srgb[f/2],unorm[f/2]);images[1].layers=1;images[1].d=16;c.r=(__typeof__(c.r)){0,0,6,16,16,5};clear_tex(&c);
            assert(copies==2 && images[2].w==16 && last_copy.dstOffset.z==7 && last_copy.dstSubresource.baseArrayLayer==0);
            setup(fmt[f],srgb[f/2],unorm[f/2]);images[1].layers=1;images[1].d=16;c.r=(__typeof__(c.r)){0,0,0,16,16,8};clear_tex(&c);assert(!copies && last_clear_im==images[1].img);
        }
        if(!strcmp(argv[1],"clear_mask")) {   // a clear of some channels only (Persona 5 Royal's alpha-only clear, mask 0x8) is the masked draw with DM_VK_TEX_CLEAR_MASK=1, not ClearColorImage
            setup(fmt[f],srgb[f/2],srgb[f/2]);masked_clears=0;last_clear=(VkClearColorValue){{-1,-1,-1,-1}};
            p_clear_tex c={.tex=&dst,.r={0,0,0,32,32,1},.mask=0x8,.c.f={0,0,0,1}};
            setenv("DM_VK_TEX_CLEAR_MASK","0",1);clear_tex(&c);   // off (the default): the whole clear, as before
            assert(masked_clears==0 && last_clear.float32[3]==1);
            last_clear=(VkClearColorValue){{-1,-1,-1,-1}};
            setenv("DM_VK_TEX_CLEAR_MASK","1",1);clear_tex(&c);
            assert(masked_clears==1 && last_clear.float32[0]==-1);
            c.mask=0xf;clear_tex(&c);assert(masked_clears==1 && last_clear.float32[3]==1);
        }
        if(!strcmp(argv[1],"blit")) for(int mirror=0;mirror<2;mirror++) {
            p_copy_t2t c=setup(fmt[f],unorm[f/2],unorm[f/2]);if(mirror)c.flags=8;else c.dr.width=c.dr.height=8;copy_t2t(&c);
            assert(blits==1 && copies==2 && retired==2);assert(blit_src_fmt==srgb[f/2] && blit_dst_fmt==srgb[f/2]);
            if(mirror)assert(last_blit.dstOffsets[0].y>last_blit.dstOffsets[1].y);
            assert(last_copy.dstSubresource.baseArrayLayer==2 && last_copy.dstSubresource.mipLevel==1);
            c=setup(fmt[f],unorm[f/2],unorm[f/2]);dst.d.format=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;copy_t2t(&c);
            assert(blits==1 && copies==1 && retired==1);assert(blit_src_fmt==srgb[f/2] && blit_dst_fmt==unorm[f/2]);
            // A conversion over the exact same aliased region must still execute.
            c=setup(fmt[f],unorm[f/2],unorm[f/2]);dst.d.format=f<2?NVN_FORMAT_RGBA8:NVN_FORMAT_BGRA8;
            same_image=1;c.dr=c.sr;copy_t2t(&c);assert(blits==1 && copies==1 && retired==1);
        }
    }
    if(!strcmp(argv[1],"depth_stencil")) {
        const VkImageAspectFlags ds_both=VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;
        p_copy_t2t c=setup(NVN_FORMAT_DEPTH24_STENCIL8,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT);
        images[0].aspect=images[1].aspect=ds_both;copy_t2t(&c);
        assert(copies==1 && !blits && !resolves);
        assert(last_copy.srcSubresource.aspectMask==ds_both && last_copy.dstSubresource.aspectMask==ds_both);

        c=setup(NVN_FORMAT_DEPTH24_STENCIL8,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT);
        images[0].aspect=images[1].aspect=ds_both;same_image=1;c.dr=c.sr;c.dv=c.sv;copy_t2t(&c);
        assert(copies==0 && !blits && !resolves);

        c=setup(NVN_FORMAT_STENCIL8,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT);
        images[0].aspect=images[1].aspect=ds_both;copy_t2t(&c);
        assert(copies==1 && !blits && !resolves);
        assert(last_copy.srcSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT && last_copy.dstSubresource.aspectMask==VK_IMAGE_ASPECT_STENCIL_BIT);

        c=setup(NVN_FORMAT_DEPTH24_STENCIL8,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D24_UNORM_S8_UINT);
        images[0].aspect=images[1].aspect=ds_both;c.flags=CF_MIRROR_Y|1u;copy_t2t(&c);
        assert(blits==1 && !copies && last_blit_filter==VK_FILTER_NEAREST);
        assert(last_blit.srcSubresource.aspectMask==ds_both && last_blit.dstSubresource.aspectMask==ds_both);
    }
    puts("texture transfer command contract passed");
}
