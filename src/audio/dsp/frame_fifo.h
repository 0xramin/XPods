#ifndef XPODS_AUDIO_DSP_FRAME_FIFO_H
#define XPODS_AUDIO_DSP_FRAME_FIFO_H

#include "common/win32_sync.h"

typedef struct wp_frame_fifo wp_frame_fifo_t;

wp_frame_fifo_t *wp_frame_fifo_create(int frame_size, int hop);
void wp_frame_fifo_destroy(wp_frame_fifo_t *f);

int wp_frame_fifo_latency_samples(const wp_frame_fifo_t *f);
void wp_frame_fifo_push_input(wp_frame_fifo_t *f, const float *frame);
bool wp_frame_fifo_pop_block(wp_frame_fifo_t *f, float *block);
void wp_frame_fifo_push_block(wp_frame_fifo_t *f, const float *block);
bool wp_frame_fifo_pop_output(wp_frame_fifo_t *f, float *frame);

#endif /* XPODS_AUDIO_DSP_FRAME_FIFO_H */
