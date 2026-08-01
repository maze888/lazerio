#pragma once


#define safe_free(p) if (p) { free(p); p = NULL; }
#define safe_close(fd) if (fd >= 0) { close(fd); fd = -1; }


#ifndef likely
#define likely(x)   __builtin_expect(!!(x), 1) // x가 참(1)일 확률이 매우 높다
#define unlikely(x) __builtin_expect(!!(x), 0) // x가 거짓(0)일 확률이 매우 높다
#endif


// 매크로를 통해 호출 시점의 파일명, 줄 번호, 함수명을 자동으로 주입합니다.
#define panic(fmt, ...) panic_impl(__FILE__, __LINE__, __func__, fmt, ##__VA_ARGS__)
 

__attribute__((noreturn))
void panic_impl(const char *file, int line, const char *func, const char *fmt, ...);

