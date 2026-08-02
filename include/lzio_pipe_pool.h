#pragma once

#include <unistd.h>
#include <errno.h>
#include <stdint.h>


struct lzio;
struct io_uring;


// Direct FD와 동기 드레인을 모두 지원하는 파이프 구조체
typedef struct lzio_pipe_pair {
    int sys_read_fd;  // 동기 드레인(read)을 위해 유지하는 시스템 FD
    int read_index;     // io_uring splice용 Direct FD 인덱스
    int write_index;    // io_uring splice용 Direct FD 인덱스
} lzio_pipe_pair_t;


typedef struct lzio_pipe_pool {
    lzio_pipe_pair_t *pipes;
    int capacity;
    int top;
} lzio_pipe_pool_t;


// 초기화 및 해제 함수 (핫패스가 아니므로 .c 파일에 선언)

int lzio_pipe_pool_init(struct lzio *lzio);
void lzio_pipe_pool_destroy(struct lzio *lzio);


/* --- 핫패스 static inline 함수 --- */

// 파이프 내부 잔여 데이터 비우기 (EINTR 시그널 예외 처리 포함)
static inline void 
pipe_drain_fast(int read_fd) 
{
    uint8_t dummy_buf[65536];
    ssize_t n;
    while (1) {
        n = read(read_fd, dummy_buf, sizeof(dummy_buf));
        if (n > 0) continue;
        if (n == -1 && errno == EINTR) continue;
        break;
    }
}


// 풀에서 파이프 쌍 가져오기
static inline int 
lzio_pipe_pool_get(lzio_pipe_pool_t *pool, lzio_pipe_pair_t **pair) 
{
    if (pool->top > 0) {
        pool->top--;
        *pair = &pool->pipes[pool->top];
        return 0;
    }

    return -1;
}


// 사용 완료된 파이프 드레인 후 풀에 반환
static inline int 
lzio_pipe_pool_put(lzio_pipe_pool_t *pool, lzio_pipe_pair_t *pair) 
{
    if (!pair) return -1;

    pipe_drain_fast(pair->sys_read_fd);

    if (pool->top < pool->capacity) {
        pool->pipes[pool->top] = *pair;
        pool->top++;
        return 0;
    }

    return -1;
}
