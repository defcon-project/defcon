// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_warnings.h>

#include <logging.h>
#include <node/interface_ui.h>
#include <sync.h>
#include <util/string.h>
#include <util/translation.h>
#include <validation.h>
#include <warnings.h>

#include <exception>
#include <vector>

namespace node {
bool CReleaseWarnings::Update(const CReleaseSignals::Status& status)
{
    // What the status warns of. `stage` grows when there is a reason for another alert about the same signal.
    struct Warning {
        std::string signal;
        int stage;
        bilingual_str text;
    };
    std::vector<Warning> warnings;
    const std::string running{ReleaseSignal::FormatVersion(m_running)};

    for (const auto& withdrawn : status.state.withdrawn) {
        if (withdrawn.signal.version != m_running) continue;
        warnings.push_back({withdrawn.signal.Text(""), 1,
                            strprintf(_("Warning: Version %s, which this node runs, has been withdrawn. Install another version."), running)});
    }
    if (status.state.mandatory && m_running < status.state.mandatory->signal.version) {
        const ReleaseSignal& signal{status.state.mandatory->signal};
        const int64_t blocks_left{int64_t{signal.mandatory_height} - status.height};
        if (blocks_left > 0) {
            warnings.push_back({signal.Text(""), blocks_left > REMINDER ? 1 : 2,
                                strprintf(_("Warning: Version %s is mandatory from block %d (blocks left: %d), and this node runs %s. Update it before that block."),
                                          signal.Version(), signal.mandatory_height, blocks_left, running)});
        } else {
            warnings.push_back({signal.Text(""), 2,
                                strprintf(_("Warning: Version %s has been mandatory since block %d, and this node runs %s. It may no longer follow the network: update it."),
                                          signal.Version(), signal.mandatory_height, running)});
        }
    }

    bool changed;
    {
        // The tip does not change while the warning and its alerts are given.
        LOCK(::cs_main);
        if (status.tip != m_active_tip()) return false;
        std::vector<bilingual_str> texts;
        for (const Warning& warning : warnings) {
            texts.push_back(warning.text);
            int& given{m_alerts[warning.signal]};
            if (given >= warning.stage) continue;
            given = warning.stage;
            try {
                m_alert(warning.text.original);
            } catch (const std::exception& e) {
                // The warning is set all the same; the alert is not tried again.
                LogPrintf("Release signals: the alert could not be given: %s\n", e.what());
            }
        }
        changed = SetReleaseWarning(Join(texts, Untranslated(" ")), status.tip);
    }
    // The one notice to the GUI: the alert does not give one.
    if (changed) uiInterface.NotifyAlertChanged();
    return true;
}
} // namespace node
