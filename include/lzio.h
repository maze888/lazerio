#pragma once

#include "lzio_context.h"
#include "lzio_pipe_pool.h"
#include "lzio_context_pool.h"
#include "lzio_log.h"


// 서버 설정
struct lzio_config {
    char ip[16];
    uint16_t port;

    // io_uring queue depth
    unsigned queue_depth;

    // io_uring direct files
    unsigned max_direct_files;

    /*
     * [TCP 수신 크기와 GRO(Generic Receive Offload)]
     * - 커널은 쪼개져 들어온 TCP 패킷을 GRO를 통해 하나로 병합하여 수신 큐에 전달함.
     * - 기존 커널: 최대 64 KB (65,535 bytes)까지 병합
     * - 최신 커널 (BIG TCP): 100GbE+ 환경에서 최대 512 KB까지 병합
     */
    unsigned provided_buffer_num;
    unsigned provided_buffer_size; // 주석 참고하여 값 설정
    unsigned provided_buffer_gid;

    // io_uring cqe batch size
    unsigned cqe_batch_size;

    unsigned pipe_pool_size;
    unsigned context_pool_size;

    int max_conn; // 최대 동접 수
};


// 서버 상태
struct lzio_status {
    int curr_conn; // 접속된 커넥션 개수
    unsigned curr_used_direct_files; // used direct file index (0부터 시작하고 순차구조)
};


struct lzio {
    struct io_uring ring;
    struct io_uring_buf_ring *provided_buffer_ring;
    uint8_t *provided_buffer_pool;

    str_int_map opened_file_map;

    lzio_pipe_pool_t *pipe_pool;
    lzio_context_pool_t *context_pool;

    struct lzio_config config;
    struct lzio_status status;

    // event callback
    lzio_event_cb_t accept_event_cb;
    lzio_event_cb_t read_event_cb;
    lzio_event_cb_t send_event_cb;
    lzio_event_cb_t send_complete_event_cb;

    // log callback
    lzio_log_cb_t log_cb;
};


int lzio_create(struct lzio **lzio);
int lzio_bind(struct lzio *lzio, const char *ip, uint16_t port);
void lzio_delete(struct lzio *lzio);

int lzio_register_static_files(struct lzio *lzio, const char *path, const char *patterns);


int lzio_send_data(const lzio_context_t *ctx, void *data, unsigned data_len);
int lzio_send_file(const lzio_context_t *ctx, const char *file_path, off_t file_length);


// 개별 설정 (lzio_bind 실행전 세팅해야 설정한 값이 적용된 서버가 구동된다.)
void lzio_config_set_buffer(struct lzio *lzio, unsigned buf_num, unsigned buf_size);
void lzio_config_set_max_conn(struct lzio *lzio, int max_conn);


void lzio_add_accept_event_listener(struct lzio *lzio, lzio_event_cb_t cb);
void lzio_add_read_event_listener(struct lzio *lzio, lzio_event_cb_t cb);
void lzio_add_send_event_listener(struct lzio *lzio, lzio_event_cb_t cb);
void lzio_add_send_complete_event_listener(struct lzio *lzio, lzio_event_cb_t cb);


int lzio_loop(struct lzio *lzio);

