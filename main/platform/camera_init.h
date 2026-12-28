#pragma once

#include "esp_camera.h"

// The main task owns sensor configuration, capture and recovery for the lifetime
// of the application. Start the selected stream after camera_start() returns.
void camera_start(void);
void camera_capture_loop(void);

// One stream consumer. Wait at most 100 ms for a fresh, validated JPEG.
// Return each non-NULL frame exactly once from the same task, even on send errors.
camera_fb_t *camera_frame_get(void);
void camera_frame_return(camera_fb_t *fb);
