#pragma once

/// <summary>
/// Port-only: a log of slow frames, for finding hitches in play (<c>-framelog &lt;file&gt;</c>). Each frame's time is
/// split into named parts (<see cref="Scope"/>) and carries notes of what happened in it (<see cref="Note"/>); a frame
/// much slower than the frames around it is written out with them. Costs a flag test per part while off.
/// </summary>
/// <remarks>Threads: the game's thread.</remarks>
namespace MCFrameLog
{
    /// <summary>Starts logging into <paramref name="path"/> (replaced).</summary>
    bool Open(const std::filesystem::path& path);

    /// <summary>Whether a log is open.</summary>
    bool Enabled();

    /// <summary>Ends the frame running since the last call (written if slow) and starts the next.</summary>
    void NextFrame();

    /// <summary>Adds <paramref name="text"/> to this frame's notes.</summary>
    void Note(std::string text);

    /// <summary>
    /// Adds the time from its construction to its end to the frame's part <c>Name</c>, and names what the game's
    /// thread is doing for the stall watch (<see cref="StartStallWatch"/>).
    /// </summary>
    class Scope
    {
    public:
        /// <summary>
        /// Starts timing part <paramref name="name"/> (copied only while a log is open). The name must be a string
        /// literal: the stall watch keeps its address.
        /// </summary>
        explicit Scope(std::string_view name);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        /// <summary>The part's name (empty while no log is open).</summary>
        std::string _Name;
        uint64_t _Start;
        /// <summary>The part this one is inside, which the game is back in when this one ends.</summary>
        const char* _Outer;
    };

    /// <summary>
    /// Port (diagnostic): starts a thread that watches the game's thread finish frames (<see cref="NextFrame"/>) and
    /// says so in the log (SDL_Log, so the launch's timestamped log) when it stops: "MCLoop: no frame finished for
    /// N s; the game's thread is in: part", again as the stall goes on, and "MCLoop: running again" when it ends. Every
    /// ten seconds of normal running it writes one "MCLoop: alive" line, so the log shows to within ten seconds when a
    /// machine stopped. A part whose name starts with "idle" is a wait the game means (an inactive window) and is no
    /// stall. Two freezes of a guest (in two test sessions) ended the log with no line saying where.
    /// </summary>
    /// <remarks>Threads: any; the watch is its own thread.</remarks>
    void StartStallWatch();

    /// <summary>Tells the stall watch's thread to end (it does within half a second).</summary>
    void StopStallWatch();

    /// <summary>
    /// What the stall watch says after <paramref name="stalledMs"/> without a frame, given the part the game's thread
    /// is in and the stall it last reported (0: none yet): the stall to report now, or 0 for nothing. Reports at 2, 5,
    /// 10 and 30 seconds, then every minute; never for an "idle" part.
    /// </summary>
    uint32_t StallToReport(uint32_t stalledMs, uint32_t reportedMs, std::string_view part);
}
