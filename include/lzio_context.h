#pragma once

typedef struct lzio_context lzio_context_t;
typedef void (*lzio_event_cb_t)(const lzio_context_t *ctx);

#include <liburing.h>


#include "lzio_pipe_pool.h"
#include "lzio_context_pool.h"


#define NAME str_int_map
#define KEY_TY char *
#define VAL_TY int
#define KEY_CSTRING // 문자열 비교 및 해쉬함수 자동 지정
#include "verstable.h"


#define LZIO_PATH_MAX 1024
#define LZIO_HALF_PATH_MAX ((LZIO_PATH_MAX) >> 1)


typedef enum {
    OP_MULTISHOT_ACCEPT = 1,
    OP_MULTISHOT_READ,
    OP_SEND,
    OP_SENDFILE,
    OP_CLOSE,
} lzio_io_type_t;


struct lzio_data_context {
    uint8_t *read_data;
    size_t read_bytes;

    uint8_t *send_data;
    size_t send_total_bytes;
    size_t sent_bytes;
};


struct lzio_file_context {
    // path 배열 공간 절약해본다. 꼭 필요한 경우는 lzio_util.c 의 get_path_from_direct_fd 함수 참고
    // char path[LZIO_PATH_MAX];

    off_t offset;        // 현재 파일 읽기 오프셋
    size_t bytes_left;   // 남은 전송 바이트 수
    size_t buffered;     // splice_in 으로 파이프에 들어간 바이트 수

    int file_fd_index;
    lzio_pipe_pair_t *pipe;

    struct statx statx_buf __attribute__((aligned(64)));

    enum {
        LZIO_STATE_SPLICE_IN,
        LZIO_STATE_SPLICE_OUT
    } state;
};


struct lzio_resource_context {
    struct io_uring *ring;

    str_int_map opened_file_map; // direct fd index map (for opened static file)
    lzio_pipe_pool_t *pipe_pool;
    lzio_context_pool_t *context_pool;
    
    struct io_uring_buf_ring *provided_buffer_ring;
    uint8_t *provided_buffer_pool;
    unsigned provided_buffer_num;
    unsigned provided_buffer_size;
    unsigned provided_buffer_gid;
};


typedef struct lzio_context {
    int type;   // OP_ACCEPT, OP_READ, OP_SEND, OP_SEND_FILE 등
    int state;  // 잔여 데이터 재전송 등 세부 상태 관리가 필요한 OP 들을 위한 필드

    struct sockaddr client_addr;
    socklen_t client_addr_len;

    struct lzio_data_context data;
    struct lzio_file_context file;

    struct lzio_resource_context resource;

    int client_fd_index; // direct fd index
    
    // event callback
    lzio_event_cb_t accept_event_cb;
    lzio_event_cb_t read_event_cb;
    lzio_event_cb_t send_event_cb;
    lzio_event_cb_t send_complete_event_cb;
} lzio_context_t;

