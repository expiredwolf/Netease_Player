#include "netease_crypto.h"
#include "esp_random.h"
#include "esp_log.h"
#include "esp_rom_md5.h"
#include "esp_heap_caps.h"
#include "aes/esp_aes.h"
#include "mbedtls/base64.h"
#include "mbedtls/bignum.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const char *TAG = "ne_crypto";

static const uint8_t EAPI_KEY[] = "e82ckenh8dichen8";
static const uint8_t WEAPI_NONCE[] = "0CoJUm6Qyw8W8jud";
static const uint8_t WEAPI_IV[] = "0102030405060708";

static const char *RSA_MODULUS_HEX =
    "00e0b509f6259df8642dbc35662901477df22677ec152b5ff68ace615bb7b725"
    "152b3ab17a876aea8a5aa76d2e417629ec4ee341f56135fccf695280104e0312ec"
    "bda92557c93870114af6c9d05c4f7f0c3685b7a46bee255932575cce10b424d813"
    "cfe4875d3e82047b97ddef52741d546b8e289dc6935b3ece0462db0a22b8e7";

/* AES hardware reads/writes work buffers through the CPU/DMA; keep them in
 * internal RAM.  All big scratch buffers are heap allocated to keep the
 * caller's task stack small (16 KB network task). */
static void *internal_alloc(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!p) p = malloc(n);
    return p;
}

static void hex_encode(const uint8_t *in, size_t len, char *out)
{
    static const char *h = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = h[in[i] >> 4];
        out[i * 2 + 1] = h[in[i] & 0xF];
    }
    out[len * 2] = 0;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static size_t hex_decode(const char *in, uint8_t *out, size_t out_cap)
{
    size_t n = 0;
    while (in[0] && in[1] && n < out_cap) {
        int a = hex_nibble(in[0]), b = hex_nibble(in[1]);
        if (a < 0 || b < 0) break;
        out[n++] = (uint8_t)((a << 4) | b);
        in += 2;
    }
    return n;
}

static uint8_t *pkcs7_pad_alloc(const uint8_t *in, size_t len, size_t *out_len)
{
    size_t pad = 16 - (len % 16);
    uint8_t *buf = internal_alloc(len + pad);
    if (!buf) return NULL;
    memcpy(buf, in, len);
    memset(buf + len, (int)pad, pad);
    *out_len = len + pad;
    return buf;
}


static bool aes_ecb_encrypt(const uint8_t *key, const uint8_t *in, size_t len,
                            uint8_t *out, size_t out_cap)
{
    size_t n = 0;
    uint8_t *padded = pkcs7_pad_alloc(in, len, &n);
    if (!padded) return false;
    if (n > out_cap) {
        heap_caps_free(padded);
        return false;
    }
    esp_aes_context ctx;
    esp_aes_init(&ctx);
    esp_aes_setkey(&ctx, key, 128);
    for (size_t i = 0; i < n; i += 16) {
        esp_aes_crypt_ecb(&ctx, ESP_AES_ENCRYPT, padded + i, out + i);
    }
    esp_aes_free(&ctx);
    heap_caps_free(padded);
    return true;
}

/* AES-CBC/PKCS7 then Base64, matching the Python reference implementation. */
static bool aes_cbc_b64(const uint8_t *key, const uint8_t *iv,
                        const uint8_t *in, size_t len, char *out, size_t out_cap)
{
    size_t n = 0;
    uint8_t *padded = pkcs7_pad_alloc(in, len, &n);
    if (!padded) return false;
    uint8_t *enc = internal_alloc(n);
    if (!enc) {
        heap_caps_free(padded);
        return false;
    }
    esp_aes_context ctx;
    esp_aes_init(&ctx);
    esp_aes_setkey(&ctx, key, 128);
    uint8_t ivc[16];
    memcpy(ivc, iv, 16);
    int ret = esp_aes_crypt_cbc(&ctx, ESP_AES_ENCRYPT, n, ivc, padded, enc);
    esp_aes_free(&ctx);
    heap_caps_free(padded);
    if (ret != 0) {
        heap_caps_free(enc);
        return false;
    }
    size_t olen = 0;
    ret = mbedtls_base64_encode((unsigned char *)out, out_cap, &olen, enc, n);
    heap_caps_free(enc);
    return ret == 0;
}

esp_err_t ne_eapi_encrypt(const char *url, const char *json, char *out_hex, size_t out_len)
{
    const char *p = strstr(url, "://");
    if (p) p = strchr(p + 3, '/');
    else p = strchr(url, '/');
    if (!p) return ESP_ERR_INVALID_ARG;

    char path[256];
    if (strncmp(p, "/eapi/", 6) == 0) {
        snprintf(path, sizeof(path), "/api/%s", p + 6);
    } else {
        snprintf(path, sizeof(path), "%s", p);
    }

    size_t jlen = strlen(json);
    size_t dlen = strlen(path) + jlen + 64;
    char *digest_input = internal_alloc(dlen);
    size_t tlen = strlen(path) + jlen + 96;
    char *text = internal_alloc(tlen);
    if (!digest_input || !text) {
        heap_caps_free(digest_input);
        heap_caps_free(text);
        return ESP_ERR_NO_MEM;
    }

    snprintf(digest_input, dlen, "nobody%suse%s"
             "md5forencrypt", path, json);
    uint8_t digest[16];
    md5_context_t md5;
    esp_rom_md5_init(&md5);
    esp_rom_md5_update(&md5, digest_input, (uint32_t)strlen(digest_input));
    esp_rom_md5_final(digest, &md5);
    char digest_hex[33];
    hex_encode(digest, 16, digest_hex);
    snprintf(text, tlen, "%s-36cd479b6b5-%s-36cd479b6b5-%s",
             path, json, digest_hex);
    size_t text_len = strlen(text);
    size_t enc_len = (text_len / 16 + 1) * 16;
    uint8_t *enc = internal_alloc(enc_len);
    if (!enc) {
        heap_caps_free(digest_input);
        heap_caps_free(text);
        return ESP_ERR_NO_MEM;
    }
    if (!aes_ecb_encrypt(EAPI_KEY, (const uint8_t *)text, text_len, enc, enc_len)) {
        heap_caps_free(digest_input);
        heap_caps_free(text);
        heap_caps_free(enc);
        return ESP_ERR_INVALID_SIZE;
    }
    heap_caps_free(digest_input);
    heap_caps_free(text);
    esp_err_t err = ESP_OK;
    if (enc_len * 2 + 1 > out_len) {
        err = ESP_ERR_INVALID_SIZE;
    } else {
        hex_encode(enc, enc_len, out_hex);
    }
    heap_caps_free(enc);
    return err;
}

esp_err_t ne_weapi_encrypt(const char *json, char *params_b64, size_t params_len,
                           char *enc_sec_key, size_t key_len)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    char secret[17];
    for (int i = 0; i < 16; i++) secret[i] = alphabet[esp_random() % 62];
    secret[16] = 0;

    size_t inner_cap = (strlen(json) / 16 + 1) * 16 * 2 + 16;
    char *inner = internal_alloc(inner_cap);
    if (!inner) return ESP_ERR_NO_MEM;
    if (!aes_cbc_b64(WEAPI_NONCE, WEAPI_IV, (const uint8_t *)json, strlen(json),
                     inner, inner_cap)) {
        heap_caps_free(inner);
        return ESP_ERR_INVALID_SIZE;
    }
    if (!aes_cbc_b64((const uint8_t *)secret, WEAPI_IV, (const uint8_t *)inner,
                     strlen(inner), params_b64, params_len)) {
        heap_caps_free(inner);
        return ESP_ERR_INVALID_SIZE;
    }
    heap_caps_free(inner);

    /* encSecKey = RSA(secret reversed, 65537, modulus), 256 hex chars. */
    uint8_t mod[256];
    size_t mod_len = hex_decode(RSA_MODULUS_HEX, mod, sizeof(mod));
    uint8_t rev[16];
    for (int i = 0; i < 16; i++) rev[i] = (uint8_t)secret[15 - i];

    mbedtls_mpi A, E, N, R;
    mbedtls_mpi_init(&A);
    mbedtls_mpi_init(&E);
    mbedtls_mpi_init(&N);
    mbedtls_mpi_init(&R);
    int ret = mbedtls_mpi_read_binary(&A, rev, sizeof(rev));
    if (ret == 0) ret = mbedtls_mpi_lset(&E, 65537);
    if (ret == 0) ret = mbedtls_mpi_read_binary(&N, mod, mod_len);
    if (ret == 0) ret = mbedtls_mpi_exp_mod(&R, &A, &E, &N, NULL);
    uint8_t rsa_out[128];  /* 1024-bit modulus -> 128-byte result */
    if (ret == 0) ret = mbedtls_mpi_write_binary(&R, rsa_out, sizeof(rsa_out));
    mbedtls_mpi_free(&A);
    mbedtls_mpi_free(&E);
    mbedtls_mpi_free(&N);
    mbedtls_mpi_free(&R);
    if (ret != 0) {
        ESP_LOGE(TAG, "RSA failed: -0x%x", -ret);
        return ESP_FAIL;
    }
    if (key_len < 257) return ESP_ERR_INVALID_SIZE;
    hex_encode(rsa_out, sizeof(rsa_out), enc_sec_key);
    return ESP_OK;
}
