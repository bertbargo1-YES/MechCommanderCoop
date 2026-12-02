#include "stdafx.h"
#include "platform/MCFrameLog.h"

#include <atomic>
#include <chrono>
#include <thread>

namespace
{
    /// <summary>
    /// The stall watch: frames the game's thread has finished, the part it is in, and whether the watching thread
    /// runs. Nothing here needs destroying: the watching thread is detached and may outlive the game's thread at a
    /// fatal exit.
    /// </summary>
    struct MCStallWatchState
    {
        std::atomic<uint32_t> Frames = 0;
        /// <summary>A string literal's address (see MCFrameLog::Scope).</summary>
        std::atomic<const char*> Part = "between frames";
        std::atomic<bool> Running = false;
    };

    MCStallWatchState& stallWatch()
    {
        static MCStallWatchState instance;
        return instance;
    }

    void watchForStalls()
    {
        constexpr uint32_t stepMs = 500;
        constexpr uint32_t aliveEveryMs = 10000;
        MCStallWatchState& watch = stallWatch();
        uint32_t lastFrames = watch.Frames.load();
        uint32_t framesAtAlive = lastFrames;
        uint32_t stalledMs = 0;
        uint32_t reportedMs = 0;
        uint32_t sinceAliveMs = 0;

        while (watch.Running.load())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(stepMs));
            const uint32_t frames = watch.Frames.load();
            const char* part = watch.Part.load();
            sinceAliveMs += stepMs;

            if (frames != lastFrames)
            {
                if (reportedMs != 0)
                {
                    SDL_Log("MCLoop: running again after about %.1f s without a frame", stalledMs / 1000.0);
                }

                lastFrames = frames;
                stalledMs = 0;
                reportedMs = 0;
            }
            else
            {
                stalledMs += stepMs;

                if (const uint32_t report = MCFrameLog::StallToReport(stalledMs, reportedMs, part); report != 0)
                {
                    SDL_Log("MCLoop: no frame finished for %.1f s; the game's thread is in: %s", report / 1000.0, part);
                    reportedMs = report;
                }
            }

            if (sinceAliveMs >= aliveEveryMs)
            {
                SDL_Log("MCLoop: alive; %u frames in the last %.0f s; in: %s", frames - framesAtAlive,
                        sinceAliveMs / 1000.0, part);
                framesAtAlive = frames;
                sinceAliveMs = 0;
            }
        }
    }

    struct MCFrameLogState
    {
        std::ofstream File;
        bool Enabled = false;
        uint64_t FrameStart = 0;
        uint64_t Frame = 0;
        /// <summary>This frame's parts and their ticks.</summary>
        std::vector<std::pair<std::string, uint64_t>> Parts;
        std::vector<std::string> Notes;
        /// <summary>The last frames' times (ms), for what is usual.</summary>
        std::deque<double> Recent;
        std::vector<double> SinceSummary;
    };

    MCFrameLogState& state()
    {
        static MCFrameLogState instance;
        return instance;
    }

    double toMs(uint64_t ticks)
    {
        return static_cast<double>(ticks) * 1000.0 / static_cast<double>(SDL_GetPerformanceFrequency());
    }

    double median(std::vector<double> times)
    {
        if (times.empty())
        {
            return 0.0;
        }

        std::ranges::nth_element(times, times.begin() + static_cast<ptrdiff_t>(times.size() / 2));
        return times[times.size() / 2];
    }
}

namespace MCFrameLog
{
    bool Open(const std::filesystem::path& path)
    {
        MCFrameLogState& log = state();
        log.File.open(path, std::ios::out | std::ios::trunc);
        log.Enabled = log.File.is_open();

        if (log.Enabled)
        {
            log.File << "MCRedux frame log: frames much slower than the usual one (SLOW), and frames with notes.\n"
                        "Times in ms; a part is listed when it ends, so after the parts inside it.\n";
            log.File.flush();
        }

        return log.Enabled;
    }

    bool Enabled()
    {
        return state().Enabled;
    }

    void StartStallWatch()
    {
        MCStallWatchState& watch = stallWatch();

        if (watch.Running.exchange(true))
        {
            return;
        }

        std::thread(watchForStalls).detach();
    }

    void StopStallWatch()
    {
        // The thread sees this within half a second and ends.
        stallWatch().Running.store(false);
    }

    uint32_t StallToReport(uint32_t stalledMs, uint32_t reportedMs, std::string_view part)
    {
        if (part.starts_with("idle"))
        {
            return 0;
        }

        // The stalls worth a line: 2, 5, 10 and 30 seconds, then every minute.
        uint32_t due = 0;

        for (const uint32_t mark : {2000u, 5000u, 10000u, 30000u})
        {
            if (stalledMs >= mark)
            {
                due = mark;
            }
        }

        if (stalledMs >= 60000)
        {
            due = stalledMs / 60000 * 60000;
        }

        return due > reportedMs ? due : 0;
    }

    void NextFrame()
    {
        stallWatch().Frames.fetch_add(1);
        MCFrameLogState& log = state();

        if (!log.Enabled)
        {
            return;
        }

        const uint64_t now = SDL_GetPerformanceCounter();

        if (log.FrameStart != 0)
        {
            const double ms = toMs(now - log.FrameStart);
            const double usual = median(std::vector<double>(log.Recent.begin(), log.Recent.end()));
            const bool slow = log.Recent.size() >= 30 && ms > usual * 1.5 && ms > usual + 6.0;

            if (slow || !log.Notes.empty())
            {
                log.File << std::format("frame {} {:.2f} ms (usual {:.2f}){}\n", log.Frame, ms, usual,
                                        slow ? " SLOW" : "");

                for (const auto& [name, ticks] : log.Parts)
                {
                    log.File << std::format("    {:<22} {:8.2f}\n", name, toMs(ticks));
                }

                for (const std::string& note : log.Notes)
                {
                    log.File << "    * " << note << "\n";
                }

                log.File.flush();
            }

            log.Recent.push_back(ms);

            if (log.Recent.size() > 120)
            {
                log.Recent.pop_front();
            }

            log.SinceSummary.push_back(ms);

            if (log.SinceSummary.size() >= 600)
            {
                std::vector<double> sorted = log.SinceSummary;
                std::ranges::sort(sorted);
                log.File << std::format("-- frames {}..{}: median {:.2f} ms, p99 {:.2f}, max {:.2f}\n",
                                        log.Frame + 1 - sorted.size(), log.Frame, sorted[sorted.size() / 2],
                                        sorted[sorted.size() * 99 / 100], sorted.back());
                log.File.flush();
                log.SinceSummary.clear();
            }
        }

        ++log.Frame;
        log.FrameStart = now;
        log.Parts.clear();
        log.Notes.clear();
    }

    void Note(std::string text)
    {
        MCFrameLogState& log = state();

        if (log.Enabled)
        {
            log.Notes.push_back(std::move(text));
        }
    }

    Scope::Scope(std::string_view name)
        : _Start(state().Enabled ? SDL_GetPerformanceCounter() : 0)
        , _Outer(stallWatch().Part.exchange(name.data()))
    {
        if (_Start != 0)
        {
            _Name = name;
        }
    }

    Scope::~Scope()
    {
        stallWatch().Part.store(_Outer);

        if (_Start == 0)
        {
            return;
        }

        const uint64_t ticks = SDL_GetPerformanceCounter() - _Start;
        std::vector<std::pair<std::string, uint64_t>>& parts = state().Parts;

        for (auto& [name, total] : parts)
        {
            if (name == _Name)
            {
                total += ticks;
                return;
            }
        }

        parts.emplace_back(_Name, ticks);
    }
}
