
/*
 * Copyright (C) 2026 Hyeon Jeongwoo
 */


#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <liburing.h>


#include "lzio.h"
#include "lzio_util.h"
#include "lzio_log.h"
#include "lzio_pipe_pool.h"


#define LZIO_DEFAULT_PIPE_POOL_SIZE 64


int 
lzio_pipe_pool_init(struct lzio *lzio) 
{

    if (!lzio) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: null");
        return -1;
    }


    if (lzio->pipe_pool->capacity == 0) {
        lzio->pipe_pool->capacity = LZIO_DEFAULT_PIPE_POOL_SIZE;
    }
    unsigned capacity = lzio->pipe_pool->capacity;


    lzio->pipe_pool->pipes = calloc(capacity, sizeof(lzio_pipe_pair_t));
    if (!lzio->pipe_pool->pipes) {
        panic("Fatal: memory allocate fail");
    }


    unsigned direct_files = lzio->config.max_direct_files - lzio->status.curr_used_direct_files;
    if (capacity * 2 > direct_files) { // 파이프만 사용할수는 없으므로 2배의 여유 두기
        LZIO_RAISE_SYS_ERROR(ENOSPC, "Insufficient Direct FD slots for pipe pool (required: %u, available: %u)", capacity * 2, direct_files);
        return -1; 
    }


    lzio->pipe_pool->top = 0;


    for (int i = 0; i < capacity; i++) {

        int fds[2];

        if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) < 0) {
            // FIXME: 생성된 파이프 정리
            LZIO_RAISE_SYS_ERROR(errno, "pipe2(O_NONBLOCK | O_CLOEXEC) failed");
            return -1;
        }


        unsigned current_index = lzio->status.curr_used_direct_files;

        // 1. 커널 Direct FD 테이블에 등록
        int ret = io_uring_register_files_update(&lzio->ring, current_index, fds, 2);
        if (ret < 0) {
            LZIO_RAISE_SYS_ERROR(ret, "io_uring_register_files_update() failed: (current_index: %d)", current_index);
            return -1;
        }


        // 2. write 쪽 시스템 FD는 즉시 제거 (Direct 인덱스로만 접근)
        close(fds[1]); 


        // 3. read 쪽 시스템 FD는 드레인을 위해 보존
        lzio->pipe_pool->pipes[i].sys_read_fd = fds[0]; 


        lzio->pipe_pool->pipes[i].read_index = current_index++;
        lzio->pipe_pool->pipes[i].write_index = current_index++;
        lzio->pipe_pool->top++;

        lzio->status.curr_used_direct_files = current_index;

    }


    return 0;
}


void 
lzio_pipe_pool_destroy(struct lzio *lzio) 
{

    if (!lzio) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: null");
        return;
    }

    int remove_fd = -1;

    for (int i = 0; i < lzio->pipe_pool->capacity; i++) {

        // Direct FD 테이블에서 슬롯 해제
        io_uring_register_files_update(&lzio->ring, lzio->pipe_pool->pipes[i].read_index, &remove_fd, 1);
        io_uring_register_files_update(&lzio->ring, lzio->pipe_pool->pipes[i].write_index, &remove_fd, 1);


        // 보존했던 read 시스템 FD 닫기
        close(lzio->pipe_pool->pipes[i].sys_read_fd);
    }

    lzio->pipe_pool->top = 0;
    lzio->pipe_pool->capacity = 0;
    safe_free(lzio->pipe_pool->pipes);
    safe_free(lzio->pipe_pool);
}
