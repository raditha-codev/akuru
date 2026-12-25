#pragma once

#include <cstdint>

#include <computerplayer.h>

class BotV0 final : public Quackle::ComputerPlayer
{
public:
    BotV0();
    Quackle::Move move() override;
    Quackle::ComputerPlayer *clone() override;
};

class BotV1 final : public Quackle::ComputerPlayer
{
public:
    BotV1(std::uint32_t seed, std::uint32_t deal);
    Quackle::Move move() override;
    Quackle::ComputerPlayer *clone() override;

private:
    std::uint32_t seed_;
    std::uint32_t deal_;
};

class BotV2 final : public Quackle::ComputerPlayer
{
public:
    BotV2(std::uint32_t seed, std::uint32_t deal);
    Quackle::Move move() override;
    Quackle::ComputerPlayer *clone() override;

private:
    std::uint32_t seed_;
    std::uint32_t deal_;
};

class BotV3 final : public Quackle::ComputerPlayer
{
public:
    BotV3(std::uint32_t seed, std::uint32_t deal, std::uint32_t maxMoveMs = 0);
    Quackle::Move move() override;
    Quackle::ComputerPlayer *clone() override;

private:
    std::uint32_t seed_;
    std::uint32_t deal_;
    std::uint32_t maxMoveMs_;
};
