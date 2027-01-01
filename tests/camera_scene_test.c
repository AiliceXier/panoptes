#include "../main/camera_scene.h"
#include "../main/camera_quality.h"
#include <assert.h>
#include <stdio.h>

static void test_quality_feedback(void)
{
    camera_quality_window_t window = {0};
    // Seven costly frames still dominate a window whose eighth frame is small.
    for (unsigned i = 0; i < 7; i++)
        assert(camera_quality_next(&window, 26, 12000, true, 80000, 80000) == 26);
    assert(camera_quality_next(&window, 26, 4000, false, 10, 10) == 26);
    assert(window.frames == 7);
    assert(camera_quality_next(&window, 26, 4000, true, 20000, 20000) == 28);
    assert(window.frames == 0);

    // Easy frames can improve quality; a single oversized capture resets that history.
    for (unsigned i = 0; i < 7; i++)
        assert(camera_quality_next(&window, 28, 4000, true, 20000, 20000) == 28);
    assert(camera_quality_next(&window, 28, 4000, true, 20000, 20000) == 26);
    assert(camera_quality_next(&window, 26, 4000, true, 20000, 20000) == 26);
    assert(camera_quality_next(&window, 26, MAX_JPEG + 1, false, 0, 0) == 28);
    assert(window.frames == 0);

    // The radio has spare capacity but a slow sensor leaves no frame-time margin.
    for (unsigned i = 0; i < 8; i++)
        assert(camera_quality_next(&window, 28, 4000, true, 25000, 105000) == 28);

    // A slow link can require more compression even with small images.
    for (unsigned i = 0; i < 7; i++)
        assert(camera_quality_next(&window, 28, 4000, true, 110000, 110000) == 28);
    assert(camera_quality_next(&window, 28, 4000, true, 10000, 10000) == 30);
    assert(camera_quality_next(&window, 42, MAX_JPEG + 1, false, 0, 0) == 42);
    for (unsigned i = 0; i < 8; i++)
        assert(camera_quality_next(&window, 20, 4000, true, 20000, 20000) == 20);
}

int main(void)
{
    test_quality_feedback();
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
