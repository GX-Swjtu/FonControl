#pragma once
#include <windows.h>

namespace fc {
// One hint for the background controller thread. Windows chooses the CPU
// and can still use performance cores. A rejected hint leaves defaults intact.
inline bool requestEcoQoS(){
    THREAD_POWER_THROTTLING_STATE power{};
    power.Version=THREAD_POWER_THROTTLING_CURRENT_VERSION;
    power.ControlMask=THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    power.StateMask=THREAD_POWER_THROTTLING_EXECUTION_SPEED;
    return SetThreadInformation(GetCurrentThread(),ThreadPowerThrottling,&power,sizeof(power))!=FALSE;
}
} // namespace fc
