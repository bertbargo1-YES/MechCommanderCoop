#include "stdafx.h"
#include "MCConsole.h"
#include "MCCrashTrace.h"
#include "MCGameFolder.h"
#include "MCVersion.h"
#include "abl/MCAblRuntime.h"
#include "gui/MCGuiStartup.h"
#include "platform/MCAllocator.h"
#include "platform/MCFileSystem.h"

#include <mutex>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace
{
    // ---- the launch log -----------------------------------------------------------------------------------------
    // Every launch writes what the game logs (SDL_Log, which the co-op diagnostics use too, and, with no console to
    // show it, the crash report on stderr) to <user folder>/logs/mcredux-<date>-<time>.log, so a player who reports a
    // problem can send the file. The newest few launches are kept.

    std::FILE* LaunchLogFile = nullptr;
    std::mutex LaunchLogLock;
    SDL_LogOutputFunction PreviousLogOutput = nullptr;
    void* PreviousLogUserdata = nullptr;
    bool LaunchLogOwnsStderr = false;

    /// <summary>The launches' logs and diagnostic logs kept in the log folder (the newest of each).</summary>
    constexpr size_t LaunchLogsKept = 10;

    /// <summary><paramref name="time"/> as "YYYYMMDD-HHMMSS" (a file name) or "HH:MM:SS.mmm" (a log line), local time.</summary>
    std::string TimeText(SDL_Time time, bool forFileName)
    {
        SDL_DateTime date{};

        if (!SDL_TimeToDateTime(time, &date, true))
        {
            return forFileName ? "unknown-time" : "??:??:??.???";
        }

        return forFileName ? std::format("{:04}{:02}{:02}-{:02}{:02}{:02}", date.year, date.month, date.day, date.hour,
                                         date.minute, date.second)
                           : std::format("{:02}:{:02}:{:02}.{:03}", date.hour, date.minute, date.second,
                                         date.nanosecond / 1000000);
    }

    SDL_Time CurrentTime()
    {
        SDL_Time now = 0;
        SDL_GetCurrentTime(&now);
        return now;
    }

    /// <summary>The logging hook: the previous output (the console, the debugger) first, then the launch log.</summary>
    void LaunchLogOutput(void*, int category, SDL_LogPriority priority, const char* message)
    {
        // With stderr pointed at the launch log, the previous output would write every line into it a second time.
        if (PreviousLogOutput != nullptr && !LaunchLogOwnsStderr)
        {
            PreviousLogOutput(PreviousLogUserdata, category, priority, message);
        }

        const std::lock_guard lock(LaunchLogLock);

        if (LaunchLogFile != nullptr)
        {
            std::fprintf(LaunchLogFile, "[%s] %s\n", TimeText(CurrentTime(), false).c_str(), message);
        }
    }

    /// <summary>Deletes all but the newest <paramref name="keep"/> files "<paramref name="prefix"/>*.log" in <paramref name="folder"/> (their names carry their times).</summary>
    void KeepNewestLogs(const std::filesystem::path& folder, std::string_view prefix, size_t keep)
    {
        std::error_code error;
        std::vector<std::filesystem::path> files;

        for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end;
             entry.increment(error))
        {
            const std::string name = MCFileSystem::ToUtf8(entry->path().filename());

            if (name.starts_with(prefix) && name.ends_with(".log") && entry->is_regular_file(error))
            {
                files.push_back(entry->path());
            }
        }

        std::ranges::sort(files);

        for (size_t i = 0; i + keep < files.size(); i++)
        {
            std::filesystem::remove(files[i], error);
        }
    }

    /// <summary>A new launch log "mcredux-<paramref name="stamp"/>.log" in <paramref name="folder"/> (made if need be), or null.</summary>
    std::FILE* OpenLaunchLogIn(const std::filesystem::path& folder, const std::string& stamp)
    {
        std::error_code error;
        std::filesystem::create_directories(folder, error);

        if (error)
        {
            return nullptr;
        }

        // Two copies started in the same second (testing on one PC) must not share a file.
        std::filesystem::path file = folder / ("mcredux-" + stamp + ".log");

        for (int copy = 2; copy < 100 && std::filesystem::exists(file, error); copy++)
        {
            file = folder / std::format("mcredux-{}-{}.log", stamp, copy);
        }

#ifdef _WIN32
        return _wfopen(file.c_str(), L"wb");
#else
        return std::fopen(file.string().c_str(), "wb");
#endif
    }

    /// <summary>
    /// Starts this launch's log in <paramref name="logFolder"/> (the --log-dir folder; without one, or when it cannot
    /// be written, <paramref name="userFolder"/>/logs), moves the last launch's co-op diagnostic log (which the game
    /// appends to in the user folder) in beside it, and keeps the newest few of each. Logging problems never stop the
    /// game.
    /// </summary>
    void StartLaunchLog(const std::filesystem::path& userFolder, const std::filesystem::path& logFolder,
                        const std::vector<std::string>& arguments)
    {
        std::error_code error;
        const SDL_Time now = CurrentTime();
        std::filesystem::path folder = logFolder.empty() ? userFolder / "logs" : logFolder;
        LaunchLogFile = OpenLaunchLogIn(folder, TimeText(now, true));
        bool usedFallback = false;

        if (LaunchLogFile == nullptr && !logFolder.empty())
        {
            // The chosen folder cannot be written (a read-only place): the user folder always can.
            folder = userFolder / "logs";
            LaunchLogFile = OpenLaunchLogIn(folder, TimeText(now, true));
            usedFallback = LaunchLogFile != nullptr;
        }

        if (LaunchLogFile == nullptr)
        {
            return;
        }

        // The last launch's co-op diagnostic log, named for when it was last written.
        const std::filesystem::path diagnostic = userFolder / "coop-deployment.log";
        SDL_PathInfo info{};

        if (std::filesystem::exists(diagnostic, error) && SDL_GetPathInfo(MCFileSystem::ToUtf8(diagnostic).c_str(), &info))
        {
            std::filesystem::rename(diagnostic, folder / ("coop-deployment-" + TimeText(info.modify_time, true) + ".log"),
                                    error);
        }

        // Unbuffered: a crash must not lose the lines before it.
        std::setvbuf(LaunchLogFile, nullptr, _IONBF, 0);
        std::string commandLine;

        for (size_t i = 1; i < arguments.size(); i++)
        {
            commandLine += (commandLine.empty() ? "" : " ") + arguments[i];
        }

        std::fprintf(LaunchLogFile, "MechCommander Redux %s (build %s, commit %s)\nStarted %s\nCommand line: %s\n\n",
                     MC_VERSION_SEMVER, MC_VERSION, MC_VERSION_COMMIT, TimeText(now, true).c_str(), commandLine.c_str());

        if (usedFallback)
        {
            std::fprintf(LaunchLogFile, "The log folder %s cannot be written; logging to %s instead.\n\n",
                         MCFileSystem::ToUtf8(logFolder).c_str(), MCFileSystem::ToUtf8(folder).c_str());
        }

        SDL_GetLogOutputFunction(&PreviousLogOutput, &PreviousLogUserdata);
        SDL_SetLogOutputFunction(LaunchLogOutput, nullptr);

        // With no console, what the game and the crash reporter write to stderr is otherwise lost: send it here too.
        if (!MCConsole::HasOutput())
        {
#ifdef _WIN32
            LaunchLogOwnsStderr = _dup2(_fileno(LaunchLogFile), 2) == 0;
#else
            LaunchLogOwnsStderr = dup2(fileno(LaunchLogFile), 2) >= 0;
#endif
        }

        KeepNewestLogs(folder, "mcredux-", LaunchLogsKept);
        KeepNewestLogs(folder, "coop-deployment-", LaunchLogsKept);
    }

    /// <summary>What the command line asks for: the two folders and the words passed on to the game.</summary>
    struct MCLaunchOptions
    {
        std::filesystem::path DataFolder;
        std::filesystem::path UserFolder;
        /// <summary>--log-dir: where the launch logs go (empty: the logs folder in the user folder).</summary>
        std::filesystem::path LogFolder;
        std::string GameCommandLine;
    };

    /// <summary>The command line's help text.</summary>
    constexpr std::string_view UsageText =
        "MechCommander Redux " MC_VERSION_SEMVER " (build " MC_VERSION ", commit " MC_VERSION_COMMIT ")\n\n"
        "MCRedux [-d|--data <install folder>] [--user <save folder>] [game options]\n\n"
        "  -d, --data     - The MechCommander Gold install; without it, or when it has no\n"
        "                   SYSTEM.CFG, the current folder, then the executable's folder;\n"
        "                   without any, the folder chosen last time or found, else ask.\n"
        "  --user         - Where saves, prefs and temp files go (default: the SDL pref path)\n"
        "  --log-dir      - Where each launch's log file goes (default: a logs folder in the user folder)\n"
        "  --no-console   - Do not write the log to the terminal that started the game (it still\n"
        "                   goes to the log folder)\n"
        "                   game options, as MCX.EXE takes them.\n"
        "  -mission <n>   - Start game segment n of SYSTEM.CFG's missionName (skips logistics)\n"
        "  -load <file>   - Load a saved game\n"
        "  -host [port]   - Host a multiplayer game (default port 28800)\n"
        "  -join <addr>   - Join a multiplayer game at host[:port]\n"
        "  -player <name> - Player callsign / name\n"
        "  -session <name>- Session / room name\n"
        "  -maxplayers <n>- Maximum players for host (2..6)\n"
        "  -port <port>   - Network port (default 28800)\n";

    /// <summary>
    /// Shows <paramref name="text"/> to the player: on the terminal MCRedux was started from, else in a message box.
    /// </summary>
    void Report(const std::string& text, bool isError)
    {
        // Into the launch log too: a player whose game would not start can send the reason.
        SDL_Log("%s: %s", isError ? "Error" : "Message", text.c_str());

        if (MCConsole::HasOutput())
        {
            (isError ? std::cerr : std::cout) << text << "\n";
            return;
        }

        SDL_ShowSimpleMessageBox(isError ? SDL_MESSAGEBOX_ERROR : SDL_MESSAGEBOX_INFORMATION, "MCRedux", text.c_str(),
                                 nullptr);
    }

    /// <summary>
    /// The game's folder: the first of the --data folder (when given), the current folder and the executable's folder
    /// that holds the game's data. Without --data, then the folder chosen last time, the one copy in the usual places
    /// (MCGameFolder), or the player's choice, remembered for next time. Empty when the player quits; an error naming
    /// every folder tried when --data names no game (a script gets no questions).
    /// </summary>
    std::expected<std::filesystem::path, std::string> FindGameData(const std::filesystem::path& dataArgument,
                                                                   const std::filesystem::path& userFolder)
    {
        std::vector<std::filesystem::path> candidates;

        if (!dataArgument.empty())
        {
            candidates.push_back(dataArgument);
        }

        std::error_code error;
        candidates.push_back(std::filesystem::current_path(error));

        // SDL keeps the base path (null when it can't tell).
        if (SDL_GetBasePath() != nullptr)
        {
            candidates.push_back(MCFileSystem::FromUtf8(SDL_GetBasePath()));
        }

        std::string tried;

        for (const std::filesystem::path& folder : candidates)
        {
            if (!folder.empty() && MCGameFolder::HasGameData(folder))
            {
                return folder;
            }

            tried += std::format("\n  {}", MCFileSystem::ToUtf8(folder));
        }

        if (!dataArgument.empty())
        {
            return std::unexpected(std::format("No SYSTEM.CFG found in:{}\nRun MCRedux from the MechCommander Gold "
                                               "install, put it beside the install, or point -d/--data at it.",
                                               tried));
        }

        const bool choose = MCGameFolder::ChoiceRequested();

        if (const std::filesystem::path remembered = MCGameFolder::Remembered(userFolder);
            !choose && !remembered.empty() && MCGameFolder::HasGameData(remembered))
        {
            return remembered;
        }

        const std::vector<std::filesystem::path> found = MCGameFolder::FindInUsualPlaces();
        std::filesystem::path chosen;

        if (found.size() == 1 && !choose)
        {
            chosen = found.front();
        }
        else
        {
            auto asked = MCGameFolder::Ask(found);

            if (!asked || asked->empty())
            {
                return asked;
            }

            chosen = std::move(*asked);
        }

        // Not remembering only means searching (or asking) again next time.
        if (const std::string error = MCGameFolder::Remember(userFolder, chosen); !error.empty())
        {
            SDL_Log("Game folder not remembered: %s", error.c_str());
        }

        return chosen;
    }

    /// <summary>The launch options in <paramref name="arguments"/> (the program's name first, as main gets them).</summary>
    std::expected<MCLaunchOptions, std::string> ParseArguments(std::span<const std::string_view> arguments)
    {
        MCLaunchOptions options;

        for (size_t i = 1; i < arguments.size(); i++)
        {
            const std::string_view arg = arguments[i];

            if (arg == "--data" || arg == "-d" || arg == "--user")
            {
                if (i + 1 >= arguments.size())
                {
                    return std::unexpected(std::format("{} needs a folder", arg));
                }

                (arg == "--user" ? options.UserFolder : options.DataFolder) = MCFileSystem::FromUtf8(arguments[++i]);
            }
            else if (arg == "--log-dir")
            {
                if (i + 1 >= arguments.size())
                {
                    return std::unexpected(std::string("--log-dir needs a folder"));
                }

                options.LogFolder = MCFileSystem::FromUtf8(arguments[++i]);
            }
            else if (arg == "--help" || arg == "-h")
            {
                return std::unexpected(std::string());
            }
            else if (arg == "--no-console")
            {
                // Handled in main, before anything is written; not a game option.
                continue;
            }
            else
            {
                if (!options.GameCommandLine.empty())
                {
                    options.GameCommandLine += ' ';
                }

                const bool hasSpace = arg.find(' ') != std::string_view::npos;

                if (hasSpace)
                {
                    options.GameCommandLine += '"';
                }

                options.GameCommandLine += arg;

                if (hasSpace)
                {
                    options.GameCommandLine += '"';
                }
            }
        }

        if (options.UserFolder.empty())
        {
            const std::unique_ptr<char, decltype(&SDL_free)> prefPath(SDL_GetPrefPath(nullptr, "MechCommander Redux"),
                                                                      &SDL_free);

            if (prefPath == nullptr)
            {
                return std::unexpected(std::format("No save folder: {}", SDL_GetError()));
            }

            options.UserFolder = MCFileSystem::FromUtf8(prefPath.get());
        }

        return options;
    }

    /// <summary>Crash reporter: where the ABL interpreter was (module, routine, source line, code position).</summary>
    void ReportAblState()
    {
        const std::shared_ptr<MCAblRuntime> abl = AblRuntime();

        if (abl == nullptr)
        {
            std::fprintf(stderr, "ABL: not running\n");
            return;
        }

        const std::shared_ptr<MCAblModule> module = abl->CurrentModule();
        std::fprintf(stderr, "ABL: module %s (handle %d)\n", module != nullptr ? module->Name().c_str() : "(none)",
                     abl->CurrentModuleHandle());

        if (const MCAblSymbolId routineId = abl->CurrentRoutine(); routineId != MCAblSymbolId::None)
        {
            const MCAblSymbol& routine = abl->Symbol(routineId);
            std::fprintf(stderr, "ABL: routine %s, code segment %d, code position +%d, statement start +%d\n",
                         routine.Name.c_str(), std::to_underlying(routine.Defn.Info.Routine.CodeSegment),
                         abl->CodePosition(), abl->StatementStart());
        }

        std::fprintf(stderr, "ABL: line %d of %s, statement %d, call depth %d\n", abl->LineNumber(),
                     module != nullptr ? std::string(abl->FileName()).c_str() : "?", abl->StatementCount(),
                     abl->CallDepth());
    }
}

#ifdef _WIN32
// Windows hands main the command line in the ANSI code page, which can't spell every folder; wmain gets it whole.
int wmain(int argc, wchar_t** argv)
#else
int main(int argc, char** argv)
#endif
{
    // --no-console: do not write the game's log into the terminal it was started from (a launcher script's window
    // would otherwise sit behind the game, scrolling); the log still goes to the launch log file.
    bool wantsConsole = true;

    for (int i = 1; i < argc; i++)
    {
#ifdef _WIN32
        wantsConsole = wantsConsole && std::wstring_view(argv[i]) != L"--no-console";
#else
        wantsConsole = wantsConsole && std::string_view(argv[i]) != "--no-console";
#endif
    }

    if (wantsConsole)
    {
        MCConsole::AttachParent();
    }

    if (const auto allocator = MCInitializeAllocator(); !allocator)
    {
        Report(allocator.error(), true);
        return 1;
    }

    MCCrashTrace::Install();
    MCCrashTrace::SetReporter(ReportAblState);
    std::vector<std::string> utf8Arguments;

    for (int i = 0; i < argc; i++)
    {
        // A path converts the wide argument to UTF-8; on other systems it is UTF-8 already.
        utf8Arguments.push_back(MCFileSystem::ToUtf8(std::filesystem::path(argv[i])));
    }

    const std::vector<std::string_view> arguments(utf8Arguments.begin(), utf8Arguments.end());
    auto options = ParseArguments(arguments);

    if (!options)
    {
        if (options.error().empty())
        {
            Report(std::string(UsageText), false);
            return 0;
        }

        // On a terminal the usage follows the error; a message box only needs the error.
        Report(MCConsole::HasOutput() ? std::format("{}\n\n{}", options.error(), UsageText) : options.error(), true);
        return 1;
    }

    // This launch's log (in the user folder's logs folder): from here on, what the game logs is kept for bug reports.
    StartLaunchLog(options->UserFolder, options->LogFolder, utf8Arguments);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS))
    {
        Report(std::format("SDL_Init failed: {}", SDL_GetError()), true);
        return 1;
    }

    const auto dataFolder = FindGameData(options->DataFolder, options->UserFolder);

    if (!dataFolder || dataFolder->empty())
    {
        if (!dataFolder)
        {
            Report(MCConsole::HasOutput() ? std::format("{}\n\n{}", dataFolder.error(), UsageText) : dataFolder.error(),
                   true);
        }

        SDL_Quit();
        return dataFolder ? 0 : 1;
    }

    options->DataFolder = *dataFolder;
    MCFileSystem::SetGameRoot(options->DataFolder);
    MCFileSystem::SetUserRoot(options->UserFolder);
    SDL_Log("Game data: %s", MCFileSystem::ToUtf8(options->DataFolder).c_str());
    SDL_Log("User data: %s", MCFileSystem::ToUtf8(options->UserFolder).c_str());

    const int result = RunGame(options->GameCommandLine);
    SDL_Quit();
    return result;
}
