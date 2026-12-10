"""Exercise LSFG setup and retry with deterministic allocation failures and a fake clock."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import csrc


class LsfgResourceRetry(unittest.TestCase):
    def test_resource_failures_rebuild_at_the_same_extent(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is required')
        src = csrc.read('nxnative/dm/android/gfx_vk_lsfg.c')
        program = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>
#define VKLOG(...) ((void)0)
static uint64_t now;
static void read_time(struct timespec *t) { t->tv_sec = now / 1000000000ull; t->tv_nsec = now % 1000000000ull; }
#define clock_gettime(id, t) read_time(t)
''' + csrc.between(src, 'static uint64_t retry_at_ns;', 'static struct stat observed_file;') + r'''
static unsigned file_epoch = 1, builds, graphs, waits;
static VkResult pipeline_error, graph_error;
static struct { unsigned epoch; } programs;
static struct { unsigned epoch; int ready; VkExtent2D size; VkOffset3D offsets[2]; } fg;
static int vk_lsfg_available(void) { return atomic_load(&available); }
static int wait_queue(void) { ++waits; return 0; }
static void vk_lsfg_forget(void) {}
static void vk_lsfg_destroy(void) { memset(&fg, 0, sizeof fg); }
static void destroy_programs(void) { programs.epoch = 0; }
static VkResult create_programs(void) {
    ++builds;
    if (!pipeline_error) programs.epoch = file_epoch;
    return pipeline_error;
}
static VkResult create_graph(void) { ++graphs; return graph_error; }
''' + csrc.function(src, 'static int build_failed(') + csrc.function(src, 'int vk_lsfg_prepare(') + r'''
static int prepare(void) {
    VkOffset3D offsets[2] = {{0,0,0}, {1280,720,1}};
    return vk_lsfg_prepare((VkExtent2D){1280,720}, offsets, 1);
}
int main(void) {
    atomic_store(&available, 1);
    const unsigned delays[] = {1,2,4,8,10,10};
    for (int stage=0; stage<2; ++stage) {
        if (stage == 0) pipeline_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        else graph_error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
        for (unsigned i=0; i<sizeof delays/sizeof delays[0]; ++i) {
            assert(!vk_lsfg_retry_pending(now));
            assert(!prepare() && vk_lsfg_available());
            assert((stage == 0 ? builds : graphs) == i + 1);
            now += delays[i] * 1000000000ull;
            assert(vk_lsfg_retry_pending(now-1) && !vk_lsfg_retry_pending(now));
        }
        pipeline_error = graph_error = VK_SUCCESS;
        assert(prepare() && prepare() && fg.ready && !vk_lsfg_retry_pending(now));
        if (stage == 0) { assert(builds == 7 && graphs == 1); vk_lsfg_destroy(); graphs = 0; }
        else assert(builds == 7 && graphs == 7);
    }
    VkOffset3D offsets[2] = {{0,0,0}, {1280,720,1}};
    assert(vk_lsfg_prepare((VkExtent2D){1280,720}, offsets, 0));
    assert(!vk_lsfg_prepare((VkExtent2D){1920,1080}, offsets, 0));
    assert(!waits && graphs == 7 && fg.ready && fg.size.width == 1280);
    vk_lsfg_destroy();
    assert(!vk_lsfg_prepare((VkExtent2D){1280,720}, offsets, 0) && graphs == 7);
    graph_error = VK_ERROR_DEVICE_LOST;
    assert(!prepare() && !vk_lsfg_available() && !vk_lsfg_retry_pending(now));
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / 'retry.c', Path(tmp) / 'retry'
            c.write_text(program, encoding='utf-8')
            headers = csrc.REPO / 'nxnative/dm/third_party/vulkan-headers/include'
            subprocess.run([cc, '-std=c11', '-I', str(headers), str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
