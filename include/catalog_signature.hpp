#pragma once

#include <cstddef>

bool verifyManifestSignature(const unsigned char* content, std::size_t contentLength,
                             const unsigned char* encodedSignature, std::size_t signatureLength);
