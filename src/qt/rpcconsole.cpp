// Copyright (c) 2011-2020 The Bitcoin Core developers
// Copyright (c) 2014-2024 The Dash Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#if defined(HAVE_CONFIG_H)
#include <config/bitcoin-config.h>
#endif

#include <qt/rpcconsole.h>
#include <qt/forms/ui_debugwindow.h>

#include <evo/deterministicmns.h>

#include <chainparams.h>
#include <interfaces/node.h>
#include <netbase.h>
#include <node/connection_types.h>
#include <qt/bantablemodel.h>
#include <qt/clientmodel.h>
#include <qt/commandbrowser.h>
#include <qt/peertablesortproxy.h>
#include <qt/walletmodel.h>
#include <rpc/client.h>
#include <rpc/server.h>
#include <util/strencodings.h>
#include <util/string.h>
#include <util/system.h>
#include <util/threadnames.h>
#include <util/underlying.h>

#include <univalue.h>

#include <algorithm>
#include <utility>
#include <vector>

#ifdef ENABLE_WALLET
#ifdef USE_BDB
#include <wallet/bdb.h>
#endif
#include <wallet/db.h>
#include <wallet/walletutil.h>
#endif

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QButtonGroup>
#include <QDir>
#include <QFont>
#include <QFontDatabase>
#include <QDateTime>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLatin1String>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QScreen>
#include <QScrollBar>
#include <QSettings>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QTime>
#include <QTimer>
#include <QVariant>
#include <QWindow>

const int CONSOLE_HISTORY = 50;
const QSize FONT_RANGE(4, 40);
const char fontSizeSettingsKey[] = "consoleFontSize";

const TrafficGraphData::GraphRange INITIAL_TRAFFIC_GRAPH_SETTING = TrafficGraphData::Range_30m;

// Repair parameters
const QString RESCAN1("-rescan=1");
const QString RESCAN2("-rescan=2");
const QString REINDEX("-reindex");

namespace {

// Commands whose arguments can hold a private key, a seed, a recovery phrase
// or a passphrase, or an output descriptor, which can hold private keys. Two
// words name a subcommand, and only that subcommand is hidden. The console
// shows such a command as "name(…)", keeps it that way in its history, and
// shows an error of its command line only by its code and a fixed text (see
// ShownError). RPCNestedTests checks that
// every registered command with such an argument is listed here.
const QStringList historyFilter = QStringList()
    << "bls fromsecret"
    << "createwallet"
    << "deriveaddresses"
    << "encryptwallet"
    << "generateblock"
    << "generatetodescriptor"
    << "getdescriptorinfo"
    << "importblsprivkey"
    << "importdescriptors"
    << "importmulti"
    << "importprivkey"
    << "protx revoke"
    << "protx update_service"
    << "protx update_service_compute"
    << "scantxoutset"
    << "sethdseed"
    << "signmessagewithprivkey"
    << "signrawtransactionwithkey"
    << "upgradetohd"
    << "utxoupdatepsbt"
    << "walletpassphrase"
    << "walletpassphrasechange";

// Commands whose reply can show a private key, a seed or a recovery phrase:
// the command, its subcommand if it has one, and the argument after them that
// decides it (-1: the reply always can). The console puts a warning above
// such a reply.
struct SecretReply {
    const char* command;
    const char* subcommand;
    int arg;
};
const SecretReply secretReplies[]{
    {"bls", "fromsecret", -1},
    {"bls", "generate", -1},
    {"dumphdinfo", "", -1},
    {"dumpprivkey", "", -1},
    {"listdescriptors", "", 0},
    {"quorum", "info", 2},
};

//! A command name as the lists hold it: lower case, its words joined by single
//! spaces, so that a quoted name with extra spaces ("protx " revoke) is found.
std::string NormalName(const std::string& name)
{
    std::string out;
    for (const std::string& word : SplitString(name, " \t\n\r\f\v")) {
        if (word.empty()) continue;
        if (!out.empty()) out += ' ';
        out += ToLower(word);
    }
    return out;
}

bool SameName(const std::string& a, const std::string& b) { return NormalName(a) == NormalName(b); }

//! Whether a listed pair has this command as its first word.
bool HasHiddenSubcommand(const std::string& command)
{
    for (const QString& entry : historyFilter) {
        if (entry.contains(' ') && SameName(entry.section(' ', 0, 0).toStdString(), command)) return true;
    }
    return false;
}

//! Whether adding token to the innermost frame of stack (each frame holds the
//! words of one command so far) starts a hidden command: a listed command, or
//! the subcommand of a listed pair, also when it is written as a nested call.
//! A computed token (the result of a nested command) is only known once that
//! runs, so in the subcommand's place it counts as a hidden subcommand.
bool StartsHiddenCommand(const std::vector<std::vector<std::string>>& stack, const std::string& token, bool computed)
{
    const auto listed = [](const std::string& name) { return historyFilter.contains(QString::fromStdString(NormalName(name)), Qt::CaseInsensitive); };
    const std::vector<std::string>& frame = stack.back();
    if (frame.size() == 1) return listed(frame[0] + " " + token) || (computed && HasHiddenSubcommand(frame[0]));
    if (!frame.empty()) return false;
    if (listed(token)) return true;
    // "bls(fromsecret(…))": the subcommand opens a frame of its own.
    return stack.size() >= 2 && stack[stack.size() - 2].size() == 1 && listed(stack[stack.size() - 2][0] + " " + token);
}

//! Whether the reply to the command in frame (its words, and which of them are
//! computed) can show a secret. A computed word is only known once its command
//! runs, so it counts as the one that shows a secret; a deciding argument
//! counts unless it is absent or plainly false.
bool ReplyShowsSecrets(const std::vector<std::string>& frame, const std::vector<bool>& computed)
{
    if (frame.empty()) return false;
    // A pair can also be typed as one quoted word: "bls generate".
    std::vector<std::string> words{frame};
    std::vector<bool> unknown{computed};
    const size_t space{frame[0].find(' ')};
    if (space != std::string::npos) {
        words[0] = frame[0].substr(0, space);
        words.insert(words.begin() + 1, frame[0].substr(space + 1));
        unknown.insert(unknown.begin() + 1, false);
    }
    for (const SecretReply& entry : secretReplies) {
        if (!SameName(words[0], entry.command)) continue;
        size_t pos{1};
        if (*entry.subcommand) {
            if (words.size() < 2) continue;
            if (!unknown[1] && !SameName(words[1], entry.subcommand)) continue;
            pos = 2;
        }
        if (entry.arg < 0) return true;
        pos += size_t(entry.arg);
        if (pos >= words.size()) continue;
        if (unknown[pos]) return true;
        const std::string value{ToLower(TrimString(words[pos]))};
        if (value != "false" && value != "no" && value != "0" && value != "null") return true;
    }
    return false;
}

//! What the console shows in place of the message of an error of a command
//! line with a hidden argument. Such a message can repeat the argument, also
//! changed (cut, in another case, decoded), so no part of it is shown.
const char* const HIDDEN_ERROR{"The details of this error are hidden, because the command can contain a private key, a recovery phrase or a passphrase."};

//! Errors of hidden commands that are shown as they are: fixed messages from
//! the source, which repeat no argument. Only an exact match counts.
const char* const FIXED_ERRORS[]{
    "Error: The wallet passphrase entered was incorrect.",
    "Error: Please enter the wallet passphrase with walletpassphrase first.",
    "Error: Wallet is already fully unlocked.",
    "Error: Wallet encrypted but passphrase not supplied to RPC.",
    "Error: running with an unencrypted wallet, but walletpassphrase was called.",
    "Error: running with an unencrypted wallet, but walletpassphrasechange was called.",
    "Error: running with an encrypted wallet, but encryptwallet was called.",
    "passphrase cannot be empty",
    "Timeout cannot be negative.",
    "Invalid private key encoding",
    "Invalid private key",
    "Invalid BLS private key specified.",
    "secretKey must be a valid BLS secret key",
    "operatorKey must be a valid BLS secret key",
    "Cannot import private keys to a wallet with private keys disabled",
    "Error: Private keys are disabled for this wallet",
    "Requested wallet does not exist or is not loaded",
    "Wallet file not specified (must request wallet RPC through /wallet/<filename> uri-path).",
    "Method not found",
};

//! The message to show for an error of a command line with a hidden argument.
std::string ShownError(const std::string& message)
{
    for (const char* fixed : FIXED_ERRORS) {
        if (message == fixed) return message;
    }
    return HIDDEN_ERROR;
}

}

/* Object for executing console RPC commands in a separate thread.
*/
class RPCExecutor : public QObject
{
    Q_OBJECT
public:
    explicit RPCExecutor(interfaces::Node& node) : m_node(node) {}

public Q_SLOTS:
    void request(const QString &command, const WalletModel* wallet_model);

Q_SIGNALS:
    void reply(int category, const QString &command);

private:
    interfaces::Node& m_node;
};

/** Class for handling RPC timers
 * (used for e.g. re-locking the wallet after a timeout)
 */
class QtRPCTimerBase: public QObject, public RPCTimerBase
{
    Q_OBJECT
public:
    QtRPCTimerBase(std::function<void()>& _func, int64_t millis):
        func(_func)
    {
        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, [this]{ func(); });
        timer.start(millis);
    }
    ~QtRPCTimerBase() {}
private:
    QTimer timer;
    std::function<void()> func;
};

class QtRPCTimerInterface: public RPCTimerInterface
{
public:
    ~QtRPCTimerInterface() {}
    const char *Name() override { return "Qt"; }
    RPCTimerBase* NewTimer(std::function<void()>& func, int64_t millis) override
    {
        return new QtRPCTimerBase(func, millis);
    }
};

class PeerIdViewDelegate : public QStyledItemDelegate
{
    Q_OBJECT
public:
    explicit PeerIdViewDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

    QString displayText(const QVariant& value, const QLocale& locale) const override
    {
        // Additional spaces should visually separate right-aligned content
        // from the next column to the right.
        return value.toString() + QLatin1String("   ");
    }
};

#include <qt/rpcconsole.moc>

/**
 * Split shell command line into a list of arguments and optionally execute the command(s).
 * Aims to emulate \c bash and friends.
 *
 * - Command nesting is possible with parenthesis; for example: validateaddress(getnewaddress())
 * - Arguments are delimited with whitespace or comma
 * - Extra whitespace at the beginning and end and between arguments will be ignored
 * - Text can be "double" or 'single' quoted
 * - The backslash \c \ is used as escape character
 *   - Outside quotes, any character can be escaped
 *   - Within double quotes, only escape \c " and backslashes before a \c " or another backslash
 *   - Within single quotes, no escaping is possible and no special interpretation takes place
 *
 * @param[in]    node    optional node to execute command on
 * @param[out]   strResult   stringified result from the executed command(chain)
 * @param[in]    strCommand  Command line to split
 * @param[in]    fExecute    set true if you want the command to be executed
 * @param[out]   pstrFilteredOut  Command line, filtered to remove any sensitive data
 * @param[in]    wallet_model  optional wallet to execute the command(s) in
 * @param[out]   reply_shows_secrets  whether the reply of the last command can show a private key, seed or recovery phrase
 * @param[out]   line_has_hidden_args  whether the line holds an argument of a hidden command
 */

bool RPCConsole::RPCParseCommandLine(interfaces::Node* node, std::string &strResult, const std::string &strCommand, const bool fExecute, std::string * const pstrFilteredOut, const WalletModel* wallet_model, bool* const reply_shows_secrets, bool* const line_has_hidden_args)
{
    std::vector< std::vector<std::string> > stack;
    stack.push_back(std::vector<std::string>());

    enum CmdParseState
    {
        STATE_EATING_SPACES,
        STATE_EATING_SPACES_IN_ARG,
        STATE_EATING_SPACES_IN_BRACKETS,
        STATE_ARGUMENT,
        STATE_SINGLEQUOTED,
        STATE_DOUBLEQUOTED,
        STATE_ESCAPE_OUTER,
        STATE_ESCAPE_DOUBLEQUOTED,
        STATE_COMMAND_EXECUTED,
        STATE_COMMAND_EXECUTED_INNER
    } state = STATE_EATING_SPACES;
    std::string curarg;
    UniValue lastResult;
    unsigned nDepthInsideSensitive = 0;
    size_t filter_begin_pos = 0, chpos;
    std::vector<std::pair<size_t, size_t>> filter_ranges;
    // Whether the line holds an argument of a hidden command anywhere: then an
    // error reported here shows only its code and a fixed text, also one of a
    // command that runs before the hidden one. So a line that runs is parsed
    // whole first, without running; one that does not parse counts as such.
    bool has_hidden_args{false};
    if (fExecute) {
        try {
            std::string unused;
            RPCParseCommandLine(nullptr, unused, strCommand, false, nullptr, nullptr, nullptr, &has_hidden_args);
        } catch (const std::exception&) {
            has_hidden_args = true;
        }
    }
    // A hidden subcommand stops its filter at the parenthesis that closes the
    // command, so "protx(revoke, …)" is shown as "protx(revoke(…))".
    bool filter_is_subcommand = false;
    size_t frame_close_pos = std::string::npos;
    bool last_reply_shows_secrets = false;
    // For each frame of stack, which of its words are computed: the result of
    // a nested command, known only once that runs.
    std::vector<std::vector<bool>> computed_words{{}};

    auto add_to_current_stack = [&](const std::string& strArg, bool computed = false) {
        // Make sure stack is not empty before adding something
        if (stack.empty()) {
            stack.push_back(std::vector<std::string>());
            computed_words.emplace_back();
        }
        if (nDepthInsideSensitive) {
            has_hidden_args = true;
        } else if (StartsHiddenCommand(stack, strArg, computed)) {
            nDepthInsideSensitive = 1;
            filter_begin_pos = chpos;
            filter_is_subcommand = !stack.back().empty();
        }
        stack.back().push_back(strArg);
        computed_words.back().push_back(computed);
    };

    auto close_out_params = [&]() {
        if (nDepthInsideSensitive) {
            if (!--nDepthInsideSensitive) {
                assert(filter_begin_pos);
                const bool keep_close = filter_is_subcommand && frame_close_pos != std::string::npos;
                filter_ranges.push_back(std::make_pair(filter_begin_pos, keep_close ? frame_close_pos : chpos));
                filter_begin_pos = 0;
            }
        }
        stack.pop_back();
        computed_words.pop_back();
    };

    std::string strCommandTerminated = strCommand;
    if (strCommandTerminated.back() != '\n')
        strCommandTerminated += "\n";
    for (chpos = 0; chpos < strCommandTerminated.size(); ++chpos)
    {
        char ch = strCommandTerminated[chpos];
        switch(state)
        {
            case STATE_COMMAND_EXECUTED_INNER:
            case STATE_COMMAND_EXECUTED:
            {
                bool breakParsing = true;
                switch(ch)
                {
                    case '[': curarg.clear(); state = STATE_COMMAND_EXECUTED_INNER; break;
                    default:
                        if (state == STATE_COMMAND_EXECUTED_INNER)
                        {
                            if (ch != ']')
                            {
                                // append char to the current argument (which is also used for the query command)
                                curarg += ch;
                                break;
                            }
                            if (curarg.size() && fExecute)
                            {
                                // if we have a value query, query arrays with index and objects with a string key
                                UniValue subelement;
                                if (lastResult.isArray())
                                {
                                    const auto parsed{ToIntegral<size_t>(curarg)};
                                    if (!parsed) {
                                        throw std::runtime_error("Invalid result query");
                                    }
                                    subelement = lastResult[parsed.value()];
                                }
                                else if (lastResult.isObject())
                                    subelement = find_value(lastResult, curarg);
                                else
                                    throw std::runtime_error("Invalid result query"); //no array or object: abort
                                lastResult = subelement;
                            }

                            state = STATE_COMMAND_EXECUTED;
                            break;
                        }
                        // don't break parsing when the char is required for the next argument
                        breakParsing = false;

                        // pop the stack and return the result to the current command arguments
                        close_out_params();

                        // don't stringify the json in case of a string to avoid doublequotes
                        if (lastResult.isStr())
                            curarg = lastResult.get_str();
                        else
                            curarg = lastResult.write(2);

                        // if we have a non empty result, use it as stack argument otherwise as general result
                        if (curarg.size())
                        {
                            if (stack.size())
                                add_to_current_stack(curarg, /*computed=*/true);
                            else
                                strResult = curarg;
                        }
                        curarg.clear();
                        // assume eating space state
                        state = STATE_EATING_SPACES;
                }
                if (breakParsing)
                    break;
                [[fallthrough]];
            }
            case STATE_ARGUMENT: // In or after argument
            case STATE_EATING_SPACES_IN_ARG:
            case STATE_EATING_SPACES_IN_BRACKETS:
            case STATE_EATING_SPACES: // Handle runs of whitespace
                switch(ch)
            {
                case '"': state = STATE_DOUBLEQUOTED; break;
                case '\'': state = STATE_SINGLEQUOTED; break;
                case '\\': state = STATE_ESCAPE_OUTER; break;
                case '(': case ')': case '\n':
                    if (state == STATE_EATING_SPACES_IN_ARG)
                        throw std::runtime_error("Invalid Syntax");
                    if (state == STATE_ARGUMENT)
                    {
                        if (ch == '(' && stack.size() && stack.back().size() > 0)
                        {
                            if (nDepthInsideSensitive) {
                                ++nDepthInsideSensitive;
                            }
                            stack.push_back(std::vector<std::string>());
                            computed_words.emplace_back();
                        }

                        // don't allow commands after executed commands on baselevel
                        if (!stack.size())
                            throw std::runtime_error("Invalid Syntax");

                        add_to_current_stack(curarg);
                        curarg.clear();
                        state = STATE_EATING_SPACES_IN_BRACKETS;
                    }
                    if ((ch == ')' || ch == '\n') && stack.size() > 0)
                    {
                        frame_close_pos = ch == ')' ? chpos : std::string::npos;
                        last_reply_shows_secrets = ReplyShowsSecrets(stack.back(), computed_words.back());
                        if (fExecute) {
                            // Convert argument list to JSON objects in method-dependent way,
                            // and pass it along with the method name to the dispatcher.
                            UniValue params;
                            try {
                                params = RPCConvertValues(stack.back()[0], std::vector<std::string>(stack.back().begin() + 1, stack.back().end()));
                            } catch (const std::runtime_error&) {
                                // The message repeats the argument that does not parse: a hidden
                                // argument, or what a hidden nested command returned.
                                if (has_hidden_args) throw std::runtime_error("Error parsing JSON: (…)");
                                throw;
                            }
                            std::string method = stack.back()[0];
                            std::string uri;
#ifdef ENABLE_WALLET
                            if (wallet_model) {
                                QByteArray encodedName = QUrl::toPercentEncoding(wallet_model->getWalletName());
                                uri = "/wallet/"+std::string(encodedName.constData(), encodedName.length());
                            }
#endif
                            assert(node);
                            try {
                                lastResult = node->executeRpc(method, params, uri);
                            } catch (const UniValue& error) {
                                // An error can repeat an argument, such as a key a descriptor
                                // does not accept, also changed: only its code stays.
                                if (!has_hidden_args) throw;
                                const UniValue& code = find_value(error, "code");
                                const UniValue& message = find_value(error, "message");
                                if (code.isNum() && message.isStr()) {
                                    throw JSONRPCError(code.get_int(), ShownError(message.get_str()));
                                }
                                throw std::runtime_error(HIDDEN_ERROR);
                            } catch (const std::exception& e) {
                                if (!has_hidden_args) throw;
                                throw std::runtime_error(ShownError(e.what()));
                            }
                        }

                        state = STATE_COMMAND_EXECUTED;
                        curarg.clear();
                    }
                    break;
                case ' ': case ',': case '\t':
                    if(state == STATE_EATING_SPACES_IN_ARG && curarg.empty() && ch == ',')
                        throw std::runtime_error("Invalid Syntax");

                    else if(state == STATE_ARGUMENT) // Space ends argument
                    {
                        add_to_current_stack(curarg);
                        curarg.clear();
                    }
                    if ((state == STATE_EATING_SPACES_IN_BRACKETS || state == STATE_ARGUMENT) && ch == ',')
                    {
                        state = STATE_EATING_SPACES_IN_ARG;
                        break;
                    }
                    state = STATE_EATING_SPACES;
                    break;
                default: curarg += ch; state = STATE_ARGUMENT;
            }
                break;
            case STATE_SINGLEQUOTED: // Single-quoted string
                switch(ch)
            {
                case '\'': state = STATE_ARGUMENT; break;
                default: curarg += ch;
            }
                break;
            case STATE_DOUBLEQUOTED: // Double-quoted string
                switch(ch)
            {
                case '"': state = STATE_ARGUMENT; break;
                case '\\': state = STATE_ESCAPE_DOUBLEQUOTED; break;
                default: curarg += ch;
            }
                break;
            case STATE_ESCAPE_OUTER: // '\' outside quotes
                curarg += ch; state = STATE_ARGUMENT;
                break;
            case STATE_ESCAPE_DOUBLEQUOTED: // '\' in double-quoted text
                if(ch != '"' && ch != '\\') curarg += '\\'; // keep '\' for everything but the quote and '\' itself
                curarg += ch; state = STATE_DOUBLEQUOTED;
                break;
        }
    }
    if (pstrFilteredOut) {
        if (STATE_COMMAND_EXECUTED == state) {
            assert(!stack.empty());
            close_out_params();
        }
        // A hidden command still open at the end, behind an inner parenthesis
        // left unclosed, is hidden to the end of the line.
        if (nDepthInsideSensitive) filter_ranges.emplace_back(filter_begin_pos, strCommand.size());
        // Ranges that touch become one, as when a hidden nested command gives
        // the subcommand: "bls(fromsecret(…))".
        std::sort(filter_ranges.begin(), filter_ranges.end());
        std::vector<std::pair<size_t, size_t>> merged;
        for (const auto& range : filter_ranges) {
            if (!merged.empty() && range.first <= merged.back().second) {
                merged.back().second = std::max(merged.back().second, range.second);
            } else {
                merged.push_back(range);
            }
        }
        *pstrFilteredOut = strCommand;
        for (auto i = merged.rbegin(); i != merged.rend(); ++i) {
            pstrFilteredOut->replace(i->first, i->second - i->first, "(…)");
        }
    }
    if (reply_shows_secrets) *reply_shows_secrets = last_reply_shows_secrets;
    if (line_has_hidden_args) *line_has_hidden_args = has_hidden_args;
    switch(state) // final state
    {
        case STATE_COMMAND_EXECUTED:
            if (lastResult.isStr())
                strResult = lastResult.get_str();
            else
                strResult = lastResult.write(2);
            [[fallthrough]];
        case STATE_ARGUMENT:
        case STATE_EATING_SPACES:
            return true;
        default: // ERROR to end in one of the other states
            return false;
    }
}

QString RPCConsole::consoleHelp(const std::vector<std::string>& listed)
{
    const auto offered = [&listed](const std::string& name) {
        return std::find(listed.begin(), listed.end(), name) != listed.end();
    };
    // Every line is shown as it is typed, so the commands stay out of the
    // translated text. A line is left out when the command it names is not
    // offered: a build without the wallet has no wallet commands.
    struct Step {
        const char* typed;
        const char* command;
        QString what;
    };
    const std::vector<Step> steps{
        //: help-console: what typing the command on the left does.
        {"help", "help", tr("lists the commands by topic")},
        //: help-console: what typing the command on the left does.
        {"help getstakinginfo", "getstakinginfo", tr("describes one command")},
        //: help-console: what typing the command on the left does.
        {"help protx info", "protx info", tr("describes one subcommand")},
        //: help-console: what typing the command on the left does.
        {"getwalletinfo", "getwalletinfo", tr("the state of the selected wallet")},
        //: help-console: what typing the command on the left does.
        {"getstakinginfo", "getstakinginfo", tr("the staking state of every wallet on the staking list")},
        //: help-console: what typing the command on the left does.
        {"mnsync status", "mnsync", tr("how far this node has synced")},
        //: help-console: what typing the command on the left does.
        {"masternode count", "masternode count", tr("how many masternodes this node knows of")},
        //: help-console: what typing the command on the left does.
        {"dslstatus", "dslstatus", tr("what this node's Sentinel probe sees in the current epoch")},
    };
    // The console's font is proportional, so the lines are not padded into columns.
    QString text = "\n" + tr("Getting started") + "\n";
    for (const Step& step : steps) {
        if (!offered(step.command)) continue;
        text += QStringLiteral("   %1 - %2\n").arg(QString::fromLatin1(step.typed), step.what);
    }
    text += "\n";
    if (offered("getwalletinfo")) {
        text += tr("A command that works on a wallet uses the wallet chosen in the Wallet list above. "
                   "While only one wallet is loaded the list stays hidden, and that wallet is used.") + "\n";
    }
    //: help-console. %1 is the name of the command-line client.
    text += tr("The examples in the help of a command are written for %1 and for curl. "
               "Here, type only the command and its arguments.").arg("defcon-cli") + "\n\n";

    text += tr("How to type a command") + "\n";
    //: help-console: the label in front of an example command.
    const QString example = tr("example:");
    const auto rule = [&](const QString& what, std::initializer_list<const char*> typed) {
        text += what + "\n";
        bool first = true;
        for (const char* line : typed) {
            text += QStringLiteral("   %1 %2\n").arg((first ? example : QString()).leftJustified(12), QString::fromLatin1(line));
            first = false;
        }
        text += "\n";
    };
    rule(tr("This console accepts RPC commands using the standard syntax."), {"getblockhash 0"});
    rule(tr("This console can also accept RPC commands using the parenthesized syntax."), {"getblockhash(0)"});
    rule(tr("Commands may be nested when specified with the parenthesized syntax."), {"getblock(getblockhash(0) 1)"});
    rule(tr("A space or a comma can be used to delimit arguments for either syntax."), {"getblockhash 0", "getblockhash,0"});
    rule(tr("Named results can be queried with a non-quoted key string in brackets using the parenthesized syntax."),
         {"getblock(getblockhash(0) 1)[tx]"});
    rule(tr("Results without keys can be queried with an integer in brackets using the parenthesized syntax."),
         {"getblock(getblockhash(0),1)[tx][0]"});
    return text;
}

void RPCExecutor::request(const QString &command, const WalletModel* wallet_model)
{
    try
    {
        std::string result;
        std::string executableCommand = command.toStdString() + "\n";

        // Catch the console-only-help command before RPC call is executed and reply with help text as-if a RPC reply.
        if(executableCommand == "help-console\n") {
            Q_EMIT reply(RPCConsole::CMD_REPLY, RPCConsole::consoleHelp(m_node.listRpcCommands()));
            return;
        }
        if (!RPCConsole::RPCExecuteCommandLine(m_node, result, executableCommand, nullptr, wallet_model)) {
            Q_EMIT reply(RPCConsole::CMD_ERROR, QString("Parse error: unbalanced ' or \""));
            return;
        }

        Q_EMIT reply(RPCConsole::CMD_REPLY, QString::fromStdString(result));
    }
    catch (UniValue& objError)
    {
        try // Nice formatting for standard-format error
        {
            int code = find_value(objError, "code").get_int();
            std::string message = find_value(objError, "message").get_str();
            Q_EMIT reply(RPCConsole::CMD_ERROR, QString::fromStdString(message) + " (code " + QString::number(code) + ")");
        }
        catch (const std::runtime_error&) // raised when converting to invalid type, i.e. missing code or message
        {   // Show raw JSON object
            Q_EMIT reply(RPCConsole::CMD_ERROR, QString::fromStdString(objError.write()));
        }
    }
    catch (const std::exception& e)
    {
        Q_EMIT reply(RPCConsole::CMD_ERROR, QString("Error: ") + QString::fromStdString(e.what()));
    }
}

RPCConsole::RPCConsole(interfaces::Node& node, QWidget* parent, Qt::WindowFlags flags) :
    QWidget(parent, flags),
    m_node(node),
    ui(new Ui::RPCConsole)
{
    ui->setupUi(this);

    GUIUtil::setFont({ui->label_9,
                      ui->labelNetwork,
                      ui->label_10,
                      ui->labelMempoolTitle,
                      ui->peerHeading,
                      ui->label_repair_header,
                      ui->banHeading
                     }, GUIUtil::FontWeight::Bold, 16);

    GUIUtil::updateFonts();

    GUIUtil::disableMacFocusRect(this);

    QSettings settings;
#ifdef ENABLE_WALLET
    if (WalletModel::isWalletEnabled()) {
        // RPCConsole widget is a window.
        m_window_geometry_restored = restoreGeometry(settings.value("RPCConsoleWindowGeometry").toByteArray());
        if (!m_window_geometry_restored && !GUIUtil::isModernTheme()) {
            // Keep the classic startup placement unchanged.
            move(QGuiApplication::primaryScreen()->availableGeometry().center() - frameGeometry().center());
        }
        ui->splitter->restoreState(settings.value("RPCConsoleWindowPeersTabSplitterSizes").toByteArray());
    } else
#endif // ENABLE_WALLET
    {
        // RPCConsole is a child widget.
        ui->splitter->restoreState(settings.value("RPCConsoleWidgetPeersTabSplitterSizes").toByteArray());
    }

    m_peer_widget_header_state = settings.value("PeersTabPeerHeaderState").toByteArray();
    m_banlist_widget_header_state = settings.value("PeersTabBanlistHeaderState").toByteArray();

    constexpr QChar nonbreaking_hyphen(8209);
    const std::vector<QString> CONNECTION_TYPE_DOC{
        //: Explanatory text for an inbound peer connection.
        tr("Inbound: initiated by peer"),
        /*: Explanatory text for an outbound peer connection that
            relays all network information. This is the default behavior for
            outbound connections. */
        tr("Outbound Full Relay: default"),
        /*: Explanatory text for an outbound peer connection that relays
            network information about blocks and not transactions or addresses. */
        tr("Outbound Block Relay: does not relay transactions or addresses"),
        /*: Explanatory text for an outbound peer connection that was
            established manually through one of several methods. The numbered
            arguments are stand-ins for the methods available to establish
            manual connections. */
        tr("Outbound Manual: added using RPC %1 or %2/%3 configuration options")
            .arg("addnode")
            .arg(QString(nonbreaking_hyphen) + "addnode")
            .arg(QString(nonbreaking_hyphen) + "connect"),
        /*: Explanatory text for a short-lived outbound peer connection that
            is used to test the aliveness of known addresses. */
        tr("Outbound Feeler: short-lived, for testing addresses"),
        /*: Explanatory text for a short-lived outbound peer connection that is used
            to request addresses from a peer. */
        tr("Outbound Address Fetch: short-lived, for soliciting addresses")};
    const QString connection_types_list{"<ul><li>" + Join(CONNECTION_TYPE_DOC, QString("</li><li>")) + "</li></ul>"};
    ui->peerConnectionTypeLabel->setToolTip(ui->peerConnectionTypeLabel->toolTip().arg(connection_types_list));
    const std::vector<QString> TRANSPORT_TYPE_DOC{
        //: Explanatory text for "detecting" transport type.
        tr("detecting: peer could be v1 or v2"),
        //: Explanatory text for v1 transport type.
        tr("v1: unencrypted, plaintext transport protocol"),
        //: Explanatory text for v2 transport type.
        tr("v2: BIP324 encrypted transport protocol")};
    const QString transport_types_list{"<ul><li>" + Join(TRANSPORT_TYPE_DOC, QString("</li><li>")) + "</li></ul>"};
    ui->peerTransportTypeLabel->setToolTip(ui->peerTransportTypeLabel->toolTip().arg(transport_types_list));
    const QString hb_list{"<ul><li>\""
        + ts.to + "\" – " + tr("we selected the peer for high bandwidth relay") + "</li><li>\""
        + ts.from + "\" – " + tr("the peer selected us for high bandwidth relay") + "</li><li>\""
        + ts.no + "\" – " + tr("no high bandwidth relay selected") + "</li></ul>"};
    ui->peerHighBandwidthLabel->setToolTip(ui->peerHighBandwidthLabel->toolTip().arg(hb_list));
    ui->dataDir->setToolTip(ui->dataDir->toolTip().arg(QString(nonbreaking_hyphen) + "datadir"));
    ui->blocksDir->setToolTip(ui->blocksDir->toolTip().arg(QString(nonbreaking_hyphen) + "blocksdir"));
    ui->openDebugLogfileButton->setToolTip(ui->openDebugLogfileButton->toolTip().arg(PACKAGE_NAME));

    setButtonIcons();

    // Install event filter for up and down arrow
    ui->lineEdit->installEventFilter(this);
    ui->lineEdit->setMaxLength(16 * 1024 * 1024);
    ui->messagesWidget->installEventFilter(this);

    connect(ui->clearButton, &QAbstractButton::clicked, [this] { clear(); });
    connect(ui->fontBiggerButton, &QAbstractButton::clicked, this, &RPCConsole::fontBigger);
    connect(ui->fontSmallerButton, &QAbstractButton::clicked, this, &RPCConsole::fontSmaller);
    connect(ui->btnClearTrafficGraph, &QPushButton::clicked, ui->trafficGraph, &TrafficGraphWidget::clear);

    // disable the wallet selector by default
    ui->WalletSelector->setVisible(false);
    ui->WalletSelectorLabel->setVisible(false);

    // Wallet Repair Buttons
    // Disable wallet repair options that require a wallet (enable them later when a wallet is added)
    ui->btn_rescan1->setEnabled(false);
    ui->btn_rescan2->setEnabled(false);
    connect(ui->btn_rescan1, &QPushButton::clicked, this, &RPCConsole::walletRescan1);
    connect(ui->btn_rescan2, &QPushButton::clicked, this, &RPCConsole::walletRescan2);
    connect(ui->btn_reindex, &QPushButton::clicked, this, &RPCConsole::walletReindex);

    // Register RPC timer interface
    rpcTimerInterface = new QtRPCTimerInterface();
    // avoid accidentally overwriting an existing, non QTThread
    // based timer interface
    m_node.rpcSetTimerInterfaceIfUnset(rpcTimerInterface);

    setTrafficGraphRange(INITIAL_TRAFFIC_GRAPH_SETTING);
    updateDetailWidget();

    setFontSize(settings.value(fontSizeSettingsKey, QFontInfo(GUIUtil::fixedPitchFont()).pointSize()).toInt());

    // The Commands page: the help's commands by topic. "Put in console" only fills the input line.
    m_command_browser = new CommandBrowser(m_node, ui->pageCommands);
    ui->pageCommands->layout()->addWidget(m_command_browser);
    connect(m_command_browser, &CommandBrowser::putInConsole, this, [this](const QString& command) {
        showPage(ToUnderlying(TabTypes::CONSOLE));
        ui->lineEdit->setText(command);
        ui->lineEdit->setFocus();
    });

    // In the order of TabTypes.
    pageButtons = new QButtonGroup(this);
    pageButtons->addButton(ui->btnInfo, pageButtons->buttons().size());
    pageButtons->addButton(ui->btnConsole, pageButtons->buttons().size());
    pageButtons->addButton(ui->btnCommands, pageButtons->buttons().size());
    pageButtons->addButton(ui->btnNetTraffic, pageButtons->buttons().size());
    pageButtons->addButton(ui->btnPeers, pageButtons->buttons().size());
    pageButtons->addButton(ui->btnRepair, pageButtons->buttons().size());
    connect(pageButtons, &QButtonGroup::idClicked, this, &RPCConsole::showPage);

    showPage(ToUnderlying(TabTypes::INFO));

    reloadThemedWidgets();

    GUIUtil::handleCloseWindowShortcut(this);
}

RPCConsole::~RPCConsole()
{
    QSettings settings;
#ifdef ENABLE_WALLET
    if (WalletModel::isWalletEnabled()) {
        // RPCConsole widget is a window.
        settings.setValue("RPCConsoleWindowGeometry", saveGeometry());
        settings.setValue("RPCConsoleWindowPeersTabSplitterSizes", ui->splitter->saveState());
    } else
#endif // ENABLE_WALLET
    {
        // RPCConsole is a child widget.
        settings.setValue("RPCConsoleWidgetPeersTabSplitterSizes", ui->splitter->saveState());
    }

    settings.setValue("PeersTabPeerHeaderState", m_peer_widget_header_state);
    settings.setValue("PeersTabBanlistHeaderState", m_banlist_widget_header_state);

    m_node.rpcUnsetTimerInterface(rpcTimerInterface);
    delete rpcTimerInterface;
    delete pageButtons;
    delete ui;
}

bool RPCConsole::eventFilter(QObject* obj, QEvent *event)
{
    if (obj == windowHandle()) {
        if (event->type() == QEvent::Expose && m_fit_on_show) {
            QTimer::singleShot(0, this, &RPCConsole::fitModernWindowGeometry);
        }
        // Native-window events must not enter the child line-edit key filter.
        return QWidget::eventFilter(obj, event);
    }
    if(event->type() == QEvent::KeyPress) // Special key handling
    {
        QKeyEvent *keyevt = static_cast<QKeyEvent*>(event);
        int key = keyevt->key();
        Qt::KeyboardModifiers mod = keyevt->modifiers();
        switch(key)
        {
        case Qt::Key_Up: if(obj == ui->lineEdit) { browseHistory(-1); return true; } break;
        case Qt::Key_Down: if(obj == ui->lineEdit) { browseHistory(1); return true; } break;
        case Qt::Key_PageUp: /* pass paging keys to messages widget */
        case Qt::Key_PageDown:
            if (obj == ui->lineEdit) {
                QApplication::sendEvent(ui->messagesWidget, keyevt);
                return true;
            }
            break;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            // forward these events to lineEdit
            if (obj == autoCompleter->popup()) {
                QApplication::sendEvent(ui->lineEdit, keyevt);
                autoCompleter->popup()->hide();
                return true;
            }
            break;
        default:
            // Typing in messages widget brings focus to line edit, and redirects key there
            // Exclude most combinations and keys that emit no text, except paste shortcuts
            if(obj == ui->messagesWidget && (
                  (!mod && !keyevt->text().isEmpty() && key != Qt::Key_Tab) ||
                  ((mod & Qt::ControlModifier) && key == Qt::Key_V) ||
                  ((mod & Qt::ShiftModifier) && key == Qt::Key_Insert)))
            {
                ui->lineEdit->setFocus();
                QApplication::sendEvent(ui->lineEdit, keyevt);
                return true;
            }
        }
    }
    return QWidget::eventFilter(obj, event);
}

void RPCConsole::setClientModel(ClientModel *model, int bestblock_height, int64_t bestblock_date, uint256 bestblock_hash, double verification_progress)
{
    clientModel = model;

    bool wallet_enabled{false};
#ifdef ENABLE_WALLET
    wallet_enabled = WalletModel::isWalletEnabled();
#endif // ENABLE_WALLET
    if (model && !wallet_enabled) {
        // Show warning, for example if this is a prerelease version
        connect(model, &ClientModel::alertsChanged, this, &RPCConsole::updateAlerts);
        updateAlerts(model->getStatusBarWarnings());
    }

    ui->trafficGraph->setClientModel(model);
    if (model && clientModel->getPeerTableModel() && clientModel->getBanTableModel()) {
        // Keep up to date with client
        setNumConnections(model->getNumConnections());
        connect(model, &ClientModel::numConnectionsChanged, this, &RPCConsole::setNumConnections);

        setNumBlocks(bestblock_height, QDateTime::fromSecsSinceEpoch(bestblock_date), QString::fromStdString(bestblock_hash.ToString()), verification_progress, SyncType::BLOCK_SYNC);
        connect(model, &ClientModel::numBlocksChanged, this, &RPCConsole::setNumBlocks);

        connect(model, &ClientModel::chainLockChanged, this, &RPCConsole::setChainLock);

        updateNetworkState();
        connect(model, &ClientModel::networkActiveChanged, this, &RPCConsole::setNetworkActive);

        connect(model, &ClientModel::masternodeListChanged, this, &RPCConsole::updateMasternodeCount);
        clientModel->refreshMasternodeList();

        connect(model, &ClientModel::mempoolSizeChanged, this, &RPCConsole::setMempoolSize);
        connect(model, &ClientModel::islockCountChanged, this, &RPCConsole::setInstantSendLockCount);


        // set up peer table
        ui->peerWidget->setModel(model->peerTableSortProxy());
        ui->peerWidget->verticalHeader()->hide();
        ui->peerWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
        ui->peerWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
        ui->peerWidget->setContextMenuPolicy(Qt::CustomContextMenu);

        if (!ui->peerWidget->horizontalHeader()->restoreState(m_peer_widget_header_state)) {
            ui->peerWidget->setColumnWidth(PeerTableModel::Address, ADDRESS_COLUMN_WIDTH);
            ui->peerWidget->setColumnWidth(PeerTableModel::Subversion, SUBVERSION_COLUMN_WIDTH);
            ui->peerWidget->setColumnWidth(PeerTableModel::Ping, PING_COLUMN_WIDTH);
        }
        ui->peerWidget->horizontalHeader()->setSectionResizeMode(PeerTableModel::Age, QHeaderView::ResizeToContents);
        ui->peerWidget->horizontalHeader()->setStretchLastSection(true);
        ui->peerWidget->setItemDelegateForColumn(PeerTableModel::NetNodeId, new PeerIdViewDelegate(this));

        // create peer table context menu
        peersTableContextMenu = new QMenu(this);
        //: Context menu action to copy the address of a peer
        peersTableContextMenu->addAction(tr("&Copy address"), [this] {
            GUIUtil::copyEntryData(ui->peerWidget, PeerTableModel::Address, Qt::DisplayRole);
        });
        peersTableContextMenu->addSeparator();
        peersTableContextMenu->addAction(tr("&Disconnect"), this, &RPCConsole::disconnectSelectedNode);
        peersTableContextMenu->addAction(ts.ban_for + " " + tr("1 &hour"), [this] { banSelectedNode(60 * 60); });
        peersTableContextMenu->addAction(ts.ban_for + " " + tr("1 d&ay"), [this] { banSelectedNode(60 * 60 * 24); });
        peersTableContextMenu->addAction(ts.ban_for + " " + tr("1 &week"), [this] { banSelectedNode(60 * 60 * 24 * 7); });
        peersTableContextMenu->addAction(ts.ban_for + " " + tr("1 &year"), [this] { banSelectedNode(60 * 60 * 24 * 365); });
        connect(ui->peerWidget, &QTableView::customContextMenuRequested, this, &RPCConsole::showPeersTableContextMenu);

        // peer table signal handling - update peer details when selecting new node
        connect(ui->peerWidget->selectionModel(), &QItemSelectionModel::selectionChanged, this, &RPCConsole::updateDetailWidget);
        connect(model->getPeerTableModel(), &QAbstractItemModel::dataChanged, this, [this] { updateDetailWidget(); });

        // set up ban table
        ui->banlistWidget->setModel(model->getBanTableModel());
        ui->banlistWidget->verticalHeader()->hide();
        ui->banlistWidget->setSelectionBehavior(QAbstractItemView::SelectRows);
        ui->banlistWidget->setSelectionMode(QAbstractItemView::SingleSelection);
        ui->banlistWidget->setContextMenuPolicy(Qt::CustomContextMenu);

        if (!ui->banlistWidget->horizontalHeader()->restoreState(m_banlist_widget_header_state)) {
            ui->banlistWidget->setColumnWidth(BanTableModel::Address, BANSUBNET_COLUMN_WIDTH);
            ui->banlistWidget->setColumnWidth(BanTableModel::Bantime, BANTIME_COLUMN_WIDTH);
        }
        ui->banlistWidget->horizontalHeader()->setSectionResizeMode(BanTableModel::Address, QHeaderView::ResizeToContents);
        ui->banlistWidget->horizontalHeader()->setStretchLastSection(true);

        // create ban table context menu
        banTableContextMenu = new QMenu(this);
        /*: Context menu action to copy the IP/Netmask of a banned peer.
            IP/Netmask is the combination of a peer's IP address and its Netmask.
            For IP address see: https://en.wikipedia.org/wiki/IP_address */
        banTableContextMenu->addAction(tr("&Copy IP/Netmask"), [this] {
            GUIUtil::copyEntryData(ui->banlistWidget, BanTableModel::Address, Qt::DisplayRole);
        });
        banTableContextMenu->addSeparator();
        banTableContextMenu->addAction(tr("&Unban"), this, &RPCConsole::unbanSelectedNode);
        connect(ui->banlistWidget, &QTableView::customContextMenuRequested, this, &RPCConsole::showBanTableContextMenu);

        // ban table signal handling - clear peer details when clicking a peer in the ban table
        connect(ui->banlistWidget, &QTableView::clicked, this, &RPCConsole::clearSelectedNode);
        // ban table signal handling - ensure ban table is shown or hidden (if empty)
        connect(model->getBanTableModel(), &BanTableModel::layoutChanged, this, &RPCConsole::showOrHideBanTableIfRequired);
        showOrHideBanTableIfRequired();

        // Provide initial values
        ui->clientVersion->setText(model->formatFullVersion());
        ui->clientUserAgent->setText(model->formatSubVersion());
        ui->dataDir->setText(model->dataDir());
        ui->blocksDir->setText(model->blocksDir());
        ui->startupTime->setText(model->formatClientStartupTime());
        ui->networkName->setText(QString::fromStdString(Params().NetworkIDString()));

        // Setup autocomplete and attach it. It offers what the help lists, by
        // the same rule; a command left out still runs when typed in full.
        QStringList wordList;
        std::vector<std::string> commandList = m_node.listRpcCommands();
        for (size_t i = 0; i < commandList.size(); ++i)
        {
            wordList << commandList[i].c_str();
            wordList << ("help " + commandList[i]).c_str();
        }

        wordList << "help-console";
        wordList.sort();
        autoCompleter = new QCompleter(wordList, this);
        autoCompleter->popup()->setItemDelegate(new QStyledItemDelegate(this));
        autoCompleter->popup()->setObjectName("rpcAutoCompleter");
        autoCompleter->setModelSorting(QCompleter::CaseSensitivelySortedModel);
        // ui->lineEdit is initially disabled because running commands is only
        // possible from now on.
        ui->lineEdit->setEnabled(true);
        ui->lineEdit->setCompleter(autoCompleter);
        autoCompleter->popup()->installEventFilter(this);
        // Start thread to execute RPC commands.
        startExecutor();
    }
    if (!model) {
        // Client model is being set to 0, this means shutdown() is about to be called.
        thread.quit();
        thread.wait();
    }
}

#ifdef ENABLE_WALLET
void RPCConsole::addWallet(WalletModel * const walletModel)
{
    // use name for text and wallet model for internal data object (to allow to move to a wallet id later)
    ui->WalletSelector->addItem(walletModel->getDisplayName(), QVariant::fromValue(walletModel));
    if (ui->WalletSelector->count() == 2) {
        if (!isVisible()) {
            // First wallet added, set to default so long as the window isn't presently visible (and potentially in use)
            ui->WalletSelector->setCurrentIndex(1);
        }
        // The only loaded wallet
        ui->btn_rescan1->setEnabled(true);
        ui->btn_rescan2->setEnabled(true);
        QString wallet_path = GUIUtil::PathToQString(GetWalletDir()) + QDir::separator().toLatin1();
        QString wallet_name = walletModel->getWalletName().isEmpty() ? "wallet.dat" : walletModel->getWalletName();
        ui->wallet_path->setText(wallet_path + wallet_name);
    } else {
        ui->WalletSelector->setVisible(true);
        ui->WalletSelectorLabel->setVisible(true);
        // No wallet recovery for multiple loaded wallets
        ui->btn_rescan1->setEnabled(false);
        ui->btn_rescan2->setEnabled(false);
        ui->wallet_path->clear();
    }
}

void RPCConsole::removeWallet(WalletModel * const walletModel)
{
    ui->WalletSelector->removeItem(ui->WalletSelector->findData(QVariant::fromValue(walletModel)));
    if (ui->WalletSelector->count() == 2) {
        ui->WalletSelector->setVisible(false);
        ui->WalletSelectorLabel->setVisible(false);
        // Back to the only loaded wallet
        ui->btn_rescan1->setEnabled(true);
        ui->btn_rescan2->setEnabled(true);
        WalletModel* wallet_model = ui->WalletSelector->itemData(1).value<WalletModel*>();
        QString wallet_path = GUIUtil::PathToQString(GetWalletDir()) + QDir::separator().toLatin1();
        QString wallet_name = wallet_model->getWalletName().isEmpty() ? "wallet.dat" : wallet_model->getWalletName();
        ui->wallet_path->setText(wallet_path + wallet_name);
    } else {
        // No wallet recovery for multiple loaded wallets
        ui->btn_rescan1->setEnabled(false);
        ui->btn_rescan2->setEnabled(false);
        ui->wallet_path->clear();
    }
}
#endif

static QString categoryClass(int category)
{
    switch(category)
    {
    case RPCConsole::CMD_REQUEST:  return "cmd-request"; break;
    case RPCConsole::CMD_REPLY:    return "cmd-reply"; break;
    case RPCConsole::CMD_ERROR:    return "cmd-error"; break;
    default:                       return "misc";
    }
}

void RPCConsole::fontBigger()
{
    setFontSize(consoleFontSize+1);
}

void RPCConsole::fontSmaller()
{
    setFontSize(consoleFontSize-1);
}

void RPCConsole::setFontSize(int newSize)
{
    QSettings settings;

    //don't allow an insane font size
    if (newSize < FONT_RANGE.width() || newSize > FONT_RANGE.height())
        return;

    // temp. store the console content
    QString str = ui->messagesWidget->toHtml();

    // replace font tags size in current content
    str.replace(QString("font-size:%1pt").arg(consoleFontSize), QString("font-size:%1pt").arg(newSize));

    // store the new font size
    consoleFontSize = newSize;
    settings.setValue(fontSizeSettingsKey, consoleFontSize);

    // clear console (reset icon sizes, default stylesheet) and re-add the content
    float oldPosFactor = 1.0 / ui->messagesWidget->verticalScrollBar()->maximum() * ui->messagesWidget->verticalScrollBar()->value();
    clear(/* keep_prompt */ true);
    ui->messagesWidget->setHtml(str);
    ui->messagesWidget->verticalScrollBar()->setValue(oldPosFactor * ui->messagesWidget->verticalScrollBar()->maximum());
}

/** Restart wallet with "-rescan=1" */
void RPCConsole::walletRescan1()
{
    buildParameterlist(RESCAN1);
}

/** Restart wallet with "-rescan=2" */
void RPCConsole::walletRescan2()
{
    buildParameterlist(RESCAN2);
}

/** Restart wallet with "-reindex" */
void RPCConsole::walletReindex()
{
    buildParameterlist(REINDEX);
}

void RPCConsole::restartClient()
{
    buildParameterlist(QString());
}

/** Build command-line parameter list for restart */
void RPCConsole::buildParameterlist(QString arg)
{
    // Get command-line arguments and remove the application name
    QStringList args;

    for (const auto& [key, values] : gArgs.GetCommandLineArgs()) {
        for (const auto& value : values) {
            if (value.getValStr().empty()) {
                args << QString::fromStdString("-" + key);
            } else {
                args << QString::fromStdString("-" + key + "=" + value.getValStr());
            }
        }
    }

    // Remove existing repair-options
    args.removeAll(RESCAN1);
    args.removeAll(RESCAN2);
    args.removeAll(REINDEX);

    // Append a repair parameter when this restart was requested by the repair tab.
    if (!arg.isEmpty()) {
        args.append(arg);
    }

    // Send command-line arguments to BitcoinGUI::handleRestart()
    Q_EMIT handleRestart(args);
}

void RPCConsole::clear(bool keep_prompt)
{
    ui->messagesWidget->clear();
    if (!keep_prompt) ui->lineEdit->clear();
    ui->lineEdit->setFocus();

    // Set default style sheet
#ifdef Q_OS_MAC
    ui->messagesWidget->setFont(GUIUtil::fixedPitchFont(/*use_embedded_font=*/true));
#else
    ui->messagesWidget->setFont(GUIUtil::fixedPitchFont());
#endif
    ui->messagesWidget->document()->setDefaultStyleSheet(
        QString(
                "table { }"
                "td.time { " + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_SECONDARY) + " font-size: %1pt; } "
                "td.message { " + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_PRIMARY) + " font-size: %1pt; white-space:pre-wrap; } "
                "td.cmd-request, b { " + GUIUtil::getLinkStyleQString(GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_COMMAND)) + " } "
                "td.cmd-error, .secwarning { " + GUIUtil::getThemedStyleQString(GUIUtil::ThemedStyle::TS_ERROR) + " }"
            ).arg(consoleFontSize)
        );

    static const QString welcome_message =
        /*: RPC console welcome message.
            Placeholders %7 and %8 are style tags for the warning content, and
            they are not space separated from the rest of the text intentionally. */
        tr("Welcome to the %1 RPC console.\n"
           "Use up and down arrows to navigate history, and %2 to clear screen.\n"
           "Use %3 and %4 to increase or decrease the font size.\n"
           "Type %5 for an overview of available commands.\n"
           "For more information on using this console, type %6.\n"
           "\n"
           "%7WARNING: Scammers have been active, telling users to type"
           " commands here, stealing their wallet contents. Do not use this console"
           " without fully understanding the ramifications of a command.%8")
            .arg(PACKAGE_NAME,
                 "<b>" + ui->clearButton->shortcut().toString(QKeySequence::NativeText) + "</b>",
                 "<b>" + ui->fontBiggerButton->shortcut().toString(QKeySequence::NativeText) + "</b>",
                 "<b>" + ui->fontSmallerButton->shortcut().toString(QKeySequence::NativeText) + "</b>",
                 "<b>help</b>",
                 "<b>help-console</b>",
                 "<span class=\"secwarning\">",
                 "<span>");

    message(CMD_REPLY, welcome_message, true);
}

void RPCConsole::keyPressEvent(QKeyEvent *event)
{
    if(windowType() != Qt::Widget && event->key() == Qt::Key_Escape)
    {
        close();
    }
}

void RPCConsole::message(int category, const QString &message, bool html)
{
    QTime time = QTime::currentTime();
    QString timeString = time.toString();
    QString out;
    out += "<table><tr><td class=\"time\" width=\"65\">" + timeString + "</td>";
    out += "<td class=\"message " + categoryClass(category) + "\" valign=\"middle\">";
    if(html)
        out += message;
    else
        out += GUIUtil::HtmlEscape(message, false);
    out += "</td></tr></table>";
    ui->messagesWidget->append(out);
}

void RPCConsole::updateNetworkState()
{
    QString connections = QString::number(clientModel->getNumConnections()) + " (";
    connections += tr("In:") + " " + QString::number(clientModel->getNumConnections(CONNECTIONS_IN)) + " / ";
    connections += tr("Out:") + " " + QString::number(clientModel->getNumConnections(CONNECTIONS_OUT)) + ")";

    if(!clientModel->node().getNetworkActive()) {
        connections += " (" + tr("Network activity disabled") + ")";
    }

    ui->numberOfConnections->setText(connections);
}

void RPCConsole::setNumConnections(int count)
{
    if (!clientModel)
        return;

    updateNetworkState();
}

void RPCConsole::setNetworkActive(bool networkActive)
{
    updateNetworkState();
}

void RPCConsole::setNumBlocks(int count, const QDateTime& blockDate, const QString& blockHash, double nVerificationProgress, SyncType synctype)
{
    if (synctype == SyncType::BLOCK_SYNC) {
        ui->numberOfBlocks->setText(QString::number(count));
        ui->lastBlockTime->setText(blockDate.toString());
        ui->lastBlockHash->setText(blockHash);
    }
}

void RPCConsole::setChainLock(const QString& bestChainLockHash, int bestChainLockHeight)
{
    ui->bestChainLockHash->setText(bestChainLockHash);
    ui->bestChainLockHeight->setText(QString::number(bestChainLockHeight));
}

void RPCConsole::updateMasternodeCount()
{
    if (!clientModel) {
        return;
    }
    auto mnList = clientModel->getMasternodeList().first;
    size_t total_mn_count = mnList.GetAllMNsCount();
    size_t total_enabled_mn_count = mnList.GetValidMNsCount();
    QString strMasternodeCount = tr("Total: %1 (Enabled: %2)")
        .arg(QString::number(total_mn_count))
        .arg(QString::number(total_enabled_mn_count));
    ui->masternodeCount->setText(strMasternodeCount);
}

void RPCConsole::setMempoolSize(long numberOfTxs, size_t dynUsage)
{
    ui->mempoolNumberTxs->setText(QString::number(numberOfTxs));

    if (dynUsage < 1000000)
        ui->mempoolSize->setText(QString::number(dynUsage/1000.0, 'f', 2) + " KB");
    else
        ui->mempoolSize->setText(QString::number(dynUsage/1000000.0, 'f', 2) + " MB");
}

void RPCConsole::setInstantSendLockCount(size_t count)
{
    ui->instantSendLockCount->setText(QString::number(count));
}

void RPCConsole::showPage(int index)
{
    std::vector<QWidget*> vecNormal;
    QAbstractButton* btnActive = pageButtons->button(index);
    for (QAbstractButton* button : pageButtons->buttons()) {
        if (button != btnActive) {
            vecNormal.push_back(button);
        }
    }

    GUIUtil::setFont({btnActive}, GUIUtil::FontWeight::Bold, 16);
    GUIUtil::setFont(vecNormal, GUIUtil::FontWeight::Normal, 16);
    GUIUtil::updateFonts();

    ui->stackedWidgetRPC->setCurrentIndex(index);
    btnActive->setChecked(true);
}

void RPCConsole::on_lineEdit_returnPressed()
{
    QString cmd = ui->lineEdit->text().trimmed();

    if (cmd.isEmpty()) {
        return;
    }

    std::string strFilteredCmd;
    bool reply_shows_secrets{false};
    try {
        std::string dummy;
        if (!RPCParseCommandLine(nullptr, dummy, cmd.toStdString(), false, &strFilteredCmd, nullptr, &reply_shows_secrets)) {
            // Failed to parse command, so we cannot even filter it for the history
            throw std::runtime_error("Invalid command line");
        }
    } catch (const std::exception& e) {
        QMessageBox::critical(this, "Error", QString("Error: ") + QString::fromStdString(e.what()));
        return;
    }

    // A special case allows to request shutdown even a long-running command is executed.
    if (cmd == QLatin1String("stop")) {
        std::string dummy;
        RPCExecuteCommandLine(m_node, dummy, cmd.toStdString());
        return;
    }

    if (m_is_executing) {
        return;
    }

    // Unlike clear(), setText() also drops the undo history, from which Ctrl+Z
    // would bring the command back, with any secret in it.
    ui->lineEdit->setText(QString());

#ifdef ENABLE_WALLET
    WalletModel* wallet_model = ui->WalletSelector->currentData().value<WalletModel*>();

    if (m_last_wallet_model != wallet_model) {
        if (wallet_model) {
            message(CMD_REQUEST, tr("Executing command using \"%1\" wallet").arg(wallet_model->getWalletName()));
        } else {
            message(CMD_REQUEST, tr("Executing command without any wallet"));
        }
        m_last_wallet_model = wallet_model;
    }
#endif // ENABLE_WALLET

    message(CMD_REQUEST, QString::fromStdString(strFilteredCmd));
    //: A console message indicating an entered command is currently being executed.
    message(CMD_REPLY, tr("Executing…"));
    m_is_executing = true;
    m_reply_shows_secrets = reply_shows_secrets;
    Q_EMIT cmdRequest(cmd, m_last_wallet_model);

    cmd = QString::fromStdString(strFilteredCmd);

    // Remove command, if already in history
    history.removeOne(cmd);
    // Append command to history
    history.append(cmd);
    // Enforce maximum history size
    while (history.size() > CONSOLE_HISTORY) {
        history.removeFirst();
    }
    // Set pointer to end of history
    historyPtr = history.size();

    // Scroll console view to end
    scrollToEnd();
}

void RPCConsole::browseHistory(int offset)
{
    // store current text when start browsing through the history
    if (historyPtr == history.size()) {
        cmdBeforeBrowsing = ui->lineEdit->text();
    }

    historyPtr += offset;
    if(historyPtr < 0)
        historyPtr = 0;
    if(historyPtr > history.size())
        historyPtr = history.size();
    QString cmd;
    if(historyPtr < history.size())
        cmd = history.at(historyPtr);
    else if (!cmdBeforeBrowsing.isNull()) {
        cmd = cmdBeforeBrowsing;
    }
    ui->lineEdit->setText(cmd);
}

void RPCConsole::startExecutor()
{
    RPCExecutor *executor = new RPCExecutor(m_node);
    executor->moveToThread(&thread);

    // Replies from executor object must go to this object
    connect(executor, &RPCExecutor::reply, this, [this](int category, const QString& command) {
        // Remove "Executing…" message.
        ui->messagesWidget->undo();
        if (category == CMD_REPLY && m_reply_shows_secrets) {
            //: A console warning above a reply that can show a private key, a seed or a recovery phrase. %1 is the shortcut that clears the console.
            message(CMD_ERROR, tr("Warning: the reply below can contain private keys or a recovery phrase. Anyone who sees them can take your coins. Never share them, and press %1 to clear the console when you are done.")
                                   .arg(ui->clearButton->shortcut().toString(QKeySequence::NativeText)));
        }
        message(category, command);
        scrollToEnd();
        m_is_executing = false;
    });

    // Requests from this object must go to executor
    connect(this, &RPCConsole::cmdRequest, executor, &RPCExecutor::request);

    // Make sure executor object is deleted in its own thread
    connect(&thread, &QThread::finished, executor, &RPCExecutor::deleteLater);

    // Default implementation of QThread::run() simply spins up an event loop in the thread,
    // which is what we want.
    thread.start();
    QTimer::singleShot(0, executor, []() {
        util::ThreadRename("qt-rpcconsole");
    });
}

void RPCConsole::on_stackedWidgetRPC_currentChanged(int index)
{
    if (ui->stackedWidgetRPC->widget(index) == ui->pageConsole) {
        ui->lineEdit->setFocus();
    } else if (ui->stackedWidgetRPC->widget(index) == ui->pageCommands) {
        m_command_browser->ensureLoaded();
        m_command_browser->setFocus();
    }
}

void RPCConsole::on_openDebugLogfileButton_clicked()
{
    GUIUtil::openDebugLogfile();
}

void RPCConsole::scrollToEnd()
{
    QScrollBar *scrollbar = ui->messagesWidget->verticalScrollBar();
    scrollbar->setValue(scrollbar->maximum());
}

void RPCConsole::on_sldGraphRange_valueChanged(int value)
{
    setTrafficGraphRange(static_cast<TrafficGraphData::GraphRange>(value));
}

void RPCConsole::setTrafficGraphRange(TrafficGraphData::GraphRange range)
{
    ui->trafficGraph->setGraphRangeMins(range);
    ui->lblGraphRange->setText(GUIUtil::formatDurationStr(std::chrono::minutes{TrafficGraphData::RangeMinutes[range]}));
}

void RPCConsole::updateDetailWidget()
{
    const QList<QModelIndex> selected_peers = GUIUtil::getEntryData(ui->peerWidget, PeerTableModel::NetNodeId);
    if (!clientModel || !clientModel->getPeerTableModel() || selected_peers.size() != 1) {
        ui->peersTabRightPanel->hide();
        ui->peerHeading->setText(tr("Select a peer to view detailed information."));
        return;
    }
    const auto stats = selected_peers.first().data(PeerTableModel::StatsRole).value<CNodeCombinedStats*>();
    // update the detail ui with latest node information
    QString peerAddrDetails(QString::fromStdString(stats->nodeStats.m_addr_name) + " ");
    peerAddrDetails += tr("(peer: %1)").arg(QString::number(stats->nodeStats.nodeid));
    if (!stats->nodeStats.addrLocal.empty())
        peerAddrDetails += "<br />" + tr("via %1").arg(QString::fromStdString(stats->nodeStats.addrLocal));
    ui->peerHeading->setText(peerAddrDetails);
    const auto time_now{GetTime<std::chrono::seconds>()};
    ui->peerConnTime->setText(GUIUtil::formatDurationStr(time_now - stats->nodeStats.m_connected));
    ui->peerLastBlock->setText(TimeDurationField(time_now, stats->nodeStats.m_last_block_time));
    ui->peerLastTx->setText(TimeDurationField(time_now, stats->nodeStats.m_last_tx_time));
    QString bip152_hb_settings;
    if (stats->nodeStats.m_bip152_highbandwidth_to) bip152_hb_settings = ts.to;
    if (stats->nodeStats.m_bip152_highbandwidth_from) bip152_hb_settings += (bip152_hb_settings.isEmpty() ? ts.from : QLatin1Char('/') + ts.from);
    if (bip152_hb_settings.isEmpty()) bip152_hb_settings = ts.no;
    ui->peerHighBandwidth->setText(bip152_hb_settings);
    ui->peerLastSend->setText(TimeDurationField(time_now, stats->nodeStats.m_last_send));
    ui->peerLastRecv->setText(TimeDurationField(time_now, stats->nodeStats.m_last_recv));
    ui->peerBytesSent->setText(GUIUtil::formatBytes(stats->nodeStats.nSendBytes));
    ui->peerBytesRecv->setText(GUIUtil::formatBytes(stats->nodeStats.nRecvBytes));
    ui->peerPingTime->setText(GUIUtil::formatPingTime(stats->nodeStats.m_last_ping_time));
    ui->peerMinPing->setText(GUIUtil::formatPingTime(stats->nodeStats.m_min_ping_time));
    ui->timeoffset->setText(GUIUtil::formatTimeOffset(stats->nodeStats.nTimeOffset));
    ui->peerVersion->setText(QString::number(stats->nodeStats.nVersion));
    ui->peerSubversion->setText(QString::fromStdString(stats->nodeStats.cleanSubVer));
    ui->peerConnectionType->setText(GUIUtil::ConnectionTypeToQString(stats->nodeStats.m_conn_type, /* prepend_direction */ true));
    ui->peerTransportType->setText(QString::fromStdString(TransportTypeAsString(stats->nodeStats.m_transport_type)));
    if (stats->nodeStats.m_transport_type == TransportProtocolType::V2) {
        ui->peerSessionIdLabel->setVisible(true);
        ui->peerSessionId->setVisible(true);
        ui->peerSessionId->setText(QString::fromStdString(stats->nodeStats.m_session_id));
    } else {
        ui->peerSessionIdLabel->setVisible(false);
        ui->peerSessionId->setVisible(false);
    }
    ui->peerNetwork->setText(GUIUtil::NetworkToQString(stats->nodeStats.m_network));
    if (stats->nodeStats.m_permission_flags == NetPermissionFlags::None) {
        ui->peerPermissions->setText(ts.na);
    } else {
        QStringList permissions;
        for (const auto& permission : NetPermissions::ToStrings(stats->nodeStats.m_permission_flags)) {
            permissions.append(QString::fromStdString(permission));
        }
        ui->peerPermissions->setText(permissions.join(" & "));
    }
    ui->peerMappedAS->setText(stats->nodeStats.m_mapped_as != 0 ? QString::number(stats->nodeStats.m_mapped_as) : ts.na);
    auto dmn = clientModel->getMasternodeList().first.GetMNByService(stats->nodeStats.addr);
    if (dmn == nullptr) {
        ui->peerNodeType->setText(tr("Regular"));
        ui->peerPoSeScore->setText(ts.na);
    } else {
        if (stats->nodeStats.verifiedProRegTxHash.IsNull()) {
            ui->peerNodeType->setText(tr("Masternode"));
        } else {
            ui->peerNodeType->setText(tr("Verified Masternode"));
        }
        ui->peerPoSeScore->setText(QString::number(dmn->pdmnState->nPoSePenalty));
    }

    // This check fails for example if the lock was busy and
    // nodeStateStats couldn't be fetched.
    if (stats->fNodeStateStatsAvailable) {
        ui->peerServices->setText(GUIUtil::formatServicesStr(stats->nodeStateStats.their_services));
        // Sync height is init to -1
        if (stats->nodeStateStats.nSyncHeight > -1) {
            ui->peerSyncHeight->setText(QString("%1").arg(stats->nodeStateStats.nSyncHeight));
        } else {
            ui->peerSyncHeight->setText(ts.unknown);
        }
        // Common height is init to -1
        if (stats->nodeStateStats.nCommonHeight > -1) {
            ui->peerCommonHeight->setText(QString("%1").arg(stats->nodeStateStats.nCommonHeight));
        } else {
            ui->peerCommonHeight->setText(ts.unknown);
        }
        ui->peerHeight->setText(QString::number(stats->nodeStateStats.m_starting_height));
        ui->peerPingWait->setText(GUIUtil::formatPingTime(stats->nodeStateStats.m_ping_wait));
        ui->peerAddrRelayEnabled->setText(stats->nodeStateStats.m_addr_relay_enabled ? ts.yes : ts.no);
        ui->peerAddrProcessed->setText(QString::number(stats->nodeStateStats.m_addr_processed));
        ui->peerAddrRateLimited->setText(QString::number(stats->nodeStateStats.m_addr_rate_limited));
        ui->peerRelayTxes->setText(stats->nodeStateStats.m_relay_txs ? ts.yes : ts.no);
    }

    ui->peersTabRightPanel->show();
}

void RPCConsole::setButtonIcons()
{
    const QSize consoleButtonsSize(BUTTON_ICONSIZE * 0.8, BUTTON_ICONSIZE * 0.8);
    GUIUtil::setIcon(ui->clearButton, "remove", GUIUtil::ThemedColor::RED, consoleButtonsSize);

    GUIUtil::setIcon(ui->fontBiggerButton, "fontbigger", GUIUtil::ThemedColor::BLUE, consoleButtonsSize);
    //: Main shortcut to increase the RPC console font size.
    ui->fontBiggerButton->setShortcut(tr("Ctrl++"));
    //: Secondary shortcut to increase the RPC console font size.
    GUIUtil::AddButtonShortcut(ui->fontBiggerButton, tr("Ctrl+="));

    GUIUtil::setIcon(ui->fontSmallerButton, "fontsmaller", GUIUtil::ThemedColor::BLUE, consoleButtonsSize);
    //: Main shortcut to decrease the RPC console font size.
    ui->fontSmallerButton->setShortcut(tr("Ctrl+-"));
    //: Secondary shortcut to decrease the RPC console font size.
    GUIUtil::AddButtonShortcut(ui->fontSmallerButton, tr("Ctrl+_"));
}

void RPCConsole::reloadThemedWidgets()
{
    clear();
    ui->promptLabel->setHidden(GUIUtil::dashThemeActive());
    // Adjust button icon colors on theme changes
    setButtonIcons();
}

void RPCConsole::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
}

void RPCConsole::fitModernWindowGeometry()
{
    if (!m_fit_on_show || !isWindow() || !isVisible() || !windowHandle() || !windowHandle()->isExposed()
        || isMinimized() || isMaximized() || isFullScreen()) return;
    if (GUIUtil::isModernTheme()) {
        GUIUtil::fitWindowToScreen(this, m_initial_geometry_pending && !m_window_geometry_restored);
    }
    m_initial_geometry_pending = false;
    m_fit_on_show = false;
}

void RPCConsole::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);

    m_fit_on_show = true;
    // Fit each opening once, after mapping has supplied the native frame.
    if (windowHandle()) windowHandle()->installEventFilter(this);
    QTimer::singleShot(0, this, &RPCConsole::fitModernWindowGeometry);
    GUIUtil::updateButtonGroupShortcuts(pageButtons);

    if (!clientModel || !clientModel->getPeerTableModel())
        return;

    // start PeerTableModel auto refresh
    clientModel->getPeerTableModel()->startAutoRefresh();
}

void RPCConsole::hideEvent(QHideEvent *event)
{
    // It is too late to call QHeaderView::saveState() in ~RPCConsole(), as all of
    // the columns of QTableView child widgets will have zero width at that moment.
    m_peer_widget_header_state = ui->peerWidget->horizontalHeader()->saveState();
    m_banlist_widget_header_state = ui->banlistWidget->horizontalHeader()->saveState();

    QWidget::hideEvent(event);

    if (!clientModel || !clientModel->getPeerTableModel())
        return;

    // stop PeerTableModel auto refresh
    clientModel->getPeerTableModel()->stopAutoRefresh();
}

void RPCConsole::changeEvent(QEvent* e)
{
    if (e->type() == QEvent::StyleChange) {
        reloadThemedWidgets();
    }

    QWidget::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange && m_initial_geometry_pending) QTimer::singleShot(0, this, &RPCConsole::fitModernWindowGeometry);
}

void RPCConsole::showPeersTableContextMenu(const QPoint& point)
{
    QModelIndex index = ui->peerWidget->indexAt(point);
    if (index.isValid())
        peersTableContextMenu->exec(QCursor::pos());
}

void RPCConsole::showBanTableContextMenu(const QPoint& point)
{
    QModelIndex index = ui->banlistWidget->indexAt(point);
    if (index.isValid())
        banTableContextMenu->exec(QCursor::pos());
}

void RPCConsole::disconnectSelectedNode()
{
    // Get selected peer addresses
    QList<QModelIndex> nodes = GUIUtil::getEntryData(ui->peerWidget, PeerTableModel::NetNodeId);
    for(int i = 0; i < nodes.count(); i++)
    {
        // Get currently selected peer address
        NodeId id = nodes.at(i).data().toLongLong();
        // Find the node, disconnect it and clear the selected node
        if(m_node.disconnectById(id))
            clearSelectedNode();
    }
}

void RPCConsole::banSelectedNode(int bantime)
{
    if (!clientModel)
        return;

    for (const QModelIndex& peer : GUIUtil::getEntryData(ui->peerWidget, PeerTableModel::NetNodeId)) {
        // Find possible nodes, ban it and clear the selected node
        const auto stats = peer.data(PeerTableModel::StatsRole).value<CNodeCombinedStats*>();
        if (stats) {
            m_node.ban(stats->nodeStats.addr, bantime);
            m_node.disconnectByAddress(stats->nodeStats.addr);
        }
    }
    clearSelectedNode();
    clientModel->getBanTableModel()->refresh();
}

void RPCConsole::unbanSelectedNode()
{
    if (!clientModel)
        return;

    // Get selected ban addresses
    QList<QModelIndex> nodes = GUIUtil::getEntryData(ui->banlistWidget, BanTableModel::Address);
    for(int i = 0; i < nodes.count(); i++)
    {
        // Get currently selected ban address
        QString strNode = nodes.at(i).data().toString();
        CSubNet possibleSubnet;

        LookupSubNet(strNode.toStdString(), possibleSubnet);
        if (possibleSubnet.IsValid() && m_node.unban(possibleSubnet))
        {
            clientModel->getBanTableModel()->refresh();
        }
    }
}

void RPCConsole::clearSelectedNode()
{
    ui->peerWidget->selectionModel()->clearSelection();
    cachedNodeids.clear();
    updateDetailWidget();
}

void RPCConsole::showOrHideBanTableIfRequired()
{
    if (!clientModel)
        return;

    bool visible = clientModel->getBanTableModel()->shouldShow();
    ui->banlistWidget->setVisible(visible);
    ui->banHeading->setVisible(visible);
}

void RPCConsole::setTabFocus(enum TabTypes tabType)
{
    showPage(ToUnderlying(tabType));
}

QString RPCConsole::tabTitle(TabTypes tab_type) const
{
    return pageButtons->button(ToUnderlying(tab_type))->text();
}

QKeySequence RPCConsole::tabShortcut(TabTypes tab_type) const
{
    switch (tab_type) {
    case TabTypes::INFO: return QKeySequence(tr("Ctrl+Shift+I"));
    case TabTypes::CONSOLE: return QKeySequence(tr("Ctrl+Shift+C"));
    case TabTypes::COMMANDS: return QKeySequence(tr("Ctrl+Shift+H"));
    case TabTypes::GRAPH: return QKeySequence(tr("Ctrl+Shift+G"));
    case TabTypes::PEERS: return QKeySequence(tr("Ctrl+Shift+P"));
    case TabTypes::REPAIR: return QKeySequence(tr("Ctrl+Shift+R"));
    } // no default case, so the compiler can warn about missing cases

    assert(false);
}

void RPCConsole::updateAlerts(const QString& warnings)
{
    this->ui->label_alerts->setVisible(!warnings.isEmpty());
    this->ui->label_alerts->setText(warnings);
}
