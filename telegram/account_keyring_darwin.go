//go:build darwin && cgo

package main

/*
#cgo LDFLAGS: -framework CoreFoundation -framework Security
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <stdlib.h>

static CFMutableDictionaryRef accountQuery(const char *service, const char *account) {
    CFStringRef serviceName = CFStringCreateWithCString(NULL, service, kCFStringEncodingUTF8);
    CFStringRef accountName = CFStringCreateWithCString(NULL, account, kCFStringEncodingUTF8);
    CFMutableDictionaryRef query = NULL;
    if (serviceName && accountName) {
        query = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (query) {
            CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
            CFDictionarySetValue(query, kSecAttrService, serviceName);
            CFDictionarySetValue(query, kSecAttrAccount, accountName);
        }
    }
    if (serviceName) CFRelease(serviceName);
    if (accountName) CFRelease(accountName);
    return query;
}

static OSStatus readAccount(const char *service, const char *account, CFTypeRef *value) {
    CFMutableDictionaryRef query = accountQuery(service, account);
    if (!query) return errSecAllocate;
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    OSStatus status = SecItemCopyMatching(query, value);
    CFRelease(query);
    return status;
}

static OSStatus writeAccount(const char *service, const char *account, const UInt8 *bytes, CFIndex length) {
    CFMutableDictionaryRef query = accountQuery(service, account);
    if (!query) return errSecAllocate;
    CFDataRef value = CFDataCreate(NULL, bytes, length);
    if (!value) {
        CFRelease(query);
        return errSecAllocate;
    }

    CFDictionarySetValue(query, kSecValueData, value);
    OSStatus status = SecItemAdd(query, NULL);
    if (status == errSecDuplicateItem) {
        CFDictionaryRemoveValue(query, kSecValueData);
        const void *keys[] = {kSecValueData};
        const void *values[] = {value};
        CFDictionaryRef update = CFDictionaryCreate(NULL, keys, values, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (update) {
            status = SecItemUpdate(query, update);
            CFRelease(update);
        } else {
            status = errSecAllocate;
        }
    }

    CFRelease(value);
    CFRelease(query);
    return status;
}
*/
import "C"

import (
	"bytes"
	"encoding/base64"
	"encoding/hex"
	"fmt"
	"unsafe"

	"github.com/zalando/go-keyring"
)

func readAccountSecret(service, account string) ([]byte, error) {
	serviceName := C.CString(service)
	defer C.free(unsafe.Pointer(serviceName))
	accountName := C.CString(account)
	defer C.free(unsafe.Pointer(accountName))

	var result C.CFTypeRef
	switch status := C.readAccount(serviceName, accountName, &result); status {
	case C.errSecItemNotFound:
		return nil, keyring.ErrNotFound
	case C.errSecSuccess:
		defer C.CFRelease(result)
	default:
		return nil, fmt.Errorf("macOS Keychain read failed (OSStatus %d)", status)
	}
	data := C.CFDataRef(result)
	value := C.GoBytes(unsafe.Pointer(C.CFDataGetBytePtr(data)), C.int(C.CFDataGetLength(data)))
	// Older helpers wrote go-keyring's encoded value in the same item.
	if encoded, ok := bytes.CutPrefix(value, []byte("go-keyring-base64:")); ok {
		return base64.StdEncoding.DecodeString(string(encoded))
	}
	if encoded, ok := bytes.CutPrefix(value, []byte("go-keyring-encoded:")); ok {
		return hex.DecodeString(string(encoded))
	}
	return value, nil
}

func writeAccountSecret(service, account string, value []byte) error {
	serviceName := C.CString(service)
	defer C.free(unsafe.Pointer(serviceName))
	accountName := C.CString(account)
	defer C.free(unsafe.Pointer(accountName))

	// Security.framework accepts the whole session without the security CLI's input limit.
	status := C.writeAccount(serviceName, accountName, (*C.UInt8)(unsafe.Pointer(unsafe.SliceData(value))), C.CFIndex(len(value)))
	if status != C.errSecSuccess {
		return fmt.Errorf("macOS Keychain write failed (OSStatus %d)", status)
	}
	return nil
}
