/*
 * AIDL Effect wrapper cho Sony ZNR (libznrwrapper.so) trong AIDL Audio Effect HAL.
 * Doc co bat/tat tu /data/vendor/audio/wind_nr_params_0 (do SonyWindNrExt ghi).
 */

#define LOG_TAG "AHAL_SonyZnrAidl"

#include <aidl/android/hardware/audio/effect/BnEffect.h>
#include <android-base/logging.h>
#include <dlfcn.h>
#include <hardware/audio_effect.h>
#include <sys/stat.h>
#include <time.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "effect-impl/EffectContext.h"
#include "effect-impl/EffectImpl.h"

using aidl::android::hardware::audio::effect::CommandId;
using aidl::android::hardware::audio::effect::Descriptor;
using aidl::android::hardware::audio::effect::Flags;
using aidl::android::hardware::audio::effect::IEffect;
using aidl::android::hardware::audio::effect::Parameter;
using aidl::android::media::audio::common::AudioUuid;
using aidl::qti::effects::EffectContext;
using aidl::qti::effects::EffectImpl;
using aidl::qti::effects::RetCode;

namespace {

constexpr const char* kZnrWrapperPath = "/vendor/lib64/soundfx/libznrwrapper.so";
constexpr const char* kZnrCorePath = "/vendor/lib64/libznr.so";
constexpr const char* kWindNrParamPath = "/data/vendor/audio/wind_nr_params_0";
constexpr const char* kZnrParamFront48 = "/vendor/etc/zoom_noise_reduction/znr_Front_48k.tbl";
constexpr const char* kZnrParamBack48 = "/vendor/etc/zoom_noise_reduction/znr_Logical_48k.tbl";
constexpr const char* kZnrParamFront44 = "/vendor/etc/zoom_noise_reduction/znr_Front_44k.tbl";
constexpr const char* kZnrParamBack44 = "/vendor/etc/zoom_noise_reduction/znr_Logical_44k.tbl";

// UUID ZNR: b8a031e0-6bbf-11e5-b9ef-0002a5d5c51b
const AudioUuid kZnrAidlUuid = {
        static_cast<int32_t>(0xb8a031e0),
        0x6bbf,
        0x11e5,
        static_cast<int32_t>(0xb9ef),
        {0x00, 0x02, 0xa5, 0xd5, 0xc5, 0x1b},
};

const effect_uuid_t kZnrLegacyUuid = {
        0xb8a031e0, 0x6bbf, 0x11e5, 0xb9ef, {0x00, 0x02, 0xa5, 0xd5, 0xc5, 0x1b}};

Descriptor makeZnrDescriptor() {
    Descriptor desc;
    desc.common.id.type = kZnrAidlUuid;
    desc.common.id.uuid = kZnrAidlUuid;
    desc.common.flags.type = Flags::Type::PRE_PROC;
    desc.common.flags.insert = Flags::Insert::ANY;
    desc.common.flags.volume = Flags::Volume::NONE;
    desc.common.name = "Zoom Noise Reduction";
    desc.common.implementor = "Sony";
    return desc;
}

const Descriptor kZnrDesc = makeZnrDescriptor();

typedef int (*LegacyEffectCreateFn)(const effect_uuid_t* uuid, int32_t sessionId, int32_t ioId,
                                    effect_handle_t* pHandle);
typedef int (*LegacyEffectReleaseFn)(effect_handle_t handle);

struct LegacyZnrLib {
    void* coreHandle = nullptr;
    void* wrapperHandle = nullptr;
    LegacyEffectCreateFn createFn = nullptr;
    LegacyEffectReleaseFn releaseFn = nullptr;
    bool loaded = false;
};

LegacyZnrLib& getLegacyZnrLib() {
    static LegacyZnrLib lib;
    if (!lib.loaded) {
        lib.loaded = true;
        lib.coreHandle = dlopen(kZnrCorePath, RTLD_NOW | RTLD_GLOBAL);
        lib.wrapperHandle = dlopen(kZnrWrapperPath, RTLD_NOW | RTLD_LOCAL);
        if (!lib.wrapperHandle) {
            LOG(ERROR) << "Khong mo duoc " << kZnrWrapperPath << ": "
                       << (dlerror() ? dlerror() : "unknown");
            return lib;
        }
        lib.createFn =
                reinterpret_cast<LegacyEffectCreateFn>(dlsym(lib.wrapperHandle, "EffectCreate"));
        lib.releaseFn =
                reinterpret_cast<LegacyEffectReleaseFn>(dlsym(lib.wrapperHandle, "EffectRelease"));
        if (!lib.createFn || !lib.releaseFn) {
            LOG(ERROR) << "Thieu EffectCreate/EffectRelease trong " << kZnrWrapperPath;
        } else {
            LOG(INFO) << "Nap thanh cong legacy ZNR wrapper";
        }
    }
    return lib;
}

bool readWindNrEnabledCached(int64_t* lastCheckSec, time_t* lastMtime, bool* cachedEnabled) {
    struct timespec ts = {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    if (ts.tv_sec == *lastCheckSec) {
        return *cachedEnabled;
    }
    *lastCheckSec = ts.tv_sec;

    struct stat st = {};
    if (stat(kWindNrParamPath, &st) != 0) {
        *cachedEnabled = false;
        return false;
    }
    if (st.st_mtime != *lastMtime) {
        *lastMtime = st.st_mtime;
        FILE* fp = fopen(kWindNrParamPath, "rb");
        if (fp) {
            uint8_t val = 0;
            if (fread(&val, 1, 1, fp) == 1) {
                *cachedEnabled = (val != 0);
            }
            fclose(fp);
        }
    }
    return *cachedEnabled;
}

class SonyZnrEffect final : public EffectImpl {
  public:
    explicit SonyZnrEffect(const AudioUuid& uuid) : mUuid(uuid) {
        mDescriptor = &kZnrDesc;
        LOG(DEBUG) << __func__ << ": " << mUuid.toString();
    }
    ~SonyZnrEffect() override { cleanUp(); }

    ndk::ScopedAStatus getDescriptor(Descriptor* _aidl_return) override {
        RETURN_IF(!_aidl_return, EX_ILLEGAL_ARGUMENT, "Parameter:nullptr");
        *_aidl_return = makeZnrDescriptor();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus commandImpl(CommandId command) override {
        RETURN_IF(!mContext, EX_NULL_POINTER, "nullContext");
        if (mLegacyHandle && (*mLegacyHandle)->command) {
            int32_t reply = 0;
            uint32_t replySize = sizeof(reply);
            if (command == CommandId::START && !mLegacyEnabled) {
                int ret = (*mLegacyHandle)
                                  ->command(mLegacyHandle, EFFECT_CMD_ENABLE, 0, nullptr, &replySize,
                                            &reply);
                mLegacyEnabled = (ret == 0 && reply == 0);
                LOG(INFO) << "Legacy ZNR ENABLE ret=" << ret << " reply=" << reply;
            } else if (command == CommandId::STOP && mLegacyEnabled) {
                (*mLegacyHandle)
                        ->command(mLegacyHandle, EFFECT_CMD_DISABLE, 0, nullptr, &replySize,
                                  &reply);
                mLegacyEnabled = false;
            } else if (command == CommandId::RESET) {
                (*mLegacyHandle)
                        ->command(mLegacyHandle, EFFECT_CMD_RESET, 0, nullptr, &replySize, &reply);
                mLegacyEnabled = false;
            }
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus setParameterSpecific(const Parameter::Specific& /*specific*/) override {
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus getParameterSpecific(const Parameter::Id& /*id*/,
                                            Parameter::Specific* /*specific*/) override {
        return ndk::ScopedAStatus::fromExceptionCodeWithMessage(EX_ILLEGAL_ARGUMENT,
                                                                "ParamUnsupported");
    }

    std::shared_ptr<EffectContext> createContext(const Parameter::Common& common,
                                                 bool processData) override {
        if (mContext) {
            return mContext;
        }
        mContext = std::make_shared<EffectContext>(common, processData);
        auto& lib = getLegacyZnrLib();
        if (lib.createFn) {
            int ret = lib.createFn(&kZnrLegacyUuid, common.session, common.ioHandle,
                                   &mLegacyHandle);
            if (ret != 0 || !mLegacyHandle) {
                LOG(WARNING) << "Legacy ZNR EffectCreate fail ret=" << ret;
                mLegacyHandle = nullptr;
            } else {
                configureLegacy(common);
            }
        }
        return mContext;
    }

    RetCode releaseContext() override {
        if (mLegacyHandle) {
            if (mLegacyEnabled && (*mLegacyHandle)->command) {
                int32_t reply = 0;
                uint32_t replySize = sizeof(reply);
                (*mLegacyHandle)->command(mLegacyHandle, EFFECT_CMD_DISABLE, 0, nullptr, &replySize,
                                          &reply);
            }
            mLegacyEnabled = false;
            auto& lib = getLegacyZnrLib();
            if (lib.releaseFn) {
                lib.releaseFn(mLegacyHandle);
            }
            mLegacyHandle = nullptr;
        }
        mContext.reset();
        return RetCode::SUCCESS;
    }

    std::string getEffectName() override { return "Zoom Noise Reduction"; }

    IEffect::Status effectProcessImpl(float* in, float* out, int sampleToProcess) override {
        if (!mContext || !in || !out || sampleToProcess <= 0) {
            return {EX_NULL_POINTER, 0, 0};
        }

        const bool windEnabled =
                readWindNrEnabledCached(&mLastCheckSec, &mLastMtime, &mWindEnabled);
        if (!mLoggedFirstProcess) {
            mLoggedFirstProcess = true;
            LOG(INFO) << "ZNR effectProcessImpl first call: samples=" << sampleToProcess
                      << " windEnabled=" << windEnabled << " legacyEnabled=" << mLegacyEnabled
                      << " convertInt16=" << mConvertInt16;
        }
        if (!windEnabled || !mLegacyHandle || !(*mLegacyHandle)->process) {
            if (out != in) {
                std::memcpy(out, in, static_cast<size_t>(sampleToProcess) * sizeof(float));
            }
            return {STATUS_OK, sampleToProcess, sampleToProcess};
        }

        const size_t n = static_cast<size_t>(sampleToProcess);
        const size_t frames = n / std::max<size_t>(1, mChannels);
        int procRet = 0;
        if (mConvertInt16) {
            mIn16.resize(n);
            mOut16.resize(n);
            for (size_t i = 0; i < n; ++i) {
                float v = std::clamp(in[i], -1.0f, 1.0f) * 32767.0f;
                mIn16[i] = static_cast<int16_t>(std::lrintf(v));
            }
            audio_buffer_t inBuf = {frames, {mIn16.data()}};
            audio_buffer_t outBuf = {frames, {mOut16.data()}};
            procRet = (*mLegacyHandle)->process(mLegacyHandle, &inBuf, &outBuf);
            if (procRet == 0) {
                for (size_t i = 0; i < n; ++i) {
                    out[i] = static_cast<float>(mOut16[i]) / 32768.0f;
                }
            }
        } else {
            audio_buffer_t inBuf = {frames, {in}};
            audio_buffer_t outBuf = {frames, {out}};
            procRet = (*mLegacyHandle)->process(mLegacyHandle, &inBuf, &outBuf);
        }

        if (procRet != 0 && procRet != -ENODATA) {
            if (out != in) {
                std::memcpy(out, in, n * sizeof(float));
            }
        }
        return {STATUS_OK, sampleToProcess, sampleToProcess};
    }

  private:
    void configureLegacy(const Parameter::Common& common) {
        if (!mLegacyHandle || !(*mLegacyHandle)->command) return;

        int32_t reply = -1;
        uint32_t replySize = sizeof(reply);
        (*mLegacyHandle)
                ->command(mLegacyHandle, EFFECT_CMD_INIT, 0, nullptr, &replySize, &reply);

        // Znr_configure chi ho tro PCM_16_BIT va AUDIO_CHANNEL_IN_STEREO (0xc)
        mChannels = 2;
        uint32_t sr = static_cast<uint32_t>(common.input.base.sampleRate > 0
                                                    ? common.input.base.sampleRate
                                                    : 48000);
        effect_config_t cfg = {};
        cfg.inputCfg.samplingRate = sr;
        cfg.inputCfg.channels = AUDIO_CHANNEL_IN_STEREO;
        cfg.inputCfg.format = AUDIO_FORMAT_PCM_16_BIT;
        cfg.inputCfg.accessMode = EFFECT_BUFFER_ACCESS_WRITE;
        cfg.inputCfg.mask = EFFECT_CONFIG_ALL;
        cfg.outputCfg = cfg.inputCfg;

        reply = -1;
        replySize = sizeof(reply);
        int cmdRet = (*mLegacyHandle)
                             ->command(mLegacyHandle, EFFECT_CMD_SET_CONFIG, sizeof(cfg), &cfg,
                                       &replySize, &reply);
        mConvertInt16 = (cmdRet == 0 && reply == 0);
        LOG(INFO) << "Legacy ZNR SET_CONFIG PCM16 sr=" << sr << " cmdRet=" << cmdRet
                  << " reply=" << reply;

        // Nap bang tham so .tbl (4184 bytes) tuy theo sample rate (param_id=0, cmdSize >= 0x28)
        const char* frontTbl = (sr == 44100) ? kZnrParamFront44 : kZnrParamFront48;
        const char* backTbl = (sr == 44100) ? kZnrParamBack44 : kZnrParamBack48;
        struct __attribute__((packed)) ZnrFileParamCmd {
            int32_t status;
            uint32_t psize;
            uint32_t vsize;
            int32_t paramId;
            const char* frontPath;
            uint64_t reserved;
            const char* backPath;
        } fileCmd = {0, 4, 24, 0, frontTbl, 0, backTbl};
        reply = -1;
        replySize = sizeof(reply);
        cmdRet = (*mLegacyHandle)
                         ->command(mLegacyHandle, EFFECT_CMD_SET_PARAM, sizeof(fileCmd), &fileCmd,
                                   &replySize, &reply);
        LOG(INFO) << "Legacy ZNR SET_PARAM file cmdRet=" << cmdRet << " reply=" << reply;

        // Dat input device (0x80000080 BACK_MIC -> thoa (dev & 0x84) != 0)
        uint32_t inDev = 0x80000080u;
        reply = -1;
        replySize = sizeof(reply);
        (*mLegacyHandle)
                ->command(mLegacyHandle, EFFECT_CMD_SET_DEVICE, sizeof(inDev), &inDev, &replySize,
                          &reply);

        // Bat co ZNR mode index 0 (param_id=1 -> *0x2130 = 1)
        struct __attribute__((packed)) ZnrModeParamCmd {
            int32_t status;
            uint32_t psize;
            uint32_t vsize;
            int32_t paramId;
            int32_t modeIdx;
            uint8_t pad[20];
        } modeCmd = {0, 4, 4, 1, 0, {}};
        reply = -1;
        replySize = sizeof(reply);
        (*mLegacyHandle)
                ->command(mLegacyHandle, EFFECT_CMD_SET_PARAM, sizeof(modeCmd), &modeCmd,
                          &replySize, &reply);
        mLegacyEnabled = false;
    }

    AudioUuid mUuid;
    std::shared_ptr<EffectContext> mContext;
    effect_handle_t mLegacyHandle = nullptr;
    size_t mChannels = 2;
    bool mConvertInt16 = false;
    bool mLegacyEnabled = false;
    bool mLoggedFirstProcess = false;
    std::vector<int16_t> mIn16;
    std::vector<int16_t> mOut16;
    int64_t mLastCheckSec = -1;
    time_t mLastMtime = 0;
    bool mWindEnabled = false;
};

}  // namespace

extern "C" binder_exception_t createEffect(const AudioUuid* uuid,
                                           std::shared_ptr<IEffect>* instanceSpp) {
    if (!uuid || *uuid != kZnrAidlUuid) {
        return EX_ILLEGAL_ARGUMENT;
    }
    if (!instanceSpp) {
        return EX_ILLEGAL_ARGUMENT;
    }
    *instanceSpp = ndk::SharedRefBase::make<SonyZnrEffect>(*uuid);
    LOG(INFO) << __func__ << ": created SonyZnrEffect " << instanceSpp->get();
    return EX_NONE;
}

extern "C" binder_exception_t queryEffect(const AudioUuid* uuid, Descriptor* _aidl_return) {
    if (!uuid || !_aidl_return || *uuid != kZnrAidlUuid) {
        return EX_ILLEGAL_ARGUMENT;
    }
    *_aidl_return = makeZnrDescriptor();
    return EX_NONE;
}
