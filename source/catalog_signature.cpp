#include "catalog_signature.hpp"
#include "embedded_romfs.hpp"

#include <mbedtls/base64.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>

#include <cstring>

namespace {

constexpr std::size_t kMaxEncodedSignatureLength = 256;
constexpr std::size_t kMaxDecodedSignatureLength = 128;

bool isBase64Character(unsigned char value) {
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
           (value >= '0' && value <= '9') || value == '+' || value == '/' || value == '=';
}

}

bool verifyManifestSignature(const unsigned char* content, std::size_t contentLength,
                             const unsigned char* encodedSignature, std::size_t signatureLength) {
    if (!content || contentLength == 0 || !encodedSignature || signatureLength == 0 ||
        signatureLength > kMaxEncodedSignatureLength) return false;

    unsigned char normalizedSignature[kMaxEncodedSignatureLength];
    std::size_t normalizedLength = 0;
    for (std::size_t i = 0; i < signatureLength; ++i) {
        const unsigned char value = encodedSignature[i];
        if (value == '\r' || value == '\n' || value == ' ' || value == '\t') continue;
        if (!isBase64Character(value) || normalizedLength == sizeof(normalizedSignature)) return false;
        normalizedSignature[normalizedLength++] = value;
    }
    if (normalizedLength == 0) return false;

    unsigned char signature[kMaxDecodedSignatureLength];
    std::size_t decodedLength = 0;
    if (mbedtls_base64_decode(signature, sizeof(signature), &decodedLength,
                              normalizedSignature, normalizedLength) != 0 ||
        decodedLength == 0) return false;

    unsigned char digest[32];
    if (mbedtls_sha256_ret(content, contentLength, digest, 0) != 0) return false;

    char publicKeyPem[512];
    if (kEmbeddedCatalogPublicKeyLength >= sizeof(publicKeyPem)) return false;
    std::memcpy(publicKeyPem, kEmbeddedCatalogPublicKey, kEmbeddedCatalogPublicKeyLength);
    publicKeyPem[kEmbeddedCatalogPublicKeyLength] = '\0';
    mbedtls_pk_context publicKey;
    mbedtls_pk_init(&publicKey);
    const int parsed = mbedtls_pk_parse_public_key(
        &publicKey, reinterpret_cast<const unsigned char*>(publicKeyPem), kEmbeddedCatalogPublicKeyLength + 1);
    const bool verified = parsed == 0 && mbedtls_pk_can_do(&publicKey, MBEDTLS_PK_ECDSA) &&
        mbedtls_pk_verify(&publicKey, MBEDTLS_MD_SHA256, digest, sizeof(digest),
                          signature, decodedLength) == 0;
    mbedtls_pk_free(&publicKey);
    std::memset(signature, 0, sizeof(signature));
    return verified;
}
