/*
 * Giao dien C ABI cho shim 360 Spatializer V2 (cach ly namespace libtinyxml2 A15).
 */

#pragma once

#include <android/binder_ibinder.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Khoi tao linker namespace sony_spat va nap blob libtsrmspataidl.so, tra 0 neu thanh cong.
int sony_spat_v2_init(void);

// Tao effect V2 qua blob, tra ve AIBinder* da tang refcount (caller so huu 1 strong ref).
int sony_spat_v2_create(const uint8_t uuid[16], AIBinder** out_binder);

// Huy effect V2 tuong ung voi AIBinder* da tao truoc do.
int sony_spat_v2_destroy(AIBinder* binder);

// Tra chuoi mo ta loi gan nhat cua shim.
const char* sony_spat_v2_error(void);

#ifdef __cplusplus
}
#endif
