#pragma once

#include <stdio.h>
#include <string.h>
#include <errno.h>

typedef enum {
    LOG_LEVEL_DEBUG = 0,
    LOG_LEVEL_INFO,
    LOG_LEVEL_WARN,
    LOG_LEVEL_ERROR,
    LOG_LEVEL_FATAL
} lzio_log_level_t;

typedef struct {
    int errcode;             // system error code
    lzio_log_level_t level;  // 심각도
    const char *msg;         // 추가 메시지
    const char *errmsg;      // system error string
    const char *file_name;   // 발생한 파일명
    const char *func_name;   // 발생한 함수명
    int line;                // 발생한 라인
} lzio_log_context_t;

typedef void (*lzio_log_cb_t)(const lzio_log_context_t *ctx);

#define LZIO_RAISE_SYS_ERROR(_errcode, _fmt, ...) do { \
    int _abs_err = (_errcode < 0) ? -_errcode: _errcode; \
    char _msg_buf[256]; \
    snprintf(_msg_buf, sizeof(_msg_buf), _fmt, ##__VA_ARGS__); \
    lzio_log_context_t _ctx = { \
        .errcode   = _abs_err, \
        .level     = lzio_classify_sys_error(_abs_err), \
        .file_name = __FILE__, \
        .func_name = __func__, \
        .line      = __LINE__, \
        .errmsg    = lzio_strerror(_abs_err), \
        .msg       = _msg_buf, \
        }; \
        \
        lzio_default_error_log_handler(&_ctx); \
    } while(0)

lzio_log_level_t lzio_classify_sys_error(int err_code);
const char * lzio_strerror(int err);
const char * lzio_log_level_str(int level);

const char * lzio_get_current_time();

void lzio_default_log_handler(const lzio_log_context_t *ctx);
void lzio_default_error_log_handler(const lzio_log_context_t *ctx);
