#pragma once

// A private key made by OpenSSL for the run, as a PEM file's text (PKCS#8, ed25519, no passphrase): for the
// tests that only need a key file grab can log in with, since one that can't log in ends a login on this PC
// before anything is connected (ADD-SERVER.md 5.2).

#include <doctest/doctest.h>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <cstddef>
#include <memory>
#include <string>

namespace grab::test {

// What `write` makes of a new key, freed here.
template <class Write>
std::string pem_text(EVP_PKEY* made, Write write) {
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> held(made, &EVP_PKEY_free);
    const std::unique_ptr<BIO, decltype(&BIO_free)> out(BIO_new(BIO_s_mem()), &BIO_free);
    REQUIRE(held != nullptr);
    REQUIRE(out != nullptr);
    REQUIRE(write(out.get(), held.get()) == 1);
    char* text = nullptr;
    const long size = BIO_get_mem_data(out.get(), &text);
    return {text, static_cast<std::size_t>(size)};
}

inline const std::string& throwaway_key() {
    static const std::string pem = pem_text(EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519"), [](BIO* out, const EVP_PKEY* pair) {
        return PEM_write_bio_PrivateKey(out, pair, nullptr, nullptr, 0, nullptr, nullptr);
    });
    return pem;
}

// One (ecdsa, nistp256) in PEM's older form, protected with AES and `passphrase`.
inline std::string locked_pem_key(const std::string& passphrase) {
    return pem_text(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"), [&](BIO* out, const EVP_PKEY* pair) {
        return PEM_write_bio_PrivateKey_traditional(out, pair, EVP_aes_128_cbc(),
                                                    reinterpret_cast<const unsigned char*>(passphrase.data()),
                                                    static_cast<int>(passphrase.size()), nullptr, nullptr);
    });
}

} // namespace grab::test
