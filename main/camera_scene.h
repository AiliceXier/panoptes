#pragma once
#include <stdint.h>
#include <stdlib.h>
#include "wire.h"

// At the configured ~15 capture attempts/s a 60 s scene has about 900 samples.
enum { SCENE_CAPACITY = 1024, SCENE_DURATION_US = 60000000 };

typedef struct {
    uint32_t samples, invalid, oversized, max_bytes;
    uint64_t jpeg_bytes;
    uint32_t sizes[SCENE_CAPACITY];
} camera_scene_t;

static inline void camera_scene_add(camera_scene_t *scene, uint32_t jpeg_size)
{
    if (!jpeg_size) {
        scene->invalid++;
        return;
    }
    if (scene->samples < SCENE_CAPACITY) scene->sizes[scene->samples] = jpeg_size;
    scene->samples++;
    scene->jpeg_bytes += jpeg_size;
    if (jpeg_size > scene->max_bytes) scene->max_bytes = jpeg_size;
    if (jpeg_size > MAX_JPEG) scene->oversized++;
}

static inline int camera_scene_compare(const void *left, const void *right)
{
    uint32_t a = *(const uint32_t *)left, b = *(const uint32_t *)right;
    return (a > b) - (a < b);
}

static inline int64_t camera_scene_p95(camera_scene_t *scene)
{
    uint32_t count = scene->samples;
    if (!count || count > SCENE_CAPACITY) return -1;
    qsort(scene->sizes, count, sizeof(scene->sizes[0]), camera_scene_compare);
    // Nearest rank ceil(0.95*N) equals N - floor(N/20), one-based.
    return scene->sizes[count - count / 20 - 1];
}
