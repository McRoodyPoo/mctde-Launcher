// linux/report.h -- one text file that says why a launch failed, so a player can send it instead
// of being walked through commands: <DATA>/mctde-launcher-report.txt.
#pragma once

#include "launch.h"

#include <string>

namespace mctde { class Install; }

namespace report {

// File name of the report inside the DATA folder.
constexpr const char* FILE_NAME = "mctde-launcher-report.txt";

// Gather the launcher's status, the system, the game folder and every log into the report file.
// `run` describes the launch the logs belong to (nullptr: no launch was made). Returns the report's
// path, or "" if it couldn't be written. The home folder is written as ~ throughout.
std::string Write(const mctde::Install& inst, const launch::Result* run);

// Start the game once with Proton's own logging on (and DSCM first, as PLAY would), wait up to
// waitSec for it to close, then Write(). The game is left running if it's still up.
std::string LaunchAndWrite(const mctde::Install& inst, int waitSec);

} // namespace report
