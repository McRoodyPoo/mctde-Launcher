// linux/cli.h -- command-line interface shared by mctde-launcher (window + CLI) and
// mctde-launcher-cli (CLI only, no Qt dependency).
#pragma once

#include <string>

namespace mctde { class Install; }

// Folder the running executable lives in (the PTDE DATA folder, when deployed).
std::string ExeDir();
// Run a command line: `[--dir <DATA>] <command> ...`. Returns the process exit code.
int RunCli(int argc, char** argv);
// What `status` prints: the install's settings and the Steam/Proton setup PLAY will use. *ok (if
// given) is false when PLAY can't run yet.
std::string StatusText(const mctde::Install& inst, bool* ok = nullptr);
