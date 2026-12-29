// Android's radio service for the Shannon modem: a bridge to shannond.py (modem: SIM,
// network, texts, data) and imsd.py (VoLTE), the same daemons as on Linux. What isn't
// here comes from AOSP's minradio library.
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <libminradio/config/RadioConfig.h>
#include <libminradio/data/RadioData.h>
#include <libminradio/debug.h>
#include <libminradio/modem/RadioModem.h>
#include <libminradio/network/RadioNetwork.h>
#include <libminradio/network/structs.h>
#include <libminradio/response.h>
#include <libminradio/sim/RadioSim.h>

#include <thread>

#include "Link.h"
#include "Messaging.h"
#include "Voice.h"

#define RADIO_MODULE "Radio8895"

namespace radio8895 {

using namespace ::android::hardware::radio;
using ::android::hardware::radio::minimal::errorResponse;
using ::android::hardware::radio::minimal::noError;
using ::aidl::android::hardware::radio::RadioConst;
using ::aidl::android::hardware::radio::RadioError;
using ::aidl::android::hardware::radio::RadioIndicationType;
using ::aidl::android::hardware::radio::RadioTechnology;
using S = ::ndk::ScopedAStatus;
namespace ad = ::aidl::android::hardware::radio::data;
namespace an = ::aidl::android::hardware::radio::network;
namespace as = ::aidl::android::hardware::radio::sim;
namespace ac = ::aidl::android::hardware::radio::config;
namespace ao = ::aidl::android::hardware::radio::modem;
constexpr auto ok = &S::ok;
constexpr auto UNSOL = RadioIndicationType::UNSOLICITED;
constexpr char USIM_AID[] = "A0000000871002F230FF018907020000";

static int hexInt(const std::string& s) { return strtol(s.c_str(), nullptr, 16); }

static bool simPresent() {
    // "sim 0x82 phone ...": 0x80 none, 0x82 and 0x83 ready
    const auto w = split(modem("status"));
    return w.size() > 1 && (w[1] == "0x82" || w[1] == "0x83");
}

static std::string iccid() {
    const auto w = split(modem("sim b0 2fe2 3f00 0 0 a"));
    std::string out;
    if (w.size() == 2 && w[0] == "9000")
        for (size_t i = 0; i + 1 < w[1].size(); i += 2) (out += w[1][i + 1]) += w[1][i];
    while (!out.empty() && toupper(out.back()) == 'F') out.pop_back();
    return out;
}

// ------------------------------------------------------------ SIM
// The description of a file as 3GPP TS 31.102 cards give it (FCP) in the 15 bytes of
// TS 51.011 9.2.1, which Android wants
static std::string fcpToGsm(const std::string& h) {
    if (h.size() < 4 || strncasecmp(h.c_str(), "62", 2)) return h;
    unsigned type = 0, record = 0, count = 0, size = 0, id = 0;
    auto at = [&](size_t i) { return i * 2 + 1 < h.size() ? (unsigned)hexInt(h.substr(i * 2, 2)) : 0; };
    for (size_t i = 2; i + 1 < h.size() / 2; i += 2 + at(i + 1)) {
        const size_t v = i + 2;
        if (at(i) == 0x82) {
            type = at(v) & 7;
            if (at(i + 1) >= 5) record = at(v + 2) << 8 | at(v + 3), count = at(v + 4);
        } else if (at(i) == 0x83) {
            id = at(v) << 8 | at(v + 1);
        } else if (at(i) == 0x80) {
            size = at(v) << 8 | at(v + 1);
        }
    }
    if (count) size = record * count;
    char out[31];
    // structure: 0 transparent, 1 linear fixed, 3 cyclic (2 and 6 in the FCP)
    snprintf(out, sizeof(out), "0000%04X%04X04000000000%d02%02X%02X", size & 0xffff, id & 0xffff,
             0, type == 2 ? 1 : type == 6 ? 3 : 0, record & 0xff);
    return out;
}

class Sim : public minimal::RadioSim {
  public:
    using minimal::RadioSim::RadioSim;
    void changed() {
        if (respond) indicate()->simStatusChanged(UNSOL);
    }

  protected:
    S getIccCardStatus(int32_t serial) override {
        as::CardStatus c;
        const bool present = simPresent();
        c.cardState = present ? as::CardStatus::STATE_PRESENT : as::CardStatus::STATE_ABSENT;
        c.universalPinState = as::PinState::DISABLED;
        c.gsmUmtsSubscriptionAppIndex = present ? 0 : -1;
        c.cdmaSubscriptionAppIndex = c.imsSubscriptionAppIndex = -1;
        if (present) {
            as::AppStatus a;
            a.appType = as::AppStatus::APP_TYPE_USIM;
            a.appState = as::AppStatus::APP_STATE_READY;
            a.persoSubstate = as::PersoSubstate::READY;
            a.aidPtr = USIM_AID;
            a.pin1 = a.pin2 = as::PinState::DISABLED;
            c.applications = {a};
            c.iccid = iccid();
        }
        respond()->getIccCardStatusResponse(noError(serial), c);
        return ok();
    }
    S getImsiForApp(int32_t serial, const std::string&) override {
        // Android asks once; right after the start shannond doesn't know it yet
        std::thread([this, serial] {
            std::string imsi;
            for (int i = 0; i < 30; i++) {
                imsi = modem("imsi");
                if (!imsi.empty() && isdigit(imsi[0])) break;
                usleep(500000);
            }
            const bool good = !imsi.empty() && isdigit(imsi[0]);
            respond()->getImsiForAppResponse(
                    good ? noError(serial) : errorResponse(serial, RadioError::SIM_ERR),
                    good ? imsi : "");
        }).detach();
        return ok();
    }
    S iccIoForApp(int32_t serial, const as::IccIo& io) override {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "sim %x %x ", io.command, io.fileId);
        std::string line = cmd + (io.path.empty() ? "-" : io.path);
        snprintf(cmd, sizeof(cmd), " %x %x %x", io.p1 & 255, io.p2 & 255, io.p3 & 255);
        line += cmd + (io.data.empty() ? "" : " " + io.data);
        const auto w = split(modem(line));
        if (w.empty() || w[0].size() != 4 || failed(w[0])) {
            respond()->iccIoForAppResponse(errorResponse(serial, RadioError::SIM_ERR), {});
            return ok();
        }
        as::IccIoResult r;
        r.sw1 = hexInt(w[0].substr(0, 2));
        r.sw2 = hexInt(w[0].substr(2));
        r.simResponse = w.size() < 2 ? "" : io.command == 0xc0 ? fcpToGsm(w[1]) : w[1];
        respond()->iccIoForAppResponse(noError(serial), r);
        return ok();
    }
};

// ------------------------------------------------------------ network
struct Registration {
    int voice = 0, data = 0;
    bool lte = false;
    std::string plmn;
    int area = 0, cell = 0;
};

static Registration registration() {
    Registration r;
    const auto w = split(modem("reg"));  // <voice> <data> <access> <network> <area> <cell>
    if (w.size() != 6) return r;
    r.voice = atoi(w[0].c_str());
    r.data = atoi(w[1].c_str());
    r.lte = w[2] == "lte";
    if (w[3] != "-") r.plmn = w[3];
    if (w[4] != "-") r.area = hexInt(w[4]), r.cell = hexInt(w[5]);
    return r;
}

static an::RegState regState(int st) {
    return st == 2   ? an::RegState::REG_HOME
           : st == 6 ? an::RegState::REG_ROAMING
           : st == 4 ? an::RegState::REG_DENIED
                     : an::RegState::NOT_REG_MT_SEARCHING_OP;
}

class Network : public minimal::RadioNetwork {
  public:
    using minimal::RadioNetwork::RadioNetwork;
    void changed() {
        if (respond) indicate()->networkStateChanged(UNSOL);
    }
    void signalChanged() {
        if (respond) indicate()->currentSignalStrength(UNSOL, strength());
    }

  protected:
    static an::SignalStrength strength() {
        auto s = minimal::structs::makeSignalStrength();
        const auto a = modem("signal");  // percent, from -120 to -80 dBm on LTE
        if (!a.empty() && isdigit(a[0])) {
            s.lte.rsrp = 120 - atoi(a.c_str()) * 40 / 100;
            s.lte.signalStrength = std::clamp(atoi(a.c_str()) * 31 / 100, 0, 31);
        }
        return s;
    }
    static an::RegStateResult state(bool voice) {
        const auto r = registration();
        an::RegStateResult s;
        s.regState = regState(voice ? r.voice : r.data);
        const bool in = s.regState == an::RegState::REG_HOME || s.regState == an::RegState::REG_ROAMING;
        an::OperatorInfo op;
        op.operatorNumeric = in ? r.plmn : "";
        op.status = in ? an::OperatorInfo::STATUS_CURRENT : an::OperatorInfo::STATUS_UNKNOWN;
        if (in) {
            const auto name = modem("operator");
            op.alphaLong = op.alphaShort = name == "none" || failed(name) ? r.plmn : name;
        }
        const std::string mcc = in ? r.plmn.substr(0, 3) : "";
        const std::string mnc = in && r.plmn.size() > 3 ? r.plmn.substr(3) : "";
        s.registeredPlmn = in ? r.plmn : "";
        constexpr int NA = RadioConst::VALUE_UNAVAILABLE;
        if (r.lte || !in) {
            an::CellIdentityLte c;
            c.mcc = mcc, c.mnc = mnc;
            c.ci = r.cell ? r.cell : NA;
            c.tac = r.area ? r.area : NA;
            c.pci = c.earfcn = c.bandwidth = NA;
            c.operatorNames = op;
            s.cellIdentity = c;
            an::EutranRegistrationInfo e;
            e.lteVopsInfo.isVopsSupported = true;
            s.accessTechnologySpecificInfo = e;
            s.rat = in ? RadioTechnology::LTE : RadioTechnology::UNKNOWN;
        } else {
            an::CellIdentityWcdma c;
            c.mcc = mcc, c.mnc = mnc;
            c.lac = c.cid = c.psc = c.uarfcn = NA;
            c.operatorNames = op;
            s.cellIdentity = c;
            s.rat = RadioTechnology::HSPA;
        }
        return s;
    }
    S getDataRegistrationState(int32_t serial) override {
        respond()->getDataRegistrationStateResponse(noError(serial), state(false));
        return ok();
    }
    S getVoiceRegistrationState(int32_t serial) override {
        respond()->getVoiceRegistrationStateResponse(noError(serial), state(true));
        return ok();
    }
    S getVoiceRadioTechnology(int32_t serial) override {
        respond()->getVoiceRadioTechnologyResponse(noError(serial), state(true).rat);
        return ok();
    }
    S getSignalStrength(int32_t serial) override {
        respond()->getSignalStrengthResponse(noError(serial), strength());
        return ok();
    }
    S setNetworkSelectionModeAutomatic(int32_t serial) override {
        respond()->setNetworkSelectionModeAutomaticResponse(noError(serial));
        return ok();
    }
    S getUsageSetting(int32_t serial) override {
        respond()->getUsageSettingResponse(noError(serial), an::UsageSetting::VOICE_CENTRIC);
        return ok();
    }
    S setUsageSetting(int32_t serial, an::UsageSetting) override {
        respond()->setUsageSettingResponse(noError(serial));
        return ok();
    }
};

// ------------------------------------------------------------ data: one connection, on context 1
// (imsd has context 2 for VoLTE)
class Data : public minimal::RadioData {
  public:
    using minimal::RadioData::RadioData;
    void changed() {
        if (respond && !getDataCallListBase().empty() && !modem("pdp info 1").starts_with("ip "))
            deactivateDataCallBase(1);
    }

  protected:
    static std::string settings(const ad::DataProfileInfo& p) {
        std::string s = percent(p.apn.empty() ? "internet" : p.apn);
        if (!p.user.empty())
            s += " " + percent(p.user) + " " + percent(p.password) +
                 (p.authType == ad::ApnAuthType::NO_PAP_CHAP ? " chap" : " pap");
        return s;
    }
    S setInitialAttachApn(int32_t serial, const std::optional<ad::DataProfileInfo>& p) override {
        if (p) modem("pdp lte 1 " + settings(*p));
        respond()->setInitialAttachApnResponse(noError(serial));
        return ok();
    }
    S setDataAllowed(int32_t serial, bool allow) override {
        modem(std::string("mobiledata ") + (allow ? "on" : "off"));
        respond()->setDataAllowedResponse(noError(serial));
        return ok();
    }
    S setupDataCall(int32_t serial, ::aidl::android::hardware::radio::AccessNetwork,
                    const ad::DataProfileInfo& p, bool, ad::DataRequestReason,
                    const std::vector<ad::LinkAddress>&, const std::vector<std::string>&, int32_t,
                    const std::optional<ad::SliceInfo>&, bool) override {
        LOG_CALL << p.apn;
        std::thread([this, serial, p] {
            ad::SetupDataCallResult r;
            r.suggestedRetryTime = RadioConst::VALUE_UNAVAILABLE_LONG;
            r.cause = ad::DataCallFailCause::ERROR_UNSPECIFIED;
            r.type = ad::PdpProtocolType::IP;
            r.handoverFailureMode = ad::SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY;
            if (!getDataCallListBase().empty()) {
                r.cause = ad::DataCallFailCause::INSUFFICIENT_RESOURCES;
                respond()->setupDataCallResponse(noError(serial), r);
                return;
            }
            modem("mobiledata on");
            std::vector<std::string> w = split(modem("pdp info 1"));
            if (w.empty() || w[0] != "ip") {
                modem("pdp define 1 " + settings(p));
                modem("pdp up 1");
                for (int i = 0; i < 40; i++) {
                    usleep(500000);
                    w = split(modem("pdp info 1"));  // "ip <address> dns <a> <b>", "none", "failed <cause>"
                    if (!w.empty() && (w[0] == "ip" || w[0] == "failed")) break;
                }
            }
            if (w.size() < 4 || w[0] != "ip") {
                LOG(ERROR) << "no data connection" << (w.size() > 1 ? ", cause " + w[1] : "");
                respond()->setupDataCallResponse(noError(serial), r);
                return;
            }
            r.cause = ad::DataCallFailCause::NONE;
            r.cid = 1;
            r.active = ad::SetupDataCallResult::DATA_CONNECTION_STATUS_ACTIVE;
            r.ifname = "rmnet0";
            ad::LinkAddress a;
            a.address = w[1] + "/32";
            a.deprecationTime = a.expirationTime = RadioConst::VALUE_UNAVAILABLE_LONG;
            r.addresses = {a};
            for (size_t i = 3; i < w.size(); i++)
                if (w[i] != "0.0.0.0") r.dnses.push_back(w[i]);
            r.gateways = {"0.0.0.0"};
            r.mtuV4 = 1400;
            setupDataCallBase(r);
            respond()->setupDataCallResponse(noError(serial), r);
        }).detach();
        return ok();
    }
    S deactivateDataCall(int32_t serial, int32_t cid, ad::DataRequestReason) override {
        LOG_CALL << cid;
        modem("pdp down 1");
        deactivateDataCallBase(cid);
        respond()->deactivateDataCallResponse(noError(serial));
        return ok();
    }
};

// ------------------------------------------------------------ modem
class Modem : public minimal::RadioModem {
  public:
    Modem(std::shared_ptr<minimal::SlotContext> c)
        : minimal::RadioModem(c, {RadioTechnology::LTE, RadioTechnology::HSPA, RadioTechnology::UMTS,
                                  RadioTechnology::EDGE, RadioTechnology::GPRS, RadioTechnology::GSM}) {}
    void changed() {
        if (respond) indicate()->radioStateChanged(UNSOL, state());
    }

  protected:
    static ao::RadioState state() {
        const auto a = modem("radio");
        return a == "on"    ? ao::RadioState::ON
               : a == "low" ? ao::RadioState::OFF
                            : ao::RadioState::UNAVAILABLE;
    }
    void onUpdatedResponseFunctions() override {
        indicate()->rilConnected(UNSOL);
        indicate()->radioStateChanged(UNSOL, state());
    }
    S setRadioPower(int32_t serial, bool on, bool, bool) override {
        LOG_CALL << on;
        std::thread([this, serial, on] {
            const bool good = modem(on ? "radio on" : "radio off", 30) == "ok";
            if (on && good) {
                modem("mobiledata on");
                modem("at AT+CFUN=1");
                modem("at AT+COPS=0", 40);
            }
            respond()->setRadioPowerResponse(good ? noError(serial)
                                                  : errorResponse(serial, RadioError::MODEM_ERR));
            changed();
        }).detach();
        return ok();
    }
    S getImei(int32_t serial) override {
        ao::ImeiInfo i;
        i.type = ao::ImeiInfo::ImeiType::PRIMARY;
        i.imei = imei();
        i.svn = "00";
        respond()->getImeiResponse(
                i.imei.empty() ? errorResponse(serial, RadioError::MODEM_ERR) : noError(serial), i);
        return ok();
    }
    S getBasebandVersion(int32_t serial) override {
        std::string v = "Shannon";
        for (auto& w : split(modem("at AT+CGMR")))
            if (w.size() > 8 && isalpha(w[0]) && w.find("AT+") == std::string::npos) v = w;
        respond()->getBasebandVersionResponse(noError(serial), v);
        return ok();
    }
};

class Config : public minimal::RadioConfig {
  protected:
    S getSimSlotsStatus(int32_t serial) override {
        ac::SimSlotStatus s;
        const bool present = simPresent();
        s.cardState = present ? as::CardStatus::STATE_PRESENT : as::CardStatus::STATE_ABSENT;
        ac::SimPortInfo p;
        p.iccId = present ? iccid() : "";
        p.logicalSlotId = 0;
        p.portActive = true;
        s.portInfo = {p};
        respond()->getSimSlotsStatusResponse(noError(serial), {s});
        return ok();
    }
};

static std::vector<std::shared_ptr<ndk::ICInterface>> gServices;

template <typename T>
static void publish(const std::string& name, std::shared_ptr<T> hal) {
    const std::string instance = std::string(T::descriptor) + "/" + name;
    gServices.push_back(hal);
    CHECK_EQ(AServiceManager_addService(hal->asBinder().get(), instance.c_str()), STATUS_OK) << instance;
}

template <typename T>
static std::shared_ptr<T> slot(std::shared_ptr<minimal::SlotContext> context) {
    auto hal = ndk::SharedRefBase::make<T>(context);
    context->addHal(hal);
    publish("slot1", hal);
    return hal;
}

}  // namespace radio8895

int main() {
    using namespace radio8895;
    android::base::InitLogging(nullptr, android::base::LogdLogger(android::base::RADIO));
    android::base::SetDefaultTag("radio8895");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto context = std::make_shared<minimal::SlotContext>(1);
    publish("default", ndk::SharedRefBase::make<Config>());
    auto data = slot<Data>(context);
    auto modemHal = slot<Modem>(context);
    auto network = slot<Network>(context);
    auto sim = slot<Sim>(context);
    auto voice = slot<Voice>(context);
    auto messaging = slot<Messaging>(context);

    // the CP takes some seconds to start; Android waits for rilConnected
    while (failed(modem("status")) || modem("radio") == "unknown") sleep(1);
    context->setConnected();
    LOG(INFO) << "modem there";

    std::thread([voice] {
        watch(true, [voice](const std::string&) { voice->callsChanged(); });
    }).detach();
    watch(false, [&](const std::string& what) {
        // lost: shannond restarts the modem
        if (what == "radio" || what.empty()) modemHal->changed();
        if (what == "sim") sim->changed();
        if (what == "reg") network->changed();
        if (what == "signal") network->signalChanged();
        if (what == "calls") voice->callsChanged();
        if (what == "data") data->changed();
        if (what == "sms") messaging->deliver();
    });
}
