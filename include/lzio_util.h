#pragma once


#include <stdio.h>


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

// io_uring ring_fd & direct_file_index 를 통해 파일의 full path 를 얻어온다.
int get_path_from_direct_fd(int ring_fd, unsigned int direct_index, char *out_path, size_t path_len);

off_t lzio_get_file_size(const char *filepath);
