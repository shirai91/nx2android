// nv:: (the GPU driver glue layer beneath NVN: creates transfer memory, connects to the nvdrv service). NVN has been replaced wholesale with a host null device, so this layer has nothing to do.
// The allocator callbacks were recorded in host globals, but nothing used them; the SDK setters must install them for NvOs allocations, including movie extractor allocations.
#include "../host/hle.h"

typedef void *(*nv_alloc_fn)(unsigned long size, unsigned long align, void *user);
typedef void (*nv_free_fn)(void *p, void *user);
typedef void *(*nv_realloc_fn)(void *p, unsigned long size, void *user);
struct nv_allocator { nv_alloc_fn alloc; nv_free_fn free; nv_realloc_fn realloc; void *user; };
struct nv_allocator g_nv_alloc, g_nv_devtools_alloc;

#define WHY "NVN has been replaced wholesale with a host null device, so the driver glue layer has nothing to do"
HLE_FORCE("_ZN2nv18InitializeGraphicsEPvm", WHY, void, h_nv_Init, void *mem, unsigned long size) { (void)mem; (void)size; }
HLE_FORCE("_ZN2nv16FinalizeGraphicsEv", WHY, void, h_nv_Fin, void) {}
// Graphics memory statistics (Webbed, GameMaker runner, SDK 12: its memory report at boot, main+0xbc21f0). The SDK's versions read the driver object InitializeGraphics never made
// (a null read at sdk+0x3e8b08). nv::MemoryInfo is 4 sizes (the game reads +0x0..+0x18), all 0 here: the host's memory is not the driver's
HLE_FORCE("_ZN2nv22DumpGraphicsMemoryInfoEv", WHY "; nothing to print", void, h_nv_DumpMem, void) {}
HLE_FORCE("_ZN2nv21GetGraphicsMemoryInfoEPNS_10MemoryInfoE", WHY "; all sizes 0", void, h_nv_GetMem, void *info) { memset(info, 0, 0x20); }
