// avcc-only: __has_builtin answers for avcc's builtins (not all of gcc's), and __AVCC__
#include <stdio.h>
int main(void)
{
#if defined(__AVCC__) && __AVCC__ >= 1 && __AVCC_MINOR__ >= 1
    puts("avcc 1.1 or later");
#endif
#if __has_builtin(__builtin_setjmp)
    puts("__builtin_setjmp 1");
#else
    puts("__builtin_setjmp 0");
#endif
#if __has_builtin(__builtin_longjmp)
    puts("__builtin_longjmp 1");
#else
    puts("__builtin_longjmp 0");
#endif
#if __has_builtin(__builtin_expect)
    puts("__builtin_expect 1");
#else
    puts("__builtin_expect 0");
#endif
#if __has_builtin(__builtin_memcpy)
    puts("__builtin_memcpy 1");
#else
    puts("__builtin_memcpy 0");
#endif
#if __has_builtin(__builtin_popcountll)
    puts("__builtin_popcountll 1");
#else
    puts("__builtin_popcountll 0");
#endif
#if __has_builtin(__builtin_isgreater)
    puts("__builtin_isgreater 1");
#else
    puts("__builtin_isgreater 0");
#endif
#if __has_builtin(__builtin_sqrtf)
    puts("__builtin_sqrtf 1");
#else
    puts("__builtin_sqrtf 0");
#endif
#if __has_builtin(__builtin_fmal)
    puts("__builtin_fmal 1");
#else
    puts("__builtin_fmal 0");
#endif
#if __has_builtin(__builtin_offsetof)
    puts("__builtin_offsetof 1");
#else
    puts("__builtin_offsetof 0");
#endif
#if __has_builtin(__builtin_object_size)
    puts("__builtin_object_size 1");
#else
    puts("__builtin_object_size 0");
#endif
#if __has_builtin(__builtin_creall)
    puts("__builtin_creall 1");
#else
    puts("__builtin_creall 0");
#endif
#if __has_builtin(__atomic_load_n)
    puts("__atomic_load_n 1");
#else
    puts("__atomic_load_n 0");
#endif
#if __has_builtin(__sync_fetch_and_add)
    puts("__sync_fetch_and_add 1");
#else
    puts("__sync_fetch_and_add 0");
#endif
#if __has_builtin(__builtin_mul_overflow)
    puts("__builtin_mul_overflow 1");
#else
    puts("__builtin_mul_overflow 0");
#endif
#if __has_builtin(__builtin_ia32_pause)
    puts("__builtin_ia32_pause 1");
#else
    puts("__builtin_ia32_pause 0");
#endif
#if __has_builtin(__builtin_ia32_crc32si)
    puts("__builtin_ia32_crc32si 1");
#else
    puts("__builtin_ia32_crc32si 0");
#endif
#if __has_builtin(__builtin_stack_save)
    puts("__builtin_stack_save 1");
#else
    puts("__builtin_stack_save 0");
#endif
#if __has_builtin(__builtin_shufflevector)
    puts("__builtin_shufflevector 1");
#else
    puts("__builtin_shufflevector 0");
#endif
#if __has_builtin(__builtin_classify_type)
    puts("__builtin_classify_type 1");
#else
    puts("__builtin_classify_type 0");
#endif
#if __has_builtin(__builtin_sadd_overflow)
    puts("__builtin_sadd_overflow 1");
#else
    puts("__builtin_sadd_overflow 0");
#endif
#if __has_builtin(__builtin_apply)
    puts("__builtin_apply 1");
#else
    puts("__builtin_apply 0");
#endif
#if __has_builtin(__builtin_bswap128)
    puts("__builtin_bswap128 1");
#else
    puts("__builtin_bswap128 0");
#endif
#if __has_builtin(__builtin_no_such_thing)
    puts("__builtin_no_such_thing 1");
#else
    puts("__builtin_no_such_thing 0");
#endif
#if __has_builtin(not_a_builtin)
    puts("not_a_builtin 1");
#else
    puts("not_a_builtin 0");
#endif
    return 0;
}
