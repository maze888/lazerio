#include "lzio_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <execinfo.h>
#include <unistd.h>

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

