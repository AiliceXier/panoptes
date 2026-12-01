#include "../main/camera_scene.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    camera_scene_t scene = {0};
    camera_scene_add(&scene, 0);
    assert(scene.invalid == 1 && scene.samples == 0 && camera_scene_p95(&scene) == -1);

    camera_scene_add(&scene, MAX_JPEG + 1);
    assert(camera_scene_p95(&scene) == MAX_JPEG + 1 && scene.oversized == 1);
    for (uint32_t size = 19; size > 0; size--) camera_scene_add(&scene, size);
    assert(scene.samples == 20 && scene.max_bytes == MAX_JPEG + 1);
    assert(scene.jpeg_bytes == MAX_JPEG + 1 + 190 && camera_scene_p95(&scene) == 19);
    camera_scene_add(&scene, MAX_JPEG);
    assert(scene.oversized == 1 && camera_scene_p95(&scene) == MAX_JPEG);

    camera_scene_t full = {0};
    for (unsigned i = 0; i < SCENE_CAPACITY; i++) camera_scene_add(&full, UINT32_MAX);
    assert(camera_scene_p95(&full) == UINT32_MAX);
    camera_scene_add(&full, 4);
    assert(camera_scene_p95(&full) == -1);
    assert(full.samples == SCENE_CAPACITY + 1 && full.oversized == SCENE_CAPACITY);
    assert(full.jpeg_bytes == (uint64_t)UINT32_MAX * SCENE_CAPACITY + 4);
    puts("camera scene statistics passed");
}
