#include "lzio.h"

// 연속된 데이터 수신이 잘되는지 테스트 목적 서버 (only 1 test client)

FILE *fp;

static void read_event_cb(const lzio_context_t *ctx)
{
    fwrite(ctx->data.read_data, ctx->data.read_bytes, 1, fp);
    fflush(fp);
}

int main(int argc, char **argv) 
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s port\n", argv[0]);
        return 1;
    }

    fp = fopen("./test.bin", "wb");
    if (!fp) {
        fprintf(stderr, "fopen() failed: (errno: %d errmsg: %s)\n", errno, strerror(errno));
        return 1;
    }

    struct lzio *lzio;
    if (lzio_create(&lzio) < 0) goto out;

    if (lzio_bind(lzio, NULL, atoi(argv[1])) < 0) goto out;

    lzio_add_read_event_listener(lzio, read_event_cb);

    if (lzio_loop(lzio) < 0) goto out;
    
    lzio_delete(lzio);
    
    fclose(fp);

    return 0;

out:
    lzio_delete(lzio);

    fclose(fp);

    return 1;
}
