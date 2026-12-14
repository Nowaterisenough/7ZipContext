#import <Foundation/Foundation.h>
#import <Security/Security.h>
#import <CommonCrypto/CommonCrypto.h>
#include <QByteArray>
#include <QStandardPaths>
#include <QString>

namespace {
NSData* LoadKey(bool create) {
    // Isolated test instances never request access to a user's login keychain.
    if (QStandardPaths::isTestModeEnabled()) {
        static NSData* testKey = [NSMutableData dataWithLength:64];
        return testKey;
    }
    NSDictionary* item = @{
        (__bridge id)kSecClass: (__bridge id)kSecClassGenericPassword,
        (__bridge id)kSecAttrService: @"com.nowaterisenough.7zipcontext",
        (__bridge id)kSecAttrAccount: @"Password library key"
    };
    NSMutableDictionary* lookup = [item mutableCopy];
    lookup[(__bridge id)kSecReturnData] = @YES;
    CFTypeRef value = nullptr;
    auto status = SecItemCopyMatching((__bridge CFDictionaryRef)lookup, &value);
    if (status == errSecSuccess) return CFBridgingRelease(value);
    if (!create || status != errSecItemNotFound) return nil;
    NSMutableData* key = [NSMutableData dataWithLength:64];
    if (SecRandomCopyBytes(kSecRandomDefault, key.length, key.mutableBytes)) return nil;
    NSMutableDictionary* entry = [item mutableCopy];
    entry[(__bridge id)kSecValueData] = key;
    status = SecItemAdd((__bridge CFDictionaryRef)entry, nullptr);
    if (status == errSecDuplicateItem) return LoadKey(false);
    return status == errSecSuccess ? key : nil;
}
}

// Store the IV and ciphertext followed by HMAC-SHA256, using independent 256-bit keys.
bool MacPasswordData(const QByteArray& input, QByteArray& output, bool encrypt) {
    @autoreleasepool {
        NSData* key = LoadKey(encrypt);
        if (key.length != 64) return false;
        const auto* bytes = static_cast<const unsigned char*>(key.bytes);
        constexpr int block = kCCBlockSizeAES128, tagSize = CC_SHA256_DIGEST_LENGTH;
        unsigned char tag[tagSize];
        if (!encrypt) {
            if (input.size() < 2 * block + tagSize) return false;
            CCHmac(kCCHmacAlgSHA256, bytes + 32, 32, input.data(), input.size() - tagSize, tag);
            if (timingsafe_bcmp(tag, input.data() + input.size() - tagSize, tagSize)) return false;
        }
        output.resize(input.size() + 2 * block);
        if (encrypt && SecRandomCopyBytes(kSecRandomDefault, block, output.data())) return false;
        const auto offset = encrypt ? block : 0;
        size_t written = 0;
        const auto result = CCCrypt(encrypt ? kCCEncrypt : kCCDecrypt, kCCAlgorithmAES, kCCOptionPKCS7Padding,
            bytes, 32, encrypt ? output.constData() : input.data(), encrypt ? input.data() : input.data() + block,
            encrypt ? input.size() : input.size() - block - tagSize, output.data() + offset, output.size() - offset, &written);
        if (result != kCCSuccess) return false;
        output.resize(written + offset);
        if (encrypt) {
            CCHmac(kCCHmacAlgSHA256, bytes + 32, 32, output.data(), output.size(), tag);
            output.append(reinterpret_cast<const char*>(tag), tagSize);
        }
        return true;
    }
}
