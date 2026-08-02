#include "lzio.h"
#include "lzio_util.h"

// 파일 데이터 송신이 잘되는지 테스트 목적 서버

static void accept_event_cb(const lzio_context_t *ctx)
{
    char path[256] = "/home/devcube/project/lazerio/examples/web/index.html";

    if (lzio_send_file(ctx, path, lzio_get_file_size(path)) < 0) {
        fprintf(stderr, "lzio_send_file() fail\n");
    }
}

int main(int argc, char **argv) 
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s port\n", argv[0]);
        return 1;
    }

    struct lzio *lzio;
    if (lzio_create(&lzio) < 0) goto out;

    if (lzio_bind(lzio, NULL, atoi(argv[1])) < 0) goto out;

    if (lzio_register_static_files(lzio, "/home/devcube/project/lazerio/examples/web", "*.html") < 0) goto out;

    lzio_add_accept_event_listener(lzio, accept_event_cb);

    if (lzio_loop(lzio) < 0) goto out;
    
    lzio_delete(lzio);
    
    return 0;

out:
    lzio_delete(lzio);

    return 1;
}
