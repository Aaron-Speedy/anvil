// cflags: -mavx2 -mfma
// x86 intrinsics of SSE to SSE4.2 (gcc's headers): each result printed
// lane by lane; SSSE3 and SSE4 functions by target attribute
#include <immintrin.h>
#include <stdio.h>
#include <string.h>
static unsigned long long h;
static void show(char const *name, void const *p, int n)
{
    unsigned char const *b = p;
    printf("%s:", name);
    for (int i = 0; i < n; i++) printf(" %02x", b[i]);
    printf("\n");
}
#define S(e) do { __m128i r_ = (__m128i)(e); show(#e, &r_, 16); } while (0)
#define I(e) printf("%s: %lld\n", #e, (long long)(e))
#define F(e) printf("%s: %.9g\n", #e, (double)(e))
static float fa[8] = {1.5f, -2.25f, 3.0f, 100.75f, -0.0f, 0.5f, 7.0f, -8.5f};
static double da[4] = {1.25, -3.5, 1e10, 0.1};
static int ia[8] = {1, -2, 0x7fffffff, -0x7fffffff - 1, 255, 65536, -300, 12345678};
__attribute__((noinline)) static void sse(void)
{
    __m128 a = _mm_loadu_ps(fa), b = _mm_loadu_ps(fa + 4);
    S(_mm_add_ps(a, b)); S(_mm_sub_ps(a, b)); S(_mm_mul_ps(a, b)); S(_mm_div_ps(a, b));
    S(_mm_add_ss(a, b)); S(_mm_sub_ss(a, b)); S(_mm_mul_ss(a, b)); S(_mm_div_ss(a, b));
    S(_mm_sqrt_ps(_mm_max_ps(a, b))); S(_mm_sqrt_ss(b)); S(_mm_min_ps(a, b)); S(_mm_max_ps(a, b));
    S(_mm_min_ss(a, b)); S(_mm_max_ss(a, b)); S(_mm_and_ps(a, b)); S(_mm_andnot_ps(a, b));
    S(_mm_or_ps(a, b)); S(_mm_xor_ps(a, b)); S(_mm_cmpeq_ps(a, a)); S(_mm_cmplt_ps(a, b));
    S(_mm_cmple_ps(a, b)); S(_mm_cmpgt_ps(a, b)); S(_mm_cmpge_ps(a, b)); S(_mm_cmpneq_ps(a, b));
    S(_mm_cmpnlt_ps(a, b)); S(_mm_cmpngt_ps(a, b)); S(_mm_cmpord_ps(a, b)); S(_mm_cmpunord_ps(a, b));
    S(_mm_cmplt_ss(a, b)); S(_mm_cmpgt_ss(a, b)); S(_mm_cmpnge_ss(a, b));
    I(_mm_comieq_ss(a, b)); I(_mm_comilt_ss(a, b)); I(_mm_comige_ss(a, b)); I(_mm_ucomineq_ss(a, b));
    I(_mm_cvtss_si32(a)); I(_mm_cvttss_si32(b)); I(_mm_cvtss_si64(b)); F(_mm_cvtss_f32(b));
    S(_mm_cvtsi32_ss(a, 77)); S(_mm_cvtsi64_ss(a, -5));
    S(_mm_shuffle_ps(a, b, _MM_SHUFFLE(1, 3, 0, 2))); S(_mm_unpackhi_ps(a, b)); S(_mm_unpacklo_ps(a, b));
    S(_mm_movehl_ps(a, b)); S(_mm_movelh_ps(a, b)); S(_mm_move_ss(a, b)); I(_mm_movemask_ps(b));
    S(_mm_rcp_ps(_mm_set1_ps(4.0f))); S(_mm_rsqrt_ps(_mm_set1_ps(16.0f)));
    S(_mm_setr_ps(1, 2, 3, 4)); S(_mm_set_ss(9)); S(_mm_setzero_ps()); S(_mm_load_ss(fa + 3));
    float st[4];
    _mm_storeu_ps(st, a);
    _mm_store_ss(st, b);
    S(_mm_loadu_ps(st));
    S(_mm_loadh_pi(a, (__m64 const *)(fa + 4))); S(_mm_loadl_pi(a, (__m64 const *)(fa + 6)));
    unsigned csr = _mm_getcsr();
    _mm_setcsr(csr);
    I(_mm_getcsr() == csr);
    _mm_sfence();
}
__attribute__((noinline)) static void sse2(void)
{
    __m128i x = _mm_loadu_si128((__m128i const *)ia), y = _mm_loadu_si128((__m128i const *)(ia + 4));
    __m128d c = _mm_loadu_pd(da), d = _mm_loadu_pd(da + 2);
    S(_mm_add_epi8(x, y)); S(_mm_add_epi16(x, y)); S(_mm_add_epi32(x, y)); S(_mm_add_epi64(x, y));
    S(_mm_sub_epi8(x, y)); S(_mm_sub_epi16(x, y)); S(_mm_sub_epi32(x, y)); S(_mm_sub_epi64(x, y));
    S(_mm_adds_epi8(x, y)); S(_mm_adds_epu8(x, y)); S(_mm_adds_epi16(x, y)); S(_mm_adds_epu16(x, y));
    S(_mm_subs_epi8(x, y)); S(_mm_subs_epu8(x, y)); S(_mm_subs_epi16(x, y)); S(_mm_subs_epu16(x, y));
    S(_mm_mullo_epi16(x, y)); S(_mm_mulhi_epi16(x, y)); S(_mm_mulhi_epu16(x, y)); S(_mm_mul_epu32(x, y));
    S(_mm_madd_epi16(x, y)); S(_mm_sad_epu8(x, y)); S(_mm_avg_epu8(x, y)); S(_mm_avg_epu16(x, y));
    S(_mm_max_epi16(x, y)); S(_mm_min_epi16(x, y)); S(_mm_max_epu8(x, y)); S(_mm_min_epu8(x, y));
    S(_mm_and_si128(x, y)); S(_mm_andnot_si128(x, y)); S(_mm_or_si128(x, y)); S(_mm_xor_si128(x, y));
    S(_mm_cmpeq_epi8(x, y)); S(_mm_cmpeq_epi16(x, x)); S(_mm_cmpeq_epi32(x, y)); S(_mm_cmpgt_epi8(x, y));
    S(_mm_cmpgt_epi16(x, y)); S(_mm_cmpgt_epi32(x, y)); S(_mm_cmplt_epi32(x, y));
    S(_mm_slli_epi16(x, 3)); S(_mm_slli_epi32(x, 7)); S(_mm_slli_epi64(x, 33)); S(_mm_srli_epi16(x, 3));
    S(_mm_srli_epi32(x, 31)); S(_mm_srli_epi64(x, 1)); S(_mm_srai_epi16(x, 5)); S(_mm_srai_epi32(x, 40));
    S(_mm_sll_epi32(x, _mm_cvtsi32_si128(4))); S(_mm_srl_epi64(x, _mm_cvtsi32_si128(9)));
    S(_mm_sra_epi16(x, _mm_cvtsi32_si128(20))); S(_mm_slli_si128(x, 5)); S(_mm_srli_si128(x, 3));
    S(_mm_packs_epi16(x, y)); S(_mm_packs_epi32(x, y)); S(_mm_packus_epi16(x, y));
    S(_mm_unpacklo_epi8(x, y)); S(_mm_unpackhi_epi8(x, y)); S(_mm_unpacklo_epi16(x, y));
    S(_mm_unpackhi_epi16(x, y)); S(_mm_unpacklo_epi32(x, y)); S(_mm_unpackhi_epi32(x, y));
    S(_mm_unpacklo_epi64(x, y)); S(_mm_unpackhi_epi64(x, y)); S(_mm_shuffle_epi32(x, 0x4e));
    S(_mm_shufflelo_epi16(x, 0x1b)); S(_mm_shufflehi_epi16(x, 0xb1)); I(_mm_movemask_epi8(x));
    I(_mm_extract_epi16(x, 3)); S(_mm_insert_epi16(x, 0x5555, 6)); I(_mm_cvtsi128_si32(y));
    I(_mm_cvtsi128_si64(y)); S(_mm_cvtsi64_si128(-77)); S(_mm_move_epi64(x)); S(_mm_set1_epi8(-3));
    S(_mm_set_epi16(1, 2, 3, 4, 5, 6, 7, 8)); S(_mm_setr_epi32(9, 8, 7, 6)); S(_mm_set1_epi64x(1LL << 40));
    S(_mm_add_pd(c, d)); S(_mm_sub_pd(c, d)); S(_mm_mul_pd(c, d)); S(_mm_div_pd(c, d)); S(_mm_sqrt_pd(c));
    S(_mm_add_sd(c, d)); S(_mm_min_pd(c, d)); S(_mm_max_sd(c, d)); S(_mm_and_pd(c, d)); S(_mm_xor_pd(c, d));
    S(_mm_cmplt_pd(c, d)); S(_mm_cmpneq_sd(c, d)); S(_mm_unpackhi_pd(c, d)); S(_mm_shuffle_pd(c, d, 1));
    S(_mm_move_sd(c, d)); I(_mm_movemask_pd(c)); I(_mm_comilt_sd(c, d)); I(_mm_cvtsd_si32(d));
    I(_mm_cvttsd_si64(c)); F(_mm_cvtsd_f64(d));
    S(_mm_cvtepi32_ps(x)); S(_mm_cvtps_epi32(_mm_loadu_ps(fa))); S(_mm_cvttps_epi32(_mm_loadu_ps(fa)));
    S(_mm_cvtepi32_pd(x)); S(_mm_cvtpd_epi32(c)); S(_mm_cvttpd_epi32(d)); S(_mm_cvtpd_ps(c));
    S(_mm_cvtps_pd(_mm_loadu_ps(fa))); S(_mm_cvtsd_ss(_mm_loadu_ps(fa), c)); S(_mm_cvtss_sd(c, _mm_loadu_ps(fa)));
    S(_mm_cvtsi32_sd(c, -9));
    int out[4];
    _mm_storeu_si128((__m128i *)out, y);
    _mm_storel_epi64((__m128i *)out, x);
    S(_mm_loadu_si128((__m128i const *)out)); S(_mm_loadl_epi64((__m128i const *)(ia + 2)));
    long long q[2] = {1, 2};
    _mm_stream_si128((__m128i *)q, x);
    _mm_maskmoveu_si128(y, _mm_set_epi8(-1, 0, -1, 0, 0, 0, 0, 0, -1, -1, 0, 0, 0, 0, 0, -1), (char *)q);
    S(_mm_loadu_si128((__m128i const *)q));
    _mm_lfence(); _mm_mfence(); _mm_pause();
}
__attribute__((noinline, target("sse4.2"))) static void sse4(void)
{
    __m128i x = _mm_loadu_si128((__m128i const *)ia), y = _mm_loadu_si128((__m128i const *)(ia + 4));
    __m128 a = _mm_loadu_ps(fa), b = _mm_loadu_ps(fa + 4);
    __m128d c = _mm_loadu_pd(da);
    S(_mm_hadd_ps(a, b)); S(_mm_hsub_pd(c, c)); S(_mm_addsub_ps(a, b)); S(_mm_movehdup_ps(a));
    S(_mm_moveldup_ps(a)); S(_mm_movedup_pd(c)); S(_mm_lddqu_si128((__m128i const *)ia));
    S(_mm_abs_epi8(x)); S(_mm_abs_epi16(x)); S(_mm_abs_epi32(x)); S(_mm_shuffle_epi8(x, y));
    S(_mm_alignr_epi8(x, y, 5)); S(_mm_hadd_epi16(x, y)); S(_mm_hadds_epi16(x, y)); S(_mm_hsub_epi32(x, y));
    S(_mm_maddubs_epi16(x, y)); S(_mm_mulhrs_epi16(x, y)); S(_mm_sign_epi8(x, y)); S(_mm_sign_epi32(x, y));
    S(_mm_blend_epi16(x, y, 0x5a)); S(_mm_blend_ps(a, b, 6)); S(_mm_blendv_ps(a, b, a));
    S(_mm_blendv_epi8(x, y, x)); S(_mm_blend_pd(c, c, 1)); S(_mm_dp_ps(a, b, 0xf1)); S(_mm_dp_pd(c, c, 0x31));
    S(_mm_insert_ps(a, b, 0x9a)); I(_mm_extract_ps(a, 3)); I(_mm_extract_epi8(x, 13)); I(_mm_extract_epi32(x, 2));
    I(_mm_extract_epi64(y, 1)); S(_mm_insert_epi8(x, 99, 4)); S(_mm_insert_epi32(x, -1, 1)); S(_mm_insert_epi64(x, 5, 1));
    S(_mm_max_epi8(x, y)); S(_mm_min_epi8(x, y)); S(_mm_max_epi32(x, y)); S(_mm_min_epu32(x, y));
    S(_mm_max_epu16(x, y)); S(_mm_min_epu16(x, y)); S(_mm_mullo_epi32(x, y)); S(_mm_mul_epi32(x, y));
    S(_mm_cvtepi8_epi16(x)); S(_mm_cvtepi8_epi32(x)); S(_mm_cvtepi16_epi64(x)); S(_mm_cvtepi32_epi64(x));
    S(_mm_cvtepu8_epi16(x)); S(_mm_cvtepu8_epi64(x)); S(_mm_cvtepu16_epi32(x)); S(_mm_cvtepu32_epi64(x));
    S(_mm_packus_epi32(x, y)); S(_mm_cmpeq_epi64(x, x)); S(_mm_cmpgt_epi64(x, y)); S(_mm_minpos_epu16(x));
    S(_mm_round_ps(a, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC)); S(_mm_floor_ps(a)); S(_mm_ceil_pd(c));
    S(_mm_round_ss(a, b, _MM_FROUND_TO_ZERO)); S(_mm_mpsadbw_epu8(x, y, 5));
    I(_mm_testz_si128(x, y)); I(_mm_testc_si128(x, x)); I(_mm_testnzc_si128(x, y));
    __m128i s1 = _mm_loadu_si128((__m128i const *)"hello, world!\0\0\0"), s2 = _mm_loadu_si128((__m128i const *)"o, w\0...........");
    I(_mm_cmpistri(s1, s2, _SIDD_CMP_EQUAL_ORDERED)); S(_mm_cmpistrm(s2, s1, _SIDD_CMP_EQUAL_ANY | _SIDD_BIT_MASK));
    I(_mm_cmpistrz(s2, s1, 0)); I(_mm_cmpistrc(s2, s1, 0));
    I(_mm_cmpestri(s2, 3, s1, 12, _SIDD_CMP_EQUAL_ORDERED)); S(_mm_cmpestrm(s2, 4, s1, 16, _SIDD_UNIT_MASK));
    I(_mm_cmpestra(s2, 2, s1, 9, 0)); I(_mm_cmpestrz(s2, 5, s1, 3, 0)); I(_mm_cmpestrc(s1, 16, s2, 16, 4));
}
__attribute__((noinline, target("aes,pclmul"))) static void aes(void)
{
    __m128i k = _mm_loadu_si128((__m128i const *)ia), v = _mm_loadu_si128((__m128i const *)(ia + 4));
    S(_mm_aesenc_si128(v, k)); S(_mm_aesenclast_si128(v, k)); S(_mm_aesdec_si128(v, k));
    S(_mm_aesdeclast_si128(v, k)); S(_mm_aesimc_si128(k)); S(_mm_aeskeygenassist_si128(k, 0x1b));
    S(_mm_clmulepi64_si128(k, v, 0x10));
}
__attribute__((noinline, target("bmi,bmi2,lzcnt,sse4.2,popcnt"))) static void scalar(void)
{
    volatile unsigned a = 0xdeadbeef, b = 0x0f0f00ff;
    volatile unsigned long long c = 0x123456789abcdef0ull, d = 0xff00ff00ff00ff00ull;
    unsigned out;
    I(_pdep_u32(a, b)); I(_pext_u32(a, b)); I(_pdep_u64(c, d)); I(_pext_u64(c, d));
    I(_bzhi_u32(a, 13)); I(_bzhi_u64(c, 70)); I(_bextr_u32(a, 4, 12)); I(_bextr_u64(c, 60, 10));
    I(_lzcnt_u32(b)); I(_lzcnt_u64(0)); I(_tzcnt_u32(0)); I(_tzcnt_u64(d)); I(__bsrd(b)); I(__bsrq(c));
    I(__rolb(0x81, 3)); I(__rorw(0x1234, 4)); I(_popcnt64(c));
    I(_mm_crc32_u8(1, 0x55)); I(_mm_crc32_u16(2, 0x5555)); I(_mm_crc32_u32(3, a)); I(_mm_crc32_u64(4, c));
    I(_addcarry_u32(1, a, b, &out)); I(out); I(_subborrow_u32(1, b, a, &out)); I(out);
    I(__rdtsc() != 0);
}
int main(void)
{
    __builtin_cpu_init();
    sse();
    sse2();
    if (__builtin_cpu_supports("sse4.2")) sse4();
    if (__builtin_cpu_supports("aes")) aes();
    if (__builtin_cpu_supports("bmi2") && __builtin_cpu_supports("sse4.2")) scalar();
    return 0;
}
