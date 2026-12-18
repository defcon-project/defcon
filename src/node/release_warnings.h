// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_NODE_RELEASE_WARNINGS_H
#define BITCOIN_NODE_RELEASE_WARNINGS_H

#include <node/release_signals.h>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace node {
static constexpr bool DEFAULT_RELEASE_SIGNALS{true};

/**
 * What the release signals mean for the version this node runs: a warning, where the node shows its warnings, if the
 * version has been withdrawn or a newer one is mandatory, and an alert (-alertnotify) when that comes up. A recommended
 * release is no reason for either.
 *
 * An alert is given once for a signal, and for a mandatory release once more when REMINDER blocks are left. Nothing is
 * stored: after a restart the alerts come again.
 */
class CReleaseWarnings
{
public:
    static constexpr int REMINDER{576};
    /** Gives the alert (RunAlertNotify()); not the notice to the GUI, which Update() gives when the warning changes. An
     *  exception it throws is logged, and the warning is set all the same. */
    using Alert = std::function<void(const std::string&)>;
    /** The tip of the active chain; called with cs_main held. */
    using ActiveTip = std::function<const CBlockIndex*()>;

    CReleaseWarnings(const std::array<uint8_t, 3>& running, Alert alert, ActiveTip active_tip)
        : m_running{running}, m_alert{std::move(alert)}, m_active_tip{std::move(active_tip)} {}

    /**
     * The warning and the alerts of the status, if it is of the active tip; returns whether it is. A status of another
     * tip (the active chain has moved on since the notifications reached it) changes nothing, the alerts given included:
     * a status of the active tip comes after it. Not for more than one thread at a time; takes cs_main, so that the tip
     * does not change while the warning and its alerts are given. A status that is not complete takes the warning away.
     */
    bool Update(const CReleaseSignals::Status& status);

private:
    const std::array<uint8_t, 3> m_running;
    const Alert m_alert;
    const ActiveTip m_active_tip;
    std::map<std::string, int> m_alerts; //!< given so far, by the signal's text
};
} // namespace node

#endif // BITCOIN_NODE_RELEASE_WARNINGS_H
