
/*
 * Copyright (C) 2026 Hyeon Jeongwoo
 */

#include "lzio.h"
#include "lzio_log.h"
#include "lzio_util.h"


#include <sys/resource.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>


#define LZIO_DEFAULT_QUEUE_DEPTH 1024
#define LZIO_DEFAULT_MAX_CONN 1024
#define LZIO_DEFAULT_CQE_BATCH_SIZE 64


// direct fd table index 고정
#define LISTEN_SLOT_INDEX 0


static inline struct io_uring_sqe * 
io_uring_get_sqe_safe(struct io_uring *ring)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe(ring);


    // Fast Path: 대부분의 경우 sqe는 NULL이 아니므로 빠른 통과
    if (likely(sqe != NULL)) goto succ;


    // Slow Path: SQ 링이 가득 찬 극단적인 상황
    int submitted = io_uring_submit(ring);
    if (unlikely(submitted < 0)) {
        LZIO_RAISE_SYS_ERROR(submitted, "io_uring_submit() failed");
    }


    sqe = io_uring_get_sqe(ring);
    if (unlikely(sqe == NULL)) {
        panic("FATAL: Unrecoverable SQ ring overflow");
    }

succ:
    return sqe;
}


static void 
add_multishot_accept(struct lzio *lzio)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(&lzio->ring);


    lzio_context_t *ctx = lzio_context_pool_get(lzio->context_pool);
    if (!ctx) panic("FATAL: Memory allocate fail");


    ctx->type = OP_MULTISHOT_ACCEPT;

    ctx->resource.ring = &lzio->ring;
    ctx->resource.opened_file_map = lzio->opened_file_map;
    ctx->resource.pipe_pool = lzio->pipe_pool;
    ctx->resource.context_pool = lzio->context_pool;

    ctx->resource.provided_buffer_ring = lzio->provided_buffer_ring;
    ctx->resource.provided_buffer_pool = lzio->provided_buffer_pool;
    ctx->resource.provided_buffer_gid = lzio->config.provided_buffer_gid;
    ctx->resource.provided_buffer_size = lzio->config.provided_buffer_size;
    ctx->resource.provided_buffer_num = lzio->config.provided_buffer_num;

    ctx->accept_event_cb = lzio->accept_event_cb;
    ctx->read_event_cb = lzio->read_event_cb;
    ctx->send_event_cb = lzio->send_event_cb;
    ctx->send_complete_event_cb = lzio->send_complete_event_cb;

    ctx->client_addr_len = sizeof(ctx->client_addr);


    io_uring_prep_multishot_accept_direct(
        sqe,
        LISTEN_SLOT_INDEX,
        &ctx->client_addr,
        &ctx->client_addr_len,
        0
    );

    sqe->flags |= IOSQE_FIXED_FILE;

    io_uring_sqe_set_data(sqe, ctx);
}


static void 
readd_multishot_accept(lzio_context_t *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);

    io_uring_prep_multishot_accept_direct(
        sqe,
        LISTEN_SLOT_INDEX,
        &ctx->client_addr,
        &ctx->client_addr_len,
        0
    );

    sqe->flags |= IOSQE_FIXED_FILE;

    io_uring_sqe_set_data(sqe, ctx);
}


static void 
readd_multishot_recv(lzio_context_t *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);


    io_uring_prep_recv_multishot(
        sqe,
        ctx->client_fd_index,
        NULL,
        0,
        0
    );


    // direct fd 라는것을 알림 & 데이터 수신시 buffer auto select 설정
    sqe->buf_group = ctx->resource.provided_buffer_gid;
    sqe->flags |= (IOSQE_FIXED_FILE | IOSQE_BUFFER_SELECT);


    io_uring_sqe_set_data(sqe, ctx);
}


static void 
add_multishot_recv(lzio_context_t *ctx, int client_fd_index)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);


    lzio_context_t *new_ctx = malloc(sizeof(lzio_context_t));
    if (!new_ctx) panic("FATAL: Memory allocate fail");


    // accept 에서 바로 넘어오는 구조이므로, data/file 관련값은 0 상태이다.
    memcpy(new_ctx, ctx, sizeof(lzio_context_t));
    new_ctx->type = OP_MULTISHOT_READ;
    new_ctx->client_fd_index = client_fd_index;


    io_uring_prep_recv_multishot(
        sqe,
        client_fd_index,
        NULL,
        0,
        0
    );


    // direct fd 라는것을 알림 & 데이터 수신시 buffer auto select 설정
    sqe->buf_group = ctx->resource.provided_buffer_gid;
    sqe->flags |= (IOSQE_FIXED_FILE | IOSQE_BUFFER_SELECT);


    io_uring_sqe_set_data(sqe, new_ctx);
}


static void 
add_close(lzio_context_t *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);

    ctx->type = OP_CLOSE;

    io_uring_prep_close_direct(sqe, ctx->client_fd_index);
    io_uring_sqe_set_data(sqe, ctx);
}


static int 
handle_accept_event(struct io_uring_cqe *cqe, lzio_context_t *ctx)
{
    if (cqe->res >= 0) {

        add_multishot_recv(ctx, cqe->res); 

        // cqe 풀이 가득찬 경우 MORE 플래그가 풀린다고 함. 재등록 로직 추가한다.
        if (!(cqe->flags & IORING_CQE_F_MORE)) {
            readd_multishot_accept(ctx);
        }
    }   
    else {
        /*
         * [io_uring accept_multishot 주요 에러 코드 (-cqe->res)]
         *
         * 1. Direct FD / 파일 서술자 한계 에러
         *  - ENOSPC : Direct FD 테이블(Fixed File Table)의 빈 슬롯이 가득 참.
         *  - EMFILE : 프로세스의 열린 파일 개수 제한(ulimit -n) 초과.
         *  - ENFILE : 시스템 전체의 열린 파일 개수 제한 초과.
         *
         * 2. 네트워크 / 소켓 에러
         *  - ECONNABORTED : accept 완료 전 클라이언트가 연결을 강제 중단함.
         *  - EBADF        : Listen 소켓이 유효하지 않거나 이미 닫힘.
         *
         * 3. 시스템 / 설정 에러
         *  - ECANCELED : io_uring_prep_cancel()에 의한 취소 또는 링 종료 진행 중.
         *  - EINVAL    : 커널 미지원(Linux 5.19 미만) 또는 인자 설정 오류.
         *
         * * 참고: 에러 발생 시 Multishot 요청은 커널에서 자동 해제(Disarm)되므로 재등록 필요.
         */


        // ECONNABORTED 가 아닌 경우는 루프 종료한다.
        if (cqe->res != -ECONNABORTED) {
            LZIO_RAISE_SYS_ERROR(cqe->res, "multishot accept Failed");
            goto out;
        }


        // ECONNABORTED 에러로 인해 IORING_CQE_F_MORE 가 풀린 상태이므로 재등록한다.
        readd_multishot_accept(ctx); 
    }

    return 0;

out:
    return -1;
}


static int 
handle_read_event(struct io_uring_cqe *cqe, lzio_context_t *ctx, int *ring_add_count)
{
    int bytes_read = cqe->res;

    if (bytes_read > 0) {

        // CQE flags 에서 커널이 선택한 buffer ID(bid) 추출
        unsigned bid = cqe->flags >> IORING_CQE_BUFFER_SHIFT;
        uint8_t *buf = ctx->resource.provided_buffer_pool + (bid * ctx->resource.provided_buffer_size);


        // 사용한 버퍼를 다시 Buffer Ring 에 반납
        io_uring_buf_ring_add(
            ctx->resource.provided_buffer_ring,
            buf,
            ctx->resource.provided_buffer_size,
            bid,
            io_uring_buf_ring_mask(ctx->resource.provided_buffer_num),
            (*ring_add_count)++ // io_uring_buf_ring_add 실행 횟수
        );

        if (ctx->read_event_cb) {
            ctx->data.read_data = buf;
            ctx->data.read_bytes = bytes_read;
            ctx->read_event_cb(ctx);
        }

        /*
         * [Multishot Recv 해제(Disarm) 조건 및 Re-arm 가이드]
         *
         * cqe->res > 0 (양수)로 데이터 읽기에 성공했더라도 커널이 Multishot 상태를
         * 해제(Disarm)하는 경우가 존재합니다. 수신 지속 여부는 cqe->res가 아닌 
         * (cqe->flags & IORING_CQE_F_MORE) 플래그 존재 여부로 판단해야 합니다.
         *
         * <cqe->res > 0 이지만 IORING_CQE_F_MORE 플래그가 꺼지는 대표적 원인>
         * 1. Provided Buffer Ring 고갈:
         *    마지막 남은 버퍼로 데이터 일부를 채워 전달(res > 0)했으나, 
         *    다음 수신에 쓸 버퍼가 부족하여 커널이 Multishot을 자동 해제함.
         * 2. CQ Ring Overflow 방지:
         *    Completion Queue가 가득 차기 직전인 경우, 커널이 CQE 유실을 
         *    막기 위해 이벤트 생성을 중단하고 Multishot을 해제함.
         * 3. 소켓/커널 상태 변화:
         *    TCP 연결 상태 변경, FIN 패킷 수신 직전, 또는 드라이버 제약으로 인해
         *    마지막 데이터 전달 후 Multishot을 유지하지 않기로 결정함.
         *
         * <대응 로직>
         * - IORING_CQE_F_MORE 설정됨 : Multishot 유지 중 (별도 조치 불필요)
         * - IORING_CQE_F_MORE 누락됨 : Multishot 해제됨 -> 소켓이 살아있다면 
         *                               add_multishot_recv()로 재등록(Re-arm) 필수
         */

        if (!(cqe->flags & IORING_CQE_F_MORE)) {
            readd_multishot_recv(ctx);
        }
    }
    else if (bytes_read == 0) {

        /*
         * [io_uring Multishot 세션 종료 및 메모리 해제(free) 원칙]
         *
         * 1. 클라이언트가 먼저 종료 (FIN 수신 / res == 0):
         *  - Multishot recv가 커널에서 자동 해제(Disarm)되므로 safe close 진행 가능.
         *  - close_direct CQE 수신 시 즉시 context 메모리 해제(free) 가능.
         *
         * 2. 서버가 먼저 강제 종료 (타임아웃 / Kick 등):
         *  - Multishot recv가 활성화된 상태에서 바로 close 시, close CQE가 먼저 발생하고
         *    뒤이어 recv 취소 CQE(-ECANCELED)가 뒤늦게 들어와 UAF 크래시 위험 발생.
         *  - 반드시 io_uring_prep_cancel()로 recv를 먼저 취소하고,
         *    취소 CQE(-ECANCELED) 확인 후 close 및 메모리 해제 진행 필요.
         *
         *  % 2번 케이스는 실제 테스트를 통해 확인하기 전까지는 100% 신뢰는 하지 말것. 
         *    io_uring_prep_cancel 처리는 애매할 수 있을 것 같다. 
         *    cqe 대기하는 prep_recv 가 없을 수도 있기때문에.. 그래서 ECANCELED 를 못받게되면
         *    free 처리가 불가능한건 않은지..처리 고민해 볼 것.
         */


        // 1번 케이스라 FIN 정상 종료 진행한다.
        add_close(ctx);
    }
    else { // socket error case

        /*
         * [io_uring recv / recv_multishot 주요 에러 코드 (-cqe->res)]
         *
         * 1. Provided Buffer 에러
         *  - ENOBUFS : Provided Buffer Ring에 사용 가능한 빈 버퍼가 없음.
         *              * Multishot 자동 해제(Disarm)되므로, 버퍼 반환/보충 후 재등록 필요.
         *
         * 2. 네트워크 / 연결 에러
         *  - ECONNRESET   : 상대방 프로세스 비정상 종료 또는 RST 패킷 수신.
         *  - ETIMEDOUT    : 소켓 타임아웃 발생.
         *  - EHOSTUNREACH : 네트워크 라우팅 실패로 호스트 도달 불가.
         *  - ENOTCONN     : 미연결 상태의 TCP 소켓에 recv 시도.
         *
         * 3. 시스템 / 리소스 에러
         *  - EBADF    : 유효하지 않거나 닫힌 FD (또는 잘못된 Direct FD 인덱스).
         *  - ECANCELED: io_uring_prep_cancel()에 의한 취소 또는 링 종료 진행 중.
         *  - EINVAL   : 미지원 SQE 플래그 지정 또는 비소켓 FD에 recv 시도.
         *  - ENOMEM   : 커널 내부 메모리 할당 실패.
         */


        // 에러 기록하고 close 처리한다.
        LZIO_RAISE_SYS_ERROR(bytes_read, "io_uring_recv() failed");


        // 위와 마찬가지 1번 케이스라 종료 진행한다.
        add_close(ctx);
    }

    return 0;

out:
    return -1;
}

static void
resend_remaining(lzio_context_t *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);

    io_uring_prep_send(
        sqe, 
        ctx->client_fd_index, 
        ctx->data.send_data + ctx->data.sent_bytes, 
        ctx->data.send_total_bytes - ctx->data.sent_bytes, 
        0
    );

    sqe->flags |= IOSQE_FIXED_FILE;

    io_uring_sqe_set_data(sqe, ctx);
}

static int 
handle_send_event(struct io_uring_cqe *cqe, lzio_context_t *ctx)
{
    int bytes_send = cqe->res;

    if (bytes_send > 0) {

        ctx->data.sent_bytes += bytes_send;

        if (ctx->send_event_cb) {
            ctx->send_event_cb(ctx);
        }


        if (ctx->data.send_total_bytes == ctx->data.sent_bytes) {

            if (ctx->send_complete_event_cb) {
                ctx->send_complete_event_cb(ctx);
            }

            lzio_context_pool_put(ctx->resource.context_pool, ctx);
        }
        else {

            resend_remaining(ctx);
        }
    }
    else if (bytes_send == 0) {

        /*
         * [send CQE: cqe->res == 0 원인 판별법]
         *
         * 1. 요청 길이(requested_len)와 비교:
         *  - requested_len == 0  : [원인 A] 애플리케이션에서 0바이트 전송 요청 (정상)
         *  - requested_len > 0   : [원인 B] 데이터 미전송 발생 (버퍼 부족 또는 끊김 직전)
         *
         * 2. 원인 B 확인 절차:
         *  - getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len)로 소켓 에러 상태 확인.
         *  - recv CQE의 EOF(res == 0) 수신 여부와 결합하여 세션 종료(is_closing) 판단.
         */


        /*
         * [send cqe->res == 0 발생 시 SO_ERROR 결과 해석]
         *
         * 1. error == 0 (대부분의 경우)
         *  - 단순 전송 버퍼 부족(EAGAIN 성격) 또는 len=0 요청.
         *  - 소켓 자체는 정상 상태 유지 중.
         *
         * 2. error > 0 (연결 단절 관련 에러)
         *  - ECONNRESET : 상대방 강제 종료 (RST 수신)
         *  - EPIPE      : 상대방 수신부 닫힘 (FIN 완료 상태)
         *  - ETIMEDOUT  : Keep-alive 실패 / 네트워크 회선 단절
         */


        // 클라이언트 FIN or RST 는 multiple recv 에서 처리되도록 위임해야한다.
        // 즉 그냥 모든 경우를 무시하면 될 듯 하다.
        lzio_context_pool_put(ctx->resource.context_pool, ctx);
    }
    else {

        /*
         * [send CQE 완료 시 cqe->res 음수(-errno) 에러 분류]
         *
         * 1. 네트워크 연결 단절 및 소켓 무효 (세션 종료 처리: is_closing = true)
         *  - -EPIPE        : 상대방이 소켓을 닫은 상태에서 전송 시도 (Broken Pipe)
         *  - -ECONNRESET   : 상대방이 강제 종료함 (RST 패킷 수신)
         *  - -EBADF        : 소켓 FD 또는 Direct FD 인덱스가 유효하지 않음
         *  - -ENOTCONN     : 소켓이 연결되지 않은 상태
         *  - -ETIMEDOUT    : TCP Keep-alive 실패 또는 네트워크 전송 타임아웃
         *  - -EHOSTUNREACH : 호스트에 도달할 수 없음 (네트워크 라우팅 실패)
         *  - -ENETDOWN     : 로컬 네트워크 인터페이스 작동 불능
         *
         * 2. 비동기 작업 취소 (정상 중단 흐름)
         *  - -ECANCELED    : io_uring_prep_cancel() 호출 또는 IOSQE_IO_LINK 체인 실패로 취소
         *
         * 3. 개발 및 인자 설정 오류 (코드 수정 필요)
         *  - -EFAULT       : 송신 버퍼 메모리 주소가 유효하지 않음 (포인터 오염/주소 에러)
         *  - -EINVAL       : 미지원 msg_flags 지정, Direct FD 범위 초과 등 파라미터 오류
         *  - -EMSGSIZE     : 메시지 크기가 소켓 버퍼/프로토콜 한도를 초과함
         *  - -ENOTSOCK     : 지정한 파일 디스크립터(FD)가 소켓이 아님
         *
         * 4. 커널 시스템 자원 일시 부족
         *  - -EAGAIN / -EWOULDBLOCK : 커널 전송 버퍼/자원 일시 부족 (비동기 재시도 필요)
         *  - -ENOMEM                : 커널 내 메모리 부족
         */


        if (cqe->res == -EAGAIN) {

            resend_remaining(ctx);
        }
        else {

            LZIO_RAISE_SYS_ERROR(cqe->res, "send error");
            lzio_context_pool_put(ctx->resource.context_pool, ctx);
        }
    }


    return 0;
}


static int 
handle_data(struct io_uring_cqe *cqe, lzio_context_t *ctx, int *ring_add_count)
{
    if (ctx->type == OP_MULTISHOT_ACCEPT) {

        if (handle_accept_event(cqe, ctx) < 0) {
            goto out;
        }
    }
    else if (ctx->type == OP_MULTISHOT_READ) {

        if (handle_read_event(cqe, ctx, ring_add_count) < 0) {
            goto out;
        }
    }
    else if (ctx->type == OP_SEND) {

        if (handle_send_event(cqe, ctx) < 0) {
            goto out;
        }
    }
    else if (ctx->type == OP_CLOSE) {

        lzio_context_pool_put(ctx->resource.context_pool, ctx);
    }

    return 0;

out:
    return -1;
}


static void 
init_default_config(struct lzio *lzio)
{
    if (lzio) {

        snprintf(lzio->config.ip, sizeof(lzio->config.ip), "0.0.0.0");   

        lzio->config.queue_depth = LZIO_DEFAULT_QUEUE_DEPTH; 

        lzio->config.max_direct_files = LZIO_DEFAULT_MAX_CONN * 4;

        lzio->config.provided_buffer_num = 4096;
        lzio->config.provided_buffer_size = getpagesize();
        lzio->config.provided_buffer_gid = 1;

        lzio->config.cqe_batch_size = LZIO_DEFAULT_CQE_BATCH_SIZE; 

        lzio->config.max_conn = LZIO_DEFAULT_MAX_CONN;
        
        lzio->config.pipe_pool_size = lzio->config.max_conn;
        lzio->config.context_pool_size = lzio->config.max_conn;

        lzio->read_event_cb = NULL;
        lzio->log_cb = NULL;
    }
}


static int 
direct_fd_bind(struct lzio *lzio, int listen_fd)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(&lzio->ring);


    lzio->status.curr_used_direct_files = LISTEN_SLOT_INDEX; // 0번 슬롯부터 첫시작

    io_uring_prep_files_update(sqe, &listen_fd, 1, lzio->status.curr_used_direct_files++);

    int ret = io_uring_submit(&lzio->ring);
    if (ret < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_submit() failed");
        goto out;
    }


    struct io_uring_cqe *cqe;
    ret = io_uring_wait_cqe(&lzio->ring, &cqe);
    if (ret < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_wait_cqe() failed");
        goto out;
    }


    if (cqe->res < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_prep_files_update() failed");
        io_uring_cqe_seen(&lzio->ring, cqe);
        goto out;
    }


    io_uring_cqe_seen(&lzio->ring, cqe);

    return 0;

out:
    return -1;
}


static int 
socket_bind(struct lzio *lzio, const char *ip, uint16_t port)
{
    if (ip) {
        strncpy(lzio->config.ip, ip, sizeof(lzio->config.ip) - 1);
    }
    else {
        strncpy(lzio->config.ip, "0.0.0.0", sizeof(lzio->config.ip) - 1);
    }
    lzio->config.port = port;


    int listen_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (listen_fd < 0) {
        LZIO_RAISE_SYS_ERROR(errno, "socket() failed");
        goto out;
    }


    int opt = 1;
    // 멀티 프로세스 동작시 소켓 공유
    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        LZIO_RAISE_SYS_ERROR(errno, "setsocopt(SO_REUSEADDR) failed");
    }


    // Nagle 알고리즘 비활성화
    if (setsockopt(listen_fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt)) < 0) {
        LZIO_RAISE_SYS_ERROR(errno, "setsocopt(TCP_NODELAY) failed");
    }


    struct sockaddr_in saddr;
    saddr.sin_family = AF_INET;
    saddr.sin_port = htons(lzio->config.port);
    if (strcmp(lzio->config.ip, "0.0.0.0") == 0) {
        saddr.sin_addr.s_addr = INADDR_ANY;
    }
    else {
        int ret = inet_pton(AF_INET, lzio->config.ip, &saddr.sin_addr);
        switch (ret) {
            case 0:
                LZIO_RAISE_SYS_ERROR(EINVAL, "inet_pton() failed: invalid ip format");
                goto out;
            case -1:
                LZIO_RAISE_SYS_ERROR(errno, "inet_pton() failed");
                goto out;
        }
    }


    if (bind(listen_fd, (struct sockaddr *)&saddr, sizeof(saddr)) < 0) {
        LZIO_RAISE_SYS_ERROR(errno, "bind() failed");
        goto out;
    }


    if (listen(listen_fd, SOMAXCONN) < 0) {
        LZIO_RAISE_SYS_ERROR(errno, "listen() failed");
        goto out;
    }


    return listen_fd;

out:
    safe_close(listen_fd);

    return -1;
}


static int 
setup_buffer_ring(struct lzio *lzio)
{

    // 1. Buffer Ring 구조체 할당 및 커널 등록을 한 번에 처리
    // (내부적으로 posix_memalign, memset, init, register_buf_ring 모두 수행)
    int ret;
    lzio->provided_buffer_ring = io_uring_setup_buf_ring(&lzio->ring, lzio->config.provided_buffer_num, lzio->config.provided_buffer_gid, 0, &ret);
    if (!lzio->provided_buffer_ring) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_setup_buf_ring() failed");
        return -1;
    }


    // 2. 실제 데이터를 담을 대용량 메모리 풀 할당
    uint32_t mem_pool_size = lzio->config.provided_buffer_num * lzio->config.provided_buffer_size; 
    ret = posix_memalign((void **)&(lzio->provided_buffer_pool), lzio->config.provided_buffer_size, mem_pool_size);
    if (ret != 0) {
        LZIO_RAISE_SYS_ERROR(ret, "posix_memalign() failed");
        return -1;
    }
    memset(lzio->provided_buffer_pool, 0, mem_pool_size);


    // 3. 통짜 데이터 공간의 포인터들을 커널 버퍼 링에 매핑 추가
    for (int i = 0; i < lzio->config.provided_buffer_num; i++) {
        uint8_t *p = lzio->provided_buffer_pool + (i * lzio->config.provided_buffer_size);
        io_uring_buf_ring_add(lzio->provided_buffer_ring, p, lzio->config.provided_buffer_size, i, io_uring_buf_ring_mask(lzio->config.provided_buffer_num), i);
    }


    // 4. 추가된 버퍼를 커널에 고지
    io_uring_buf_ring_advance(lzio->provided_buffer_ring, lzio->config.provided_buffer_num);

    return 0;
}


static int 
register_files_sparse(struct lzio *lzio)
{
    int ret = io_uring_register_files_sparse(&lzio->ring, lzio->config.max_direct_files);
    if (ret < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_register_files_sparse() fail: max_direct_files: %u", lzio->config.max_direct_files);
        return -1;
    }

    return 0;
}


static int 
uring_queue_init(struct lzio *lzio) 
{
    struct io_uring_params params;

    memset(&params, 0, sizeof(params));


    // CQ 링 크기를 SQ 링(queue_depth)의 2배로 명시적 설정 (for zerocopy api)
    params.cq_entries = lzio->config.queue_depth * 2;
    params.flags = IORING_SETUP_CQSIZE;

    /*
     * [io_uring 환경 설정 플래그 (Setup Flags)]
     * 
     * 1. IORING_SETUP_SINGLE_ISSUER (Linux 6.0+)
     *    - 이 io_uring 인스턴스에 요청(SQE)을 제출할 수 있는 스레드를 '단 1개의 스레드'로 제한합니다.
     *    - 단일 스레드 제출을 보장함으로써 커널 내부의 원자적 연산(Atomic Operation) 및 락(Lock) 경합을
     *      완전히 제거하여, 단일 스레드 I/O 처리 성능을 극대화합니다.
     * 
     * 2. IORING_SETUP_DEFER_TASKRUN (Linux 6.1+)
     *    - I/O 완료 후 커널이 수행해야 하는 후속 작업(Task Work) 처리를 '요청 제출 스레드'가 
     *      io_uring_enter() 등을 호출하여 커널로 진입할 때까지 뒤로 미룹니다(Defer).
     *    - 커널 인터럽트/비동기 컨텍스트에서 불필요하게 발생하는 컨텍스트 스위칭 및 CPU 간 캐시 바운싱
     *      (Inter-Processor Interrupt)을 억제하여 반응성(Latency)을 획기적으로 개선합니다.
     *    - (*주의: IORING_SETUP_SINGLE_ISSUER 플래그가 반드시 함께 설정되어 있어야 동작합니다.)
     */

    params.flags |= IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN;


    int ret = io_uring_queue_init_params(lzio->config.queue_depth, &lzio->ring, &params);
    if (ret < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_queue_init_params() failed");
    }


    return ret;
}


static void 
set_fd_limit(struct lzio *lzio) 
{
    struct rlimit rl;

    if (getrlimit(RLIMIT_NOFILE, &rl) == 0) {

        // 최대 open fd 수를 동시접속 설정의 4배로 설정
        uint64_t fd_limit = lzio->config.max_conn * 4;

        // fd_limit 가 hard limit 보다 더 크면 hard limit 적용
        rl.rlim_cur = fd_limit > rl.rlim_max ? rl.rlim_max : fd_limit;

        if (setrlimit(RLIMIT_NOFILE, &rl) != 0) {
            LZIO_RAISE_SYS_ERROR(errno, "setrlimit(RLIMIT_NOFILE) failed: rl.rlim_cur: %lu rl.rlim_max: %lu", rl.rlim_cur, rl.rlim_max);
        }
    }
    else {
        LZIO_RAISE_SYS_ERROR(errno, "getrlimit(RLIMIT_NOFILE) failed");
    }
}


static int 
setup_io_uring_queue(struct lzio *lzio) 
{
    struct io_uring_params params;

    memset(&params, 0, sizeof(params));

    return 0;
}


int 
lzio_create(struct lzio **lzio)
{
    if (!lzio) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: null");
        return -1;
    }


    struct lzio *lz = calloc(1, sizeof(struct lzio));
    if (!lz) {
        panic("Fatal: memory allocate fail");
    }
    *lzio = lz;


    lz->context_pool = calloc(1, sizeof(lzio_context_pool_t));
    if (!lz->context_pool) {
        panic("Fatal: memory allocate fail");
    }


    vt_init(&lz->opened_file_map);


    // 기본설정 삽입
    init_default_config(lz);


    // fd 제한 확장
    set_fd_limit(lz);


    return 0;

out:
    safe_free(lz);

    return -1;
}


int 
lzio_bind(struct lzio *lzio, const char *ip, uint16_t port)
{
    if (!lzio || port == 0) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: %p port: %u", lzio, port);
        goto out;
    }


    // io_uring 큐 초기화
    if (uring_queue_init(lzio) < 0) goto out;


    // Direct file table 초기화
    if (register_files_sparse(lzio) < 0) goto out;


    // Provided Buffer Ring 설정
    if (setup_buffer_ring(lzio) < 0) goto out;


    // context pool 초기화
    if (lzio_context_pool_init(lzio) < 0) goto out;


    // 소켓 바인딩
    int listen_fd = socket_bind(lzio, ip, port);
    if (listen_fd < 0) goto out;


    if (direct_fd_bind(lzio, listen_fd) < 0) goto out;


    // 커널 테이블에 바인딩 완료라 닫아도 상관없다.
    close(listen_fd);


    return 0;

out:
    lzio_delete(lzio);

    return -1;
}


void 
lzio_delete(struct lzio *lzio)
{
    if (lzio) {

        int ret;
        if (lzio->provided_buffer_ring) {
            ret = io_uring_free_buf_ring(&(lzio->ring), lzio->provided_buffer_ring, lzio->config.provided_buffer_num, lzio->config.provided_buffer_gid);
            if (ret < 0) {
                LZIO_RAISE_SYS_ERROR(ret, "io_uring_free_buf_ring() failed");
            }
        }

        safe_free(lzio->provided_buffer_pool);
        // 맵을 순회하면서 힙에 할당했던 Key 문자열들을 직접 free
        // for (fd_map_itr it = vt_first(&server->opened_fd_map); !vt_is_end(it); it = vt_next(it)) {
        //     free(it.data->key);
        // }
        vt_cleanup(&lzio->opened_file_map);
        io_uring_queue_exit(&(lzio->ring));
        lzio_context_pool_destroy(lzio);

        free(lzio);
    }
}

int 
lzio_send_data(const lzio_context_t *ctx, int client_fd_index, void *data, unsigned data_len)
{
    if (!ctx || client_fd_index < 0 || !data || data_len == 0) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "ctx: %p client_fd_index: %d data: %p data_len: %u", ctx, client_fd_index, data, data_len);
        return -1;
    }


    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);


    lzio_context_t *send_ctx = lzio_context_pool_get(ctx->resource.context_pool);
    if (!ctx) panic("FATAL: Memory allocate fail");


    send_ctx->type = OP_SEND;

    send_ctx->resource.ring = ctx->resource.ring;
    send_ctx->resource.opened_file_map = ctx->resource.opened_file_map;
    send_ctx->resource.pipe_pool = ctx->resource.pipe_pool;
    send_ctx->resource.context_pool = ctx->resource.context_pool;

    send_ctx->client_fd_index = client_fd_index;

    send_ctx->data.send_data = data;
    send_ctx->data.send_total_bytes = data_len;
    send_ctx->data.sent_bytes = 0;


    io_uring_prep_send(
        sqe,
        client_fd_index,
        data,
        data_len,
        0
    );
    sqe->flags |= IOSQE_FIXED_FILE;

    io_uring_sqe_set_data(sqe, send_ctx);

    return 0;
}


void 
lzio_config_set_buffer(struct lzio *lzio, uint32_t buf_num, uint32_t buf_size)
{
    if (lzio) {
        lzio->config.provided_buffer_num = buf_num;
        lzio->config.provided_buffer_size = buf_size;
    }
}


void 
lzio_config_set_max_conn(struct lzio *lzio, int max_conn)
{
    if (lzio) lzio->config.max_conn = max_conn;
}


void 
lzio_add_read_event_listener(struct lzio *lzio, lzio_event_cb_t cb)
{
    if (lzio) lzio->read_event_cb = cb;
}


void
lzio_add_send_event_listener(struct lzio *lzio, lzio_event_cb_t cb)
{
    if (lzio) lzio->send_event_cb = cb;
}


void 
lzio_add_send_complete_event_listener(struct lzio *lzio, lzio_event_cb_t cb)
{
    if (lzio) lzio->send_complete_event_cb = cb;
}


int 
lzio_loop(struct lzio *lzio)
{

    if (!lzio) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: null");
        return -1;
    }


    struct io_uring *ring = &lzio->ring;
    unsigned batch_size = lzio->config.cqe_batch_size;


    add_multishot_accept(lzio);


    struct io_uring_cqe **cqes = calloc(lzio->config.cqe_batch_size, sizeof(struct io_uring_cqe *));
    if (!cqes) {
        LZIO_RAISE_SYS_ERROR(errno, "calloc() failed: cqe_batch_size: %u", lzio->config.cqe_batch_size);
        return -1;
    }


    while (1) {

        if (io_uring_sq_ready(ring) > 0) {
            io_uring_submit(ring);
        }


        unsigned count = io_uring_peek_batch_cqe(ring, cqes, batch_size);
        // 응답큐가 비어있다면 이벤트가 올 때까지 블로킹 (CPU 100% 점유방지)
        if (count == 0) {

            int ret;
            do {
                ret = io_uring_wait_cqe(ring, &cqes[0]);
            } while (ret == -EINTR);

            // 대기하는동안 응답이 여러개 왔을 수 있으므로 batch cqe
            count = io_uring_peek_batch_cqe(ring, cqes, batch_size);
        }


        int ring_add_count = 0;
        for (unsigned i = 0; i < count; i++) {
            handle_data(cqes[i], io_uring_cqe_get_data(cqes[i]), &ring_add_count);
        }

        if (ring_add_count > 0) {
            io_uring_buf_ring_advance(lzio->provided_buffer_ring, ring_add_count);
        }

        io_uring_cq_advance(ring, count);

    }

    safe_free(cqes);

    return 0;

out:
    safe_free(cqes);

    return -1;
}
