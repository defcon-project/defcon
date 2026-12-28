// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2020 The Bitcoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WARNINGS_H
#define BITCOIN_WARNINGS_H

#include <string>

class CBlockIndex;
struct bilingual_str;

void SetMiscWarning(const bilingual_str& warning);
void SetfLargeWorkInvalidChainFound(bool flag);
/** Outbound peers serve headers on a branch too deep to take without a trusted peer (net_processing.cpp,
 *  MaybeWarnDeepFork). Returns whether the flag changed. */
bool SetDeepForkWarning(bool flag);
/** What the project's release signals say about the version this node runs at the block `tip` (node/release_warnings.h);
 *  empty if they say nothing. Returns whether what GetWarnings() gives can have changed: the text, or the tip of a text
 *  that is not empty. */
bool SetReleaseWarning(const bilingual_str& warning, const CBlockIndex* tip);
/** Format a string that describes several potential problems detected by the core.
 * @param[in] verbose bool
 * - if true, get all warnings separated by <hr />
 * - if false, get the most important warning
 * @param[in] active_tip the tip of the active chain, read under cs_main: the release warning is given only if it is
 *  the one of that tip (the notifications that set it can be behind the active chain), and never without a tip
 * @returns the warning string
 */
bilingual_str GetWarnings(bool verbose, const CBlockIndex* active_tip = nullptr);
/** All warnings, with the release warning as it was set last, whatever the active tip is by now. For the GUI: it is told
 *  of each change (NotifyAlertChanged) and shows the text until then, and it does not wait for cs_main here. */
bilingual_str GetWarningsForGUI();

#endif // BITCOIN_WARNINGS_H
