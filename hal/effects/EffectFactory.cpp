/*
 * Copyright (C) 2022 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 * Changes from Qualcomm Innovation Center, Inc. are provided under the following license:
 * Copyright (c) 2023-2024 Qualcomm Innovation Center, Inc. All rights reserved.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#include <climits>
#include <dlfcn.h>
#include <iterator>
#include <memory>
#include <tuple>
#include <unordered_set>
#define LOG_TAG "AHAL_EffectFactoryQti"

#include <aidl/android/media/audio/common/AudioChannelLayout.h>
#include <aidl/android/media/audio/common/HeadTracking.h>
#include <aidl/android/media/audio/common/Spatialization.h>
#include <android-base/logging.h>
#include <android/binder_ibinder_platform.h>
#include <system/audio_effects/effect_uuid.h>
#include <system/thread_defs.h>

#include "effect-impl/EffectTypes.h"
#include "effectFactory-impl/EffectFactory.h"

using aidl::android::hardware::audio::effect::Capability;
using aidl::android::hardware::audio::effect::Flags;
using aidl::android::hardware::audio::effect::Range;
using aidl::android::hardware::audio::effect::Spatializer;
using aidl::android::hardware::audio::effect::getEffectTypeUuidSpatializer;
using aidl::android::hardware::audio::effect::stringToUuid;
using aidl::android::media::audio::common::AudioChannelLayout;
using aidl::android::media::audio::common::AudioUuid;
using aidl::android::media::audio::common::HeadTracking;
using aidl::android::media::audio::common::Spatialization;

namespace aidl::qti::effects {

namespace {

constexpr const char* kSonySpatShimPath = "/vendor/lib64/hw/libsonyspatializerv2shim.so";
constexpr const char* kSonySpatImplUuidStr = "0712c33f-a001-476d-bfad-9a8d53e43e3f";
constexpr uint8_t kSonySpatImplBytes[16] = {
        0x07, 0x12, 0xc3, 0x3f, 0xa0, 0x01, 0x47, 0x6d,
        0xbf, 0xad, 0x9a, 0x8d, 0x53, 0xe4, 0x3e, 0x3f,
};

}  // namespace

const AudioUuid& Factory::sonySpatializerUuid() {
    static const AudioUuid kUuid = stringToUuid(kSonySpatImplUuidStr);
    return kUuid;
}

bool Factory::isSonySpatializerUuid(const AudioUuid& uuid) {
    return uuid == sonySpatializerUuid();
}

const Descriptor& Factory::sonySpatializerDescriptor() {
    static const Descriptor kDesc = []() {
        Descriptor d;
        d.common.id.type = getEffectTypeUuidSpatializer();
        d.common.id.uuid = sonySpatializerUuid();
        d.common.id.proxy = std::nullopt;
        d.common.flags.type = Flags::Type::INSERT;
        d.common.flags.insert = Flags::Insert::FIRST;
        d.common.flags.volume = Flags::Volume::NONE;
        d.common.flags.hwAcceleratorMode = Flags::HardwareAccelerator::NONE;
        d.common.flags.deviceIndication = true;
        d.common.cpuLoad = 0;
        d.common.memoryUsage = 0;
        d.common.name = "MainSpatializer";
        d.common.implementor = "Sony Corporation";

        // Dung 6 SpatializerRange khop chinh xac ket qua probe V2 cua blob 1VII
        const std::vector<AudioChannelLayout> chLayouts = {
                AudioChannelLayout::make<AudioChannelLayout::layoutMask>(7534143),
        };
        std::vector<Range::SpatializerRange> spatRanges;
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::supportedChannelLayout>(chLayouts),
                .max = Spatializer::make<Spatializer::supportedChannelLayout>(chLayouts),
        });
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::spatializationLevel>(
                        Spatialization::Level::NONE),
                .max = Spatializer::make<Spatializer::spatializationLevel>(
                        Spatialization::Level::MULTICHANNEL),
        });
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::spatializationMode>(
                        Spatialization::Mode::BINAURAL),
                .max = Spatializer::make<Spatializer::spatializationMode>(
                        Spatialization::Mode::TRANSAURAL),
        });
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::headTrackingSensorId>(INT32_MIN),
                .max = Spatializer::make<Spatializer::headTrackingSensorId>(INT32_MAX),
        });
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::headTrackingMode>(
                        HeadTracking::Mode::OTHER),
                .max = Spatializer::make<Spatializer::headTrackingMode>(
                        HeadTracking::Mode::RELATIVE_SCREEN),
        });
        spatRanges.push_back({
                .min = Spatializer::make<Spatializer::headTrackingConnectionMode>(
                        HeadTracking::ConnectionMode::FRAMEWORK_PROCESSED),
                .max = Spatializer::make<Spatializer::headTrackingConnectionMode>(
                        HeadTracking::ConnectionMode::DIRECT_TO_SENSOR_TUNNEL),
        });
        d.capability.range.set<Range::spatializer>(std::move(spatRanges));
        return d;
    }();
    return kDesc;
}

Factory::Factory(const std::string& file) : mConfig(EffectConfig(file)) {
    LOG(VERBOSE) << __func__ << " with config file: " << file;
    loadEffectLibs();
    loadSonySpatializerEffect();
}

Factory::~Factory() {
    if (auto count = mEffectMap.size()) {
        LOG(ERROR) << __func__ << " remaining " << count
                   << " effect instances not destroyed indicating resource leak!";
        for (const auto& it : mEffectMap) {
            if (auto spEffect = it.first.lock()) {
                LOG(ERROR) << __func__ << " erase remaining instance UUID "
                           << it.second.first.toString();
                destroyEffectImpl_l(spEffect);
            }
        }
    }
}

ndk::ScopedAStatus Factory::getDescriptorWithUuid_l(const AudioUuid& uuid, Descriptor* desc) {
    RETURN_IF(!desc, EX_NULL_POINTER, "nullDescriptor");

    if (mSonySpatEnabled && isSonySpatializerUuid(uuid)) {
        *desc = sonySpatializerDescriptor();
        return ndk::ScopedAStatus::ok();
    }

    if (mEffectLibMap.count(uuid)) {
        auto& entry = mEffectLibMap[uuid];
        getDlSyms_l(entry);
        auto& libInterface = std::get<kMapEntryInterfaceIndex>(entry);
        RETURN_IF(!libInterface || !libInterface->queryEffectFunc, EX_NULL_POINTER,
                  "dlNullQueryEffectFunc");
        RETURN_IF_BINDER_EXCEPTION(libInterface->queryEffectFunc(&uuid, desc));
        return ndk::ScopedAStatus::ok();
    }

    return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus Factory::queryEffects(const std::optional<AudioUuid>& in_type_uuid,
                                         const std::optional<AudioUuid>& in_impl_uuid,
                                         const std::optional<AudioUuid>& in_proxy_uuid,
                                         std::vector<Descriptor>* _aidl_return) {
    std::lock_guard lg(mMutex);
    // get the matching list
    std::vector<Descriptor::Identity> idList;
    std::copy_if(mIdentitySet.begin(), mIdentitySet.end(), std::back_inserter(idList),
                 [&](auto& id) {
                     return (!in_type_uuid.has_value() || in_type_uuid.value() == id.type) &&
                            (!in_impl_uuid.has_value() || in_impl_uuid.value() == id.uuid) &&
                            (!in_proxy_uuid.has_value() ||
                             (id.proxy.has_value() && in_proxy_uuid.value() == id.proxy.value()));
                 });
    // query through the matching list
    for (const auto& id : idList) {
        if (mEffectLibMap.count(id.uuid) || (mSonySpatEnabled && isSonySpatializerUuid(id.uuid))) {
            Descriptor desc;
            RETURN_IF_ASTATUS_NOT_OK(getDescriptorWithUuid_l(id.uuid, &desc),
                                     "getDescriptorFailed");
            // update proxy UUID with information from config xml
            desc.common.id.proxy = id.proxy;
            _aidl_return->emplace_back(std::move(desc));
        }
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Factory::queryProcessing(const std::optional<Processing::Type>& in_type,
                                            std::vector<Processing>* _aidl_return) {
    std::lock_guard lg(mMutex);
    const auto& processings = mConfig.getProcessingMap();
    // Processing stream type
    for (const auto& procIter : processings) {
        if (!in_type.has_value() || in_type.value() == procIter.first) {
            Processing process = {.type = procIter.first /* Processing::Type */};
            for (const auto& libs : procIter.second /* std::vector<struct EffectLibraries> */) {
                for (const auto& lib : libs.libraries /* std::vector<struct Library> */) {
                    Descriptor desc;
                    if (libs.proxyLibrary.has_value()) {
                        desc.common.id.proxy = libs.proxyLibrary.value().uuid;
                    }
                    RETURN_IF_ASTATUS_NOT_OK(getDescriptorWithUuid_l(lib.uuid, &desc),
                                             "getDescriptorFailed");
                    process.ids.emplace_back(desc);
                }
            }
            LOG(VERBOSE) << __func__ << " insert processing " << process.toString();
            _aidl_return->emplace_back(process);
        }
    }
    LOG(VERBOSE) << __func__ << " return " << _aidl_return->size();
    return ndk::ScopedAStatus::ok();
}

void Factory::loadSonySpatializerEffect() {
    auto dlClose = [](void* handle) -> void {
        if (handle && dlclose(handle)) {
            LOG(ERROR) << "dlclose sony shim failed: " << dlerror();
        }
    };
    auto handle = std::unique_ptr<void, std::function<void(void*)>>(
            dlopen(kSonySpatShimPath, RTLD_NOW | RTLD_LOCAL), dlClose);
    if (!handle) {
        LOG(INFO) << __func__ << " shim khong co san, bo qua: " << dlerror();
        return;
    }

    auto initFn = reinterpret_cast<int (*)(void)>(dlsym(handle.get(), "sony_spat_v2_init"));
    auto createFn = reinterpret_cast<int (*)(const uint8_t[16], AIBinder**)>(
            dlsym(handle.get(), "sony_spat_v2_create"));
    auto destroyFn = reinterpret_cast<int (*)(AIBinder*)>(
            dlsym(handle.get(), "sony_spat_v2_destroy"));
    auto errFn = reinterpret_cast<const char* (*)(void)>(
            dlsym(handle.get(), "sony_spat_v2_error"));

    if (!initFn || !createFn || !destroyFn) {
        LOG(WARNING) << __func__ << " thieu symbol trong " << kSonySpatShimPath;
        return;
    }
    if (initFn() != 0) {
        LOG(WARNING) << __func__ << " sony_spat_v2_init that bai: "
                     << (errFn ? errFn() : "unknown");
        return;
    }

    std::lock_guard lg(mMutex);
    mSonyShimHandle = std::move(handle);
    mSonyCreateFn = createFn;
    mSonyDestroyFn = destroyFn;
    mSonySpatEnabled = true;

    Descriptor::Identity id;
    id.type = getEffectTypeUuidSpatializer();
    id.uuid = sonySpatializerUuid();
    id.proxy = std::nullopt;
    mIdentitySet.insert(std::move(id));
    LOG(INFO) << __func__ << " da nap Sony 360 Spatializer qua shim V2";
}

ndk::ScopedAStatus Factory::createEffect(const AudioUuid& in_impl_uuid,
                                         std::shared_ptr<IEffect>* _aidl_return) {
    LOG(VERBOSE) << __func__ << ": UUID " << toString(in_impl_uuid);
    std::lock_guard lg(mMutex);
    if (mSonySpatEnabled && isSonySpatializerUuid(in_impl_uuid)) {
        AIBinder* rawBinder = nullptr;
        if (!mSonyCreateFn || mSonyCreateFn(kSonySpatImplBytes, &rawBinder) != 0 || !rawBinder) {
            LOG(ERROR) << __func__ << ": Sony spatializer shim createEffect that bai";
            return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
        }
        std::shared_ptr<IEffect> effectSp = IEffect::fromBinder(ndk::SpAIBinder(rawBinder));
        if (!effectSp) {
            LOG(ERROR) << __func__ << ": IEffect::fromBinder tra null cho Sony spatializer";
            if (mSonyDestroyFn) {
                mSonyDestroyFn(rawBinder);
            }
            return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
        }
        *_aidl_return = effectSp;
        ndk::SpAIBinder effectBinder = effectSp->asBinder();
        AIBinder_setMinSchedulerPolicy(effectBinder.get(), SCHED_NORMAL, ANDROID_PRIORITY_AUDIO);
        AIBinder_setInheritRt(effectBinder.get(), true);
        mEffectMap[std::weak_ptr<IEffect>(effectSp)] =
                std::make_pair(in_impl_uuid, std::move(effectBinder));
        LOG(DEBUG) << __func__ << ": Sony spatializer V2 instance created via shim";
        return ndk::ScopedAStatus::ok();
    }
    if (mEffectLibMap.count(in_impl_uuid)) {
        auto& entry = mEffectLibMap[in_impl_uuid];
        getDlSyms_l(entry);

        auto& libInterface = std::get<kMapEntryInterfaceIndex>(entry);
        RETURN_IF(!libInterface || !libInterface->createEffectFunc, EX_NULL_POINTER,
                  "dlNullcreateEffectFunc");
        std::shared_ptr<IEffect> effectSp;
        RETURN_IF_BINDER_EXCEPTION(libInterface->createEffectFunc(&in_impl_uuid, &effectSp));
        if (!effectSp) {
            LOG(ERROR) << __func__ << ": library created null instance without return error!";
            return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
        }
        *_aidl_return = effectSp;
        ndk::SpAIBinder effectBinder = effectSp->asBinder();
        AIBinder_setMinSchedulerPolicy(effectBinder.get(), SCHED_NORMAL, ANDROID_PRIORITY_AUDIO);
        AIBinder_setInheritRt(effectBinder.get(), true);
        mEffectMap[std::weak_ptr<IEffect>(effectSp)] =
                std::make_pair(in_impl_uuid, std::move(effectBinder));
        LOG(DEBUG) << __func__ << ": UUID " << toString(in_impl_uuid) << ": instance "
                   << effectSp.get() << " created successfully";
        return ndk::ScopedAStatus::ok();
    } else {
        LOG(ERROR) << __func__ << ": library doesn't exist for uuid" << toString(in_impl_uuid);
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Factory::destroyEffectImpl_l(const std::shared_ptr<IEffect>& in_handle) {
    std::weak_ptr<IEffect> wpHandle(in_handle);
    // find the effect entry with key (std::weak_ptr<IEffect>)
    if (auto effectIt = mEffectMap.find(wpHandle); effectIt != mEffectMap.end()) {
        auto& uuid = effectIt->second.first;
        if (mSonySpatEnabled && isSonySpatializerUuid(uuid)) {
            if (!mSonyDestroyFn) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_NULL_POINTER);
            }
            if (mSonyDestroyFn(effectIt->second.second.get()) != 0) {
                LOG(ERROR) << __func__ << ": Sony spatializer destroyEffect that bai";
                return ndk::ScopedAStatus::fromExceptionCode(EX_TRANSACTION_FAILED);
            }
            mEffectMap.erase(effectIt);
            return ndk::ScopedAStatus::ok();
        }
        // find implementation library with UUID
        if (auto libIt = mEffectLibMap.find(uuid); libIt != mEffectLibMap.end()) {
            auto& interface = std::get<kMapEntryInterfaceIndex>(libIt->second);
            RETURN_IF(!interface || !interface->destroyEffectFunc, EX_NULL_POINTER,
                      "dlNulldestroyEffectFunc");
            RETURN_IF_BINDER_EXCEPTION(interface->destroyEffectFunc(in_handle));
        } else {
            LOG(ERROR) << __func__ << ": UUID " << uuid.toString() << " does not exist in libMap!";
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        mEffectMap.erase(effectIt);
        return ndk::ScopedAStatus::ok();
    } else {
        LOG(ERROR) << __func__ << ": instance " << in_handle << " does not exist!";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }
}

// go over the map and cleanup all expired weak_ptrs.
void Factory::cleanupEffectMap_l() {
    for (auto it = mEffectMap.begin(); it != mEffectMap.end();) {
        if (nullptr == it->first.lock()) {
            it = mEffectMap.erase(it);
        } else {
            ++it;
        }
    }
}

ndk::ScopedAStatus Factory::destroyEffect(const std::shared_ptr<IEffect>& in_handle) {
    LOG(DEBUG) << __func__ << ": instance " << in_handle.get();
    std::lock_guard lg(mMutex);
    ndk::ScopedAStatus status = destroyEffectImpl_l(in_handle);
    // always do the cleanup
    cleanupEffectMap_l();
    return status;
}

bool Factory::openEffectLibrary(const AudioUuid& impl,
                                const std::string& path) NO_THREAD_SAFETY_ANALYSIS {
    std::function<void(void*)> dlClose = [](void* handle) -> void {
        if (handle && dlclose(handle)) {
            LOG(ERROR) << " dlclose failed " << dlerror();
        }
    };

    auto libHandle =
            std::unique_ptr<void, decltype(dlClose)>{dlopen(path.c_str(), RTLD_LAZY), dlClose};
    if (!libHandle) {
        LOG(ERROR) << __func__ << ": dlopen failed, err: " << dlerror();
        return false;
    }

    LOG(VERBOSE) << __func__ << " dlopen lib: " << path.c_str() << " Impl " << toString(impl)
                 << " handle:" << libHandle;
    auto interface = new effect_dl_interface_s{nullptr, nullptr, nullptr};
    mEffectLibMap.insert(
            {impl,
             std::make_tuple(std::move(libHandle),
                             std::unique_ptr<struct effect_dl_interface_s>(interface), path)});
    return true;
}

void Factory::createIdentityWithConfig(
        const EffectConfig::Library& configLib, const AudioUuid& typeUuid,
        const std::optional<AudioUuid> proxyUuid) NO_THREAD_SAFETY_ANALYSIS {
    static const auto& libMap = mConfig.getLibraryMap();
    const std::string& libName = configLib.name;
    if (auto path = libMap.find(libName); path != libMap.end()) {
        Descriptor::Identity id;
        id.type = typeUuid;
        id.uuid = configLib.uuid;
        id.proxy = proxyUuid;
        LOG(VERBOSE) << __func__ << " loading lib " << path->second << ": typeUuid "
                     << toString(id.type) << " implUuid " << toString(id.uuid) << " proxyUuid "
                     << (proxyUuid.has_value() ? toString(proxyUuid.value()) : "null");
        if (openEffectLibrary(id.uuid, path->second)) {
            mIdentitySet.insert(std::move(id));
        }
    } else {
        LOG(ERROR) << __func__ << ": library " << libName << " does not exist!";
    }
}

void Factory::loadEffectLibs() {
    const auto& configEffectsMap = mConfig.getEffectsMap();
    for (const auto& configEffects : configEffectsMap) {
        if (AudioUuid type; EffectConfig::findUuid(configEffects /* xml effect */, &type)) {
            const auto& configLibs = configEffects.second;
            std::optional<AudioUuid> proxyUuid;
            if (configLibs.proxyLibrary.has_value()) {
                const auto& proxyLib = configLibs.proxyLibrary.value();
                proxyUuid = proxyLib.uuid;
            }
            for (const auto& configLib : configLibs.libraries) {
                createIdentityWithConfig(configLib, type, proxyUuid);
            }
        } else {
            LOG(ERROR) << __func__ << ": can not find type UUID for effect " << configEffects.first
                       << " skipping!";
        }
    }
}

void Factory::getDlSyms_l(DlEntry& entry) {
    auto& dlHandle = std::get<kMapEntryHandleIndex>(entry);
    RETURN_VALUE_IF(!dlHandle, void(), "dlNullHandle");
    // Get the reference of the DL interfaces in library map tuple.
    auto& dlInterface = std::get<kMapEntryInterfaceIndex>(entry);
    // return if interface already exists
    if (!dlInterface->createEffectFunc) {
        dlInterface->createEffectFunc = (EffectCreateFunctor)dlsym(dlHandle.get(), "createEffect");
    }
    if (!dlInterface->queryEffectFunc) {
        dlInterface->queryEffectFunc = (EffectQueryFunctor)dlsym(dlHandle.get(), "queryEffect");
    }
    if (!dlInterface->destroyEffectFunc) {
        dlInterface->destroyEffectFunc =
                (EffectDestroyFunctor)dlsym(dlHandle.get(), "destroyEffect");
    }

    if (!dlInterface->createEffectFunc || !dlInterface->destroyEffectFunc ||
        !dlInterface->queryEffectFunc) {
        LOG(ERROR) << __func__ << ": create (" << dlInterface->createEffectFunc << "), query ("
                   << dlInterface->queryEffectFunc << "), or destroy ("
                   << dlInterface->destroyEffectFunc
                   << ") not exist in library: " << std::get<kMapEntryLibNameIndex>(entry)
                   << " handle: " << dlHandle << " with dlerror: " << dlerror();
    }
}

} // namespace aidl::qti::effects
