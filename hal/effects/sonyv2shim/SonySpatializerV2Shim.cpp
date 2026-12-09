/*
 * Shim C ABI cho 360 Spatializer V2 (libtsrmspataidl.so) dung libtxml2a15.so.
 */

#define LOG_TAG "AHAL_SonySpatShim"

#include "sony_spat_v2_shim.h"

#include <aidl/android/hardware/audio/effect/Descriptor.h>
#include <aidl/android/hardware/audio/effect/IEffect.h>
#include <aidl/android/media/audio/common/AudioUuid.h>
#include <dlfcn.h>
#include <log/log.h>
#include <unistd.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

using aidl::android::hardware::audio::effect::Descriptor;
using aidl::android::hardware::audio::effect::IEffect;
using aidl::android::media::audio::common::AudioUuid;

namespace {

constexpr const char* kBlobPath = "/vendor/lib64/libtsrmspataidl.so";
constexpr const char* kTinyXmlA15Path = "/vendor/lib64/libtxml2a15.so";

// UUID impl MainSpatializer: 0712c33f-a001-476d-bfad-9a8d53e43e3f
constexpr uint8_t kSonySpatImplBytes[16] = {
        0x07, 0x12, 0xc3, 0x3f, 0xa0, 0x01, 0x47, 0x6d,
        0xbf, 0xad, 0x9a, 0x8d, 0x53, 0xe4, 0x3e, 0x3f,
};

typedef binder_exception_t (*EffectCreateV2Fn)(const AudioUuid*, std::shared_ptr<IEffect>*);
typedef binder_exception_t (*EffectDestroyV2Fn)(const std::shared_ptr<IEffect>&);
typedef binder_exception_t (*EffectQueryV2Fn)(const AudioUuid*, Descriptor*);

std::mutex gMutex;
bool gInitialized = false;
void* gBlobHandle = nullptr;
EffectCreateV2Fn gCreateFn = nullptr;
EffectDestroyV2Fn gDestroyFn = nullptr;
EffectQueryV2Fn gQueryFn = nullptr;
std::string gLastError;
std::unordered_map<AIBinder*, std::shared_ptr<IEffect>> gInstances;

const char* safeDlerror() {
    const char* err = dlerror();
    return err ? err : "unknown";
}

void setError(const std::string& err) {
    gLastError = err;
    ALOGE("%s", err.c_str());
}

AudioUuid bytesToAudioUuid(const uint8_t u[16]) {
    AudioUuid id;
    const uint32_t low = (static_cast<uint32_t>(u[0]) << 24) |
                         (static_cast<uint32_t>(u[1]) << 16) |
                         (static_cast<uint32_t>(u[2]) << 8) |
                         static_cast<uint32_t>(u[3]);
    const uint16_t mid = (static_cast<uint16_t>(u[4]) << 8) | static_cast<uint16_t>(u[5]);
    const uint16_t hi = (static_cast<uint16_t>(u[6]) << 8) | static_cast<uint16_t>(u[7]);
    const uint16_t seq = (static_cast<uint16_t>(u[8]) << 8) | static_cast<uint16_t>(u[9]);
    id.timeLow = static_cast<int32_t>(low);
    id.timeMid = static_cast<int32_t>(mid);
    id.timeHiAndVersion = static_cast<int32_t>(hi);
    id.clockSeq = static_cast<int32_t>(seq);
    id.node.assign(u + 10, u + 16);
    return id;
}

void* openBlob() {
    // Nap blob trong namespace vendor mac dinh; libtxml2a15.so da co soname rieng
    return dlopen(kBlobPath, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
}

}  // namespace

extern "C" int sony_spat_v2_init(void) {
    std::lock_guard<std::mutex> lock(gMutex);
    if (gInitialized) {
        return 0;
    }

    if (access(kBlobPath, R_OK) != 0) {
        setError(std::string("Khong tim thay blob ") + kBlobPath);
        return -1;
    }
    if (access(kTinyXmlA15Path, R_OK) != 0) {
        setError("Thieu /vendor/lib64/libtxml2a15.so (A15)");
        return -1;
    }

    gBlobHandle = openBlob();
    if (!gBlobHandle) {
        setError(std::string("dlopen blob that bai: ") + safeDlerror());
        return -1;
    }

    gQueryFn = reinterpret_cast<EffectQueryV2Fn>(dlsym(gBlobHandle, "queryEffect"));
    gCreateFn = reinterpret_cast<EffectCreateV2Fn>(dlsym(gBlobHandle, "createEffect"));
    gDestroyFn = reinterpret_cast<EffectDestroyV2Fn>(dlsym(gBlobHandle, "destroyEffect"));
    if (!gQueryFn || !gCreateFn || !gDestroyFn) {
        setError("Thieu symbol queryEffect/createEffect/destroyEffect trong blob");
        return -1;
    }

    // Xac minh queryEffect V2 chay an toan voi namespace libtinyxml2 A15
    Descriptor probeDesc;
    const AudioUuid uuid = bytesToAudioUuid(kSonySpatImplBytes);
    const binder_exception_t rc = gQueryFn(&uuid, &probeDesc);
    if (rc != EX_NONE) {
        setError("queryEffect V2 that bai voi rc=" + std::to_string(rc));
        return -1;
    }

    ALOGI("Nap thanh cong %s (%s / %s)", kBlobPath, probeDesc.common.name.c_str(),
          probeDesc.common.implementor.c_str());
    gInitialized = true;
    return 0;
}

extern "C" int sony_spat_v2_create(const uint8_t uuid[16], AIBinder** out_binder) {
    if (!uuid || !out_binder) {
        return -1;
    }
    *out_binder = nullptr;

    std::lock_guard<std::mutex> lock(gMutex);
    if (!gInitialized || !gCreateFn) {
        setError("Shim chua khoi tao");
        return -1;
    }

    const AudioUuid aidlUuid = bytesToAudioUuid(uuid);
    std::shared_ptr<IEffect> effect;
    const binder_exception_t rc = gCreateFn(&aidlUuid, &effect);
    if (rc != EX_NONE || !effect) {
        setError("createEffect V2 that bai rc=" + std::to_string(rc));
        return -1;
    }

    ndk::SpAIBinder spBinder = effect->asBinder();
    AIBinder* raw = spBinder.get();
    if (!raw) {
        setError("createEffect tra binder null");
        if (gDestroyFn) {
            gDestroyFn(effect);
        }
        return -1;
    }

    AIBinder_incStrong(raw);
    gInstances[raw] = std::move(effect);
    *out_binder = raw;
    return 0;
}

extern "C" int sony_spat_v2_destroy(AIBinder* binder) {
    if (!binder) {
        return -1;
    }

    std::shared_ptr<IEffect> effect;
    EffectDestroyV2Fn destroyFn = nullptr;
    {
        std::lock_guard<std::mutex> lock(gMutex);
        auto it = gInstances.find(binder);
        if (it == gInstances.end()) {
            setError("Khong tim thay instance trong shim");
            return -1;
        }
        effect = std::move(it->second);
        gInstances.erase(it);
        destroyFn = gDestroyFn;
    }

    if (!destroyFn) {
        return -1;
    }
    const binder_exception_t rc = destroyFn(effect);
    return (rc == EX_NONE) ? 0 : -1;
}

extern "C" const char* sony_spat_v2_error(void) {
    std::lock_guard<std::mutex> lock(gMutex);
    return gLastError.c_str();
}
