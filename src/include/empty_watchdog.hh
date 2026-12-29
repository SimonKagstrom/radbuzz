#pragma once

#include "hal/i_watchdog.hh"

/// For targets without a watchdog to pet
class EmptyWatchdog : public hal::IWatchdog
{
public:
    void Pet() final
    {
    }
};
