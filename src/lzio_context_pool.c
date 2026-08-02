#include "lzio.h"
#include "lzio_util.h"

#define LZIO_DEFAULT_CONTEXT_POOL_SIZE 1024


int
lzio_context_pool_init(struct lzio *lzio)
{

    if (!lzio) {
        LZIO_RAISE_SYS_ERROR(EINVAL, "lzio: null");
        return -1;
    }


    if (lzio->config.context_pool_size == 0) {
        lzio->context_pool->capacity = LZIO_DEFAULT_CONTEXT_POOL_SIZE;
    }
    else {
        lzio->context_pool->capacity = lzio->config.context_pool_size;
    }


    unsigned capacity = lzio->context_pool->capacity;


    // 1. 포인터들을 담을 배열 할당
    lzio->context_pool->contexts = calloc(capacity, sizeof(lzio_context_t *));
    if (!lzio->context_pool->contexts) {
        panic("Fatal: memory allocate fail");
    }


    // 2. Context 구조체를 메모리에 연속된 하나의 블록으로 할당 (캐시 히트율 극대화)
    lzio->context_pool->memory_block = calloc(capacity, sizeof(lzio_context_t));
    if (!lzio->context_pool->memory_block) {
        panic("Fatal: memory allocate fail");
    }


    // 3. 포인터 배열이 연속된 메모리 블록의 각 요소를 가리키도록 연결
    for (unsigned i = 0; i < capacity; i++) {
        lzio->context_pool->contexts[i] = &lzio->context_pool->memory_block[i];
    }


    // 4. 스택 초기화
    lzio->context_pool->top = capacity;

    return 0;
}

void
lzio_context_pool_destroy(struct lzio *lzio)
{

    if (!lzio || !lzio->context_pool) return;
    
    
    lzio->context_pool->top = 0;
    lzio->context_pool->capacity = 0;


    // 내부 포인터 순서가 어떻게 섞여 있든, 원본 메모리 블록 통째로 단 2번만 해제하면 됨
    safe_free(lzio->context_pool->memory_block);
    safe_free(lzio->context_pool->contexts);
    safe_free(lzio->context_pool);
}
