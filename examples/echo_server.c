#include "lzio.h"

static void read_event_cb(const lzio_context_t *ctx)
{
    // read_bytes 길이만큼만 정확하게 잘라서 문자열로 출력
    // printf("Read Data: %.*s (Length: %zu)\n", 
    //     (int)ctx->data.read_bytes, 
    //     ctx->data.read_data, 
    //     ctx->data.read_bytes);
    lzio_send_data(ctx, ctx->client_fd_index, ctx->data.read_data, ctx->data.read_bytes);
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

    lzio_add_read_event_listener(lzio, read_event_cb);

    if (lzio_loop(lzio) < 0) goto out;

    return 0;

out:
    lzio_delete(lzio);

    return 1;
}
