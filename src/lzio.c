
/*
 * Copyright (C) 2026 Hyeon Jeongwoo
 */

#include "lzio.h"
#include "lzio_log.h"
#include "lzio_util.h"
#include "lzio_pipe_pool.h"


#include <sys/resource.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <dirent.h>
#include <fnmatch.h>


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
    if (!ctx) panic("FATAL: context allocate fail");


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


static lzio_context_t *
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

    return new_ctx;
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

        lzio_context_t *read_ctx = add_multishot_recv(ctx, cqe->res); 

        if (ctx->accept_event_cb) {
            ctx->accept_event_cb(read_ctx);
        }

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

static void
splice_send_data(lzio_context_t *ctx)
{
    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);

    if (ctx->file.state == LZIO_STATE_SPLICE_IN) {

        io_uring_prep_splice(
            sqe,
            ctx->file.file_fd_index,      // file fd index
            ctx->file.offset,             // 읽을 파일 위치(오프셋)
            ctx->file.pipe->write_index,  // file -> pipe
            -1,                           // 파이프는 오프셋 없음
            ctx->file.bytes_left,         // 전송할 바이트 수
            SPLICE_F_FD_IN_FIXED          // fd_in 인자는 direct fd index 라고 명시
        );
        // 입력이 direct fd 일 때는 sqe->flags 에 IOSQE_FIXED_FILE 을 세팅하면 안됨
        // IOSQE_FIXED_FILE 은 출력이 direct fd 일 때만 선언하는게 커널 규칙이다.

        // 출력(pipe) 역시 Direct FD 이므로 플래그 추가
        sqe->flags |= IOSQE_FIXED_FILE;
    }
    else if (ctx->file.state == LZIO_STATE_SPLICE_OUT) {
        io_uring_prep_splice(
            sqe,
            ctx->file.pipe->read_index,   // pipe read index
            -1,                           // 파이프는 오프셋 없음
            ctx->client_fd_index,         // pipe -> socket
            -1,                           // 소켓은 오프셋 없음
            ctx->file.buffered,           // pipe 에 남아있는 바이트 수
            SPLICE_F_FD_IN_FIXED
        );
        sqe->flags |= IOSQE_FIXED_FILE; 
        // sqe->flags |= IOSQE_ASYNC; // 소켓 전송 지연 시 커널 워커 스레드로 넘겨 메인 루프 방어
    }

    io_uring_sqe_set_data(sqe, ctx);
}


static int 
handle_sendfile_event(struct io_uring_cqe *cqe, lzio_context_t *ctx)
{
    if (ctx->file.state == LZIO_STATE_SPLICE_IN) {

        if (cqe->res > 0) {

            ctx->file.buffered = cqe->res; // SPLICE_OUT 에서 보낼 바이트 수 
            ctx->file.offset += cqe->res;  // 다음 읽기 위치 이동
            ctx->file.state = LZIO_STATE_SPLICE_OUT;

            splice_send_data(ctx);
        }
        else { // 0 or -errno
            if (cqe->res == 0) {

                /*
                 * [io_uring splice(in) (File -> Pipe): cqe->res == 0 발생 원인]
                 *
                 * 1. 파일 파일 끝(EOF, End-Of-File) 도달:
                 *  - 요청한 file.offset 이 파일의 전체 크기(file_size)와 같거나 초과한 상태에서 splice 시도.
                 *  - 더 이상 읽을 데이터가 없으므로 커널이 0 바이트 반환.
                 *
                 * 2. 요청 길이(len) 0 지정:
                 *  - bytes_left 가 0인 상태에서 splice_in 을 호출한 경우 (상태 머신 오동작).
                 *
                 * % 처리 가이드:
                 *  - EOF 도달 시 아직 파일 전송(bytes_left)이 남았는데 0이 왔다면 파일이 도중에 축소(Truncate)되었거나
                 *    잘못된 offset 설정 문제일 수 있으므로 세션 에러 종료 및 파이프/컨텍스트 반납 필요.
                 */

                LZIO_RAISE_SYS_ERROR(EINVAL, "splice_in unexpected EOF: offset %ld, bytes_left %ld", 
                    ctx->file.offset, ctx->file.bytes_left);
            }
            else if (cqe->res < 0) {

                /*
                 * [io_uring splice(in) (File -> Pipe) 주요 음수 에러 코드 (-cqe->res)]
                 *
                 * 1. 파일 서술자 / Direct FD 에러
                 *  - EBADF    : fd_in 또는 fd_out이 유효하지 않거나 읽기/쓰기 권한이 없음.
                 *               SPLICE_F_FD_IN_FIXED 지정 시 Direct FD 테이블 슬롯이 비어있음.
                 *  - ESPIPE   : 오프셋(offset)을 넘겼으나, 대상 FD가 Seek을 지원하지 않는 파일/파이프임.
                 *
                 * 2. 파라미터 및 타입 설정 에러
                 *  - EINVAL   : fd_out 이 파이프(Pipe)가 아니거나, 파이프 오프셋이 -1이 아님.
                 *               또는 미지원 splice_flags 가 지정됨.
                 *  - EOVERFLOW: 파일 오프셋 + 전송 바이트 수가 최대 파일 오프셋 범위를 초과함.
                 *
                 * 3. 파이프 상태 및 자원 일시 부족
                 *  - EAGAIN / EWOULDBLOCK : 파이프 버퍼가 꽉 차서 더 이상 쓸 수 없음 (O_NONBLOCK 상태).
                 *  - ENOMEM               : 커널 내부 페이지 버퍼/메모리 할당 실패.
                 *
                 * 4. 디바이스 I/O 및 시스템 에러
                 *  - EIO       : 디스크 하드웨어 읽기 오류 또는 파일시스템 손상.
                 *  - ECANCELED : io_uring_prep_cancel() 호출에 의해 작업이 취소됨.
                 */

                LZIO_RAISE_SYS_ERROR(cqe->res, "splice_in failed");
            }

            // 이런 경우는 어차피 클라이언트 소켓 오류 발생하여
            // read 쪽에서 close 정리될거라 생각하고 있으므로 따로 close sqe 를 넣지는 않는다.
            goto err;
        }
    }
    else if (ctx->file.state == LZIO_STATE_SPLICE_OUT) {

        if (cqe->res > 0) {

            ctx->file.buffered -= cqe->res;    // SPLICE_IN 으로 받은 buffered 바이트 수 감소
            ctx->file.bytes_left -= cqe->res;  // 총 처리해야 할 남은 바이트 수 감소


            // 파일 전송 완료
            if (ctx->file.bytes_left == 0) {

                lzio_pipe_pool_put(ctx->resource.pipe_pool, ctx->file.pipe);
                lzio_context_pool_put(ctx->resource.context_pool, ctx);


                if (ctx->send_complete_event_cb) {
                    ctx->send_complete_event_cb(ctx);
                }
            }
            // 파일 전송 미완료
            else if (ctx->file.bytes_left > 0) {

                // SPLICE_IN 에서 받은 바이트 전송 완료
                if (ctx->file.buffered == 0) {

                    // pipe 에 남아있는 바이트를 다 전송했으므로 파이프 읽기 모드로

                    ctx->file.state = LZIO_STATE_SPLICE_IN;

                    splice_send_data(ctx);
                }
                // SPLICE_IN 에서 받은 바이트 전송 미완료
                else if (ctx->file.buffered > 0) {

                    // pipe 에 아직 바이트가 남아있으므로 파이프 쓰기 모드로

                    ctx->file.state = LZIO_STATE_SPLICE_OUT;

                    splice_send_data(ctx);
                }
                else {
                    panic("sendfile process confused");
                }
            }
            else {
                panic("sendfile process confused");
            }
        }
        else if (cqe->res == 0) {

            /*
             * [io_uring splice(out) (Pipe -> Socket): cqe->res == 0 발생 원인]
             *
             * 1. 클라이언트 소켓 단절 (EOF / FIN 수신):
             *  - 상대방 프로세스가 소켓을 닫았거나(FIN) 연결을 끊어 소켓 전송 버퍼 쓰기가 불가능한 상태.
             *
             * 2. 파이프 버퍼 고갈 / 쓰기 단 단절:
             *  - 파이프 쓰기 단이 닫힌 상태에서 남아있는 파이프 버퍼 데이터를 모두 소비함.
             *
             * 3. 요청 바이트(buffered)가 0인 상태:
             *  - ctx->file.buffered 가 0인 상태에서 splice_out 이 호출된 경우 (상태 머신 오동작).
             */

            LZIO_RAISE_SYS_ERROR(0, "splice_out unexpected 0 bytes transferred");
            goto err;
        }
        else { // cqe->res < 0 (-errno)

            if (cqe->res == -EAGAIN || cqe->res == -EWOULDBLOCK) {

                /*
                 * [Non-blocking 일시 대기 (EAGAIN / EWOULDBLOCK)]
                 *
                 * - 소켓의 전송 버퍼가 가득 찼거나, 파이프에서 즉시 읽을 수 있는 데이터가 부족한 상태.
                 * - 동일한 상태(SPLICE_OUT)를 유지하며 splice_send_data()를 호출하여 재시도.
                 */
                splice_send_data(ctx);
            }
            else if (cqe->res == -EPIPE || cqe->res == -ECONNRESET) {
                // 클라이언트가 먼저 연결을 끊은 정상적 예외 케이스
                // 시스템 ERROR 로그 대신 INFO/DEBUG 로그 남김
                // LZIO_LOG_INFO("Client disconnected during file transfer (res: %d)", cqe->res);
            }
            else {
                /*
                 * [io_uring splice(out) (Pipe -> Socket) 주요 음수 에러 코드 (-cqe->res)]
                 *
                 * 1. 네트워크 연결 단절 및 소켓 에러
                 *  - -EPIPE      : 상대방이 소켓을 닫은 상태에서 전송 시도 (Broken Pipe).
                 *  - -ECONNRESET : 상대방 프로세스가 강제 종료되었거나 RST 패킷을 수신함.
                 *  - -ETIMEDOUT  : TCP Keep-alive 실패 또는 네트워크 회선 단절.
                 *  - -ENOTCONN   : 소켓이 미연결 상태임.
                 *
                 * 2. 파일 서술자 / Direct FD 인덱스 에러
                 *  - -EBADF : 파이프 read_index 또는 클라이언트 client_fd_index 가 유효하지 않음.
                 *             SPLICE_F_FD_IN_FIXED 또는 IOSQE_FIXED_FILE 지정 시 슬롯 설정 오류.
                 *
                 * 3. 파라미터 및 인자 설정 에러
                 *  - -EINVAL : fd_in 이 파이프가 아니거나, fd_out 이 splice 미지원 소켓임.
                 *              파이프/소켓 오프셋 설정 오류(-1 불일치) 또는 미지원 splice_flags 지정.
                 *
                 * 4. 시스템 및 작업 취소 에러
                 *  - -ECANCELED : 링 종료 진행 중이거나 io_uring_prep_cancel()에 의해 작업 취소됨.
                 */

                if (cqe->res == -EPIPE || cqe->res == -ECONNRESET) {
                }
                else {
                    LZIO_RAISE_SYS_ERROR(cqe->res, "splice_out failed");
                }

                // 어떤 케이스든 pool 정리는 해야함
                goto err;
            }
        }
    }
    else {
        panic("sendfile process confused");
    }

    return 0;

err:
    lzio_pipe_pool_put(ctx->resource.pipe_pool, ctx->file.pipe);
    lzio_context_pool_put(ctx->resource.context_pool, ctx);

    return -1;
}


static int 
handle_data(struct io_uring_cqe *cqe, lzio_context_t *ctx, int *ring_add_count)
{

    if (ctx->type == OP_MULTISHOT_ACCEPT) {

        if (handle_accept_event(cqe, ctx) < 0) goto out;
    }
    else if (ctx->type == OP_MULTISHOT_READ) {

        if (handle_read_event(cqe, ctx, ring_add_count) < 0) goto out;
    }
    else if (ctx->type == OP_SEND) {

        if (handle_send_event(cqe, ctx) < 0) goto out;
    }
    else if (ctx->type == OP_SENDFILE) {

        if (handle_sendfile_event(cqe, ctx) < 0) goto out;
    }
    else if (ctx->type == OP_CLOSE) {

        lzio_context_pool_put(ctx->resource.context_pool, ctx);
        lzio_pipe_pool_put(ctx->resource.pipe_pool, ctx->file.pipe);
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

    // 0번 슬롯부터 최초 시작
    lzio->status.curr_used_direct_files = LISTEN_SLOT_INDEX;


    int ret = io_uring_register_files_update(&lzio->ring, lzio->status.curr_used_direct_files++, &listen_fd, 1);
    if (ret < 0) {
        LZIO_RAISE_SYS_ERROR(ret, "io_uring_register_files_update() failed)");
        return -1;
    }


    // 커널 테이블에 바인딩 완료라 닫아도 상관없다.
    close(listen_fd);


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


    lz->pipe_pool = calloc(1, sizeof(lzio_pipe_pool_t));
    if (!lz->pipe_pool) {
        panic("Fatal: memory allocate fail");
    }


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


    // pipe pool 초기화
    if (lzio_pipe_pool_init(lzio) < 0) goto out;


    return 0;

out:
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
        for (str_int_map_itr it = vt_first(&lzio->opened_file_map); !vt_is_end(it); it = vt_next(it)) {
            free(it.data->key);
        }
        vt_cleanup(&lzio->opened_file_map);

        io_uring_queue_exit(&(lzio->ring));

        lzio_context_pool_destroy(lzio);
        lzio_pipe_pool_destroy(lzio);

        free(lzio);
    }
}


int 
lzio_send_data(const lzio_context_t *ctx, void *data, unsigned data_len)
{
    if (!ctx || !data || data_len == 0) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "ctx: %p data: %p data_len: %u", ctx, data, data_len);
        return -1;
    }


    struct io_uring_sqe *sqe = io_uring_get_sqe_safe(ctx->resource.ring);


    lzio_context_t *send_ctx = lzio_context_pool_get(ctx->resource.context_pool);
    if (!send_ctx) panic("FATAL: context allocate fail");


    send_ctx->type = OP_SEND;

    send_ctx->resource.ring = ctx->resource.ring;
    send_ctx->resource.opened_file_map = ctx->resource.opened_file_map;
    send_ctx->resource.pipe_pool = ctx->resource.pipe_pool;
    send_ctx->resource.context_pool = ctx->resource.context_pool;

    send_ctx->client_fd_index = ctx->client_fd_index;

    send_ctx->data.send_data = data;
    send_ctx->data.send_total_bytes = data_len;
    send_ctx->data.sent_bytes = 0;


    io_uring_prep_send(
        sqe,
        send_ctx->client_fd_index,
        data,
        data_len,
        0
    );
    sqe->flags |= IOSQE_FIXED_FILE;

    io_uring_sqe_set_data(sqe, send_ctx);

    return 0;
}


int
lzio_send_file(const lzio_context_t *ctx, const char *file_path, off_t file_length)
{
    if (!ctx || !file_path || file_length <= 0) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "ctx: %p file_path: %p file_length: %ld", ctx, file_path, file_length);
        return -1;
    }


    lzio_context_t *send_ctx = lzio_context_pool_get(ctx->resource.context_pool);
    if (!send_ctx) {
        panic("Fatal: context allocate fail");
    }


    // copy read context (context_pool, pipe_pool 등 내부 리소스들은 공용으로 사용한다.)
    *send_ctx = *ctx;


    send_ctx->type = OP_SENDFILE;


    // 전송할 파일 길이 및 상태 세팅
    send_ctx->file.offset = 0;
    send_ctx->file.bytes_left = file_length;
    send_ctx->file.buffered = 0;


    // 파일 전송에 사용할 pipe 세팅
    if (lzio_pipe_pool_get(send_ctx->resource.pipe_pool, &send_ctx->file.pipe) < 0) {
        panic("Fatal: pipe allocate fail");
    }


    str_int_map_itr it = vt_get(&ctx->resource.opened_file_map, (char *)file_path);
    if (!vt_is_end(it)) {

        // 이미 파일이 오픈되어 kernel fd table 에 세팅되어 있으므로 SPLICE_IN 상태로 바로 간다.
        send_ctx->file.state = LZIO_STATE_SPLICE_IN;
        // 미리 kernel fd table 에 등록한 static file index
        send_ctx->file.file_fd_index = it.data->val; 

        splice_send_data(send_ctx);
    }
    else {
        printf("...\n");
        // 등록된 static file 이 아니므로 openat 하여 file_fd_index 세팅
        // TODO: 구현.. 
    }


    return 0;

out:
    lzio_context_pool_put(ctx->resource.context_pool, send_ctx);

    return -1;
}


// 패턴 예시:
//   * : 확장자나 이름에 상관없이 모든 파일 (index.html, favicon.ico, script.js 등)
//   *.html : html 확장자를 가진 모든 파일
//   image.* : 확장자와 상관없이 파일명이 image인 모든 파일
//   "*.html,*.css,*.js,*.woff,*.woff2,*.ttf" : 웹 브라우저가 자주 요청하는 프론트엔드 핵심 파일들만 모은 조합
int lzio_register_static_files(struct lzio *lzio, const char *path, const char *patterns) {

    // 1. 콤마로 구분된 패턴 문자열 파싱 (성능을 위해 루프 밖에서 1회 수행)
    char pat_buf[256] = {0};
    strncpy(pat_buf, patterns, sizeof(pat_buf) - 1);
    pat_buf[sizeof(pat_buf) - 1] = '\0';


    char *pat_arr[16]; // 최대 16개 패턴 지원 가정
    int pat_cnt = 0;
    char *saveptr;


    char *tok = strtok_r(pat_buf, ",", &saveptr);
    while (tok != NULL && pat_cnt < 16) {
        pat_arr[pat_cnt++] = tok;
        tok = strtok_r(NULL, ",", &saveptr);
    }


    char abs_path[LZIO_HALF_PATH_MAX] = {0};
    if (realpath(path, abs_path) == NULL) {
        LZIO_RAISE_SYS_ERROR(errno, "realpath() fail");
        return -1;
    }


    // 2. 디렉토리 열기
    DIR *dir = opendir(abs_path);
    if (!dir) {
        LZIO_RAISE_SYS_ERROR(errno, "opendir() fail");
        return -1;
    }


    // 3. 디렉토리 내 파일 순회
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {

        // 현재 디렉토리(.)와 상위 디렉토리(..) 무시
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        // 4. 추출된 패턴들과 매칭 검사
        for (int i = 0; i < pat_cnt; i++) {

            // fnmatch 반환값이 0이면 패턴과 일치함
            // FNM_CASEFOLD 플래그를 넣으면 대소문자를 구분하지 않습니다(선택사항).
            if (fnmatch(pat_arr[i], entry->d_name, 0) == 0) {

                // dirfd() 로 얻은 fd 는 closedir 이 알아서 같이 닫아줌
                int dir_fd = dirfd(dir); // opendir()로 얻은 DIR*의 디렉터리 FD 추출
                if (dir_fd < 0) {
                    LZIO_RAISE_SYS_ERROR(errno, "dirfd() fail: d_name: %.128s", entry->d_name);
                    continue;
                }


                // 전체 경로 문자열을 만들 필요 없이, 디렉터리 FD와 d_name만 넘겨서 파일 열기 가능
                int file_fd = openat(dir_fd, entry->d_name, O_RDONLY);
                if (file_fd < 0) {
                    LZIO_RAISE_SYS_ERROR(errno, "openat() fail: d_name: %.128s", entry->d_name);
                    continue;
                }


                // 패턴이 일치하므로 open() 후 direct file arr 에 등록한다.
                int ret = io_uring_register_files_update(&lzio->ring, lzio->status.curr_used_direct_files, &file_fd, 1);
                if (ret < 0) {
                    LZIO_RAISE_SYS_ERROR(ret, "io_uring_register_files_update() failed: d_name: %.128s", entry->d_name);
                }


                char *full_path = calloc(1, LZIO_PATH_MAX);
                if (!full_path) {
                    panic("Fatal: memory allocate fail");
                }
                snprintf(full_path, LZIO_PATH_MAX, "%s/%s", abs_path, entry->d_name);

                // curr_used_direct_files 는 kernel fd array 의 index 값이다. 
                // listen_fd 부터 등록하는데 0 부터 시작해서 순차적으로 늘어나도록 구현된다.
                vt_insert(&lzio->opened_file_map, full_path, lzio->status.curr_used_direct_files++);


                // 커널 테이블에 등록됐으므로 닫는다.
                close(file_fd);


                break; // 이미 일치했으므로 나머지 패턴은 검사할 필요 없음
            }
        }
    }


    closedir(dir);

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
lzio_add_accept_event_listener(struct lzio *lzio, lzio_event_cb_t cb)
{
    if (lzio) lzio->accept_event_cb = cb;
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

            lzio_context_t *ctx = io_uring_cqe_get_data(cqes[i]);

            if (!ctx) {
                // TODO: user_data가 없는 이벤트는 무시하거나 경고 로그 남기기
                continue;
            }

            handle_data(cqes[i], ctx, &ring_add_count);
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
