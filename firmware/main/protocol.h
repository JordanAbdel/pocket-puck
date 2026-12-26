/* The sound format and the puck's states. */
#pragma once

#define PROTO_RATE 16000
#define PROTO_MIC_FRAME_SAMPLES 320 /* 20 ms */

typedef enum {
    PUCK_BOOT = 0,   /* local only: starting up */
    PUCK_OFFLINE,    /* local only: cannot be talked to; the caption says why */
    PUCK_IDLE,
    PUCK_LISTENING,
    PUCK_THINKING,
    PUCK_SPEAKING,
    PUCK_ACTING,
    PUCK_ERROR,
    PUCK_STATE_COUNT,
} puck_state_t;
