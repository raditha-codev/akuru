#include "bot.h"

#include <algorithm>
#include <chrono>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <vector>

#include <datamanager.h>
#include <gameparameters.h>
#include <generator.h>
#include <strategyparameters.h>

BotV0::BotV0()
{
    m_name = MARK_UV("v0");
}

Quackle::Move BotV0::move()
{
    return currentPosition().staticBestMove();
}

Quackle::ComputerPlayer *BotV0::clone()
{
    return new BotV0;
}

namespace {

using Quackle::GamePosition;
using Quackle::Move;
using Quackle::MoveList;

enum class Policy { V1, V2, V3 };

struct Deadline
{
    bool enabled = false;
    std::chrono::steady_clock::time_point limit{};
    std::uint64_t checks = 0;
    bool hit = false;

    static Deadline fromMs(std::uint32_t ms)
    {
        if (ms == 0)
            return {};
        return {true, std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), 0, false};
    }

    bool expired()
    {
        if (!enabled)
            return false;
        if (hit)
            return true;
        if (std::chrono::steady_clock::now() >= limit)
        {
            hit = true;
            return true;
        }
        return false;
    }

    bool expiredPeriodic()
    {
        if (!enabled)
            return false;
        if (hit)
            return true;
        if ((++checks & 63) == 0 && std::chrono::steady_clock::now() >= limit)
        {
            hit = true;
            return true;
        }
        return false;
    }
};

struct Search
{
    int candidates;
    int survivors;
    int firstIterations;
    int finalIterations;
    int plies;
};

Search rolloutSearch(bool late, Policy policy)
{
    if (policy == Policy::V3)
        return late ? Search{18, 6, 30, 50, 8} : Search{14, 5, 20, 60, 3};
    if (policy == Policy::V2)
        return late ? Search{16, 4, 25, 45, 6} : Search{12, 4, 15, 35, 3};
    return late ? Search{20, 5, 30, 50, 4} : Search{15, 5, 20, 40, 3};
}

int opponentId(const GamePosition &position)
{
    return position.players().front().id() == position.currentPlayer().id()
        ? position.players().back().id() : position.players().front().id();
}

Quackle::LongLetterString unseenTiles(const GamePosition &position)
{
    auto unseen = position.board().tilesNotOnBoard();
    unseen.removeLetters(position.currentPlayer().rack().tiles());
    return unseen.tiles();
}

Quackle::LetterString takeTail(const Quackle::LongLetterString &tiles, std::size_t limit)
{
    Quackle::LetterString tail;
    for (auto i = tiles.size() - std::min(tiles.size(), limit); i < tiles.size(); ++i)
        tail.push_back(tiles[i]);
    return tail;
}

void advance(GamePosition &position, const Move &move, bool prepareNextBoard)
{
    position.setMoveMade(move);
    position.incrementTurn();
    if (prepareNextBoard || move.action == Move::Exchange)
        position.makeMove(move, prepareNextBoard);
}

int scoreSpread(const GamePosition &position, int id)
{
    const auto spread = [id](const auto &players) {
        return players.front().id() == id ? players.front().score() - players.back().score()
                                          : players.back().score() - players.front().score();
    };
    return position.gameOver() ? spread(position.endgameAdjustedScores()) : spread(position.players());
}

int rackSpread(const GamePosition &position)
{
    const int difference = position.players().back().rack().score() - position.players().front().rack().score();
    return position.currentPlayer().id() == position.players().front().id() ? difference : -difference;
}

MoveList endgameMoves(const GamePosition &position, int width, Policy policy)
{
    Quackle::Generator generator(position);
    generator.kibitz(2, Quackle::Generator::CannotExchange);
    auto moves = generator.allPossiblePlays();
    std::erase_if(moves, [](const Move &move) { return move.action != Move::Place; });
    Quackle::LetterString deadwood;
    const int outBonus = position.deadwood(&deadwood);
    const auto rank = [&](const Move &move) {
        return move.effectiveScore() + (position.doesMoveEndGame(move) ? outBonus : 0);
    };
    const auto keep = std::min<std::size_t>(width, moves.size());
    std::partial_sort(moves.begin(), moves.begin() + keep, moves.end(), [&](const Move &lhs, const Move &rhs) {
        if (policy != Policy::V1)
        {
            const bool lhsOut = position.doesMoveEndGame(lhs);
            const bool rhsOut = position.doesMoveEndGame(rhs);
            if (lhsOut != rhsOut)
                return lhsOut;
        }
        if (policy == Policy::V3 && lhs.effectiveScore() != rhs.effectiveScore())
            return lhs.effectiveScore() > rhs.effectiveScore();
        const int lhsRank = rank(lhs);
        const int rhsRank = rank(rhs);
        return lhsRank != rhsRank ? lhsRank > rhsRank : MoveList::equityComparator(rhs, lhs);
    });
    moves.resize(keep);
    moves.push_back(Move::createPassMove());
    return moves;
}

int negamax(const GamePosition &position, int depth, int alpha, int beta, Policy policy,
            Deadline &deadline, Move *bestMove = nullptr, int ply = 0)
{
    if (deadline.expiredPeriodic())
        return 0;
    const int seat = position.currentPlayer().id();
    if (depth == 0)
        return scoreSpread(position, seat) + rackSpread(position);

    int best = std::numeric_limits<int>::min();
    const int width = policy == Policy::V3 ? (ply == 0 ? 20 : ply < 3 ? 12 : 8)
        : policy == Policy::V2 ? (bestMove ? 15 : 10) : 12;
    for (const auto &move : endgameMoves(position, width, policy))
    {
        auto next = position;
        advance(next, move, depth > 1);
        // Quackle leaves the mover on turn in terminal positions.
        const int value = next.gameOver() ? scoreSpread(next, seat)
                                         : -negamax(next, depth - 1, -beta, -alpha, policy, deadline, nullptr, ply + 1);
        if (deadline.hit)
            return 0;
        if (value > best)
        {
            best = value;
            if (bestMove)
                *bestMove = move;
        }
        alpha = std::max(alpha, value);
        if (alpha >= beta)
            break;
    }
    return best;
}

bool provesWin(const GamePosition &position, int depth, int seat, int ply, Deadline &deadline)
{
    if (deadline.expiredPeriodic())
        return false;
    if (position.gameOver())
        return scoreSpread(position, seat) > 0;
    if (depth == 0)
        return false;

    const bool ourTurn = position.currentPlayer().id() == seat;
    const int width = ourTurn ? (ply < 3 ? 12 : 8) : std::numeric_limits<int>::max();
    for (const auto &move : endgameMoves(position, width, Policy::V3))
    {
        auto next = position;
        advance(next, move, depth > 1);
        const bool wins = provesWin(next, depth - 1, seat, ply + 1, deadline);
        if (deadline.hit)
            return false;
        if (wins == ourTurn)
            return ourTurn;
    }
    return !ourTurn;
}

Move solveEndgameV3(const GamePosition &position, Deadline &deadline)
{
    struct ScoredMove
    {
        Move move;
        int spread;
    };
    const auto rootMoves = endgameMoves(position, 20, Policy::V3);
    std::vector<ScoredMove> ranked;
    const int seat = position.currentPlayer().id();
    constexpr int bound = std::numeric_limits<int>::max();
    for (const auto &move : rootMoves)
    {
        if (!ranked.empty() && deadline.expired())
            break;
        auto next = position;
        advance(next, move, true);
        const int spread = next.gameOver() ? scoreSpread(next, seat)
            : -negamax(next, 7, -bound, bound, Policy::V3, deadline, nullptr, 1);
        if (deadline.hit)
            break;
        ranked.push_back({move, spread});
    }
    if (ranked.empty())
        return rootMoves.front();
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto &lhs, const auto &rhs) {
        return lhs.spread > rhs.spread;
    });
    for (const auto &candidate : ranked)
    {
        if (deadline.expired())
            break;
        auto next = position;
        advance(next, candidate.move, true);
        if (provesWin(next, 7, seat, 1, deadline) && !deadline.hit)
            return candidate.move;
    }
    return ranked.front().move;
}

Move solveEndgame(GamePosition position, Policy policy, Deadline &deadline)
{
    const auto tiles = unseenTiles(position);
    if (tiles.size() > static_cast<std::size_t>(QUACKLE_PARAMETERS->rackSize()))
        throw std::logic_error("endgame unseen tiles exceed rack size");
    auto unseen = takeTail(tiles, tiles.size());
    std::sort(unseen.begin(), unseen.end());
    position.setPlayerRack(opponentId(position), Quackle::Rack(unseen), false);
    if (policy == Policy::V3)
        return solveEndgameV3(position, deadline);

    auto best = Move::createPassMove();
    constexpr int bound = std::numeric_limits<int>::max();
    negamax(position, policy == Policy::V2 ? 6 : 4, -bound, bound, policy, deadline, &best);
    return best;
}

MoveList rolloutMoves(const GamePosition &position, int limit, Policy policy)
{
    Quackle::Generator generator(position);
    const bool exchangeAllowed = position.exchangeAllowed();
    generator.kibitz(limit, exchangeAllowed ? Quackle::Generator::RegularKibitz
                                            : Quackle::Generator::CannotExchange);
    auto moves = generator.kibitzList();
    if (policy == Policy::V3 && position.bag().size() > 7)
    {
        struct FishingMove
        {
            Move move;
            double leave;
        };
        std::vector<FishingMove> fishing;
        int exchanges = 0;
        for (const auto &move : generator.allPossiblePlays())
        {
            if (move.action == Move::Exchange && exchanges < 2)
            {
                if (!moves.contains(move))
                    moves.push_back(move);
                ++exchanges;
            }
            if (move.action == Move::Place && move.effectiveScore() >= 4 && !moves.contains(move))
                fishing.push_back({move, position.leaveValue((position.currentPlayer().rack() - move).tiles())});
        }
        const auto keep = std::min<std::size_t>(2, fishing.size());
        std::partial_sort(fishing.begin(), fishing.begin() + keep, fishing.end(),
            [](const auto &lhs, const auto &rhs) {
                return lhs.leave != rhs.leave ? lhs.leave > rhs.leave
                    : MoveList::equityComparator(rhs.move, lhs.move);
            });
        for (std::size_t i = 0; i < keep; ++i)
            if (!moves.contains(fishing[i].move))
                moves.push_back(fishing[i].move);
        return moves;
    }
    if (policy == Policy::V3)
        return moves;

    if (policy == Policy::V2 && exchangeAllowed)
    {
        moves.clear();
        const auto &ranked = generator.allPossiblePlays();
        int exchanges = 0;
        for (const auto &move : ranked)
            if (move.action == Move::Exchange)
            {
                moves.push_back(move);
                if (++exchanges == 2)
                    break;
            }
        for (const auto &move : ranked)
        {
            if (moves.size() == static_cast<std::size_t>(limit))
                break;
            if (move.action != Move::Exchange)
                moves.push_back(move);
        }
        MoveList::sort(moves, MoveList::Equity);
        return moves;
    }

    if (exchangeAllowed)
    {
        int exchanges = 0;
        for (const auto &move : generator.allPossiblePlays())
        {
            if (move.action != Move::Exchange)
                continue;
            if (!moves.contains(move))
            {
                if (moves.size() == static_cast<std::size_t>(limit))
                {
                    const auto worst = std::find_if(moves.rbegin(), moves.rend(),
                        [](const Move &candidate) { return candidate.action != Move::Exchange; });
                    moves.erase(std::prev(worst.base()));
                }
                moves.push_back(move);
            }
            if (++exchanges == 2)
                break;
        }
        MoveList::sort(moves, MoveList::Equity);
    }
    return moves;
}

double leafValue(const GamePosition &position, int botSeat, double residual, Policy policy,
                 double spreadWeight)
{
    const int spread = scoreSpread(position, botSeat);
    const double adjustedSpread = spread + (position.gameOver() ? 0 : residual);
    double win;
    if (position.gameOver())
        win = spread > 0 ? 1.0 : spread < 0 ? 0.0 : 0.5;
    else
    {
        const bool botToMove = position.currentPlayer().id() == botSeat;
        const auto &players = position.players();
        const auto &other = position.currentPlayer().id() == players.front().id() ? players.back() : players.front();
        const int unseen = position.bag().size()
            + (policy != Policy::V1 ? QUACKLE_PARAMETERS->rackSize() : other.rack().tiles().size());
        win = QUACKLE_STRATEGY_PARAMETERS->bogowin(
            static_cast<int>(botToMove ? adjustedSpread : -adjustedSpread), unseen, 0);
        if (!botToMove)
            win = 1.0 - win;
    }
    return win * 100.0 + spreadWeight * (policy == Policy::V3 ? adjustedSpread : spread);
}

Move fastReply(const GamePosition &position)
{
    Quackle::Generator generator(position);
    generator.kibitz(1, position.exchangeAllowed() ? Quackle::Generator::RegularKibitz
                                                   : Quackle::Generator::CannotExchange);
    return generator.kibitzList().front();
}

double rollout(GamePosition position, const Move &candidate, const Quackle::Board *candidateBoard,
               Quackle::LongLetterString order, std::uint64_t exchangeSeed, int plies, int botSeat,
               Policy policy, double spreadWeight)
{
    auto move = candidate;
    double residual = 0;
    for (int ply = 0; ply < plies; ++ply)
    {
        const bool lastPly = ply + 1 == plies;
        if (policy != Policy::V1 && ply + 2 >= plies)
        {
            const double leave = position.calculatePlayerConsideration(move);
            residual += position.currentPlayer().id() == botSeat ? leave : -leave;
        }
        position.setDrawingOrder(takeTail(order, 2 * QUACKLE_PARAMETERS->rackSize()));
        const auto *prepared = ply == 0 ? candidateBoard : nullptr;
        advance(position, move, !lastPly && !prepared);
        if (position.gameOver() || lastPly)
            break;
        if (prepared)
            position.setBoard(*prepared);

        const auto returned = move.action == Move::Exchange ? move.usedTiles() : Quackle::LetterString{};
        order.erase(position.bag().size() - returned.size());
        if (!returned.empty())
        {
            // Exchange randomness is shared across candidates at the same ply.
            std::mt19937_64 exchangeRng(exchangeSeed + ply);
            for (const auto tile : returned)
            {
                std::uniform_int_distribution<std::size_t> slot(0, order.size());
                order.insert(order.begin() + slot(exchangeRng), tile);
            }
        }
        move = policy != Policy::V1 ? fastReply(position) : position.staticBestMove();
    }
    return leafValue(position, botSeat, residual, policy, spreadWeight);
}

double exactSplitValue(GamePosition position, const Move &candidate, const Quackle::Board *candidateBoard,
                       Quackle::LetterString order, int botSeat, Deadline &deadline)
{
    position.setDrawingOrder(order);
    advance(position, candidate, !candidateBoard);
    if (!position.gameOver() && candidateBoard)
        position.setBoard(*candidateBoard);

    int spread;
    if (!position.gameOver() && position.bag().empty())
    {
        constexpr int bound = std::numeric_limits<int>::max();
        spread = -negamax(position, 4, -bound, bound, Policy::V3, deadline);
        if (deadline.hit)
            return 0;
    }
    else
    {
        while (!position.gameOver())
        {
            if (deadline.expiredPeriodic())
                return 0;
            order = order.substr(0, position.bag().size());
            position.setDrawingOrder(order);
            advance(position, fastReply(position), true);
        }
        spread = scoreSpread(position, botSeat);
    }
    const double win = spread > 0 ? 1.0 : spread < 0 ? 0.0 : 0.5;
    return win + 0.001 * spread;
}

Move simulate(const GamePosition &position, std::mt19937_64 &rng, Policy policy, Deadline &deadline)
{
    const auto search = rolloutSearch(position.bag().size() <= 7, policy);
    const auto bagSize = static_cast<std::size_t>(position.bag().size());
    const bool exact = policy == Policy::V3 && bagSize <= 2;
    const double spreadWeight = policy == Policy::V3 ? (bagSize > 20 ? 0.15 : 0.03) : 0.05;
    const auto moves = rolloutMoves(position, exact ? 16 : search.candidates, policy);
    if (moves.size() == 1)
        return moves.front();

    struct Candidate
    {
        Move move;
        std::unique_ptr<Quackle::Board> board;
        double total = 0;
    };
    std::vector<Candidate> candidates;
    for (const auto &move : moves)
    {
        std::unique_ptr<Quackle::Board> board;
        if (policy != Policy::V1 && move.action == Move::Place)
        {
            Quackle::Generator generator(position);
            generator.makeMove(move, true);
            board = std::make_unique<Quackle::Board>(generator.position().board());
        }
        candidates.push_back({move, std::move(board)});
    }

    const auto unseen = unseenTiles(position);
    if (unseen.size() < bagSize || unseen.size() - bagSize > static_cast<std::size_t>(QUACKLE_PARAMETERS->rackSize()))
        throw std::logic_error("unseen tiles do not match the bag and opponent rack");
    const int botSeat = position.currentPlayer().id();
    const int otherSeat = opponentId(position);
    const auto byTotal = [](const Candidate &lhs, const Candidate &rhs) { return lhs.total < rhs.total; };
    if (exact)
    {
        auto sampled = position;
        int completedSplits = 0;
        std::vector<double> splitValues(candidates.size());
        const auto evaluateSplit = [&](std::size_t first, std::size_t second) {
            if (deadline.expired())
                return;
            Quackle::LetterString rack;
            Quackle::LetterString order;
            for (std::size_t i = 0; i < unseen.size(); ++i)
                (i == first || i == second ? order : rack).push_back(unseen[i]);
            std::sort(rack.begin(), rack.end());
            Quackle::Bag bag(Quackle::LetterString{});
            bag.toss(order);
            sampled.setPlayerRack(otherSeat, Quackle::Rack(rack), false);
            sampled.setBag(bag);
            for (std::size_t idx = 0; idx < candidates.size(); ++idx)
            {
                const auto &candidate = candidates[idx];
                double value = exactSplitValue(sampled, candidate.move, candidate.board.get(), order, botSeat, deadline);
                if (deadline.hit)
                    return;
                if (order.size() == 2 && order[0] != order[1]
                    && candidate.move.usedTiles().size() < order.size())
                {
                    std::iter_swap(order.begin(), order.begin() + 1);
                    const double secondValue = exactSplitValue(
                        sampled, candidate.move, candidate.board.get(), order, botSeat, deadline);
                    std::iter_swap(order.begin(), order.begin() + 1);
                    if (deadline.hit)
                        return;
                    value = (value + secondValue) / 2;
                }
                splitValues[idx] = value;
            }
            for (std::size_t idx = 0; idx < candidates.size(); ++idx)
                candidates[idx].total += splitValues[idx];
            ++completedSplits;
        };
        for (std::size_t i = 0; i < unseen.size() && !deadline.hit; ++i)
            if (bagSize == 1)
                evaluateSplit(i, unseen.size());
            else
                for (std::size_t j = i + 1; j < unseen.size() && !deadline.hit; ++j)
                    evaluateSplit(i, j);
        if (completedSplits == 0)
            return moves.front();
        return std::max_element(candidates.begin(), candidates.end(), byTotal)->move;
    }
    int completedIterations = 0;
    const auto iterations = [&](int count) {
        std::vector<double> iterValues(candidates.size());
        for (int i = 0; i < count; ++i)
        {
            if (deadline.expired())
                return;
            auto order = unseen;
            std::shuffle(order.begin(), order.end(), rng);
            auto rack = takeTail(order, order.size() - bagSize);
            order.erase(bagSize);
            std::sort(rack.begin(), rack.end());
            Quackle::Bag bag(Quackle::LetterString{});
            bag.toss(order);
            auto sampled = position;
            sampled.setPlayerRack(otherSeat, Quackle::Rack(rack), false);
            sampled.setBag(bag);
            const auto exchangeSeed = rng();
            for (std::size_t idx = 0; idx < candidates.size(); ++idx)
            {
                if (deadline.expired())
                    return;
                const auto &candidate = candidates[idx];
                iterValues[idx] = rollout(sampled, candidate.move, candidate.board.get(), order,
                                          exchangeSeed, search.plies, botSeat, policy, spreadWeight);
            }
            for (std::size_t idx = 0; idx < candidates.size(); ++idx)
                candidates[idx].total += iterValues[idx];
            ++completedIterations;
        }
    };
    iterations(search.firstIterations);
    if (completedIterations == 0)
        return moves.front();
    if (!deadline.hit && candidates.size() > static_cast<std::size_t>(search.survivors))
    {
        std::stable_sort(candidates.begin(), candidates.end(),
                         [&](const Candidate &lhs, const Candidate &rhs) { return byTotal(rhs, lhs); });
        candidates.resize(search.survivors);
    }
    if (!deadline.hit)
        iterations(search.finalIterations);
    return std::max_element(candidates.begin(), candidates.end(), byTotal)->move;
}

Move chooseMove(const GamePosition &position, std::uint32_t seed, std::uint32_t deal, Policy policy,
                std::uint32_t maxMoveMs = 0)
{
    auto deadline = Deadline::fromMs(maxMoveMs);
    if (position.bag().empty())
        return solveEndgame(position, policy, deadline);

    std::seed_seq sequence{seed, deal, static_cast<std::uint32_t>(position.turnNumber()),
                           static_cast<std::uint32_t>(position.currentPlayer().id())};
    std::mt19937_64 rng(sequence);
    return simulate(position, rng, policy, deadline);
}

} // namespace

BotV1::BotV1(std::uint32_t seed, std::uint32_t deal) : seed_(seed), deal_(deal)
{
    m_name = MARK_UV("v1");
}

Quackle::Move BotV1::move()
{
    return chooseMove(currentPosition(), seed_, deal_, Policy::V1);
}

Quackle::ComputerPlayer *BotV1::clone()
{
    return new BotV1(seed_, deal_);
}

BotV2::BotV2(std::uint32_t seed, std::uint32_t deal) : seed_(seed), deal_(deal)
{
    m_name = MARK_UV("v2");
}

Quackle::Move BotV2::move()
{
    return chooseMove(currentPosition(), seed_, deal_, Policy::V2);
}

Quackle::ComputerPlayer *BotV2::clone()
{
    return new BotV2(seed_, deal_);
}

BotV3::BotV3(std::uint32_t seed, std::uint32_t deal, std::uint32_t maxMoveMs)
    : seed_(seed), deal_(deal), maxMoveMs_(maxMoveMs)
{
    m_name = MARK_UV("v3");
}

Quackle::Move BotV3::move()
{
    return chooseMove(currentPosition(), seed_, deal_, Policy::V3, maxMoveMs_);
}

Quackle::ComputerPlayer *BotV3::clone()
{
    return new BotV3(seed_, deal_, maxMoveMs_);
}
