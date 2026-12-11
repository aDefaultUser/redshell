#pragma once

// The console's ECC identity behind /dev/es: the device certificate (ES_GetDeviceCert)
// and signatures made with a title-specific key it certifies (ES_Sign). Online services
// verify the chain MS -> NG (console) -> AP (title) -> data. The console's private key and
// the signature Nintendo's MS key made over its certificate come from a BootMii or Dolphin
// keys.bin dump the user supplies; RedShell carries no keys.
//
// Keys are on sect233r1 (Nintendo's "ECC B-233"). Public keys are x || y and signatures
// r || s, each 30 bytes big endian; certificates sign the SHA-1 of their 0x100-byte body.

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace redshell::hle {

using EccPrivateKey = std::array<uint8_t, 30>;
using EccPublicKey = std::array<uint8_t, 60>;
using EccSignature = std::array<uint8_t, 60>;
using Sha1Digest = std::array<uint8_t, 20>;

// IOSCECCCert: signature type, signature, issuer, key type, name, key ID, public key.
inline constexpr size_t kEccCertSize = 0x180;
using EccCert = std::array<uint8_t, kEccCertSize>;
namespace ecc_cert {
inline constexpr size_t kSignatureType = 0x000;  // u32 0x00010002: ECC B-233 over SHA-1
inline constexpr size_t kSignature = 0x004;
inline constexpr size_t kBody = 0x080;  // the signed part, to the end
inline constexpr size_t kIssuer = 0x080;
inline constexpr size_t kKeyType = 0x0C0;  // u32 2: ECC B-233
inline constexpr size_t kName = 0x0C4;
inline constexpr size_t kKeyId = 0x104;  // u32; the NG certificate's is the NG key ID
inline constexpr size_t kPublicKey = 0x108;
inline constexpr size_t kBodySize = kEccCertSize - kBody;
}  // namespace ecc_cert

// A 1024-byte keys.bin as BootMii writes it (Dolphin reads the same layout): a text
// header, the OTP at 0x100 and the SEEPROM at 0x200.
struct KeysBin {
    static constexpr size_t kSize = 0x400;
    static constexpr size_t kNgId = 0x124;      // u32, OTP
    static constexpr size_t kNgPrivate = 0x128;  // 30 bytes, OTP
    static constexpr size_t kMsId = 0x200;      // u32, SEEPROM
    static constexpr size_t kCaId = 0x204;      // u32
    static constexpr size_t kNgKeyId = 0x208;   // u32
    static constexpr size_t kNgSignature = 0x20C;  // 60 bytes: MS's signature over the NG certificate

    uint32_t ng_id = 0;
    EccPrivateKey ng_private{};
    uint32_t ms_id = 0;
    uint32_t ca_id = 0;
    uint32_t ng_key_id = 0;
    EccSignature ng_signature{};
};

std::optional<KeysBin> parse_keys_bin(std::span<const uint8_t> data, std::string* error);
std::optional<KeysBin> load_keys_bin(const std::filesystem::path& path, std::string* error);

Sha1Digest sha1(std::span<const uint8_t> data);
EccPublicKey ecc_public_key(const EccPrivateKey& key);
EccSignature ecc_sign(const EccPrivateKey& key, const Sha1Digest& digest);
bool ecc_verify(const EccPublicKey& key, const EccSignature& signature, const Sha1Digest& digest);

// A certificate for `key`, signed by `signer`.
EccCert make_ecc_cert(const std::string& issuer, const std::string& name, uint32_t key_id, const EccPublicKey& key,
                      const EccPrivateKey* signer);

class Es {
public:
    explicit Es(std::optional<KeysBin> keys) : keys_(std::move(keys)) {}

    bool has_keys() const { return keys_.has_value(); }
    const std::optional<KeysBin>& keys() const { return keys_; }
    // "Root-CA%08x-MS%08x", the issuer of the NG certificate.
    std::string ng_issuer() const;
    // The console's NG certificate, signed by MS (the signature from keys.bin).
    EccCert device_cert() const;
    // Signs SHA-1(data) with the AP key of `title_id`, whose certificate the NG key signs.
    void sign(uint64_t title_id, std::span<const uint8_t> data, EccSignature* signature, EccCert* ap_cert) const;

private:
    std::optional<KeysBin> keys_;
};

}  // namespace redshell::hle
