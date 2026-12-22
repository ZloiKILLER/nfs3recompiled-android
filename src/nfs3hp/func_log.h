#pragma once

namespace nfs3hp
{
/* Debug mode's "Live functions log" (NFS_FUNC_LOG=1): starts sampling which of
 * the game's functions run, and writes it to functions.bin in the game's
 * folder as the game plays.  See func_log.cpp. */
void startFunctionLog();
// port_log_file.cpp: deaths recorded in logs/crash.txt, in debug mode or not (called once); debug mode's log
// in logs/game.log.
void startCrashRecord();
void startLogFiles();
}
