#define RADIO_MODULE "Voice"
#include "Voice.h"

#include <android-base/logging.h>
#include <libminradio/debug.h>
#include <libminradio/response.h>

#include <thread>

#include "Link.h"

namespace radio8895 {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using namespace ::android::hardware::radio::minimal;
using S = ::ndk::ScopedAStatus;
constexpr auto ok = &S::ok;
constexpr auto UNSOL = RadioIndicationType::UNSOLICITED;

static auto result(int32_t serial, bool good, RadioError e = RadioError::GENERIC_FAILURE) {
    return good ? noError(serial) : errorResponse(serial, e);
}

void Voice::callsChanged() {
    if (!respond) return;
    bool ringing = false;
    for (auto& c : calls()) ringing |= c.state == "incoming";
    indicate()->callStateChanged(UNSOL);
    if (ringing && !mRinging.exchange(true)) indicate()->callRing(UNSOL, true, {});
    if (!ringing) mRinging = false;
}

S Voice::getCurrentCalls(int32_t serial) {
    std::vector<av::Call> out;
    int32_t index = 1;
    for (auto& c : calls()) {
        av::Call a;
        a.state = c.state == "connected"  ? av::Call::STATE_ACTIVE
                  : c.state == "held"     ? av::Call::STATE_HOLDING
                  : c.state == "alerting" ? av::Call::STATE_ALERTING
                  : c.state == "incoming" ? av::Call::STATE_INCOMING
                  : c.state == "waiting"  ? av::Call::STATE_WAITING
                                          : av::Call::STATE_DIALING;
        a.index = index++;
        a.toa = c.number.starts_with("+") ? 145 : 129;
        a.isMT = !c.out;
        a.isVoice = true;
        a.number = c.number;
        a.numberPresentation = c.number.empty() ? av::Call::PRESENTATION_UNKNOWN
                                                : av::Call::PRESENTATION_ALLOWED;
        a.namePresentation = av::Call::PRESENTATION_UNKNOWN;
        out.push_back(a);
    }
    respond()->getCurrentCallsResponse(noError(serial), out);
    return ok();
}

S Voice::dial(int32_t serial, const av::Dial& info) {
    LOG_CALL;
    // Only VoLTE has sound (the CP's calls need the ABOX voice path): better no call than a silent one
    const bool good = imsStatus().registered && !failed(ims("dial " + info.address));
    if (!good) LOG(ERROR) << "dial: not registered for VoLTE, or busy";
    mLastWasIms = true;
    respond()->dialResponse(result(serial, good, RadioError::NETWORK_NOT_READY));
    return ok();
}

S Voice::emergencyDial(int32_t serial, const av::Dial& info, int32_t, const std::vector<std::string>&,
                       av::EmergencyCallRouting, bool, bool) {
    LOG_CALL;
    // through the CP: imsd has no emergency calls. WITHOUT SOUND on this kernel, but it goes out
    mLastWasIms = false;
    std::thread([this, serial, number = info.address] {
        const auto a = modem("dial " + number, 40);
        respond()->emergencyDialResponse(result(serial, a.find("OK") != std::string::npos));
    }).detach();
    return ok();
}

S Voice::acceptCall(int32_t serial) {
    LOG_CALL;
    auto st = imsStatus();
    if (st.call && st.call->state == "incoming") {
        respond()->acceptCallResponse(result(serial, !failed(ims("answer"))));
        return ok();
    }
    std::thread([this, serial] {
        respond()->acceptCallResponse(
                result(serial, modem("answer", 40).find("OK") != std::string::npos));
    }).detach();
    return ok();
}

bool Voice::hangupAll() {
    bool good = false;
    for (auto& c : calls()) {
        mLastWasIms = c.volte;
        good |= c.volte ? !failed(ims("hangup"))
                        : modem("hangup", 20).find("OK") != std::string::npos;
        if (!c.volte) break;  // AT+CHUP ends all of the CP's
    }
    return good;
}

S Voice::hangup(int32_t serial, int32_t) {
    LOG_CALL;
    std::thread([this, serial] {
        respond()->hangupConnectionResponse(result(serial, hangupAll(), RadioError::INVALID_CALL_ID));
    }).detach();
    return ok();
}

S Voice::hangupForegroundResumeBackground(int32_t serial) {
    LOG_CALL;
    std::thread([this, serial] {
        respond()->hangupForegroundResumeBackgroundResponse(result(serial, hangupAll()));
    }).detach();
    return ok();
}

S Voice::hangupWaitingOrBackground(int32_t serial) {
    LOG_CALL;
    std::thread([this, serial] {
        respond()->hangupWaitingOrBackgroundResponse(result(serial, hangupAll()));
    }).detach();
    return ok();
}

S Voice::rejectCall(int32_t serial) {
    LOG_CALL;
    std::thread([this, serial] {
        respond()->rejectCallResponse(result(serial, hangupAll()));
    }).detach();
    return ok();
}

S Voice::getLastCallFailCause(int32_t serial) {
    LOG_CALL;
    using C = av::LastCallFailCause;
    av::LastCallFailCauseInfo info;
    info.causeCode = C::NORMAL;
    if (mLastWasIms) {
        const auto a = ims("cause");
        info.vendorCause = "SIP " + a;
        switch (atoi(a.c_str())) {
            case 0: case 487: break;
            case 486: case 600: info.causeCode = C::BUSY; break;
            case 404: case 484: case 604: info.causeCode = C::UNOBTAINABLE_NUMBER; break;
            case 403: case 603: info.causeCode = C::CALL_REJECTED; break;
            case 408: case 480: info.causeCode = C::NO_USER_RESPONDING; break;
            default: info.causeCode = C::TEMPORARY_FAILURE;
        }
    }
    respond()->getLastCallFailCauseResponse(noError(serial), info);
    return ok();
}

bool Voice::key(const std::string& s) {
    if (imsStatus().call) return !failed(ims("dtmf " + s));
    return modem("at AT+VTS=" + s).find("OK") != std::string::npos;
}

S Voice::sendDtmf(int32_t serial, const std::string& s) {
    respond()->sendDtmfResponse(result(serial, key(s)));
    return ok();
}

// a press has a fixed length: sent at its start
S Voice::startDtmf(int32_t serial, const std::string& s) {
    respond()->startDtmfResponse(result(serial, key(s)));
    return ok();
}

S Voice::stopDtmf(int32_t serial) {
    respond()->stopDtmfResponse(noError(serial));
    return ok();
}

static std::string fromHex(const std::string& h) {
    std::string out;
    for (size_t i = 0; i + 1 < h.size(); i += 2) out += (char)strtol(h.substr(i, 2).c_str(), 0, 16);
    return out;
}

S Voice::sendUssd(int32_t serial, const std::string& ussd) {
    LOG_CALL;
    std::thread([this, serial, ussd] {
        const auto w = split(modem((mUssdOpen ? "ussd reply " : "ussd new ") + ussd, 65));
        const bool good = w.size() >= 2 && isdigit(w[0][0]);
        respond()->sendUssdResponse(result(serial, good, RadioError::NETWORK_REJECT));
        if (!good) {
            mUssdOpen = false;
            return;
        }
        // as +CUSD: 1 wants an answer
        mUssdOpen = w[0] == "1";
        indicate()->onUssd(UNSOL, mUssdOpen ? av::UssdModeType::REQUEST : av::UssdModeType::NOTIFY,
                           w[1] == "-" ? "" : fromHex(w[1]));
    }).detach();
    return ok();
}

S Voice::cancelPendingUssd(int32_t serial) {
    modem("ussd cancel");
    mUssdOpen = false;
    respond()->cancelPendingUssdResponse(noError(serial));
    return ok();
}

// Android mutes the recording itself
S Voice::setMute(int32_t serial, bool) {
    respond()->setMuteResponse(noError(serial));
    return ok();
}

S Voice::getMute(int32_t serial) {
    respond()->getMuteResponse(noError(serial), false);
    return ok();
}

S Voice::getClip(int32_t serial) {
    respond()->getClipResponse(noError(serial), av::ClipStatus::CLIP_PROVISIONED);
    return ok();
}

S Voice::getTtyMode(int32_t serial) {
    respond()->getTtyModeResponse(noError(serial), av::TtyMode::OFF);
    return ok();
}

S Voice::setTtyMode(int32_t serial, av::TtyMode mode) {
    respond()->setTtyModeResponse(mode == av::TtyMode::OFF ? noError(serial) : notSupported(serial));
    return ok();
}

S Voice::exitEmergencyCallbackMode(int32_t serial) {
    respond()->exitEmergencyCallbackModeResponse(noError(serial));
    return ok();
}

S Voice::isVoNrEnabled(int32_t serial) {
    respond()->isVoNrEnabledResponse(noError(serial), false);
    return ok();
}

S Voice::responseAcknowledgement() {
    return ok();
}

S Voice::setResponseFunctions(const std::shared_ptr<av::IRadioVoiceResponse>& r,
                              const std::shared_ptr<av::IRadioVoiceIndication>& i) {
    respond = r;
    indicate = i;
    setResponseFunctionsBase();
    return ok();
}

#define NOT_SUPPORTED(name, args, ...)                             \
    S Voice::name args {                                           \
        LOG_NOT_SUPPORTED;                                         \
        respond()->name##Response(notSupported(serial) __VA_ARGS__); \
        return ok();                                               \
    }
NOT_SUPPORTED(conference, (int32_t serial))
NOT_SUPPORTED(explicitCallTransfer, (int32_t serial))
NOT_SUPPORTED(getCallForwardStatus, (int32_t serial, const av::CallForwardInfo&), , {})
NOT_SUPPORTED(getCallWaiting, (int32_t serial, int32_t), , false, 0)
NOT_SUPPORTED(getClir, (int32_t serial), , 0, 0)
NOT_SUPPORTED(getPreferredVoicePrivacy, (int32_t serial), , false)
NOT_SUPPORTED(handleStkCallSetupRequestFromSim, (int32_t serial, bool))
NOT_SUPPORTED(sendBurstDtmf, (int32_t serial, const std::string&, int32_t, int32_t))
NOT_SUPPORTED(sendCdmaFeatureCode, (int32_t serial, const std::string&))
NOT_SUPPORTED(separateConnection, (int32_t serial, int32_t))
NOT_SUPPORTED(setCallForward, (int32_t serial, const av::CallForwardInfo&))
NOT_SUPPORTED(setCallWaiting, (int32_t serial, bool, int32_t))
NOT_SUPPORTED(setClir, (int32_t serial, int32_t))
NOT_SUPPORTED(setPreferredVoicePrivacy, (int32_t serial, bool))
NOT_SUPPORTED(setVoNrEnabled, (int32_t serial, bool))
NOT_SUPPORTED(switchWaitingOrHoldingAndActive, (int32_t serial))

}  // namespace radio8895
