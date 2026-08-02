#include "lzio_util.h"

#include <stdlib.h>
#include <stdarg.h>
#include <execinfo.h>
#include <unistd.h>
#include <sys/stat.h>


/*
 * __attribute__((noreturn)):
 * 이 함수가 절대 리턴하지 않음을 컴파일러에 알려줍니다.
 * 리턴값이 없는 함수에서 경고(warning)를 방지하고 최적화를 돕습니다.
 */
 __attribute__((noreturn))
void panic_impl(const char *file, int line, const char *func, const char *fmt, ...) {
    // 1. 에러 발생 위치 출력
    fprintf(stderr, "\n==================== [PANIC] ====================\n");
    fprintf(stderr, "Location : %s:%d (%s)\n", file, line, func);

    // 2. 가변 인자 메시지 포맷팅 및 출력
    fprintf(stderr, "Message  : ");
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    va_end(args);
    fprintf(stderr, "\n");

    // 3. Call Stack (Backtrace) 출력
    void *callstack[32];
    int frames = backtrace(callstack, 32);
    fprintf(stderr, "--- Call Stack (%d frames) ---\n", frames);
    backtrace_symbols_fd(callstack, frames, STDERR_FILENO);
    fprintf(stderr, "=================================================\n\n");

    // 4. 버퍼 플러시 및 프로세스 종료
    fflush(NULL);
    
    // SIGABRT 신호를 발생시켜 종료 (Core Dump 생성 가능)
    abort(); 
}


/**
 * io_uring ring_fd와 direct_index를 통해 실제 파일의 Full Path를 추출합니다.
 * 
 * @param ring_fd      io_uring의 인스턴스 fd (ring->ring_fd)
 * @param direct_index io_uring direct file table index (슬롯 번호)
 * @param out_path     경로를 저장할 버퍼
 * @param path_len     버퍼 크기 (PATH_MAX 권장)
 * @return 성공 시 0, 실패 시 -1
 */
int get_path_from_direct_fd(int ring_fd, unsigned int direct_index, char *out_path, size_t path_len) {
    char fdinfo_path[64];
    snprintf(fdinfo_path, sizeof(fdinfo_path), "/proc/self/fdinfo/%d", ring_fd);

    FILE *fp = fopen(fdinfo_path, "r");
    if (!fp) {
        return -1;
    }

    char line[256];
    int target_real_fd = -1;

    // fdinfo 파일을 줄 단위로 읽어 해당 direct_index 탐색
    while (fgets(line, sizeof(line), fp)) {
        unsigned int idx;
        int real_fd;

        // 패턴 매칭: "0:  fd: 7" 형태
        if (sscanf(line, "%u: fd: %d", &idx, &real_fd) == 2) {
            if (idx == direct_index) {
                target_real_fd = real_fd;
                break;
            }
        }
    }

    fclose(fp);

    // direct_index에 해당하는 real_fd를 찾지 못한 경우
    if (target_real_fd == -1) {
        return -1;
    }

    // 찾은 real_fd를 통해 /proc/self/fd/<real_fd> 의 심볼릭 링크 해석
    char real_fd_proc_path[64];
    snprintf(real_fd_proc_path, sizeof(real_fd_proc_path), "/proc/self/fd/%d", target_real_fd);

    ssize_t len = readlink(real_fd_proc_path, out_path, path_len - 1);
    if (len == -1) {
        return -1;
    }

    out_path[len] = '\0'; // NUL 종단 처리
    return 0;
}


/**
 * 파일 경로를 받아 파일 크기(바이트)를 반환합니다.
 * 
 * @param filepath 탐색할 파일의 경로
 * @return 성공 시 파일 크기(off_t), 실패 시 -1
 */
off_t 
lzio_get_file_size(const char *filepath) {

    if (!filepath) return -1;

    struct stat st;
    
    // 파일 메타데이터 조회
    if (stat(filepath, &st) == -1) {
        return -1; // 파일이 존재하지 않거나 접근 권한 없음
    }

    // 일반 파일(Regular File)인 경우에만 크기 반환
    if (!S_ISREG(st.st_mode)) {
        return -1; // 디렉터리, 소켓, 파이프 등은 제외
    }

    return st.st_size;
}
