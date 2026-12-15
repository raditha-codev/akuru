#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iomanip>
#include <iostream>
#include <memory>
#include <random>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <datamanager.h>
#include <endgameplayer.h>
#include <game.h>
#include <gameparameters.h>
#include <lexiconparameters.h>
#include <resolvent.h>
#include <strategyparameters.h>
#include <trademarkedboards.h>

#include "bot.h"

namespace {

constexpr auto usage = "Usage: scrabble-bench [--opponent Static|Speedy|Championship] "
                       "[--deals N] [--seed S] [--threads T] [--bot v0|v1|v2|v3]";

enum class Opponent { Static, Speedy, Championship };
enum class Bot { V0, V1, V2, V3 };

struct Options
{
    Opponent opponent = Opponent::Static;
    Bot bot = Bot::V3;
    std::uint32_t deals = 50;
    std::uint32_t seed = 1;
    std::uint32_t threads = 8;
};

std::uint32_t parseNumber(std::string_view flag, std::string_view text, bool allowZero)
{
    std::uint32_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || (!allowZero && value == 0))
        throw std::invalid_argument("invalid value for " + std::string(flag) + ": " + std::string(text));
    return value;
}

Options parseOptions(int argc, char **argv)
{
    Options options;
    for (int i = 1; i < argc; i += 2)
    {
        const std::string_view flag = argv[i];
        if (i + 1 == argc || std::string_view(argv[i + 1]).starts_with("--"))
            throw std::invalid_argument("missing value for " + std::string(flag));
        const std::string_view value = argv[i + 1];

        if (flag == "--opponent")
        {
            if (value == "Static")
                options.opponent = Opponent::Static;
            else if (value == "Speedy")
                options.opponent = Opponent::Speedy;
            else if (value == "Championship")
                options.opponent = Opponent::Championship;
            else
                throw std::invalid_argument("unknown opponent: " + std::string(value));
        }
        else if (flag == "--bot")
        {
            if (value == "v0")
                options.bot = Bot::V0;
            else if (value == "v1")
                options.bot = Bot::V1;
            else if (value == "v2")
                options.bot = Bot::V2;
            else if (value == "v3")
                options.bot = Bot::V3;
            else
                throw std::invalid_argument("unknown bot: " + std::string(value));
        }
        else if (flag == "--deals")
            options.deals = parseNumber(flag, value, false);
        else if (flag == "--seed")
            options.seed = parseNumber(flag, value, true);
        else if (flag == "--threads")
            options.threads = parseNumber(flag, value, false);
        else
            throw std::invalid_argument("unknown option: " + std::string(flag));
    }
    return options;
}

void setupQuackle(Quackle::DataManager &data)
{
    data.setAppDataDirectory(QUACKLE_ROOT "/data");
    data.setUserDataDirectory(QUACKLE_ROOT "/build");
    data.setBackupLexicon("default_english");
    data.setBoardParameters(new ScrabbleBoard);
    auto *lexicon = data.lexiconParameters();
    lexicon->loadDawg(Quackle::LexiconParameters::findDictionaryFile("nwl23.dawg"));
    if (!lexicon->hasDawg())
        throw std::runtime_error("cannot load NWL23 DAWG from Quackle data directory");
    lexicon->loadGaddag(Quackle::LexiconParameters::findDictionaryFile("nwl23.gaddag"));
    if (!lexicon->hasGaddag())
        throw std::runtime_error("cannot load NWL23 GADDAG from Quackle build/lexica directory");
    data.strategyParameters()->initialize("nwl23");
}

std::unique_ptr<Quackle::ComputerPlayer> makeOpponent(Opponent opponent)
{
    switch (opponent)
    {
    case Opponent::Static:
        return std::make_unique<Quackle::StaticPlayer>();
    case Opponent::Speedy:
        return std::make_unique<Quackle::EndgamePlayer>();
    case Opponent::Championship:
        return std::make_unique<Quackle::TorontoPlayer>();
    }
    throw std::logic_error("unhandled opponent");
}

std::unique_ptr<Quackle::ComputerPlayer> makeBot(const Options &options, std::uint32_t deal)
{
    if (options.bot == Bot::V0)
        return std::make_unique<BotV0>();
    if (options.bot == Bot::V1)
        return std::make_unique<BotV1>(options.seed, deal);
    if (options.bot == Bot::V2)
        return std::make_unique<BotV2>(options.seed, deal);
    return std::make_unique<BotV3>(options.seed, deal);
}

class DealBag
{
public:
    DealBag(std::uint32_t seed, std::uint32_t deal) : order_(Quackle::Bag().tiles())
    {
        std::seed_seq sequence{seed, deal};
        rng_.seed(sequence);
        std::shuffle(order_.begin(), order_.end(), rng_);
    }

    void start(Quackle::GamePosition &position)
    {
        for (const auto &player : position.players())
        {
            auto rack = nextDraw(QUACKLE_PARAMETERS->rackSize());
            std::sort(rack.begin(), rack.end());
            position.setPlayerRack(player.id(), Quackle::Rack(rack), false);
            order_.resize(order_.size() - rack.size());
        }
        Quackle::Bag bag(Quackle::LetterString{});
        bag.toss(order_);
        position.setBag(bag);
    }

    void commit(Quackle::Game &game, const Quackle::Move &move)
    {
        const auto returned = move.action == Quackle::Move::Exchange
            ? move.usedTiles() : Quackle::LetterString{};
        // Quackle consumes this list from the back and clears it after each turn.
        game.currentPosition().setDrawingOrder(nextDraw(2 * QUACKLE_PARAMETERS->rackSize()));
        game.commitMove(move);
        const auto newSize = static_cast<std::size_t>(game.currentPosition().bag().size());
        if (newSize < returned.size() || newSize > order_.size() + returned.size())
            throw std::logic_error("unexpected tile count after move");
        order_.resize(newSize - returned.size());
        for (const auto tile : returned)
        {
            std::uniform_int_distribution<std::size_t> slot(0, order_.size());
            order_.insert(order_.begin() + slot(rng_), tile);
        }
    }

private:
    Quackle::LetterString nextDraw(std::size_t count) const
    {
        Quackle::LetterString draw;
        const auto first = order_.size() - std::min(order_.size(), count);
        for (auto i = first; i < order_.size(); ++i)
            draw.push_back(order_[i]);
        return draw;
    }

    Quackle::LongLetterString order_;
    std::mt19937_64 rng_;
};

struct Result
{
    int bot;
    int opponent;
};

Result playGame(const Options &options, std::uint32_t deal, bool botFirst)
{
    std::seed_seq quackleSeed{options.seed, deal};
    QUACKLE_DATAMANAGER->seedRandomNumbers(quackleSeed);
    DealBag bag(options.seed, deal);
    const auto bot = makeBot(options, deal);
    const auto opponent = makeOpponent(options.opponent);
    opponent->setThreadCount(1, opponent->threadQoS());

    const int botSeat = botFirst ? 0 : 1;
    Quackle::PlayerList players;
    for (int seat = 0; seat < 2; ++seat)
        players.emplace_back(seat == botSeat ? bot->name() : opponent->name(),
                             Quackle::Player::ComputerPlayerType, seat);
    Quackle::Game game;
    game.setPlayers(players);
    game.addPosition();
    bag.start(game.currentPosition());

    for (int turn = 0; !game.currentPosition().gameOver(); ++turn)
    {
        if (turn == 1000)
            throw std::runtime_error("game did not finish after 1000 turns");
        const auto &position = game.currentPosition();
        Quackle::ComputerPlayer &player = position.currentPlayer().id() == botSeat ? *bot : *opponent;
        player.setPosition(position);
        const auto move = player.move();
        if ((move.action != Quackle::Move::Place && move.action != Quackle::Move::Exchange
                 && move.action != Quackle::Move::Pass)
            || position.validateMove(move) != Quackle::GamePosition::ValidMove)
            throw std::runtime_error(player.name() + " returned an invalid move: " + move.toString());
        bag.commit(game, move);
    }

    Result result{};
    for (const auto &player : game.currentPosition().endgameAdjustedScores())
        (player.id() == botSeat ? result.bot : result.opponent) = player.score();
    return result;
}

struct Summary
{
    std::uint64_t wins = 0;
    std::uint64_t ties = 0;
    std::uint64_t losses = 0;
    std::int64_t botScore = 0;
    std::int64_t oppScore = 0;

    void add(Result result)
    {
        wins += result.bot > result.opponent;
        ties += result.bot == result.opponent;
        losses += result.bot < result.opponent;
        botScore += result.bot;
        oppScore += result.opponent;
    }
};

Summary benchmark(const Options &options)
{
    std::atomic<std::uint64_t> nextDeal = 0;
    std::atomic<bool> failed = false;
    const auto threadCount = std::min(options.deals, options.threads);
    std::vector<Summary> scores(threadCount);
    std::vector<std::exception_ptr> errors(threadCount);
    std::vector<std::jthread> workers;
    workers.reserve(threadCount);
    for (std::uint32_t worker = 0; worker < threadCount; ++worker)
    {
        workers.emplace_back([&, worker](std::stop_token stop) {
            try
            {
                while (!stop.stop_requested() && !failed.load())
                {
                    const auto deal = nextDeal.fetch_add(1);
                    if (deal >= options.deals)
                        break;
                    scores[worker].add(playGame(options, deal, true));
                    scores[worker].add(playGame(options, deal, false));
                }
            }
            catch (...)
            {
                errors[worker] = std::current_exception();
                failed.store(true);
            }
        });
    }
    for (auto &worker : workers)
        worker.join();

    Summary total;
    for (std::uint32_t worker = 0; worker < threadCount; ++worker)
    {
        if (errors[worker])
            std::rethrow_exception(errors[worker]);
        const auto &score = scores[worker];
        total.wins += score.wins;
        total.ties += score.ties;
        total.losses += score.losses;
        total.botScore += score.botScore;
        total.oppScore += score.oppScore;
    }
    return total;
}

// Quackle's Championship implementation writes diagnostic messages to stdout.
class SilenceDiagnostics : public std::streambuf
{
public:
    SilenceDiagnostics() : previous_(std::cout.rdbuf(this)) {}
    ~SilenceDiagnostics() override { std::cout.rdbuf(previous_); }

protected:
    int_type overflow(int_type character) override { return traits_type::not_eof(character); }
    std::streamsize xsputn(const char *, std::streamsize count) override { return count; }

private:
    std::streambuf *previous_;
};

void printSummary(const Summary &summary, double seconds)
{
    const auto games = summary.wins + summary.ties + summary.losses;
    const auto denominator = static_cast<double>(games);
    std::cout << std::fixed << std::setprecision(1)
              << "Games: " << games << " | Bot Wins: " << summary.wins
              << " (" << 100.0 * summary.wins / denominator << "%)"
              << " | Ties: " << summary.ties << " | Losses: " << summary.losses
              << " | Avg Spread: " << std::showpos << (summary.botScore - summary.oppScore) / denominator
              << std::noshowpos << " | Bot Avg: " << summary.botScore / denominator
              << " | Opp Avg: " << summary.oppScore / denominator
              << " | Time: " << seconds << "s\n";
}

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
        // DataManager is a process-wide singleton; initialize it once before any worker starts.
        Quackle::DataManager data;
        const auto start = std::chrono::steady_clock::now();
        Summary summary;
        {
            SilenceDiagnostics silence;
            setupQuackle(data);
            summary = benchmark(options);
        }
        printSummary(summary, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    catch (const std::invalid_argument &error)
    {
        std::cerr << error.what() << '\n' << usage << '\n';
        return 2;
    }
    catch (const std::exception &error)
    {
        std::cerr << "Benchmark failed: " << error.what() << '\n';
        return 1;
    }
}
