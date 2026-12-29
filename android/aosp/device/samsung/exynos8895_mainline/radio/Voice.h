// IRadioVoice: VoLTE calls through imsd.py, the CP's own calls through shannond.py.
#pragma once
#include <aidl/android/hardware/radio/voice/BnRadioVoice.h>
#include <libminradio/GuaranteedCallback.h>
#include <libminradio/RadioSlotBase.h>

namespace radio8895 {

namespace av = ::aidl::android::hardware::radio::voice;

class Voice : public android::hardware::radio::minimal::RadioSlotBase, public av::BnRadioVoice {
  public:
    using RadioSlotBase::RadioSlotBase;
    void callsChanged();
    using S = ::ndk::ScopedAStatus;

    S acceptCall(int32_t serial) override;
    S cancelPendingUssd(int32_t serial) override;
    S conference(int32_t serial) override;
    S dial(int32_t serial, const av::Dial& info) override;
    S emergencyDial(int32_t serial, const av::Dial& info, int32_t categories,
                    const std::vector<std::string>& urns, av::EmergencyCallRouting routing,
                    bool knownIntent, bool testing) override;
    S exitEmergencyCallbackMode(int32_t serial) override;
    S explicitCallTransfer(int32_t serial) override;
    S getCallForwardStatus(int32_t serial, const av::CallForwardInfo& info) override;
    S getCallWaiting(int32_t serial, int32_t serviceClass) override;
    S getClip(int32_t serial) override;
    S getClir(int32_t serial) override;
    S getCurrentCalls(int32_t serial) override;
    S getLastCallFailCause(int32_t serial) override;
    S getMute(int32_t serial) override;
    S getPreferredVoicePrivacy(int32_t serial) override;
    S getTtyMode(int32_t serial) override;
    S handleStkCallSetupRequestFromSim(int32_t serial, bool accept) override;
    S hangup(int32_t serial, int32_t index) override;
    S hangupForegroundResumeBackground(int32_t serial) override;
    S hangupWaitingOrBackground(int32_t serial) override;
    S isVoNrEnabled(int32_t serial) override;
    S rejectCall(int32_t serial) override;
    S responseAcknowledgement() override;
    S sendBurstDtmf(int32_t serial, const std::string& dtmf, int32_t on, int32_t off) override;
    S sendCdmaFeatureCode(int32_t serial, const std::string& code) override;
    S sendDtmf(int32_t serial, const std::string& s) override;
    S sendUssd(int32_t serial, const std::string& ussd) override;
    S separateConnection(int32_t serial, int32_t index) override;
    S setCallForward(int32_t serial, const av::CallForwardInfo& info) override;
    S setCallWaiting(int32_t serial, bool enable, int32_t serviceClass) override;
    S setClir(int32_t serial, int32_t status) override;
    S setMute(int32_t serial, bool enable) override;
    S setPreferredVoicePrivacy(int32_t serial, bool enable) override;
    S setResponseFunctions(const std::shared_ptr<av::IRadioVoiceResponse>& r,
                           const std::shared_ptr<av::IRadioVoiceIndication>& i) override;
    S setTtyMode(int32_t serial, av::TtyMode mode) override;
    S setVoNrEnabled(int32_t serial, bool enable) override;
    S startDtmf(int32_t serial, const std::string& s) override;
    S stopDtmf(int32_t serial) override;
    S switchWaitingOrHoldingAndActive(int32_t serial) override;

  private:
    bool hangupAll();
    bool key(const std::string& s);
    android::hardware::radio::minimal::GuaranteedCallback<av::IRadioVoiceIndication,
                                                          av::IRadioVoiceIndicationDefault, true>
            indicate;
    android::hardware::radio::minimal::GuaranteedCallback<av::IRadioVoiceResponse,
                                                          av::IRadioVoiceResponseDefault>
            respond;
    std::atomic<bool> mRinging = false, mUssdOpen = false, mLastWasIms = true;
};

}  // namespace radio8895
