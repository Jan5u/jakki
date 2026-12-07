#include "auth.hpp"
#include "log.hpp"

#ifdef _WIN32
#include <windows.h>
#include <wincred.h>
#else
#include <libsecret/secret.h>
#endif

Auth::Auth() {}

Auth::~Auth() {}

#ifndef _WIN32
static const SecretSchema *jakki_get_schema() {
    static const SecretSchema schema = {
        "org.jakki.PrivateKey",
        SECRET_SCHEMA_NONE,
        {
        {NULL, static_cast<SecretSchemaAttributeType>(0)},
        }
    };
    return &schema;
}
#endif

bool Auth::savePrivateKey() {
    if (!keypair) {
        logError("No keypair to save");
        return false;
    }

    BIO *bio = BIO_new(BIO_s_mem());
    if (!bio) {
        logError("Failed to create BIO");
        return false;
    }
    if (PEM_write_bio_PrivateKey(bio, keypair, nullptr, nullptr, 0, nullptr, nullptr) != 1) {
        logError("Failed to write private key to BIO");
        ERR_print_errors_cb(logOpenSslError, nullptr);
        BIO_free(bio);
        return false;
    }
    char *pem_data = nullptr;
    long pem_len = BIO_get_mem_data(bio, &pem_data);
    std::string pemString;
    if (pem_len > 0 && pem_data)
        pemString.assign(pem_data, pem_len);
    BIO_free(bio);

#ifdef _WIN32
    CREDENTIALW cred = {};
    cred.Type = CRED_TYPE_GENERIC;
    cred.TargetName = const_cast<LPWSTR>(L"org.jakki.PrivateKey");
    cred.UserName = const_cast<LPWSTR>(L"jakki");
    cred.Persist = CRED_PERSIST_LOCAL_MACHINE;
    cred.CredentialBlobSize = static_cast<DWORD>(pemString.size());
    cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char *>(pemString.data()));

    if (!CredWriteW(&cred, 0)) {
        logError("Credential Manager store error: {}", GetLastError());
        return false;
    }
#else
    GError *error = NULL;
    const SecretSchema *schema = jakki_get_schema();
    const char *label = "jakki ed25519 private key";

    /* store synchronously; no attributes */
    secret_password_store_sync(schema, SECRET_COLLECTION_DEFAULT, label, pemString.c_str(), NULL, &error, NULL);
    if (error) {
        logError("libsecret store error: {}", error->message);
        g_error_free(error);
        return false;
    }
#endif

    return true;
}

bool Auth::loadPrivateKey() {
#ifdef _WIN32
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(L"org.jakki.PrivateKey", CRED_TYPE_GENERIC, 0, &cred)) {
        if (GetLastError() == ERROR_NOT_FOUND) {
            logInfo("No existing key found in Credential Manager");
        } else {
            logError("Credential Manager lookup error: {}", GetLastError());
        }
        return false;
    }

    std::string pemString(reinterpret_cast<char *>(cred->CredentialBlob), cred->CredentialBlobSize);
    CredFree(cred);
#else
    GError *error = NULL;
    const SecretSchema *schema = jakki_get_schema();

    gchar *pem_c = secret_password_lookup_sync(schema, NULL, &error, NULL);
    if (error) {
        logError("libsecret lookup error: {}", error->message);
        g_error_free(error);
        return false;
    }
    if (!pem_c) {
        logInfo("No existing key found in secret service");
        return false;
    }

    std::string pemString(pem_c);
    secret_password_free(pem_c);
#endif

    BIO *bio = BIO_new_mem_buf(pemString.data(), static_cast<int>(pemString.size()));
    if (!bio) {
        logError("Failed to create BIO from PEM data");
        return false;
    }

    keypair = PEM_read_bio_PrivateKey(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);

    if (!keypair) {
        logError("Failed to parse private key from PEM");
        ERR_print_errors_cb(logOpenSslError, nullptr);
        return false;
    }

    return true;
}

bool Auth::generateKeys()
{
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, NULL);
    if (!pctx) {
        logError("Failed to create EVP_PKEY_CTX");
        return false;
    }
    if (EVP_PKEY_keygen_init(pctx) <= 0) {
        logError("Failed to init keygen");
        EVP_PKEY_CTX_free(pctx);
        return false;
    }
    if (EVP_PKEY_keygen(pctx, &keypair) <= 0) {
        logError("Failed to generate keypair");
        EVP_PKEY_CTX_free(pctx);
        return false;
    }
    EVP_PKEY_CTX_free(pctx);
    return derivePublicKey();
}

bool Auth::derivePublicKey()
{
    if (!keypair) return false;
    publicKeyBytes.resize(32);
    size_t len = publicKeyBytes.size();
    if (EVP_PKEY_get_raw_public_key(keypair, publicKeyBytes.data(), &len) != 1) {
        logError("Failed to extract public key");
        ERR_print_errors_cb(logOpenSslError, nullptr);
        return false;
    }
    if (len != 32) {
        logError("Invalid public key length: {}", len);
        return false;
    }
    return true;
}

static std::string bytesToHexStr(const std::vector<uint8_t> &bytes)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size()*2);
    for (uint8_t b: bytes) {
        out.push_back(hex[b>>4]);
        out.push_back(hex[b&0xf]);
    }
    return out;
}

std::string Auth::getPublicKeyHex() const {
    return bytesToHexStr(publicKeyBytes);
}

std::string Auth::getUsername() const { return username; }

void Auth::setUsername(const std::string &u) { username = u; }

std::vector<uint8_t> Auth::signChallenge(const std::vector<uint8_t> &challenge)
{
    if (!keypair) {
        logError("No keypair to sign with");
        return {};
    }
    EVP_MD_CTX *mdctx = EVP_MD_CTX_new();
    if (!mdctx) return {};
    if (EVP_DigestSignInit(mdctx, NULL, NULL, NULL, keypair) != 1) {
        ERR_print_errors_cb(logOpenSslError, nullptr);
        EVP_MD_CTX_free(mdctx);
        return {};
    }
    size_t siglen = 0;
    if (EVP_DigestSign(mdctx, NULL, &siglen, challenge.data(), challenge.size()) != 1) {
        ERR_print_errors_cb(logOpenSslError, nullptr);
        EVP_MD_CTX_free(mdctx);
        return {};
    }
    std::vector<uint8_t> sig(siglen);
    if (EVP_DigestSign(mdctx, sig.data(), &siglen, challenge.data(), challenge.size()) != 1) {
        ERR_print_errors_cb(logOpenSslError, nullptr);
        EVP_MD_CTX_free(mdctx);
        return {};
    }
    EVP_MD_CTX_free(mdctx);
    sig.resize(siglen);
    return sig;
}

bool Auth::loadOrGenerateKeys()
{
    if (loadPrivateKey()) {
        if (derivePublicKey()) return true;
    }
    if (generateKeys()) {
        if (savePrivateKey()) return true;
    }
    return false;
}
