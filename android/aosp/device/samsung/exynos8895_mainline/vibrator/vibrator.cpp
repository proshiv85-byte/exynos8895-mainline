// SPDX-License-Identifier: Apache-2.0
//
// Vibrator HAL for the motor on the MAX77865 (max77865-haptic, an input device
// with force feedback). AOSP's example service only pretends to vibrate.

#define LOG_TAG "vibrator-exynos8895"

#include <aidl/android/hardware/vibrator/BnVibrator.h>
#include <android-base/logging.h>
#include <android-base/unique_fd.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using ndk::ScopedAStatus;

namespace aidl::android::hardware::vibrator {

using Callback = std::shared_ptr<IVibratorCallback>;

static ScopedAStatus unsupported() {
    return ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
}

// The motor runs until it is told to stop: the length is up to the caller
class Motor {
  public:
    bool on(float amplitude) {
        if (!open()) return false;
        mEffect.type = FF_RUMBLE;
        // 0 would be off
        mEffect.u.rumble.strong_magnitude = std::clamp<int>(amplitude * 0xffff, 1, 0xffff);
        if (ioctl(mFd.get(), EVIOCSFF, &mEffect) < 0) {
            PLOG(ERROR) << "cannot set the vibration";
            close();
            return false;
        }
        return play(1);
    }

    void off() {
        if (mFd.ok()) play(0);
    }

  private:
    bool open() {
        if (mFd.ok()) return true;
        std::unique_ptr<DIR, int (*)(DIR*)> dir(opendir("/dev/input"), closedir);
        while (dirent* e = dir ? readdir(dir.get()) : nullptr) {
            if (strncmp(e->d_name, "event", 5)) continue;
            ::android::base::unique_fd fd(
                    ::open((std::string("/dev/input/") + e->d_name).c_str(), O_RDWR | O_CLOEXEC));
            char name[64] = "";
            if (!fd.ok() || ioctl(fd.get(), EVIOCGNAME(sizeof(name) - 1), name) < 0) continue;
            if (strcmp(name, "max77865-haptic")) continue;
            mFd = std::move(fd);
            mEffect = {};
            mEffect.id = -1;        // a new one; the kernel fills it in
            return true;
        }
        LOG(ERROR) << "no vibration motor";
        return false;
    }

    void close() { mFd.reset(); }

    bool play(int value) {
        input_event ev = {};
        ev.type = EV_FF;
        ev.code = mEffect.id;
        ev.value = value;
        if (write(mFd.get(), &ev, sizeof(ev)) == sizeof(ev)) return true;
        PLOG(ERROR) << "cannot " << (value ? "start" : "stop") << " the motor";
        close();                    // which stops it too
        return false;
    }

    ::android::base::unique_fd mFd;
    ff_effect mEffect = {};
};

class Vibrator : public BnVibrator {
  public:
    Vibrator() : mTimer([this] { timer(); }) {}

    ScopedAStatus getCapabilities(int32_t* out) override {
        *out = int32_t{CAP_ON_CALLBACK} | int32_t{CAP_PERFORM_CALLBACK} |
               int32_t{CAP_AMPLITUDE_CONTROL};
        return ScopedAStatus::ok();
    }

    ScopedAStatus on(int32_t ms, const Callback& callback) override {
        if (ms <= 0) return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        return start(ms, 1.0f, callback);
    }

    ScopedAStatus off() override {
        Callback done;
        {
            std::lock_guard lock(mLock);
            done = stop();
        }
        if (done) std::thread([done] { done->onComplete(); }).detach();
        return ScopedAStatus::ok();
    }

    ScopedAStatus setAmplitude(float amplitude) override {
        if (!(amplitude > 0.0f && amplitude <= 1.0f))
            return ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        std::lock_guard lock(mLock);
        if (mRunning && !mMotor.on(amplitude)) return failed();
        return ScopedAStatus::ok();
    }

    // the motor needs some 10 ms to be felt at all
    ScopedAStatus perform(Effect effect, EffectStrength strength, const Callback& callback,
                          int32_t* out) override {
        int32_t ms;
        switch (effect) {
            case Effect::TEXTURE_TICK: ms = 10; break;
            case Effect::TICK: ms = 14; break;
            case Effect::CLICK: ms = 20; break;
            case Effect::HEAVY_CLICK: ms = 30; break;
            default: return unsupported();
        }
        float amplitude;
        switch (strength) {
            case EffectStrength::LIGHT: amplitude = 0.5f; break;
            case EffectStrength::MEDIUM: amplitude = 0.75f; break;
            case EffectStrength::STRONG: amplitude = 1.0f; break;
            default: return unsupported();
        }
        *out = ms;
        return start(ms, amplitude, callback);
    }

    ScopedAStatus getSupportedEffects(std::vector<Effect>* out) override {
        *out = {Effect::CLICK, Effect::TICK, Effect::HEAVY_CLICK, Effect::TEXTURE_TICK};
        return ScopedAStatus::ok();
    }

    // none of the rest is among the capabilities
    ScopedAStatus setExternalControl(bool) override { return unsupported(); }
    ScopedAStatus getCompositionDelayMax(int32_t*) override { return unsupported(); }
    ScopedAStatus getCompositionSizeMax(int32_t*) override { return unsupported(); }
    ScopedAStatus getSupportedPrimitives(std::vector<CompositePrimitive>* out) override {
        out->clear();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getPrimitiveDuration(CompositePrimitive, int32_t*) override { return unsupported(); }
    ScopedAStatus compose(const std::vector<CompositeEffect>&, const Callback&) override { return unsupported(); }
    ScopedAStatus getSupportedAlwaysOnEffects(std::vector<Effect>*) override { return unsupported(); }
    ScopedAStatus alwaysOnEnable(int32_t, Effect, EffectStrength) override { return unsupported(); }
    ScopedAStatus alwaysOnDisable(int32_t) override { return unsupported(); }
    ScopedAStatus getResonantFrequency(float*) override { return unsupported(); }
    ScopedAStatus getQFactor(float*) override { return unsupported(); }
    ScopedAStatus getFrequencyResolution(float*) override { return unsupported(); }
    ScopedAStatus getFrequencyMinimum(float*) override { return unsupported(); }
    ScopedAStatus getBandwidthAmplitudeMap(std::vector<float>*) override { return unsupported(); }
    ScopedAStatus getPwlePrimitiveDurationMax(int32_t*) override { return unsupported(); }
    ScopedAStatus getPwleCompositionSizeMax(int32_t*) override { return unsupported(); }
    ScopedAStatus getSupportedBraking(std::vector<Braking>*) override { return unsupported(); }
    ScopedAStatus composePwle(const std::vector<PrimitivePwle>&, const Callback&) override { return unsupported(); }
    ScopedAStatus performVendorEffect(const VendorEffect&, const Callback&) override { return unsupported(); }
    ScopedAStatus getFrequencyToOutputAccelerationMap(std::vector<FrequencyAccelerationMapEntry>*) override { return unsupported(); }
    ScopedAStatus getPwleV2PrimitiveDurationMaxMillis(int32_t*) override { return unsupported(); }
    ScopedAStatus getPwleV2CompositionSizeMax(int32_t*) override { return unsupported(); }
    ScopedAStatus getPwleV2PrimitiveDurationMinMillis(int32_t*) override { return unsupported(); }
    ScopedAStatus composePwleV2(const CompositePwleV2&, const Callback&) override { return unsupported(); }

  private:
    static ScopedAStatus failed() { return ScopedAStatus::fromServiceSpecificError(EIO); }

    ScopedAStatus start(int32_t ms, float amplitude, const Callback& callback) {
        Callback old;
        bool ok;
        {
            std::lock_guard lock(mLock);
            old = std::move(mCallback);
            mCallback = nullptr;
            ok = mRunning = mMotor.on(amplitude);
            if (ok) {
                mCallback = callback;
                mEnd = Clock::now() + std::chrono::milliseconds(ms);
            }
        }
        mWake.notify_one();
        if (old) std::thread([old] { old->onComplete(); }).detach();
        return ok ? ScopedAStatus::ok() : failed();
    }

    // with the lock held; returns whom to tell
    Callback stop() {
        if (mRunning) mMotor.off();
        mRunning = false;
        return std::exchange(mCallback, nullptr);
    }

    void timer() {
        std::unique_lock lock(mLock);
        for (;;) {
            if (!mRunning) {
                mWake.wait(lock);
            } else if (Clock::now() < mEnd) {
                mWake.wait_until(lock, Clock::time_point(mEnd));
            } else {
                Callback done = stop();
                lock.unlock();
                if (done) done->onComplete();
                lock.lock();
            }
        }
    }

    std::mutex mLock;
    std::condition_variable mWake;
    Motor mMotor;
    bool mRunning = false;
    Clock::time_point mEnd;
    Callback mCallback;
    std::thread mTimer;     // last: it uses the others
};

}  // namespace aidl::android::hardware::vibrator

int main() {
    using aidl::android::hardware::vibrator::Vibrator;

    ABinderProcess_setThreadPoolMaxThreadCount(1);
    ABinderProcess_startThreadPool();
    auto vibrator = ndk::SharedRefBase::make<Vibrator>();
    const std::string name = std::string(Vibrator::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(vibrator->asBinder().get(), name.c_str()), STATUS_OK);
    ABinderProcess_joinThreadPool();
    return 1;
}
