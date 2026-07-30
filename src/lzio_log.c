#include "lzio_log.h"

#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/time.h>

static const char* const log_level_list[] = {
    [LOG_LEVEL_DEBUG] = "DEBUG",
    [LOG_LEVEL_INFO]  = "INFO",
    [LOG_LEVEL_WARN]  = "WARN",
    [LOG_LEVEL_ERROR] = "ERROR",
    [LOG_LEVEL_FATAL] = "FATAL",
};

// Linux 전용 시스템 에러 조회 테이블
static const char* const fast_errlist[] = {
    [0]               = "Success",
    [EPERM]           = "Operation not permitted",
    [ENOENT]          = "No such file or directory",
    [ESRCH]           = "No such process",
    [EINTR]           = "Interrupted system call",
    [EIO]             = "I/O error",
    [ENXIO]           = "No such device or address",
    [E2BIG]           = "Argument list too long",
    [ENOEXEC]         = "Exec format error",
    [EBADF]           = "Bad file number",
    [ECHILD]          = "No child processes",
    [EAGAIN]          = "Resource temporarily unavailable", // EWOULDBLOCK 동일
    [ENOMEM]          = "Out of memory",
    [EACCES]          = "Permission denied",
    [EFAULT]          = "Bad address",
    [ENOTBLK]         = "Block device required",
    [EBUSY]           = "Device or resource busy",
    [EEXIST]          = "File exists",
    [EXDEV]           = "Cross-device link",
    [ENODEV]          = "No such device",
    [ENOTDIR]         = "Not a directory",
    [EISDIR]          = "Is a directory",
    [EINVAL]          = "Invalid argument",
    [ENFILE]          = "File table overflow",
    [EMFILE]          = "Too many open files",
    [ENOTTY]          = "Not a typewriter",
    [ETXTBSY]         = "Text file busy",
    [EFBIG]           = "File too large",
    [ENOSPC]          = "No space left on device",
    [ESPIPE]          = "Illegal seek",
    [EROFS]           = "Read-only file system",
    [EMLINK]          = "Too many links",
    [EPIPE]           = "Broken pipe",
    [EDOM]            = "Math argument out of domain of func",
    [ERANGE]          = "Math result not representable",

    /* IPC / Network / Socket 에러 레벨 */
    [EDEADLK]         = "Resource deadlock would occur",
    [ENAMETOOLONG]    = "File name too long",
    [ENOLCK]          = "No record locks available",
    [ENOSYS]          = "Function not implemented",
    [ENOTEMPTY]       = "Directory not empty",
    [ELOOP]           = "Too many symbolic links encountered",
    [ENOMSG]          = "No message of desired type",
    [EIDRM]           = "Identifier removed",
    [ECHRNG]          = "Channel number out of range",
    [EL2NSYNC]        = "Level 2 not synchronized",
    [EL3HLT]          = "Level 3 halted",
    [EL3RST]          = "Level 3 reset",
    [ELNRNG]          = "Link number out of range",
    [EUNATCH]         = "Protocol driver not attached",
    [ENOCSI]          = "No CSI structure available",
    [EL2HLT]          = "Level 2 halted",
    [EBADE]           = "Invalid exchange",
    [EBADR]           = "Invalid request descriptor",
    [EXFULL]          = "Exchange full",
    [ENOANO]          = "No anode",
    [EBADRQC]         = "Invalid request code",
    [EBADSLT]         = "Invalid slot",
    [EBFONT]          = "Bad font file format",
    [ENOSTR]          = "Device not a stream",
    [ENODATA]         = "No data available",
    [ETIME]           = "Timer expired",
    [ENOSR]           = "Out of streams resources",
    [ENONET]          = "Machine is not on the network",
    [ENOPKG]          = "Package not installed",
    [EREMOTE]         = "Object is remote",
    [ENOLINK]         = "Link has been severed",
    [EADV]            = "Advertise error",
    [ESRMNT]          = "Srmount error",
    [ECOMM]           = "Communication error on send",
    [EPROTO]          = "Protocol error",
    [EMULTIHOP]       = "Multihop attempted",
    [EDOTDOT]         = "RFS specific error",
    [EBADMSG]         = "Not a data message",
    [EOVERFLOW]       = "Value too large for defined data type",
    [ENOTUNIQ]        = "Name not unique on network",
    [EBADFD]          = "File descriptor in bad state",
    [EREMCHG]         = "Remote address changed",
    [ELIBACC]         = "Can not access a needed shared library",
    [ELIBBAD]         = "Accessing a corrupted shared library",
    [ELIBSCN]         = ".lib section in a.out corrupted",
    [ELIBMAX]         = "Attempting to link in too many shared libraries",
    [ELIBEXEC]        = "Cannot exec a shared library directly",
    [EILSEQ]          = "Illegal byte sequence",
    [ERESTART]        = "Interrupted system call should be restarted",
    [ESTRPIPE]        = "Streams pipe error",
    [EUSERS]          = "Too many users",
    [ENOTSOCK]        = "Socket operation on non-socket",
    [EDESTADDRREQ]    = "Destination address required",
    [EMSGSIZE]        = "Message too long",
    [EPROTOTYPE]      = "Protocol wrong type for socket",
    [ENOPROTOOPT]     = "Protocol not available",
    [EPROTONOSUPPORT] = "Protocol not supported",
    [ESOCKTNOSUPPORT] = "Socket type not supported",
    [EOPNOTSUPP]      = "Operation not supported on transport endpoint",
    [EPFNOSUPPORT]    = "Protocol family not supported",
    [EAFNOSUPPORT]    = "Address family not supported by protocol",
    [EADDRINUSE]      = "Address already in use",
    [EADDRNOTAVAIL]   = "Cannot assign requested address",
    [ENETDOWN]        = "Network is down",
    [ENETUNREACH]     = "Network is unreachable",
    [ENETRESET]       = "Network dropped connection because of reset",
    [ECONNABORTED]    = "Software caused connection abort",
    [ECONNRESET]      = "Connection reset by peer",
    [ENOBUFS]         = "No buffer space available",
    [EISCONN]         = "Transport endpoint is already connected",
    [ENOTCONN]        = "Transport endpoint is not connected",
    [ESHUTDOWN]       = "Cannot send after transport endpoint shutdown",
    [ETOOMANYREFS]    = "Too many references: cannot splice",
    [ETIMEDOUT]       = "Connection timed out",
    [ECONNREFUSED]    = "Connection refused",
    [EHOSTDOWN]       = "Host is down",
    [EHOSTUNREACH]    = "No route to host",
    [EALREADY]        = "Operation already in progress",
    [EINPROGRESS]     = "Operation now in progress",
    [ESTALE]          = "Stale file handle",
    [EUCLEAN]         = "Structure needs cleaning",
    [ENOTNAM]         = "Not a XENIX named type file",
    [ENAVAIL]         = "No XENIX semaphores available",
    [EISNAM]          = "Is a XENIX named type file",
    [EREMOTEIO]       = "Remote I/O error",
    [EDQUOT]          = "Quota exceeded",
    [ENOMEDIUM]       = "No medium found",
    [EMEDIUMTYPE]     = "Wrong medium type",
    [ECANCELED]       = "Operation Canceled",
    [ENOKEY]          = "Required key not available",
    [EKEYEXPIRED]     = "Key has expired",
    [EKEYREVOKED]     = "Key has been revoked",
    [EKEYREJECTED]    = "Key was rejected by service",
    [EOWNERDEAD]      = "Owner died",
    [ENOTRECOVERABLE] = "State not recoverable",
    [ERFKILL]         = "Operation not possible due to RF-kill",
    [EHWPOISON]       = "Memory page has hardware error",
};

lzio_log_level_t lzio_classify_sys_error(int err_code) {
    /* io_uring CQE res 값 등 음수 errno 처리 */
    if (err_code < 0) {
        err_code = -err_code;
    }

    switch (err_code) {
        /* =========================================================================
         * 1. 성공 및 정상 비동기 제어 흐름 (INFO / DEBUG)
         * ========================================================================= */
        case 0:
            return LOG_LEVEL_INFO;

        case EAGAIN:          /* 11:  Resource temporarily unavailable (EWOULDBLOCK) */
        case EINPROGRESS:     /* 115: Operation now in progress */
        case EALREADY:        /* 114: Operation already in progress */
        case EINTR:           /* 4:   Interrupted system call (시그널 재시도) */
        case ERESTART:        /* 85:  Interrupted system call should be restarted */
        case ECANCELED:       /* 125: Operation Canceled (io_uring 비동기 취소) */
            return LOG_LEVEL_DEBUG;

        /* =========================================================================
         * 2. 클라이언트 세션 이탈 및 일반 네트워크 흐름 (WARN)
         *    - 서버 결함이 아닌 클라이언트/외부 원격지의 상태 변화로 인한 경고
         * ========================================================================= */
        case ECONNRESET:      /* 104: Connection reset by peer */
        case EPIPE:           /* 32:  Broken pipe */
        case ETIMEDOUT:       /* 110: Connection timed out */
        case ECONNABORTED:    /* 103: Software caused connection abort */
        case ENOTCONN:        /* 107: Transport endpoint is not connected */
        case ECONNREFUSED:    /* 111: Connection refused */
        case EHOSTUNREACH:    /* 113: No route to host */
        case ENETUNREACH:     /* 101: Network is unreachable */
        case ENETDOWN:        /* 100: Network is down */
        case ENETRESET:       /* 102: Network dropped connection because of reset */
        case EHOSTDOWN:       /* 112: Host is down */
        case ESHUTDOWN:       /* 108: Cannot send after transport endpoint shutdown */
        case EREMOTEIO:       /* 121: Remote I/O error */
        case EREMCHG:         /* 89:  Remote address changed */
            return LOG_LEVEL_WARN;

        /* =========================================================================
         * 3. 애플리케이션 I/O, 권한, 인자, 프로토콜, IPC 설정 오류 (ERROR)
         *    - 로직 문제, 잘못된 요청, 리소스 상태 불일치 등 복구/재시도가 필요한 수준
         * ========================================================================= */
        /* 기본 파일 및 장치 I/O */
        case EPERM:           /* 1:   Operation not permitted */
        case ENOENT:          /* 2:   No such file or directory */
        case ESRCH:           /* 3:   No such process */
        case EIO:             /* 5:   I/O error */
        case ENXIO:           /* 6:   No such device or address */
        case E2BIG:           /* 7:   Argument list too long */
        case ENOEXEC:         /* 8:   Exec format error */
        case EBADF:           /* 9:   Bad file number */
        case ECHILD:          /* 10:  No child processes */
        case EACCES:          /* 13:  Permission denied */
        case EFAULT:          /* 14:  Bad address */
        case ENOTBLK:         /* 15:  Block device required */
        case EBUSY:           /* 16:  Device or resource busy */
        case EEXIST:          /* 17:  File exists */
        case EXDEV:           /* 18:  Cross-device link */
        case ENODEV:          /* 19:  No such device */
        case ENOTDIR:         /* 20:  Not a directory */
        case EISDIR:          /* 21:  Is a directory */
        case EINVAL:          /* 22:  Invalid argument */
        case ENOTTY:          /* 25:  Not a typewriter */
        case ETXTBSY:         /* 26:  Text file busy */
        case EFBIG:           /* 27:  File too large */
        case ESPIPE:          /* 29:  Illegal seek */
        case EROFS:           /* 30:  Read-only file system */
        case EMLINK:          /* 31:  Too many links */
        case EDOM:            /* 33:  Math argument out of domain */
        case ERANGE:          /* 34:  Math result not representable */
        case EDEADLK:         /* 35:  Resource deadlock would occur */
        case ENAMETOOLONG:    /* 36:  File name too long */
        case ENOLCK:          /* 37:  No record locks available */
        case ENOSYS:          /* 38:  Function not implemented */
        case ENOTEMPTY:       /* 39:  Directory not empty */
        case ELOOP:           /* 40:  Too many symbolic links */
        case ENOMSG:          /* 42:  No message of desired type */
        case EIDRM:           /* 43:  Identifier removed */

        /* 레거시/유닉스 특수 에러 계열 */
        case ECHRNG:          /* 44:  Channel number out of range */
        case EL2NSYNC:        /* 45:  Level 2 not synchronized */
        case EL3HLT:          /* 46:  Level 3 halted */
        case EL3RST:          /* 47:  Level 3 reset */
        case ELNRNG:          /* 48:  Link number out of range */
        case EUNATCH:         /* 49:  Protocol driver not attached */
        case ENOCSI:          /* 50:  No CSI structure available */
        case EL2HLT:          /* 51:  Level 2 halted */
        case EBADE:           /* 52:  Invalid exchange */
        case EBADR:           /* 53:  Invalid request descriptor */
        case EXFULL:          /* 54:  Exchange full */
        case ENOANO:          /* 55:  No anode */
        case EBADRQC:         /* 56:  Invalid request code */
        case EBADSLT:         /* 57:  Invalid slot */
        case EBFONT:          /* 59:  Bad font file format */
        case ENOSTR:          /* 60:  Device not a stream */
        case ENODATA:         /* 61:  No data available */
        case ETIME:           /* 62:  Timer expired */
        case ENOSR:           /* 63:  Out of streams resources */
        case ENONET:          /* 64:  Machine is not on the network */
        case ENOPKG:          /* 65:  Package not installed */
        case EREMOTE:         /* 66:  Object is remote */
        case ENOLINK:         /* 67:  Link has been severed */
        case EADV:            /* 68:  Advertise error */
        case ESRMNT:          /* 69:  Srmount error */
        case ECOMM:           /* 70:  Communication error on send */
        case EPROTO:          /* 71:  Protocol error */
        case EMULTIHOP:       /* 72:  Multihop attempted */
        case EDOTDOT:         /* 73:  RFS specific error */
        case EBADMSG:         /* 74:  Not a data message */
        case EOVERFLOW:       /* 75:  Value too large for defined data type */
        case ENOTUNIQ:        /* 76:  Name not unique on network */
        case EBADFD:          /* 77:  File descriptor in bad state */
        case ESTRPIPE:        /* 86:  Streams pipe error */
        case EUSERS:          /* 87:  Too many users */

        /* 소켓 및 네트워크 통신 설정 에러 */
        case ENOTSOCK:        /* 88:  Socket operation on non-socket */
        case EDESTADDRREQ:    /* 89:  Destination address required */
        case EMSGSIZE:        /* 90:  Message too long */
        case EPROTOTYPE:      /* 91:  Protocol wrong type for socket */
        case ENOPROTOOPT:     /* 92:  Protocol not available */
        case EPROTONOSUPPORT: /* 93: Protocol not supported */
        case ESOCKTNOSUPPORT: /* 94: Socket type not supported */
        case EOPNOTSUPP:      /* 95:  Operation not supported */
        case EPFNOSUPPORT:    /* 96:  Protocol family not supported */
        case EAFNOSUPPORT:    /* 97:  Address family not supported */
        case EADDRINUSE:      /* 98:  Address already in use */
        case EADDRNOTAVAIL:   /* 99:  Cannot assign requested address */
        case EISCONN:         /* 106: Transport endpoint is already connected */
        case ETOOMANYREFS:    /* 109: Too many references */
        case ESTALE:          /* 116: Stale file handle */
        case EUCLEAN:         /* 117: Structure needs cleaning */

        /* XENIX, 라이브러리, 보안 키링, 하드웨어 장치 설정 */
        case ENOTNAM:         /* 118: Not a XENIX named type file */
        case ENAVAIL:         /* 119: No XENIX semaphores available */
        case EISNAM:          /* 120: Is a XENIX named type file */
        case EDQUOT:          /* 122: Quota exceeded */
        case ENOMEDIUM:       /* 123: No medium found */
        case EMEDIUMTYPE:     /* 124: Wrong medium type */
        case ENOKEY:          /* 126: Required key not available */
        case EKEYEXPIRED:     /* 127: Key has expired */
        case EKEYREVOKED:     /* 128: Key has been revoked */
        case EKEYREJECTED:    /* 129: Key was rejected by service */
        case ERFKILL:         /* 132: Operation not possible due to RF-kill */
        case EILSEQ:          /* 84:  Illegal byte sequence */
        case ELIBACC:         /* 79:  Can not access a needed shared library */
        case ELIBBAD:         /* 80:  Accessing a corrupted shared library */
        case ELIBSCN:         /* 81:  .lib section in a.out corrupted */
        case ELIBMAX:         /* 82:  Attempting to link in too many shared libraries */
        case ELIBEXEC:        /* 83:  Cannot exec a shared library directly */
            return LOG_LEVEL_ERROR;

        /* =========================================================================
         * 4. 서버 자원 고갈, 동기화 붕괴, 물리 하드웨어 고장 (FATAL)
         *    - 프로세스 운용 지속 불능 및 즉각 조치가 필요한 최상위 심각 수준
         * ========================================================================= */
        case ENOMEM:          /* 12:  Out of memory */
        case EMFILE:          /* 24:  Too many open files (프로세스 제한) */
        case ENFILE:          /* 23:  File table overflow (시스템 전체 제한) */
        case ENOSPC:          /* 28:  No space left on device */
        case ENOBUFS:         /* 105: No buffer space available */
        case EOWNERDEAD:      /* 130: Owner died (Mutex 소유자 사망) */
        case ENOTRECOVERABLE: /* 131: State not recoverable (동기화 복구 불가) */
        case EHWPOISON:       /* 133: Memory page has hardware error (RAM 물리 고장) */
            return LOG_LEVEL_FATAL;

        /* =========================================================================
         * 5. 기타 미분류 에러 기본값
         * ========================================================================= */
        default:
            return LOG_LEVEL_ERROR;
    }
}

const char * lzio_strerror(int err) {
    if (err > 0 && err < (int)(sizeof(fast_errlist) / sizeof(fast_errlist[0])) && fast_errlist[err]) {
        return fast_errlist[err];
    }
    return "Unknown or rare error";
}

const char * lzio_log_level_str(int level) {
    if (level > 0 && level < (int)(sizeof(log_level_list) / sizeof(log_level_list[0])) && log_level_list[level]) {
        return log_level_list[level];
    }
    return "Unknown";
}

const char * lzio_get_current_time() {
    static char buf[64] = {0};

    struct timeval tv;
    gettimeofday(&tv, NULL);

    struct tm tm_info;
    localtime_r(&tv.tv_sec, &tm_info);

    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_info);
    size_t buf_len = strlen(buf);

    // tv.tv_usec / 1000 을 통해 밀리초(ms) 계산
    char *p = buf + buf_len;
    snprintf(p, buf_len-5, ".%03d", (int)(tv.tv_usec / 1000));

    return buf;
}

void lzio_default_log_handler(const lzio_log_context_t *ctx) {
    // 2026-07-26 15:45:07.891 [INFO ] [PID:4102] [connection.c:85] Client connected: fd=12, ip=192.168.1.50
    // 2026-07-26 15:45:07.895 [WARN ] [PID:4102] [io_uring.c:210] SQ ring space low: ready=4000, capacity=4096
    // 2026-07-26 15:45:08.002 [ERROR] [PID:4105] [http_parse.c:45] Failed to parse HTTP header: ret=-22         
    fprintf(stderr, "%s [%-5s] [PID:%d] [%s:%d] %s\n", lzio_get_current_time(), lzio_log_level_str(ctx->level), getpid(), ctx->file_name, ctx->line, ctx->msg);
}

void lzio_default_error_log_handler(const lzio_log_context_t *ctx) {
    fprintf(stderr, "%s [%-5s] [PID:%d] [%s:%d] %s (errno: %d errmsg: %s)\n", lzio_get_current_time(), lzio_log_level_str(ctx->level), getpid(), ctx->file_name, ctx->line, ctx->msg, ctx->errcode, ctx->errmsg);
}
