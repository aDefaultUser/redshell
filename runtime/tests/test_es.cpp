// /dev/es with a console identity from keys.bin: the device certificate and ES_Sign, checked
// the way an online sign-in checks them: MS signs the NG certificate, NG signs the AP
// certificate, AP signs the auth token. Signatures are checked with the runtime's
// ecc_verify and, independently, with OpenSSL's EVP verifier hashing the signed bytes
// itself. The test makes its own MS and NG keys; no real console key is involved.
#include <gtest/gtest.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/rand.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <utility>
#include <string>
#include <vector>

#include "hle/console.h"
#include "hle/es.h"
#include "hle/modules.h"
#include "hle/system.h"

using namespace redshell;
using namespace redshell::hle;
namespace fs = std::filesystem;

namespace {

// The sect233r1 base point (SEC 2, section 3.3.1), x || y.
constexpr EccPublicKey kGenerator = {
    0x00, 0xFA, 0xC9, 0xDF, 0xCB, 0xAC, 0x83, 0x13, 0xBB, 0x21, 0x39, 0xF1, 0xBB, 0x75, 0x5F, 0xEF,
    0x65, 0xBC, 0x39, 0x1F, 0x8B, 0x36, 0xF8, 0xF8, 0xEB, 0x73, 0x71, 0xFD, 0x55, 0x8B, 0x01, 0x00,
    0x6A, 0x08, 0xA4, 0x19, 0x03, 0x35, 0x06, 0x78, 0xE5, 0x85, 0x28, 0xBE, 0xBF, 0x8A, 0x0B, 0xEF,
    0xF8, 0x67, 0xA7, 0xCA, 0x36, 0x71, 0x6F, 0x7E, 0x01, 0xF8, 0x10, 0x52};

template <typename T, void (*Free)(T*)>
struct Deleter {
    void operator()(T* value) const { Free(value); }
};

struct OpenSslFree {
    void operator()(unsigned char* data) const { OPENSSL_free(data); }
};

// ECDSA-SHA1 over `message` on sect233r1 by OpenSSL alone: a public key from its encoded
// point, the r || s signature as DER, EVP_DigestVerify hashing the message.
bool openssl_verify(const EccPublicKey& key, const EccSignature& signature, std::span<const uint8_t> message) {
    std::array<uint8_t, 61> point{0x04};
    std::copy(key.begin(), key.end(), point.begin() + 1);
    std::unique_ptr<OSSL_PARAM_BLD, Deleter<OSSL_PARAM_BLD, OSSL_PARAM_BLD_free>> build(OSSL_PARAM_BLD_new());
    OSSL_PARAM_BLD_push_utf8_string(build.get(), OSSL_PKEY_PARAM_GROUP_NAME, "sect233r1", 0);
    OSSL_PARAM_BLD_push_octet_string(build.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(), point.size());
    std::unique_ptr<OSSL_PARAM, Deleter<OSSL_PARAM, OSSL_PARAM_free>> params(OSSL_PARAM_BLD_to_param(build.get()));
    std::unique_ptr<EVP_PKEY_CTX, Deleter<EVP_PKEY_CTX, EVP_PKEY_CTX_free>> from(
        EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
    EVP_PKEY* raw = nullptr;
    if (!params || !from || EVP_PKEY_fromdata_init(from.get()) != 1 ||
        EVP_PKEY_fromdata(from.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) != 1) {
        ADD_FAILURE() << "OpenSSL rejected the public key";
        return false;
    }
    std::unique_ptr<EVP_PKEY, Deleter<EVP_PKEY, EVP_PKEY_free>> pkey(raw);

    std::unique_ptr<ECDSA_SIG, Deleter<ECDSA_SIG, ECDSA_SIG_free>> sig(ECDSA_SIG_new());
    ECDSA_SIG_set0(sig.get(), BN_bin2bn(signature.data(), 30, nullptr), BN_bin2bn(signature.data() + 30, 30, nullptr));
    unsigned char* der = nullptr;
    const int der_size = i2d_ECDSA_SIG(sig.get(), &der);
    const std::unique_ptr<unsigned char, OpenSslFree> der_owner(der);

    std::unique_ptr<EVP_MD_CTX, Deleter<EVP_MD_CTX, EVP_MD_CTX_free>> md(EVP_MD_CTX_new());
    return der_size > 0 && EVP_DigestVerifyInit(md.get(), nullptr, EVP_sha1(), nullptr, pkey.get()) == 1 &&
           EVP_DigestVerify(md.get(), der, static_cast<size_t>(der_size), message.data(), message.size()) == 1;
}

// issuer[0x40] + key type 2 + name[0x40] + key ID + public key[0x3C] + zeros[0x3C].
std::vector<uint8_t> cert_blob(const std::string& issuer, const std::string& name, uint32_t key_id,
                               const EccPublicKey& key) {
    std::vector<uint8_t> blob(issuer.begin(), issuer.end());
    blob.resize(0x40, 0);
    blob.insert(blob.end(), {0x00, 0x00, 0x00, 0x02});
    blob.insert(blob.end(), name.begin(), name.end());
    blob.resize(0x84, 0);
    for (int shift = 24; shift >= 0; shift -= 8) blob.push_back(static_cast<uint8_t>(key_id >> shift));
    blob.insert(blob.end(), key.begin(), key.end());
    blob.resize(blob.size() + 0x3C, 0);
    return blob;
}

std::string hex32(uint32_t value) {
    char text[9];
    std::snprintf(text, sizeof(text), "%08x", value);
    return text;
}

EccPrivateKey random_key() {
    EccPrivateKey key{};
    // 29 random bytes under a zero byte: nonzero and below the 233-bit curve order.
    while (key == EccPrivateKey{}) RAND_bytes(key.data() + 1, 29);
    return key;
}

uint32_t be32(std::span<const uint8_t> data, size_t offset) {
    return uint32_t{data[offset]} << 24 | uint32_t{data[offset + 1]} << 16 | uint32_t{data[offset + 2]} << 8 |
           data[offset + 3];
}

void put32(std::vector<uint8_t>& data, size_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) data[offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
}

std::vector<uint8_t> read_guest(const Memory& mem, uint32_t address, size_t size) {
    std::vector<uint8_t> data(size);
    for (size_t i = 0; i < size; ++i) data[i] = mem.read8(address + static_cast<uint32_t>(i));
    return data;
}

// The auth signature a sign-in sends: everything a server needs to rebuild and check the
// chain, packed from the NG certificate, the AP certificate and ES_Sign's signature. The
// 0x148-byte form also carries the AP certificate's key ID after the AP ID; without it
// (0x144 bytes) verifiers take 0.
namespace auth_sig {
inline constexpr size_t kNgId = 0x000;
inline constexpr size_t kNgKeyId = 0x004;
inline constexpr size_t kCaId = 0x008;
inline constexpr size_t kMsId = 0x00C;
inline constexpr size_t kApId = 0x010;  // u64 title ID
inline constexpr size_t kTail = 0x018;  // the 0x148-byte form inserts the AP key ID here
// From kTail (+4 in the 0x148-byte form):
inline constexpr size_t kMsSignature = 0x00;
inline constexpr size_t kNgPublicKey = 0x3C;
inline constexpr size_t kNgSignature = 0x78;
inline constexpr size_t kApPublicKey = 0xB4;
inline constexpr size_t kApSignature = 0xF0;
inline constexpr size_t kShortSize = 0x144, kLongSize = 0x148;
}  // namespace auth_sig

std::vector<uint8_t> pack_auth_signature(const std::vector<uint8_t>& ng_cert, const std::vector<uint8_t>& ap_cert,
                                         const std::vector<uint8_t>& signature, uint32_t ng_id, uint32_t ca_id,
                                         uint32_t ms_id, uint64_t title_id, bool with_ap_key_id) {
    using namespace auth_sig;
    std::vector<uint8_t> packed(with_ap_key_id ? kLongSize : kShortSize, 0);
    put32(packed, kNgId, ng_id);
    put32(packed, kNgKeyId, be32(ng_cert, ecc_cert::kKeyId));
    put32(packed, kCaId, ca_id);
    put32(packed, kMsId, ms_id);
    put32(packed, kApId, static_cast<uint32_t>(title_id >> 32));
    put32(packed, kApId + 4, static_cast<uint32_t>(title_id));
    size_t tail = kTail;
    if (with_ap_key_id) {
        put32(packed, kTail, be32(ap_cert, ecc_cert::kKeyId));
        tail += 4;
    }
    const auto copy = [&](const std::vector<uint8_t>& from, size_t offset, size_t to) {
        std::copy_n(from.begin() + static_cast<ptrdiff_t>(offset), 60,
                    packed.begin() + static_cast<ptrdiff_t>(tail + to));
    };
    copy(ng_cert, ecc_cert::kSignature, kMsSignature);
    copy(ng_cert, ecc_cert::kPublicKey, kNgPublicKey);
    copy(ap_cert, ecc_cert::kSignature, kNgSignature);
    copy(ap_cert, ecc_cert::kPublicKey, kApPublicKey);
    copy(signature, 0, kApSignature);
    return packed;
}

template <size_t N>
std::array<uint8_t, N> take(const std::vector<uint8_t>& data, size_t offset) {
    std::array<uint8_t, N> out;
    std::copy_n(data.begin() + static_cast<ptrdiff_t>(offset), N, out.begin());
    return out;
}

// What a server does with a packed auth signature: rebuild the NG and AP certificate
// bodies from the IDs and keys, then check MS -> NG -> AP -> token with OpenSSL.
bool verify_auth_signature(const std::vector<uint8_t>& packed, const EccPublicKey& ms_public,
                           std::span<const uint8_t> token) {
    using namespace auth_sig;
    if (packed.size() != kShortSize && packed.size() != kLongSize) return false;
    const size_t tail = packed.size() == kLongSize ? kTail + 4 : kTail;
    const uint32_t ap_key_id = packed.size() == kLongSize ? be32(packed, kTail) : 0;
    const std::string ng_issuer = "Root-CA" + hex32(be32(packed, kCaId)) + "-MS" + hex32(be32(packed, kMsId));
    const std::string ng_name = "NG" + hex32(be32(packed, kNgId));
    char ap_name[19];
    std::snprintf(ap_name, sizeof(ap_name), "AP%08x%08x", be32(packed, kApId), be32(packed, kApId + 4));
    const auto ng_public = take<60>(packed, tail + kNgPublicKey), ap_public = take<60>(packed, tail + kApPublicKey);
    return openssl_verify(ms_public, take<60>(packed, tail + kMsSignature),
                          cert_blob(ng_issuer, ng_name, be32(packed, kNgKeyId), ng_public)) &&
           openssl_verify(ng_public, take<60>(packed, tail + kNgSignature),
                          cert_blob(ng_issuer + "-" + ng_name, ap_name, ap_key_id, ap_public)) &&
           openssl_verify(ap_public, take<60>(packed, tail + kApSignature), token);
}

Handler ios_handler(const char* name);

}  // namespace

TEST(Es, KeysAndSignaturesAreEcdsaOnSect233r1) {
    // The key for scalar 1 is the curve's published base point.
    EccPrivateKey one{};
    one.back() = 1;
    EXPECT_EQ(ecc_public_key(one), kGenerator);

    const EccPrivateKey key = random_key();
    const EccPublicKey derived = ecc_public_key(key);
    const std::string message = "data";
    const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(message.data()), message.size());
    const Sha1Digest digest = sha1(bytes);
    const EccSignature signature = ecc_sign(key, digest);
    EXPECT_TRUE(ecc_verify(derived, signature, digest));
    EXPECT_TRUE(openssl_verify(derived, signature, bytes));
    Sha1Digest other = digest;
    other[0] ^= 1;
    EXPECT_FALSE(ecc_verify(derived, signature, other));
    EXPECT_FALSE(openssl_verify(derived, signature, std::span(bytes).first(3)));
    EXPECT_FALSE(openssl_verify(ecc_public_key(random_key()), signature, bytes));
}

TEST(Es, KeysBinParsesTheBootMiiLayout) {
    std::vector<uint8_t> data(0x400, 0);
    std::string error;
    EXPECT_FALSE(parse_keys_bin(std::span(data).first(0x3FF), &error));
    EXPECT_NE(error.find("1024"), std::string::npos);
    EXPECT_FALSE(parse_keys_bin(data, &error));  // no console key
    put32(data, 0x124, 0x0403AC68);
    for (int i = 0; i < 30; ++i) data[0x128 + i] = static_cast<uint8_t>(i + 1);
    data[0x144] = 0xEE;  // the NAND HMAC overlaps the last bytes of the key's 0x30-byte slot
    put32(data, 0x200, 2);
    put32(data, 0x204, 1);
    put32(data, 0x208, 0x12345678);
    for (int i = 0; i < 60; ++i) data[0x20C + i] = static_cast<uint8_t>(0x80 + i);
    const auto keys = parse_keys_bin(data, &error);
    ASSERT_TRUE(keys) << error;
    EXPECT_EQ(keys->ng_id, 0x0403AC68u);
    EXPECT_EQ(keys->ng_private[0], 1);
    EXPECT_EQ(keys->ng_private[29], 30);
    EXPECT_EQ(keys->ms_id, 2u);
    EXPECT_EQ(keys->ca_id, 1u);
    EXPECT_EQ(keys->ng_key_id, 0x12345678u);
    EXPECT_EQ(keys->ng_signature[0], 0x80);
    EXPECT_EQ(keys->ng_signature[59], 0x80 + 59);
}

class EsDevice : public ::testing::Test {
protected:
    void SetUp() override {
        dir = fs::temp_directory_path() / ("redshell-es-" + std::to_string(::getpid()));
        fs::remove_all(dir);
        fs::create_directories(dir / "extracted/files");
        options.extracted = dir / "extracted";
        options.nand_dir = dir / "nand";
        options.fst = {0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};  // an empty disc
        env.title_id_low = 0x524D4350;
    }
    void TearDown() override { fs::remove_all(dir); }

    void call(const char* name, std::initializer_list<uint32_t> args) {
        uint32_t reg = 3;
        for (const uint32_t arg : args) ctx.r[reg++] = arg;
        ios_handler(name)(ctx, mem);
    }

    int32_t ioctlv(uint32_t fd, uint32_t command, std::vector<IoVector> in, std::vector<IoVector> out) {
        constexpr uint32_t kVectors = 0x80180000;
        uint32_t at = kVectors;
        for (const auto& list : {in, out}) {
            for (const IoVector& v : list) {
                mem.write32(at, v.base);
                mem.write32(at + 4, v.length);
                at += 8;
            }
        }
        call("IOS_Ioctlv", {fd, command, static_cast<uint32_t>(in.size()), static_cast<uint32_t>(out.size()), kVectors});
        return static_cast<int32_t>(ctx.r[3]);
    }

    uint32_t open_es() {
        constexpr uint32_t kPath = 0x80170000;
        mem.copy_in(kPath, std::span(reinterpret_cast<const uint8_t*>("/dev/es"), 8));
        call("IOS_Open", {kPath, 0});
        return ctx.r[3];
    }

    fs::path dir;
    Memory mem;
    PpcContext ctx;
    GuestLayout layout{};
    BootEnvironment env;
    System::Options options;
};

TEST_F(EsDevice, CertificatesAndSignaturesVerifyLikeRetroWfcSignIn) {
    // A test MS key certifies a test console (NG) key, as Nintendo's MS key does for a real one.
    constexpr uint32_t kNgId = 0x0403AC68, kNgKeyId = 0x5F3A0C21, kMsId = 2, kCaId = 1;
    const EccPrivateKey ms_private = random_key(), ng_private = random_key();
    const EccPublicKey ms_public = ecc_public_key(ms_private), ng_public = ecc_public_key(ng_private);
    const std::string ng_issuer = "Root-CA" + hex32(kCaId) + "-MS" + hex32(kMsId), ng_name = "NG" + hex32(kNgId);
    const EccSignature ms_signature = ecc_sign(ms_private, sha1(cert_blob(ng_issuer, ng_name, kNgKeyId, ng_public)));

    std::vector<uint8_t> keys(0x400, 0);
    std::memcpy(keys.data(), "BackupMii v1, ConsoleID: 0403ac68\n", 34);
    put32(keys, 0x124, kNgId);
    std::copy(ng_private.begin(), ng_private.end(), keys.begin() + 0x128);
    put32(keys, 0x200, kMsId);
    put32(keys, 0x204, kCaId);
    put32(keys, 0x208, kNgKeyId);
    std::copy(ms_signature.begin(), ms_signature.end(), keys.begin() + 0x20C);
    fs::create_directories(dir);
    std::ofstream(dir / "keys.bin", std::ios::binary).write(reinterpret_cast<const char*>(keys.data()), 0x400);
    options.keys_bin = dir / "keys.bin";
    System system(mem, layout, LoadedImage{}, env, options);
    const uint32_t es = open_es();

    // ES_GetDeviceCert: the NG certificate, an IOSCECCCert whose signed body is the
    // 0x100 bytes from 0x80.
    constexpr uint32_t kNgCert = 0x80100000, kSignature = 0x80100200, kApCert = 0x80100300, kData = 0x80100500;
    ASSERT_EQ(ioctlv(es, 0x1E, {}, {{kNgCert, 0x180}}), 0);
    const std::vector<uint8_t> ng_cert = read_guest(mem, kNgCert, 0x180);
    const auto check_cert_layout = [](const std::vector<uint8_t>& cert, const std::string& issuer,
                                      const std::string& name, uint32_t key_id) {
        EXPECT_EQ(be32(cert, 0x000), 0x00010002u);  // ECC B-233 signature over SHA-1
        EXPECT_TRUE(std::all_of(cert.begin() + 0x40, cert.begin() + 0x80, [](uint8_t b) { return b == 0; }));
        EXPECT_EQ(std::string(reinterpret_cast<const char*>(&cert[0x080])), issuer);
        EXPECT_TRUE(std::all_of(cert.begin() + 0x80 + static_cast<ptrdiff_t>(issuer.size()), cert.begin() + 0xC0,
                                [](uint8_t b) { return b == 0; }));
        EXPECT_EQ(be32(cert, 0x0C0), 2u);  // ECC B-233 key
        EXPECT_EQ(std::string(reinterpret_cast<const char*>(&cert[0x0C4])), name);
        EXPECT_EQ(be32(cert, 0x104), key_id);
        EXPECT_TRUE(std::all_of(cert.begin() + 0x144, cert.end(), [](uint8_t b) { return b == 0; }));
    };
    static_assert(ecc_cert::kBody == 0x80 && ecc_cert::kBodySize == 0x100 && kEccCertSize == 0x180);
    check_cert_layout(ng_cert, ng_issuer, ng_name, kNgKeyId);
    EXPECT_EQ(take<60>(ng_cert, 0x108), ng_public);
    EXPECT_EQ(take<60>(ng_cert, 0x004), ms_signature);
    EXPECT_EQ(std::vector<uint8_t>(ng_cert.begin() + 0x80, ng_cert.end()),
              cert_blob(ng_issuer, ng_name, kNgKeyId, ng_public));

    // ES_Sign over an auth token: the signature and the AP certificate (key ID 0).
    const std::string token = "NDS/Rk1DUAAA...an auth token from NAS";
    const std::span<const uint8_t> token_bytes(reinterpret_cast<const uint8_t*>(token.data()), token.size());
    mem.copy_in(kData, token_bytes);
    ASSERT_EQ(ioctlv(es, 0x30, {{kData, static_cast<uint32_t>(token.size())}}, {{kSignature, 0x3C}, {kApCert, 0x180}}), 0);
    const std::vector<uint8_t> ap_cert = read_guest(mem, kApCert, 0x180);
    const std::vector<uint8_t> signature = read_guest(mem, kSignature, 0x3C);
    const std::string ap_issuer = ng_issuer + "-" + ng_name, ap_name = "AP00010004524d4350";
    check_cert_layout(ap_cert, ap_issuer, ap_name, 0);
    const EccPublicKey ap_public = take<60>(ap_cert, 0x108);
    const EccSignature ng_signature = take<60>(ap_cert, 0x004), ap_signature = take<60>(signature, 0);

    // The chain, each signature over its signed bytes: by OpenSSL's own hashing and by
    // the runtime's ecc_verify over the SHA-1.
    const std::vector<uint8_t> ng_body(ng_cert.begin() + 0x80, ng_cert.end());
    const std::vector<uint8_t> ap_body(ap_cert.begin() + 0x80, ap_cert.end());
    EXPECT_TRUE(openssl_verify(ms_public, ms_signature, ng_body));
    EXPECT_TRUE(openssl_verify(ng_public, ng_signature, ap_body));
    EXPECT_TRUE(openssl_verify(ap_public, ap_signature, token_bytes));
    EXPECT_TRUE(ecc_verify(ms_public, ms_signature, sha1(ng_body)));
    EXPECT_TRUE(ecc_verify(ng_public, ng_signature, sha1(ap_body)));
    EXPECT_TRUE(ecc_verify(ap_public, ap_signature, sha1(token_bytes)));
    EXPECT_FALSE(openssl_verify(ap_public, ap_signature, ap_body));
    EXPECT_FALSE(openssl_verify(ng_public, ms_signature, ng_body));

    // Packed into the auth signature a sign-in sends, in both sizes, the chain checks out
    // from the packed fields alone, and only for the token that was signed.
    for (const bool with_ap_key_id : {false, true}) {
        const std::vector<uint8_t> packed = pack_auth_signature(ng_cert, ap_cert, signature, kNgId, kCaId, kMsId,
                                                                0x00010004524D4350ull, with_ap_key_id);
        ASSERT_EQ(packed.size(), with_ap_key_id ? 0x148u : 0x144u);
        const size_t tail = with_ap_key_id ? 0x1C : 0x18;
        EXPECT_EQ(be32(packed, 0x000), kNgId);
        EXPECT_EQ(be32(packed, 0x004), kNgKeyId);
        EXPECT_EQ(be32(packed, 0x008), kCaId);
        EXPECT_EQ(be32(packed, 0x00C), kMsId);
        EXPECT_EQ(be32(packed, 0x010), 0x00010004u);
        EXPECT_EQ(be32(packed, 0x014), 0x524D4350u);
        if (with_ap_key_id) EXPECT_EQ(be32(packed, 0x018), 0u);
        EXPECT_EQ(take<60>(packed, tail + 0x00), ms_signature);
        EXPECT_EQ(take<60>(packed, tail + 0x3C), ng_public);
        EXPECT_EQ(take<60>(packed, tail + 0x78), ng_signature);
        EXPECT_EQ(take<60>(packed, tail + 0xB4), ap_public);
        EXPECT_EQ(take<60>(packed, tail + 0xF0), ap_signature);
        EXPECT_EQ(tail + 0xF0 + 60, packed.size());
        EXPECT_TRUE(verify_auth_signature(packed, ms_public, token_bytes));
        EXPECT_FALSE(verify_auth_signature(packed, ms_public, token_bytes.first(token.size() - 1)));
        std::vector<uint8_t> wrong_ng = packed;
        wrong_ng[0x003] ^= 1;  // another console's NG ID: its certificate body differs
        EXPECT_FALSE(verify_auth_signature(wrong_ng, ms_public, token_bytes));
    }

    // The AP key is stable across calls and boots (it is derived, not stored).
    ASSERT_EQ(ioctlv(es, 0x30, {{kData, 4}}, {{kSignature, 0x3C}, {kApCert, 0x180}}), 0);
    EXPECT_EQ(read_guest(mem, kApCert + 0x108, 60), std::vector<uint8_t>(ap_public.begin(), ap_public.end()));

    // ES_GetDeviceId is the NG ID.
    ASSERT_EQ(ioctlv(es, 0x1D, {}, {{kData, 4}}), 0);
    EXPECT_EQ(mem.read32(kData), kNgId);
}

TEST_F(EsDevice, WithoutKeysBinTheCertificateAndSigningFail) {
    System system(mem, layout, LoadedImage{}, env, options);
    EXPECT_FALSE(system.es().has_keys());
    const uint32_t es = open_es();
    constexpr uint32_t kOut = 0x80100000, kData = 0x80100400;
    EXPECT_EQ(ioctlv(es, 0x1E, {}, {{kOut, 0x180}}), -4);
    EXPECT_EQ(ioctlv(es, 0x30, {{kData, 4}}, {{kOut, 0x3C}, {kOut + 0x40, 0x180}}), -4);
    // The title ID still answers.
    ASSERT_EQ(ioctlv(es, 0x20, {}, {{kOut, 8}}), 0);
    EXPECT_EQ(mem.read64(kOut), 0x00010004524D4350ull);
}

TEST_F(EsDevice, AMalformedKeysBinStopsTheBoot) {
    fs::create_directories(dir);
    std::ofstream(dir / "keys.bin", std::ios::binary) << "short";
    options.keys_bin = dir / "keys.bin";
    EXPECT_THROW(System(mem, layout, LoadedImage{}, env, options), std::runtime_error);
}

namespace {

Handler ios_handler(const char* name) {
    for (const HandlerEntry& entry : ios_handlers()) {
        if (std::strcmp(entry.name, name) == 0) return entry.handler;
    }
    ADD_FAILURE() << "no handler " << name;
    return nullptr;
}

// The console's region settings follow the disc unless an imported NAND says otherwise.
class ConsoleRegion : public ::testing::Test {
protected:
    void SetUp() override {
        nand = fs::temp_directory_path() / ("redshell-console-region-" + std::to_string(::getpid()));
        fs::remove_all(nand);
    }
    void TearDown() override { fs::remove_all(nand); }

    void write(const fs::path& relative, std::span<const uint8_t> bytes) {
        fs::create_directories((nand / relative).parent_path());
        std::ofstream(nand / relative, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    // A 0x4000-byte SYSCONF holding IPL.AR (aspect ratio) and IPL.LNG as Byte items.
    void write_sysconf(uint8_t language) {
        std::vector<uint8_t> sysconf = {'S', 'C', 'v', '0', 0, 2, 0, 10, 0, 18};
        for (const auto& [name, value] : {std::pair<std::string, uint8_t>{"IPL.AR", 1}, {"IPL.LNG", language}}) {
            sysconf.push_back(static_cast<uint8_t>(3 << 5 | (name.size() - 1)));
            sysconf.insert(sysconf.end(), name.begin(), name.end());
            sysconf.push_back(value);
        }
        sysconf.resize(0x4000);
        write("shared2/sys/SYSCONF", sysconf);
    }

    fs::path nand;
};

TEST_F(ConsoleRegion, NewNandsGetTheSettingsOfAConsoleFromTheDiscRegion) {
    struct Expected {
        char region;
        const char* area;
        const char* code;
        const char* video;
        const char* game;
        uint8_t language;
        int32_t area_number;
        int32_t game_number;
    };
    for (const Expected& e : {Expected{'P', "EUR", "LEH", "PAL", "EU", 1, 2, 2}, Expected{'E', "USA", "LU", "NTSC", "US", 1, 1, 1},
                              Expected{'J', "JPN", "LJH", "NTSC", "JP", 0, 0, 0},
                              Expected{'K', "KOR", "LKH", "NTSC", "KR", 9, 7, 4}}) {
        fs::remove_all(nand);
        const ConsoleIdentity identity = load_console_identity(nand, e.region);
        EXPECT_EQ(identity.area, e.area) << e.region;
        EXPECT_EQ(identity.model, std::string("RVL-001(") + e.area + ")") << e.region;
        EXPECT_EQ(identity.code, e.code) << e.region;
        EXPECT_EQ(identity.video, e.video) << e.region;
        EXPECT_EQ(identity.game, e.game) << e.region;
        EXPECT_EQ(identity.language, e.language) << e.region;
        EXPECT_EQ(product_area(identity.area), e.area_number) << e.region;
        EXPECT_EQ(product_game_region(identity.game), e.game_number) << e.region;
        EXPECT_FALSE(identity.from_setting_txt || identity.region_mismatch) << e.region;
        const auto setting = decode_setting_txt(encode_setting_txt(identity));
        EXPECT_EQ(setting.at("AREA"), e.area);
        EXPECT_EQ(setting.at("GAME"), e.game);
    }
    EXPECT_EQ(product_area("XYZ"), -1);
    EXPECT_EQ(product_game_region(""), -1);
}

TEST_F(ConsoleRegion, TheSavedIdentityIsKeptAcrossRegions) {
    const ConsoleIdentity pal = load_console_identity(nand, 'P');
    const std::string saved = [&] {
        std::ifstream file(nand / "redshell_identity.txt");
        return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }();
    const ConsoleIdentity usa = load_console_identity(nand, 'E');
    EXPECT_EQ(usa.serial, pal.serial);
    EXPECT_EQ(usa.mac, pal.mac);
    EXPECT_EQ(usa.device_id, pal.device_id);
    EXPECT_EQ(usa.code, "LU");  // the European product code saved first does not fit a USA console
    std::ifstream file(nand / "redshell_identity.txt");
    EXPECT_EQ(std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()), saved);
    EXPECT_EQ(load_console_identity(nand, 'P').code, "LEH");
}

TEST_F(ConsoleRegion, AnImportedNandKeepsItsSettingsAndLanguage) {
    ConsoleIdentity imported = load_console_identity(nand, 'P');
    imported.code = "LEF";
    imported.serial = "123456789";
    write(fs::path(kSettingTxtPath).relative_path(), encode_setting_txt(imported));
    write_sysconf(3);  // French

    const ConsoleIdentity pal = load_console_identity(nand, 'P');
    EXPECT_TRUE(pal.from_setting_txt);
    EXPECT_FALSE(pal.region_mismatch);
    EXPECT_EQ(pal.code, "LEF");
    EXPECT_EQ(pal.language, 3);

    // A European NAND with a USA disc: its settings stay, flagged; French is a USA language.
    const ConsoleIdentity usa = load_console_identity(nand, 'E');
    EXPECT_TRUE(usa.region_mismatch);
    EXPECT_EQ(usa.area, "EUR");
    EXPECT_EQ(usa.game, "EU");
    EXPECT_EQ(usa.language, 3);
    // Japanese and Korean discs have one language each; German is not a USA language.
    EXPECT_EQ(load_console_identity(nand, 'J').language, kLanguageJapanese);
    EXPECT_EQ(load_console_identity(nand, 'K').language, kLanguageKorean);
    write_sysconf(2);
    EXPECT_EQ(load_console_identity(nand, 'E').language, kLanguageEnglish);
    EXPECT_EQ(load_console_identity(nand, 'P').language, 2);
}

TEST(Sysconf, FindsByteItemsAndIgnoresMalformedFiles) {
    std::vector<uint8_t> sysconf = {'S', 'C', 'v', '0', 0, 2, 0, 10, 0, 0xFF, 0x66, 'I', 'P', 'L', '.', 'L', 'N', 'G', 4};
    EXPECT_EQ(sysconf_byte(sysconf, "IPL.LNG"), 4);
    EXPECT_EQ(sysconf_byte(sysconf, "IPL.AR"), std::nullopt);
    sysconf.pop_back();  // the value is cut off
    EXPECT_EQ(sysconf_byte(sysconf, "IPL.LNG"), std::nullopt);
    sysconf = {'S', 'C', 'v', '1', 0, 1, 0, 8, 0x66, 'I', 'P', 'L', '.', 'L', 'N', 'G', 4};
    EXPECT_EQ(sysconf_byte(sysconf, "IPL.LNG"), std::nullopt);
    EXPECT_EQ(sysconf_byte({}, "IPL.LNG"), std::nullopt);
}

}  // namespace
