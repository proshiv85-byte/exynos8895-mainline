// IRadioMessaging: texts through shannond.py, which keeps received ones until Android has them.
#pragma once
#include <aidl/android/hardware/radio/messaging/BnRadioMessaging.h>
#include <libminradio/GuaranteedCallback.h>
#include <libminradio/RadioSlotBase.h>

#include <mutex>

namespace radio8895 {

namespace am = ::aidl::android::hardware::radio::messaging;

class Messaging : public android::hardware::radio::minimal::RadioSlotBase,
                  public am::BnRadioMessaging {
  public:
    using RadioSlotBase::RadioSlotBase;
    void deliver();  // the oldest stored text, if Android isn't busy with one
    using S = ::ndk::ScopedAStatus;

    S acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success, const std::string& pdu) override;
    S acknowledgeLastIncomingCdmaSms(int32_t serial, const am::CdmaSmsAck& ack) override;
    S acknowledgeLastIncomingGsmSms(int32_t serial, bool success,
                                    am::SmsAcknowledgeFailCause cause) override;
    S deleteSmsOnRuim(int32_t serial, int32_t index) override;
    S deleteSmsOnSim(int32_t serial, int32_t index) override;
    S getCdmaBroadcastConfig(int32_t serial) override;
    S getGsmBroadcastConfig(int32_t serial) override;
    S getSmscAddress(int32_t serial) override;
    S reportSmsMemoryStatus(int32_t serial, bool available) override;
    S responseAcknowledgement() override;
    S sendCdmaSms(int32_t serial, const am::CdmaSmsMessage& sms) override;
    S sendCdmaSmsExpectMore(int32_t serial, const am::CdmaSmsMessage& sms) override;
    S sendImsSms(int32_t serial, const am::ImsSmsMessage& message) override;
    S sendSms(int32_t serial, const am::GsmSmsMessage& message) override;
    S sendSmsExpectMore(int32_t serial, const am::GsmSmsMessage& message) override;
    S setCdmaBroadcastActivation(int32_t serial, bool activate) override;
    S setCdmaBroadcastConfig(int32_t serial,
                             const std::vector<am::CdmaBroadcastSmsConfigInfo>& c) override;
    S setGsmBroadcastActivation(int32_t serial, bool activate) override;
    S setGsmBroadcastConfig(int32_t serial,
                            const std::vector<am::GsmBroadcastSmsConfigInfo>& c) override;
    S setResponseFunctions(const std::shared_ptr<am::IRadioMessagingResponse>& r,
                           const std::shared_ptr<am::IRadioMessagingIndication>& i) override;
    S setSmscAddress(int32_t serial, const std::string& smsc) override;
    S writeSmsToRuim(int32_t serial, const am::CdmaSmsWriteArgs& sms) override;
    S writeSmsToSim(int32_t serial, const am::SmsWriteArgs& sms) override;

  private:
    void onUpdatedResponseFunctions() override;
    void acknowledged(bool success);
    std::pair<bool, am::SendSmsResult> send(const am::GsmSmsMessage& message);
    android::hardware::radio::minimal::GuaranteedCallback<
            am::IRadioMessagingIndication, am::IRadioMessagingIndicationDefault, true>
            indicate;
    android::hardware::radio::minimal::GuaranteedCallback<am::IRadioMessagingResponse,
                                                          am::IRadioMessagingResponseDefault>
            respond;
    std::mutex mLock;
    std::string mDelivering;  // shannond's id
    int64_t mDeliveredAt = 0;
};

}  // namespace radio8895
