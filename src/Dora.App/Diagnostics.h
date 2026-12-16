#pragma once

#include <string>

// Local crash dumps and ETW logging. Nothing leaves the machine.
//
//   Dumps: %LOCALAPPDATA%\Packages\Dora.FileManager_*\LocalState\crashes\dora-<time>.dmp
//          (the newest 5 are kept). Open them in WinDbg or Visual Studio.
//   ETW:   provider "Dora" {63d10ab6-80d6-4ea5-a24e-3d2989cdb180}; capture with
//          `wpr -start tools\dora.wprp -filemode`, reproduce, `wpr -stop dora.etl`.
namespace dora::app::diag
{
    // Call once, first thing at start-up.
    void Install();

    // Puts Dora's crash handler back in front: frameworks that start later (XAML) install their
    // own filter, which would otherwise hide crashes from us. Call once the window is up.
    void Reinstall();

    // A dump of the process as it is now (e.g. from XAML's UnhandledException, which ends in a
    // fail-fast that no exception filter sees). `reason` goes into the ETW log.
    void WriteDump(std::wstring const& reason);

    // One line of text as an ETW event (also used for the perf.log lines).
    void Trace(wchar_t const* text);
}
