/*
 * Minimal mbedTLS configuration tailored for Xbox 360 (Xenon PowerPC / 512 MB shared RAM).
 * Drop this header alongside an upstream open-source mbedTLS 2.28 / 3.x checkout under
 * xbox360-dash/third_party/mbedtls/ and define:
 *   C360_USE_MBEDTLS
 *   MBEDTLS_CONFIG_FILE="mbedtls_config_xenon.h"
 * in 360CentralDash.vcxproj when building Release|Xbox 360 with standalone HTTPS enabled.
 *
 * Keeps TLS buffer memory under ~64 KB per connection (max fragment 16 KB) so the 60fps
 * D3D9 dashboard and 96 MB cover TextureCache never suffer RAM pressure.
 */
#ifndef C360_MBEDTLS_CONFIG_XENON_H
#define C360_MBEDTLS_CONFIG_XENON_H

/* Big-endian PowerPC Xenon platform primitives */
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_NO_PLATFORM_ENTROPY

/* Core TLS 1.2 client-only subset (no server bloat, no legacy ciphers) */
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_MAX_CONTENT_LEN 16384

/* Modern AEAD + ECDHE cipher suites supported by archive.org, github.com, xboxunity.net */
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_MD_C

/* X.509 certificate parsing + DRBG */
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C

#endif /* C360_MBEDTLS_CONFIG_XENON_H */
