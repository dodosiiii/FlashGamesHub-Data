.section .rodata
.balign 4

.global kEmbeddedCatalogJson
.type kEmbeddedCatalogJson, %object
kEmbeddedCatalogJson:
.incbin "../romfs/catalog.json"
.Lcatalog_end:
.size kEmbeddedCatalogJson, .Lcatalog_end-kEmbeddedCatalogJson

.global kEmbeddedCatalogJsonLength
.type kEmbeddedCatalogJsonLength, %object
kEmbeddedCatalogJsonLength:
.word .Lcatalog_end-kEmbeddedCatalogJson
.size kEmbeddedCatalogJsonLength, 4

.balign 4
.global kEmbeddedHubJson
.type kEmbeddedHubJson, %object
kEmbeddedHubJson:
.incbin "../romfs/hub.json"
.Lhub_end:
.size kEmbeddedHubJson, .Lhub_end-kEmbeddedHubJson

.global kEmbeddedHubJsonLength
.type kEmbeddedHubJsonLength, %object
kEmbeddedHubJsonLength:
.word .Lhub_end-kEmbeddedHubJson
.size kEmbeddedHubJsonLength, 4

.balign 4
.global kEmbeddedCatalogSignature
.type kEmbeddedCatalogSignature, %object
kEmbeddedCatalogSignature:
.incbin "../romfs/catalog.json.sig"
.Lcatalog_signature_end:
.size kEmbeddedCatalogSignature, .Lcatalog_signature_end-kEmbeddedCatalogSignature

.global kEmbeddedCatalogSignatureLength
.type kEmbeddedCatalogSignatureLength, %object
kEmbeddedCatalogSignatureLength:
.word .Lcatalog_signature_end-kEmbeddedCatalogSignature
.size kEmbeddedCatalogSignatureLength, 4

.balign 4
.global kEmbeddedHubSignature
.type kEmbeddedHubSignature, %object
kEmbeddedHubSignature:
.incbin "../romfs/hub.json.sig"
.Lhub_signature_end:
.size kEmbeddedHubSignature, .Lhub_signature_end-kEmbeddedHubSignature

.global kEmbeddedHubSignatureLength
.type kEmbeddedHubSignatureLength, %object
kEmbeddedHubSignatureLength:
.word .Lhub_signature_end-kEmbeddedHubSignature
.size kEmbeddedHubSignatureLength, 4

.balign 4
.global kEmbeddedCatalogPublicKey
.type kEmbeddedCatalogPublicKey, %object
kEmbeddedCatalogPublicKey:
.incbin "../romfs/catalog-signing-public.pem"
.Lcatalog_public_key_end:
.size kEmbeddedCatalogPublicKey, .Lcatalog_public_key_end-kEmbeddedCatalogPublicKey

.global kEmbeddedCatalogPublicKeyLength
.type kEmbeddedCatalogPublicKeyLength, %object
kEmbeddedCatalogPublicKeyLength:
.word .Lcatalog_public_key_end-kEmbeddedCatalogPublicKey
.size kEmbeddedCatalogPublicKeyLength, 4

.balign 4
.global kEmbeddedCaBundlePem
.type kEmbeddedCaBundlePem, %object
kEmbeddedCaBundlePem:
.incbin "../romfs/ca-bundle.pem"
.Lca_bundle_end:
.size kEmbeddedCaBundlePem, .Lca_bundle_end-kEmbeddedCaBundlePem

.global kEmbeddedCaBundlePemLength
.type kEmbeddedCaBundlePemLength, %object
kEmbeddedCaBundlePemLength:
.word .Lca_bundle_end-kEmbeddedCaBundlePem
.size kEmbeddedCaBundlePemLength, 4
