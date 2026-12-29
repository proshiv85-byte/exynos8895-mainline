// The connections to shannond.py and imsd.py (UNIX sockets).
#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace radio8895 {

// a command to shannond: the answer without its end mark, "error ..." when it isn't there
std::string modem(const std::string& command, int timeoutSec = 15);
// a command to imsd, one line back
std::string ims(const std::string& command);
// calls back for every line of "watch", reconnects for ever; blocks. "" when the connection is lost
void watch(bool imsd, const std::function<void(const std::string&)>& line);

std::vector<std::string> split(const std::string& s);
bool failed(const std::string& answer);
std::string percent(const std::string& s);  // for the arguments of "pdp define"
std::string imei();

struct VoiceCall {
    bool out;
    std::string state, number;  // dialing, alerting, incoming, waiting, held, connected
    bool volte;
};
struct ImsStatus {
    bool registered = false;
    std::optional<VoiceCall> call;
};
ImsStatus imsStatus();
std::vector<VoiceCall> calls();  // VoLTE first, then the CP's own; index in Android: position + 1

}  // namespace radio8895
