#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>

#include <datamanager.h>
#include <game.h>
#include <gameparameters.h>
#include <lexiconparameters.h>
#include <strategyparameters.h>
#include <trademarkedboards.h>

#include "bot.h"

namespace {

using namespace Quackle;

constexpr auto usage =
    "Usage: akuru-engine --data-dir DIR --dawg PATH [--gaddag PATH] "
    "[--lexicon NAME] [--max-move-ms MS] [--dump-words]";

struct Options
{
    std::string dataDir;
    std::string dawgPath;
    std::string gaddagPath;
    std::string lexicon = "csw24";
    std::uint32_t maxMoveMs = 0;
    bool dumpWords = false;
};

class RedirectCoutToCerr
{
public:
    RedirectCoutToCerr() : previous_(std::cout.rdbuf(std::cerr.rdbuf())) {}
    ~RedirectCoutToCerr() { std::cout.rdbuf(previous_); }

private:
    std::streambuf *previous_;
};

std::uint32_t parseU32(std::string_view flag, std::string_view text)
{
    std::uint32_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::invalid_argument("invalid value for " + std::string(flag) + ": " + std::string(text));
    return value;
}

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view flag = argv[i];
        if (flag == "--dump-words")
        {
            options.dumpWords = true;
            continue;
        }
        if (i + 1 == argc)
            throw std::invalid_argument("missing value for " + std::string(flag));
        const std::string_view value = argv[++i];
        if (flag == "--data-dir")
            options.dataDir = std::string(value);
        else if (flag == "--dawg")
            options.dawgPath = std::string(value);
        else if (flag == "--gaddag")
            options.gaddagPath = std::string(value);
        else if (flag == "--lexicon")
            options.lexicon = std::string(value);
        else if (flag == "--max-move-ms")
            options.maxMoveMs = parseU32(flag, value);
        else
            throw std::invalid_argument("unknown option: " + std::string(flag));
    }
    if (options.dataDir.empty())
        throw std::invalid_argument("missing required option: --data-dir");
    if (options.dawgPath.empty())
        throw std::invalid_argument("missing required option: --dawg");
    if (!options.dumpWords && options.gaddagPath.empty())
        throw std::invalid_argument("missing required option: --gaddag");
    return options;
}

void dumpDawgWords(const LexiconParameters &lexicon, unsigned index, const std::string &prefix)
{
    for (;; ++index)
    {
        unsigned child = 0;
        Letter letter = 0;
        bool terminal = false;
        bool last = false;
        bool british = false;
        int playability = 0;
        lexicon.dawgAt(index, child, letter, terminal, last, british, playability);
        const auto word = prefix + static_cast<char>('A' + letter - QUACKLE_FIRST_LETTER);
        if (terminal)
            std::cout << word << '\n';
        if (child)
            dumpDawgWords(lexicon, child, word);
        if (last)
            return;
    }
}

Letter encodeTile(char c, bool allowAssignedBlank)
{
    if (c == '?')
        return QUACKLE_BLANK_MARK;
    if (c >= 'A' && c <= 'Z')
        return static_cast<Letter>(c - 'A' + QUACKLE_FIRST_LETTER);
    if (allowAssignedBlank && c >= 'a' && c <= 'z')
        return QUACKLE_ALPHABET_PARAMETERS->setBlankness(static_cast<Letter>(c - 'a' + QUACKLE_FIRST_LETTER));
    throw std::invalid_argument(std::string("invalid tile character: ") + c);
}

LetterString encodeTiles(std::string_view text, bool allowAssignedBlank)
{
    LetterString result;
    for (char c : text)
        result.push_back(encodeTile(c, allowAssignedBlank));
    return result;
}

char decodeTile(Letter letter)
{
    if (letter == QUACKLE_BLANK_MARK)
        return '?';
    const bool blank = QUACKLE_ALPHABET_PARAMETERS->isBlankLetter(letter);
    const char c = static_cast<char>('A' + QUACKLE_ALPHABET_PARAMETERS->clearBlankness(letter) - QUACKLE_FIRST_LETTER);
    return blank ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : c;
}

class ProtocolPosition : public GamePosition
{
public:
    ProtocolPosition(const PlayerList &players, int turnNumber, int scorelessTurns)
        : GamePosition(players)
    {
        setTurnNumber(turnNumber);
        m_scorelessTurnsInARow = scorelessTurns;
    }
};

} // namespace

int main(int argc, char **argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--help")
    {
        std::cout << usage << '\n';
        return 0;
    }

    try
    {
        const auto options = parseOptions(argc, argv);

        DataManager data;
        {
            RedirectCoutToCerr redirect;
            data.setAppDataDirectory(options.dataDir);
            data.setUserDataDirectory(options.dataDir);
            data.setBackupLexicon("default_english");
            data.setBoardParameters(new ScrabbleBoard);

            auto *lexicon = data.lexiconParameters();
            lexicon->loadDawg(options.dawgPath);
            if (!lexicon->hasDawg())
            {
                std::cerr << "failed to load DAWG: " << options.dawgPath << '\n';
                return 1;
            }
            if (!options.dumpWords)
            {
                lexicon->loadGaddag(options.gaddagPath);
                if (!lexicon->hasGaddag())
                {
                    std::cerr << "failed to load GADDAG: " << options.gaddagPath << '\n';
                    return 1;
                }
                data.strategyParameters()->initialize(options.lexicon);
                if (!data.strategyParameters()->hasSuperleaves() || !data.strategyParameters()->hasBogowin())
                {
                    std::cerr << "failed to load strategy parameters from: " << options.dataDir << '\n';
                    return 1;
                }
            }
        }

        if (options.dumpWords)
        {
            dumpDawgWords(*data.lexiconParameters(), 1, "");
            return 0;
        }

        std::string headerLine;
        while (std::getline(std::cin, headerLine))
        {
            if (!headerLine.empty() && headerLine.back() == '\r')
                headerLine.pop_back();
            if (headerLine.empty())
                continue;
            std::istringstream header(headerLine);
            std::uint32_t seed = 0;
            std::uint32_t turn = 0;
            int seat = 0;
            int ownScore = 0;
            int oppScore = 0;
            int bagCount = 0;
            std::string rack;
            std::string unseen;
            int scorelessTurns = 0;
            if (!(header >> seed >> turn >> seat >> ownScore >> oppScore >> bagCount >> rack >> unseen))
            {
                std::cerr << "invalid position header\n";
                return 1;
            }
            if (header >> scorelessTurns)
            {
                if (scorelessTurns < 0)
                {
                    std::cerr << "invalid scoreless turns\n";
                    return 1;
                }
            }
            if (rack == "-")
                rack.clear();
            if (unseen == "-")
                unseen.clear();
            if ((seat != 0 && seat != 1) || bagCount < 0
                || static_cast<std::size_t>(bagCount) > unseen.size())
            {
                std::cerr << "invalid position header\n";
                return 1;
            }

            Board board;
            board.prepareEmptyBoard();
            for (int r = 0; r < 15; ++r)
            {
                std::string row;
                if (!std::getline(std::cin, row))
                {
                    std::cerr << "invalid board row " << r << '\n';
                    return 1;
                }
                if (!row.empty() && row.back() == '\r')
                    row.pop_back();
                if (row.size() != 15)
                {
                    std::cerr << "invalid board row " << r << '\n';
                    return 1;
                }
                for (int c = 0; c < 15; ++c)
                {
                    if (row[c] != '.')
                        board.makeMove(Move::createPlaceMove(
                            r, c, true, encodeTiles(std::string_view(row).substr(c, 1), true)));
                }
            }

            PlayerList players;
            for (int i = 0; i < 2; ++i)
                players.emplace_back(i == seat ? "akuru" : "opponent", Player::ComputerPlayerType, i);
            for (auto &player : players)
                player.setScore(player.id() == seat ? ownScore : oppScore);

            ProtocolPosition position(players, static_cast<int>(turn) + 1, scorelessTurns);
            position.setBoard(board);
            position.setCurrentPlayer(seat);
            position.setPlayerOnTurn(seat);
            position.setPlayerRack(seat, Rack(encodeTiles(rack, false)), false);
            position.setPlayerRack(1 - seat, Rack(encodeTiles(unseen.substr(bagCount), false)), false);

            Bag bag{LetterString{}};
            LongLetterString order;
            for (char ch : unseen.substr(0, bagCount))
                order.push_back(encodeTile(ch, false));
            bag.toss(order);
            position.setBag(bag);
            position.ensureBoardIsPreparedForAnalysis();

            Move chosen;
            {
                RedirectCoutToCerr redirect;
                BotV3 bot(seed, turn, options.maxMoveMs);
                bot.setPosition(position);
                chosen = bot.move();
            }

            if (chosen.action == Move::Pass)
            {
                std::cout << "P 0 0 H - 0" << std::endl;
                continue;
            }
            if (chosen.action == Move::Exchange)
            {
                std::string tiles;
                for (Letter l : chosen.usedTiles())
                    tiles += decodeTile(l);
                std::cout << "X 0 0 H " << tiles << " 0" << std::endl;
                continue;
            }

            std::string tiles;
            int r = chosen.startrow;
            int c = chosen.startcol;
            for (Letter l : chosen.tiles())
            {
                tiles += board.letter(r, c) != QUACKLE_NULL_MARK ? '.' : decodeTile(l);
                (chosen.horizontal ? c : r)++;
            }
            std::cout << "M " << chosen.startrow << ' ' << chosen.startcol << ' '
                      << (chosen.horizontal ? 'H' : 'V') << ' ' << tiles << ' '
                      << chosen.effectiveScore() << std::endl;
        }
        return 0;
    }
    catch (const std::invalid_argument &error)
    {
        std::cerr << error.what() << '\n' << usage << '\n';
        return 2;
    }
    catch (const std::exception &error)
    {
        std::cerr << "akuru-engine failed: " << error.what() << '\n';
        return 1;
    }
}
