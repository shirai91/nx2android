#pragma once
#include "gfx_vk.h"

int vk_lsfg_validate_dll(const void *data, size_t size);

// Poll and record on the present thread. The front end reads availability atomically.
int vk_lsfg_poll(uint64_t now_ns);
int vk_lsfg_available(void);
int vk_lsfg_retry_pending(uint64_t now_ns);
int vk_lsfg_prepare(VkExtent2D size, const VkOffset3D offsets[2], int allow_build);
int vk_lsfg_has_history(void);
void vk_lsfg_forget(void);
void vk_lsfg_destroy(void);   // releases size-dependent resources; the queue must be idle
// Interpolation returns the cropped, upright output and writes its matching sampled view.
VkImage vk_lsfg_record(VkCommandBuffer cb, VkImage source, int interpolate, VkImageView *midpoint_view);
void vk_lsfg_submitted(void);
