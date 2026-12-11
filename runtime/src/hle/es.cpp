#include "hle/es.h"

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#include <openssl/param_build.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace redshell::hle {
namespace {

constexpr const char* kCurve = "sect233r1";
constexpr uint32_t kSignatureTypeEcc = 0x00010002;
constexpr uint32_t kKeyTypeEcc = 2;

template <typename T, void (*Free)(T*)>
struct Deleter {
    void operator()(T* p) const { Free(p); }
};
using BnPtr = std::unique_ptr<BIGNUM, Deleter<BIGNUM, BN_free>>;
using BnCtxPtr = std::unique_ptr<BN_CTX, Deleter<BN_CTX, BN_CTX_free>>;
using GroupPtr = std::unique_ptr<EC_GROUP, Deleter<EC_GROUP, EC_GROUP_free>>;
using PointPtr = std::unique_ptr<EC_POINT, Deleter<EC_POINT, EC_POINT_free>>;
using PkeyPtr = std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>>;
using PkeyCtxPtr = std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX, EVP_PKEY_CTX_free>>;
using ParamBldPtr = std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD, OSSL_PARAM_BLD_free>>;
using ParamsPtr = std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM, OSSL_PARAM_free>>;
using SigPtr = std::unique_ptr<ECDSA_SIG, Deleter<ECDSA_SIG, ECDSA_SIG_free>>;

void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(std::string("OpenSSL: ") + what + " failed");
}

uint32_t be32(std::span<const uint8_t> data, size_t offset) {
    return uint32_t{data[offset]} << 24 | uint32_t{data[offset + 1]} << 16 | uint32_t{data[offset + 2]} << 8 |
           data[offset + 3];
}

void put32(std::span<uint8_t> data, size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

BnPtr bignum(std::span<const uint8_t> bytes) {
    BnPtr bn(BN_bin2bn(bytes.data(), static_cast<int>(bytes.size()), nullptr));
    check(bn != nullptr, "BN_bin2bn");
    return bn;
}

// The uncompressed SEC 1 encoding (0x04 || x || y) OpenSSL takes for EC public keys.
std::array<uint8_t, 61> sec1_point(const EccPublicKey& key) {
    std::array<uint8_t, 61> point{0x04};
    std::copy(key.begin(), key.end(), point.begin() + 1);
    return point;
}

// An EVP_PKEY on sect233r1 from its public key and, to sign, its private key.
PkeyPtr make_pkey(const EccPublicKey& public_key, const EccPrivateKey* private_key) {
    ParamBldPtr builder(OSSL_PARAM_BLD_new());
    check(builder != nullptr, "OSSL_PARAM_BLD_new");
    const auto point = sec1_point(public_key);
    BnPtr secret;
    check(OSSL_PARAM_BLD_push_utf8_string(builder.get(), OSSL_PKEY_PARAM_GROUP_NAME, kCurve, 0) == 1, "group name");
    check(OSSL_PARAM_BLD_push_octet_string(builder.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size()) == 1,
          "public key");
    if (private_key != nullptr) {
        secret = bignum(*private_key);
        check(OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_PRIV_KEY, secret.get()) == 1, "private key");
    }
    ParamsPtr params(OSSL_PARAM_BLD_to_param(builder.get()));
    check(params != nullptr, "OSSL_PARAM_BLD_to_param");
    PkeyCtxPtr ctx(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
    check(ctx != nullptr && EVP_PKEY_fromdata_init(ctx.get()) == 1, "EVP_PKEY_fromdata_init");
    EVP_PKEY* raw = nullptr;
    check(EVP_PKEY_fromdata(ctx.get(), &raw, private_key != nullptr ? EVP_PKEY_KEYPAIR : EVP_PKEY_PUBLIC_KEY,
                            params.get()) == 1,
          "EVP_PKEY_fromdata");
    return PkeyPtr(raw);
}

void copy_string(std::span<uint8_t> field, const std::string& text) {
    std::fill(field.begin(), field.end(), 0);
    std::memcpy(field.data(), text.data(), std::min(text.size(), field.size() - 1));
}

std::string hex32(uint32_t value) {
    char text[9];
    std::snprintf(text, sizeof(text), "%08x", value);
    return text;
}

}  // namespace

std::optional<KeysBin> parse_keys_bin(std::span<const uint8_t> data, std::string* error) {
    if (data.size() != KeysBin::kSize) {
        *error = "keys.bin must be exactly 1024 bytes (a BootMii or Dolphin dump), got " + std::to_string(data.size());
        return std::nullopt;
    }
    KeysBin keys;
    keys.ng_id = be32(data, KeysBin::kNgId);
    std::copy_n(data.begin() + KeysBin::kNgPrivate, keys.ng_private.size(), keys.ng_private.begin());
    keys.ms_id = be32(data, KeysBin::kMsId);
    keys.ca_id = be32(data, KeysBin::kCaId);
    keys.ng_key_id = be32(data, KeysBin::kNgKeyId);
    std::copy_n(data.begin() + KeysBin::kNgSignature, keys.ng_signature.size(), keys.ng_signature.begin());
    if (keys.ng_private == EccPrivateKey{}) {
        *error = "keys.bin has no console private key (the OTP at 0x100 is empty)";
        return std::nullopt;
    }
    return keys;
}

std::optional<KeysBin> load_keys_bin(const std::filesystem::path& path, std::string* error) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        *error = "cannot open " + path.string();
        return std::nullopt;
    }
    const std::vector<uint8_t> data{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    auto keys = parse_keys_bin(data, error);
    if (!keys) *error = path.string() + ": " + *error;
    return keys;
}

Sha1Digest sha1(std::span<const uint8_t> data) {
    Sha1Digest digest{};
    unsigned int size = 0;
    check(EVP_Digest(data.data(), data.size(), digest.data(), &size, EVP_sha1(), nullptr) == 1 && size == digest.size(),
          "SHA-1");
    return digest;
}

EccPublicKey ecc_public_key(const EccPrivateKey& key) {
    GroupPtr group(EC_GROUP_new_by_curve_name(NID_sect233r1));
    check(group != nullptr, "sect233r1");
    BnCtxPtr bn_ctx(BN_CTX_new());
    PointPtr point(EC_POINT_new(group.get()));
    const BnPtr secret = bignum(key);
    check(bn_ctx && point && EC_POINT_mul(group.get(), point.get(), secret.get(), nullptr, nullptr, bn_ctx.get()) == 1,
          "EC_POINT_mul");
    std::array<uint8_t, 61> encoded{};
    check(EC_POINT_point2oct(group.get(), point.get(), POINT_CONVERSION_UNCOMPRESSED, encoded.data(), encoded.size(),
                             bn_ctx.get()) == encoded.size(),
          "EC_POINT_point2oct");
    EccPublicKey public_key{};
    std::copy(encoded.begin() + 1, encoded.end(), public_key.begin());
    return public_key;
}

EccSignature ecc_sign(const EccPrivateKey& key, const Sha1Digest& digest) {
    const PkeyPtr pkey = make_pkey(ecc_public_key(key), &key);
    PkeyCtxPtr ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, pkey.get(), nullptr));
    check(ctx != nullptr && EVP_PKEY_sign_init(ctx.get()) == 1, "EVP_PKEY_sign_init");
    size_t size = 0;
    check(EVP_PKEY_sign(ctx.get(), nullptr, &size, digest.data(), digest.size()) == 1, "EVP_PKEY_sign size");
    std::vector<uint8_t> der(size);
    check(EVP_PKEY_sign(ctx.get(), der.data(), &size, digest.data(), digest.size()) == 1, "EVP_PKEY_sign");
    const uint8_t* cursor = der.data();
    SigPtr sig(d2i_ECDSA_SIG(nullptr, &cursor, static_cast<long>(size)));
    check(sig != nullptr, "d2i_ECDSA_SIG");
    EccSignature signature{};
    check(BN_bn2binpad(ECDSA_SIG_get0_r(sig.get()), signature.data(), 30) == 30 &&
              BN_bn2binpad(ECDSA_SIG_get0_s(sig.get()), signature.data() + 30, 30) == 30,
          "BN_bn2binpad");
    return signature;
}

bool ecc_verify(const EccPublicKey& key, const EccSignature& signature, const Sha1Digest& digest) {
    PkeyPtr pkey;
    try {
        pkey = make_pkey(key, nullptr);  // rejects points that are not on the curve
    } catch (const std::runtime_error&) {
        return false;
    }
    SigPtr sig(ECDSA_SIG_new());
    BnPtr r = bignum(std::span(signature).first(30)), s = bignum(std::span(signature).last(30));
    check(sig != nullptr && ECDSA_SIG_set0(sig.get(), r.get(), s.get()) == 1, "ECDSA_SIG_set0");
    (void)r.release();  // owned by sig now
    (void)s.release();
    unsigned char* der = nullptr;
    const int size = i2d_ECDSA_SIG(sig.get(), &der);
    check(size > 0, "i2d_ECDSA_SIG");
    std::unique_ptr<unsigned char, void (*)(unsigned char*)> owned(der, [](unsigned char* p) { OPENSSL_free(p); });
    PkeyCtxPtr ctx(EVP_PKEY_CTX_new_from_pkey(nullptr, pkey.get(), nullptr));
    check(ctx != nullptr && EVP_PKEY_verify_init(ctx.get()) == 1, "EVP_PKEY_verify_init");
    return EVP_PKEY_verify(ctx.get(), der, static_cast<size_t>(size), digest.data(), digest.size()) == 1;
}

EccCert make_ecc_cert(const std::string& issuer, const std::string& name, uint32_t key_id, const EccPublicKey& key,
                      const EccPrivateKey* signer) {
    using namespace ecc_cert;
    EccCert cert{};
    put32(cert, kSignatureType, kSignatureTypeEcc);
    copy_string(std::span(cert).subspan(kIssuer, 0x40), issuer);
    put32(cert, kKeyType, kKeyTypeEcc);
    copy_string(std::span(cert).subspan(kName, 0x40), name);
    put32(cert, kKeyId, key_id);
    std::copy(key.begin(), key.end(), cert.begin() + kPublicKey);
    if (signer != nullptr) {
        const EccSignature signature = ecc_sign(*signer, sha1(std::span(cert).subspan(kBody)));
        std::copy(signature.begin(), signature.end(), cert.begin() + kSignature);
    }
    return cert;
}

std::string Es::ng_issuer() const {
    // Retail consoles are certified by Root-CA00000001-MS00000002.
    const uint32_t ca = keys_ && keys_->ca_id != 0 ? keys_->ca_id : 1;
    const uint32_t ms = keys_ && keys_->ms_id != 0 ? keys_->ms_id : 2;
    return "Root-CA" + hex32(ca) + "-MS" + hex32(ms);
}

EccCert Es::device_cert() const {
    if (!keys_) throw std::logic_error("no keys.bin loaded");
    EccCert cert = make_ecc_cert(ng_issuer(), "NG" + hex32(keys_->ng_id), keys_->ng_key_id,
                                 ecc_public_key(keys_->ng_private), nullptr);
    std::copy(keys_->ng_signature.begin(), keys_->ng_signature.end(), cert.begin() + ecc_cert::kSignature);
    return cert;
}

void Es::sign(uint64_t title_id, std::span<const uint8_t> data, EccSignature* signature, EccCert* ap_cert) const {
    if (!keys_) throw std::logic_error("no keys.bin loaded");
    // The AP key is derived from the console key and the title, so it is the same on every
    // boot without being stored. A 160-bit value is always below the curve order.
    std::array<uint8_t, 38> seed{};
    std::copy(keys_->ng_private.begin(), keys_->ng_private.end(), seed.begin());
    for (int i = 0; i < 8; ++i) seed[30 + i] = static_cast<uint8_t>(title_id >> (56 - 8 * i));
    const Sha1Digest derived = sha1(seed);
    EccPrivateKey ap_private{};
    std::copy(derived.begin(), derived.end(), ap_private.begin() + 10);
    if (ap_private == EccPrivateKey{}) ap_private.back() = 1;

    char name[19];
    std::snprintf(name, sizeof(name), "AP%016llx", static_cast<unsigned long long>(title_id));
    // AP certificates carry key ID 0, which is what verifiers assume for the 0x144-byte
    // signature blob that omits it.
    *ap_cert = make_ecc_cert(ng_issuer() + "-NG" + hex32(keys_->ng_id), name, 0, ecc_public_key(ap_private),
                             &keys_->ng_private);
    *signature = ecc_sign(ap_private, sha1(data));
}

}  // namespace redshell::hle
