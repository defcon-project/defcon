// Copyright (c) 2026 The DeFCoN Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include <node/release_warnings.h>

#include <chain.h>
#include <interfaces/node.h>
#include <node/interface_ui.h>
#include <test/util/logging.h>
#include <test/util/setup_common.h>
#include <tinyformat.h>
#include <util/translation.h>
#include <validation.h>
#include <warnings.h>

#include <boost/signals2/connection.hpp>
#include <boost/test/unit_test.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

using node::CReleaseSignals;
using node::CReleaseWarnings;
using node::FoundReleaseSignal;
using node::ReleaseSignal;
using Type = ReleaseSignal::Type;
using Version = std::array<uint8_t, 3>;

namespace {
struct ReleaseWarningsSetup : public BasicTestingSetup {
    std::vector<std::string> alerts;
    int changes{0};
    boost::signals2::scoped_connection connection{uiInterface.NotifyAlertChanged_connect([this] { ++changes; })};
    std::deque<CBlockIndex> tips;
    const CBlockIndex* active{nullptr};
    const CReleaseWarnings::ActiveTip active_tip{[this] {
        AssertLockHeld(::cs_main);
        return active;
    }};
    CReleaseWarnings warnings{{23, 3, 1}, [this](const std::string& text) { alerts.push_back(text); }, active_tip};

    ~ReleaseWarningsSetup() { SetReleaseWarning({}, nullptr); }

    //! A complete status at a tip of its own.
    CReleaseSignals::Status At(int height)
    {
        CBlockIndex& tip{tips.emplace_back()};
        tip.nHeight = height;
        CReleaseSignals::Status status;
        status.complete = true;
        status.tip = &tip;
        status.height = height;
        return status;
    }
    static FoundReleaseSignal Mandatory(const Version& version, uint32_t height, uint16_t sequence = 5) { return {{Type::MANDATORY, version, height, sequence, 100}, nullptr}; }
    static FoundReleaseSignal Withdrawn(const Version& version, uint16_t sequence = 5) { return {{Type::WITHDRAWN, version, 0, sequence, 100}, nullptr}; }

    //! The warning at the active tip.
    std::string Shown() const
    {
        // The release warning comes first; a build that is no release warns of that too.
        const std::string verbose{GetWarnings(/*verbose=*/true, active).original};
        return verbose.substr(0, verbose.find("<hr />"));
    }
    //! The warning after this status, whose tip is the active one.
    std::string Update(CReleaseWarnings& of, const CReleaseSignals::Status& status)
    {
        active = status.tip;
        BOOST_CHECK(of.Update(status));
        return Shown();
    }
    std::string Update(const CReleaseSignals::Status& status) { return Update(warnings, status); }
};

// a literal format, which the format-string lint can count against the argument
std::string MandatoryWarning(int blocks_left)
{
    return strprintf("Warning: Version 23.4.0 is mandatory from block 50000 (blocks left: %d), and this node runs 23.3.1. Update it before that block.", blocks_left);
}
const std::string OVERDUE{"Warning: Version 23.4.0 has been mandatory since block 50000, and this node runs 23.3.1. It may no longer follow the network: update it."};
const std::string WITHDRAWN{"Warning: Version 23.3.1, which this node runs, has been withdrawn. Install another version."};
} // namespace

BOOST_FIXTURE_TEST_SUITE(release_warnings_tests, ReleaseWarningsSetup)

BOOST_AUTO_TEST_CASE(a_mandatory_release_is_counted_down)
{
    auto status{At(49000)};
    const std::string before{Update(status)};
    BOOST_CHECK_EQUAL(changes, 0);
    status.state.mandatory = Mandatory({23, 4, 0}, 50000);
    BOOST_CHECK_EQUAL(Update(status), MandatoryWarning(1000));
    BOOST_CHECK_EQUAL(changes, 1);
    BOOST_CHECK_EQUAL(Update(status), MandatoryWarning(1000));
    BOOST_CHECK_EQUAL(changes, 1);
    BOOST_CHECK(alerts == std::vector<std::string>{MandatoryWarning(1000)});
    for (int height = 49001; height <= 50100; ++height) {
        status.height = height;
        BOOST_REQUIRE_EQUAL(Update(status), height < 50000 ? MandatoryWarning(50000 - height) : OVERDUE);
        BOOST_REQUIRE_EQUAL(alerts.size(), height < 49424 ? 1U : 2U);
    }
    BOOST_CHECK_EQUAL(alerts.back(), MandatoryWarning(576));
    BOOST_CHECK_EQUAL(changes, 1001); // the last one at the block from which it is mandatory
    // The same release in a later signal is something new to tell.
    status.state.mandatory = Mandatory({23, 4, 0}, 50000, /*sequence=*/6);
    BOOST_CHECK_EQUAL(Update(status), OVERDUE);
    BOOST_CHECK_EQUAL(alerts.size(), 3U);
    // It ends, or is cancelled; and when the same signal is back (a reorganization), the alert is not.
    BOOST_CHECK_EQUAL(Update(At(50101)), before);
    BOOST_CHECK_EQUAL(changes, 1002);
    BOOST_CHECK_EQUAL(Update(status), OVERDUE);
    BOOST_CHECK_EQUAL(alerts.size(), 3U);
}

BOOST_AUTO_TEST_CASE(a_signal_that_comes_late_alerts_once)
{
    auto status{At(49900)};
    status.state.mandatory = Mandatory({23, 4, 0}, 50000);
    Update(status);
    status.height = 50001;
    Update(status);
    BOOST_CHECK(alerts == std::vector<std::string>{MandatoryWarning(100)});
}

BOOST_AUTO_TEST_CASE(only_what_concerns_the_running_version_is_warned_of)
{
    const std::string nothing{Update(At(100))};
    auto status{At(100)};
    status.state.recommended = FoundReleaseSignal{{Type::RECOMMENDED, {24, 0, 0}, 0, 9, 100}, nullptr};
    status.state.withdrawn = {Withdrawn({23, 3, 0}), Withdrawn({23, 3, 2}), Withdrawn({24, 3, 1})};
    for (const auto& version : {Version{23, 3, 1}, Version{23, 3, 0}, Version{23, 2, 255}, Version{22, 255, 255}}) {
        status.state.mandatory = Mandatory(version, 10);
        BOOST_CHECK_EQUAL(Update(status), nothing);
    }
    for (const auto& version : {Version{23, 3, 2}, Version{23, 4, 0}, Version{24, 0, 0}}) {
        status.state.mandatory = Mandatory(version, 10);
        BOOST_CHECK(Update(status) != nothing);
    }
    BOOST_CHECK_EQUAL(alerts.size(), 3U);
}

BOOST_AUTO_TEST_CASE(both_warnings_stand_together_and_below_the_others)
{
    auto status{At(100)};
    status.state.withdrawn = {Withdrawn({23, 3, 1})};
    BOOST_CHECK_EQUAL(Update(status), WITHDRAWN);
    status.state.mandatory = Mandatory({23, 4, 0}, 50000);
    BOOST_CHECK_EQUAL(Update(status), WITHDRAWN + " " + MandatoryWarning(49900));
    BOOST_CHECK(alerts == (std::vector<std::string>{WITHDRAWN, MandatoryWarning(49900)}));

    // The concise form keeps one warning, and every other one comes before this.
    SetMiscWarning(Untranslated("the clock is wrong"));
    BOOST_CHECK_EQUAL(GetWarnings(/*verbose=*/false, active).original, "the clock is wrong");
    const std::string verbose{GetWarnings(/*verbose=*/true, active).original};
    BOOST_CHECK(verbose.find(WITHDRAWN) != std::string::npos && verbose.find("the clock is wrong") != std::string::npos);
    // The other one goes: this one is still there. And the other way around.
    SetMiscWarning({});
    BOOST_CHECK(GetWarnings(/*verbose=*/true, active).original.find(WITHDRAWN) != std::string::npos);
    SetMiscWarning(Untranslated("the clock is wrong"));
    Update(At(101));
    BOOST_CHECK(GetWarnings(/*verbose=*/true, active).original.find("23.3.1") == std::string::npos);
    BOOST_CHECK_EQUAL(GetWarnings(/*verbose=*/false, active).original, "the clock is wrong");
    SetMiscWarning({});

    // Until the blocks have been read nothing is known, so nothing is warned of.
    Update(status);
    auto unknown{At(102)};
    unknown.complete = false;
    Update(unknown);
    BOOST_CHECK(GetWarnings(/*verbose=*/true, active).original.find("23.3.1") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(an_alert_that_fails_leaves_the_warning)
{
    // Starting the thread of -alertnotify can throw: the warning is set all the same, and the alert is not tried again.
    int tries{0};
    CReleaseWarnings failing{{23, 3, 1}, [&](const std::string&) {
        ++tries;
        throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
    }, active_tip};
    auto status{At(49000)};
    status.state.mandatory = Mandatory({23, 4, 0}, 50000);
    {
        ASSERT_DEBUG_LOG("Release signals: the alert could not be given");
        BOOST_CHECK_NO_THROW(BOOST_CHECK_EQUAL(Update(failing, status), MandatoryWarning(1000)));
    }
    BOOST_CHECK_EQUAL(changes, 1);
    status.height = 49001;
    Update(failing, status);
    BOOST_CHECK_EQUAL(tries, 1);
}

BOOST_AUTO_TEST_CASE(the_gui_is_told_once)
{
    // The alert of the node: -alertnotify is not set here, and the GUI is not told by it.
    CReleaseWarnings of_node{{23, 3, 1}, RunAlertNotify, active_tip};
    auto status{At(100)};
    status.state.withdrawn = {Withdrawn({23, 3, 1})};
    Update(of_node, status);
    BOOST_CHECK_EQUAL(changes, 1);
    Update(of_node, status);
    BOOST_CHECK_EQUAL(changes, 1);
    // The same warning at the next tip: it holds at that tip now, and the GUI is told again.
    auto next{At(101)};
    next.state = status.state;
    Update(of_node, next);
    BOOST_CHECK_EQUAL(changes, 2);
    Update(of_node, At(102));
    BOOST_CHECK_EQUAL(changes, 3);
    // Nothing at the next tip either: nothing to read again.
    Update(of_node, At(103));
    BOOST_CHECK_EQUAL(changes, 3);
}

BOOST_AUTO_TEST_CASE(the_gui_shows_what_was_set_last)
{
    // The window reads the text when it is told of a change, and at a tip of which it knows nothing. There is no chain
    // here, as when an error ends the start before the chain is loaded: the window asks for the warnings then, too.
    const std::unique_ptr<interfaces::Node> node{interfaces::MakeNode(&m_node)};
    const auto shown = [&] { return node->getWarnings().original; };
    BOOST_REQUIRE(!m_node.chainman);
    const std::string before{shown()};
    auto status{At(49000)};
    status.state.mandatory = Mandatory({23, 4, 0}, 50000);
    Update(status);
    BOOST_CHECK(shown().find(MandatoryWarning(1000)) != std::string::npos);
    // The active chain goes on, or back, before the notifications do: nothing has told the window to read again, so the
    // warning has to be there whenever it does.
    auto next{At(49001)};
    next.state = status.state;
    active = next.tip;
    BOOST_CHECK(shown().find(MandatoryWarning(1000)) != std::string::npos);
    active = status.tip;
    BOOST_CHECK(!warnings.Update(next));
    BOOST_CHECK(shown().find(MandatoryWarning(1000)) != std::string::npos);
    BOOST_CHECK_EQUAL(changes, 1);
    // Each block has its own text, and the window is told of it.
    Update(next);
    BOOST_CHECK(shown().find(MandatoryWarning(999)) != std::string::npos);
    BOOST_CHECK_EQUAL(changes, 2);
    Update(At(49002));
    BOOST_CHECK_EQUAL(shown(), before);
    BOOST_CHECK_EQUAL(changes, 3);
}

BOOST_AUTO_TEST_CASE(a_status_of_another_tip_than_the_active_one_changes_nothing)
{
    // The notifications reached a tip that the active chain has moved on from: a mandatory release that holds there.
    auto old{At(49000)};
    old.state.mandatory = Mandatory({23, 4, 0}, 50000);
    const auto now{At(49001)};
    active = now.tip;
    BOOST_CHECK(!warnings.Update(old));
    BOOST_CHECK(alerts.empty());
    BOOST_CHECK_EQUAL(changes, 0);
    BOOST_CHECK(Shown().find("23.4.0") == std::string::npos);
    // At the tip, the warning and the alert of the first stage come: the status before took neither.
    BOOST_CHECK_EQUAL(Update(old), MandatoryWarning(1000));
    BOOST_CHECK(alerts == std::vector<std::string>{MandatoryWarning(1000)});
    // Shown at that tip only: not before the notifications reach the active tip, and not without a tip.
    for (const CBlockIndex* other : {now.tip, static_cast<const CBlockIndex*>(nullptr)}) {
        BOOST_CHECK(GetWarnings(/*verbose=*/true, other).original.find("23.4.0") == std::string::npos);
    }
    // A status of another tip does not take it away either, nor give the alert of the next stage (576 blocks left).
    auto later{At(49430)};
    later.state = old.state;
    BOOST_CHECK(!warnings.Update(later));
    BOOST_CHECK_EQUAL(Shown(), MandatoryWarning(1000));
    BOOST_CHECK_EQUAL(alerts.size(), 1U);
    BOOST_CHECK_EQUAL(Update(later), MandatoryWarning(570));
    BOOST_CHECK_EQUAL(alerts.size(), 2U);
}

BOOST_AUTO_TEST_SUITE_END()
