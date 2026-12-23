#include "audio/dsp/frame_fifo.h"

struct wp_frame_fifo {
    int frame_size;
    int hop;
    int latency_samples;
    float *input;
    float *output;
    int input_count;
    int output_count;
};

static int gcd_int(int a, int b) {
    while (b != 0) {
        int t = a % b;
        a = b;
        b = t;
    }
    return a;
}

wp_frame_fifo_t *wp_frame_fifo_create(int frame_size, int hop) {
    if (frame_size < 1 || hop < 1) return NULL;
    wp_frame_fifo_t *f = (wp_frame_fifo_t *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->frame_size = frame_size;
    f->hop = hop;
    f->latency_samples = hop - gcd_int(frame_size, hop);
    f->input = (float *)calloc((size_t)(frame_size + hop), sizeof(float));
    f->output = (float *)calloc((size_t)(f->latency_samples + frame_size + hop), sizeof(float));
    if (!f->input || !f->output) {
        wp_frame_fifo_destroy(f);
        return NULL;
    }
    f->output_count = f->latency_samples;
    return f;
}

void wp_frame_fifo_destroy(wp_frame_fifo_t *f) {
    if (!f) return;
    free(f->input);
    free(f->output);
    free(f);
}

int wp_frame_fifo_latency_samples(const wp_frame_fifo_t *f) {
    return f ? f->latency_samples : 0;
}

void wp_frame_fifo_push_input(wp_frame_fifo_t *f, const float *frame) {
    memcpy(f->input + f->input_count, frame, (size_t)f->frame_size * sizeof(float));
    f->input_count += f->frame_size;
}

bool wp_frame_fifo_pop_block(wp_frame_fifo_t *f, float *block) {
    if (f->input_count < f->hop) return false;
    memcpy(block, f->input, (size_t)f->hop * sizeof(float));
    f->input_count -= f->hop;
    if (f->input_count > 0) {
        memmove(f->input, f->input + f->hop, (size_t)f->input_count * sizeof(float));
    }
    return true;
}

void wp_frame_fifo_push_block(wp_frame_fifo_t *f, const float *block) {
    memcpy(f->output + f->output_count, block, (size_t)f->hop * sizeof(float));
    f->output_count += f->hop;
}

bool wp_frame_fifo_pop_output(wp_frame_fifo_t *f, float *frame) {
    if (f->output_count < f->frame_size) return false;
    memcpy(frame, f->output, (size_t)f->frame_size * sizeof(float));
    f->output_count -= f->frame_size;
    if (f->output_count > 0) {
        memmove(f->output, f->output + f->frame_size, (size_t)f->output_count * sizeof(float));
    }
    return true;
}
