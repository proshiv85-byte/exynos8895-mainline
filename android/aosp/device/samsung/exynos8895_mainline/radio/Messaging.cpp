#define RADIO_MODULE "Messaging"
#include "Messaging.h"

#include <android-base/logging.h>
#include <libminradio/debug.h>
#include <libminradio/response.h>
#include <time.h>

#include <sstream>
#include <thread>

#include "Link.h"

namespace radio8895 {

using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using namespace ::android::hardware::radio::minimal;
using S = ::ndk::ScopedAStatus;
constexpr auto ok = &S::ok;

void Messaging::deliver() {
    if (!respond) return;
    std::lock_guard l(mLock);
    // an answer that never comes (Android's phone process died) must not hold up the rest
    if (!mDelivering.empty() && time(nullptr) - mDeliveredAt < 60) return;
    std::istringstream in(modem("sms list"));  // "<id> <SMSC and TPDU in hex>"
    for (std::string line; std::getline(in, line);) {
        auto w = split(line);
        if (w.size() != 2 || w[0].find_first_not_of("0123456789") != std::string::npos) continue;
        std::vector<uint8_t> pdu;
        for (size_t i = 0; i + 1 < w[1].size(); i += 2)
            pdu.push_back(strtol(w[1].substr(i, 2).c_str(), nullptr, 16));
        mDelivering = w[0];
        mDeliveredAt = time(nullptr);
        // TP-MTI after the SMSC: 2 is the report of a text that was sent
        const size_t first = pdu.empty() ? 0 : pdu[0] + 1;
        if (first < pdu.size() && (pdu[first] & 3) == 2)
            indicate()->newSmsStatusReport(RadioIndicationType::UNSOLICITED, pdu);
        else
            indicate()->newSms(RadioIndicationType::UNSOLICITED, pdu);
        return;
    }
    mDelivering.clear();
}

void Messaging::acknowledged(bool success) {
    {
        std::lock_guard l(mLock);
        if (success && !mDelivering.empty()) modem("sms delete " + mDelivering);
        if (success) mDelivering.clear();
        // else: kept, and offered again after a minute
    }
    if (success) deliver();
}

void Messaging::onUpdatedResponseFunctions() {
    {
        std::lock_guard l(mLock);
        mDelivering.clear();
    }
    std::thread([this] {
        sleep(10);  // the framework listens a little later
        deliver();
    }).detach();
}

S Messaging::acknowledgeLastIncomingGsmSms(int32_t serial, bool success, am::SmsAcknowledgeFailCause) {
    LOG_CALL << success;
    respond()->acknowledgeLastIncomingGsmSmsResponse(noError(serial));
    std::thread([this, success] { acknowledged(success); }).detach();
    return ok();
}

S Messaging::acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success, const std::string&) {
    respond()->acknowledgeIncomingGsmSmsWithPduResponse(noError(serial));
    std::thread([this, success] { acknowledged(success); }).detach();
    return ok();
}

std::pair<bool, am::SendSmsResult> Messaging::send(const am::GsmSmsMessage& m) {
    // no SMSC: shannond takes the SIM's
    const auto w = split(modem("sms send " + (m.smscPdu.empty() ? "00" : m.smscPdu) + m.pdu, 150));
    am::SendSmsResult r;
    if (w.size() >= 1 && w[0] == "ok") {
        r.messageRef = w.size() > 1 ? atoi(w[1].c_str()) : 0;
        return {true, r};
    }
    LOG(ERROR) << "text not sent";
    return {false, r};
}

S Messaging::sendSms(int32_t serial, const am::GsmSmsMessage& message) {
    LOG_CALL;
    std::thread([this, serial, message] {
        auto [good, r] = send(message);
        respond()->sendSmsResponse(
                good ? noError(serial) : errorResponse(serial, RadioError::NETWORK_REJECT), r);
    }).detach();
    return ok();
}

S Messaging::sendSmsExpectMore(int32_t serial, const am::GsmSmsMessage& message) {
    LOG_CALL;
    std::thread([this, serial, message] {
        auto [good, r] = send(message);
        respond()->sendSmsExpectMoreResponse(
                good ? noError(serial) : errorResponse(serial, RadioError::NETWORK_REJECT), r);
    }).detach();
    return ok();
}

S Messaging::reportSmsMemoryStatus(int32_t serial, bool) {
    respond()->reportSmsMemoryStatusResponse(noError(serial));
    return ok();
}

S Messaging::setGsmBroadcastActivation(int32_t serial, bool) {
    respond()->setGsmBroadcastActivationResponse(noError(serial));
    return ok();
}

S Messaging::setGsmBroadcastConfig(int32_t serial, const std::vector<am::GsmBroadcastSmsConfigInfo>&) {
    respond()->setGsmBroadcastConfigResponse(noError(serial));
    return ok();
}

S Messaging::responseAcknowledgement() {
    return ok();
}

S Messaging::setResponseFunctions(const std::shared_ptr<am::IRadioMessagingResponse>& r,
                                  const std::shared_ptr<am::IRadioMessagingIndication>& i) {
    respond = r;
    indicate = i;
    setResponseFunctionsBase();
    return ok();
}

#define NOT_SUPPORTED(name, args, ...)                             \
    S Messaging::name args {                                       \
        LOG_NOT_SUPPORTED;                                         \
        respond()->name##Response(notSupported(serial) __VA_ARGS__); \
        return ok();                                               \
    }
NOT_SUPPORTED(acknowledgeLastIncomingCdmaSms, (int32_t serial, const am::CdmaSmsAck&))
NOT_SUPPORTED(deleteSmsOnRuim, (int32_t serial, int32_t))
NOT_SUPPORTED(deleteSmsOnSim, (int32_t serial, int32_t))
NOT_SUPPORTED(getCdmaBroadcastConfig, (int32_t serial), , {})
NOT_SUPPORTED(getGsmBroadcastConfig, (int32_t serial), , {})
NOT_SUPPORTED(getSmscAddress, (int32_t serial), , "")
NOT_SUPPORTED(sendCdmaSms, (int32_t serial, const am::CdmaSmsMessage&), , {})
NOT_SUPPORTED(sendCdmaSmsExpectMore, (int32_t serial, const am::CdmaSmsMessage&), , {})
NOT_SUPPORTED(sendImsSms, (int32_t serial, const am::ImsSmsMessage&), , {})
NOT_SUPPORTED(setCdmaBroadcastActivation, (int32_t serial, bool))
NOT_SUPPORTED(setCdmaBroadcastConfig,
              (int32_t serial, const std::vector<am::CdmaBroadcastSmsConfigInfo>&))
NOT_SUPPORTED(setSmscAddress, (int32_t serial, const std::string&))
NOT_SUPPORTED(writeSmsToRuim, (int32_t serial, const am::CdmaSmsWriteArgs&), , 0)
NOT_SUPPORTED(writeSmsToSim, (int32_t serial, const am::SmsWriteArgs&), , 0)

}  // namespace radio8895
