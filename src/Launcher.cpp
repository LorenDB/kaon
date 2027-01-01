#include "Launcher.h"

#include <QLoggingCategory>
#include <QSettings>

#include "GameStatus.h"
#include "GamesFilterModel.h"
#include "UevrPlugins.h"
#include "WinePrefix.h"

Q_LOGGING_CATEGORY(LauncherLog, "launcher")

namespace
{
    // How often to look for the game's binary, and how long before giving up and counting down anyway
    const auto pollIntervalMs = 500;
    const auto maxPollAttempts = 240; // 120 seconds
    // How long the game may be out of sight during the countdown before it counts as quit. A launcher that starts the
    // game proper and exits can leave a moment with neither running.
    const auto maxMissedPolls = 6; // 3 seconds

    // Whether one of the Windows binaries UEVR would inject into is running in the game's prefix.
    // Falls back to any Wine process in the prefix when the game has no Windows executable Kaon can name.
    bool gameBinaryRunning(Game *game)
    {
        if (!game)
            return false;

        return WinePrefix::hasRunningExecutable(game, UevrPlugins::exeStems(game));
    }
} // namespace

Launcher *Launcher::instance()
{
    static auto l = new Launcher;
    return l;
}

Launcher::Launcher(QObject *parent)
    : QObject{parent}
{
    m_tick.setInterval(1000);
    connect(&m_tick, &QTimer::timeout, this, [this] {
        if (--m_remaining <= 0)
            openModNow();
        else
            emit remainingChanged();
    });

    m_poll.setInterval(pollIntervalMs);
    connect(&m_poll, &QTimer::timeout, this, [this] {
        if (m_game && m_phase == Countdown)
        {
            watchCountdown();
            return;
        }
        if (!m_game || m_phase != WaitingForGame)
        {
            m_poll.stop();
            return;
        }
        if (gameBinaryRunning(m_game))
        {
            qCInfo(LauncherLog) << "Saw" << m_game->name() << "running";
            m_sawGame = true;
            onGameReady();
            return;
        }
        if (++m_pollAttempts >= maxPollAttempts)
        {
            qCWarning(LauncherLog) << "Timed out waiting for" << m_game->name() << "to start; counting down anyway";
            startCountdown();
        }
    });

    // The final message stays up long enough to read, then the launch view closes by itself
    m_dismiss.setSingleShot(true);
    connect(&m_dismiss, &QTimer::timeout, this, &Launcher::stop);
}

void Launcher::play(Game *game)
{
    if (!game || m_phase == Countdown || m_phase == WaitingForGame)
        return;
    if (game->awaitingLibraryCheck())
    {
        GamesFilterModel::instance()->checkFirst(game);
        emit GameStatus::instance()->noticed("Kaon is still checking %1. Play waits until that finishes."_L1.arg(game->name()),
                                             "warn"_L1);
        return;
    }

    const auto status = GameStatus::instance();
    const auto group = status->group(game);
    if (group != "ready"_L1 && group != "native"_L1)
        return;

    const auto mod = group == "native"_L1 ? nullptr : status->preferredMod(game);
    // Installed mods and native VR only need the game itself. Kaon has nothing to do for one it can't start, and
    // whatever is on show from an earlier launch stays as it was.
    const bool gameOnly = !mod || mod->type() == Mod::Type::Installable;
    if (gameOnly && !game->canLaunch())
    {
        emit status->noticed("Kaon can't start %1. Start it from its launcher."_L1.arg(game->name()), "warn"_L1);
        return;
    }

    m_game = game;
    m_mod = mod;
    m_dismiss.stop();
    m_tick.stop();
    m_poll.stop();
    m_sawGame = false;

    if (gameOnly)
    {
        game->launch();
        setPhase(GameStarting);
        m_dismiss.start(8000);
        return;
    }

    m_total = m_mod->launchDelay();
    m_remaining = m_total;
    emit remainingChanged();

    // Kaon can't start games from every store; then the player starts it by hand and Kaon still
    // waits for its binary rather than opening the mod right away
    if (game->canLaunch())
        game->launch();

    // The game may already be running from an earlier start
    if (gameBinaryRunning(m_game))
    {
        m_sawGame = true;
        onGameReady();
        return;
    }

    m_pollAttempts = 0;
    setPhase(WaitingForGame);
    m_poll.start();
}

void Launcher::openModNow()
{
    if (m_phase != WaitingForGame && m_phase != Countdown)
        return;
    launchModNow();
}

void Launcher::launchModNow()
{
    m_tick.stop();
    m_poll.stop();
    if (!m_game || !m_mod)
    {
        stop();
        return;
    }

    m_remaining = 0;
    emit remainingChanged();
    // Without auto-attach this is a plain open, e.g. skipping the countdown by hand
    if (autoAttach())
        m_mod->autoLaunch(m_game);
    else
        m_mod->launchMod(m_game);
    setPhase(ModOpen);
    m_dismiss.start(20000);
}

bool Launcher::retargetGame(const QList<Game *> &previous, const QList<Game *> &current)
{
    if (!m_game || !previous.contains(m_game))
        return false;

    for (auto *game : current)
    {
        if (game->store() == m_game->store() && game->settingsId() == m_game->settingsId())
        {
            if (game == m_game)
                return false;
            m_game = game;
            return true;
        }
    }

    stop();
    return false;
}

void Launcher::announceGame()
{
    emit stateChanged();
}

void Launcher::stop()
{
    m_tick.stop();
    m_poll.stop();
    m_dismiss.stop();
    m_remaining = 0;
    emit remainingChanged();
    m_game.clear();
    m_mod.clear();
    setPhase(Idle);
}

void Launcher::startCountdown()
{
    m_poll.stop();
    if (!m_game || !m_mod)
    {
        stop();
        return;
    }

    m_total = m_mod->launchDelay();
    m_remaining = m_total;
    emit remainingChanged();
    setPhase(Countdown);
    m_tick.start();
    // A game that was seen running is watched until the mod opens, so one that crashes or is quit doesn't get an
    // injector opened (or with --attach, left waiting) for nothing. One never seen can't be told apart from one Kaon
    // can't see, so its countdown runs out regardless.
    m_missedPolls = 0;
    if (m_sawGame)
        m_poll.start();
}

void Launcher::watchCountdown()
{
    if (gameBinaryRunning(m_game))
    {
        m_missedPolls = 0;
        return;
    }
    if (++m_missedPolls < maxMissedPolls)
        return;

    qCInfo(LauncherLog) << m_game->name() << "quit during the countdown; not opening"
                        << (m_mod ? m_mod->displayName() : QString{});
    const auto text = m_mod ? "%1 closed before %2 opened, so Kaon stopped."_L1.arg(m_game->name(), m_mod->displayName()) :
                              "%1 closed before the mod opened, so Kaon stopped."_L1.arg(m_game->name());
    stop();
    const auto status = GameStatus::instance();
    emit status->noticed(text, "warn"_L1);
}

void Launcher::onGameReady()
{
    m_poll.stop();
    if (!m_game || !m_mod)
    {
        stop();
        return;
    }

    // --attach waits for the game by itself, so there is nothing to count down to
    if (autoAttach())
        launchModNow();
    else
        startCountdown();
}

void Launcher::setPhase(Phase phase)
{
    m_phase = phase;
    emit stateChanged();
}

bool Launcher::autoAttach() const
{
    QSettings settings;
    settings.beginGroup("launcher"_L1);
    return settings.value("autoAttach"_L1, true).toBool();
}

void Launcher::setAutoAttach(bool attach)
{
    QSettings settings;
    settings.beginGroup("launcher"_L1);
    settings.setValue("autoAttach"_L1, attach);
    emit autoAttachChanged();
}
