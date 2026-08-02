#pragma once

#include <stdio.h>

struct lzio;
typedef struct lzio_context lzio_context_t;

typedef struct lzio_context_pool {
    lzio_context_t *memory_block; // 구조체들이 위치한 하나의 거대한 연속된 메모리 공간
    lzio_context_t **contexts;    // 위 공간을 가리키는 포인터 스택 배열
    int capacity;
    int top;
} lzio_context_pool_t;


int lzio_context_pool_init(struct lzio *lzio);
void lzio_context_pool_destroy(struct lzio *lzio);


/* --- hot path functions --- */


static inline lzio_context_t *
lzio_context_pool_get(lzio_context_pool_t *pool)
{
    if (pool->top > 0) {
        pool->top--;
        return pool->contexts[pool->top];
    }
    return NULL;
}


static inline int
lzio_context_pool_put(lzio_context_pool_t *pool, lzio_context_t *ctx)
{
    if (!ctx) return -1;

    if (pool->top < pool->capacity) {
        pool->contexts[pool->top] = ctx;
        pool->top++;
        return 0;
    }
    return -1;
}
