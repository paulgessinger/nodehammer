#include "cli_common.hpp"
#include "importer_options.hpp"
#include "run_internal.hpp"

#include <CLI/CLI.hpp>
#include <nodehammer/version.hpp>

#include <cstdio>
#include <print>
#include <string>
#include <vector>

namespace nodehammer::cli {

namespace {

/// Parse and dispatch, turning everything a command can throw into a code.
///
/// This is what `CLI11_PARSE` used to do, written out. The macro expands to a
/// `catch` around a `return`, so it can only ever live in the function it
/// returns from — which was `main`, and is the reason there was no entry point
/// to call from anywhere else.
///
/// Three clauses rather than one:
///
///   CLI::ParseError    a bad flag, or `--help`. `App::exit` prints and picks
///                      the code, including 0 for help.
///   CommandFailure     a command reported its failure and chose a code.
///   nodehammer::Error  deliberately *not* caught here. A command body that
///                      escapes its `runOrReport` is a defect, and the front
///                      door is where the caller decides what a defect looks
///                      like: the executable prints it (main.cpp), while an
///                      API caller gets the exception.
int parseAndDispatch(CLI::App &app, std::span<const std::string_view> args) {
    // The argc/argv overload rather than the vector one: CLI11's
    // `parse(std::vector<std::string> &)` "expects a reversed vector"
    // (CLI/App.hpp), which is a trap for the sake of nothing here, and only the
    // argv form wants an element 0 at all. It is synthetic, and `runWith` has
    // already set the name explicitly, so the two agree and neither depends on
    // what the caller's argv[0] happened to be.
    std::vector<std::string> owned;
    owned.reserve(args.size() + 1);
    owned.emplace_back("nodehammer");
    for (const auto arg : args) {
        owned.emplace_back(arg);
    }

    std::vector<const char *> argv;
    argv.reserve(owned.size());
    for (const auto &arg : owned) {
        argv.push_back(arg.c_str());
    }

    try {
        app.parse(static_cast<int>(argv.size()), argv.data());
    } catch (const CLI::ParseError &e) {
        return app.exit(e);
    } catch (const detail::CommandFailure &failure) {
        return failure.code;
    }
    return 0;
}

} // namespace

namespace detail {

int runWith(std::span<const std::string_view> args, const CliOptions &options,
            std::span<const Registrar> extra) {
    CLI::App app{"nodehammer -- HEP geometry conversion pipeline"};
    app.require_subcommand(1);

    // Named here rather than left to argv[0], because the help below is printed
    // on a path that never parses -- and CLI11 takes the name during the parse.
    // Without this, `nodehammer` with no arguments in a build with no viewer
    // answers "Usage: [OPTIONS] SUBCOMMAND", with nothing to type.
    //
    // Fixing it here rather than at the print also settles the general case: the
    // name is a property of the program being described, not of how the caller
    // spelled its path, so `nh.cli.run([...])` under an interpreter does not
    // produce help that tells the reader to run `python3`.
    app.name("nodehammer");

    // set_version_flag rather than add_flag_callback, and the difference is the
    // whole bug: a flag callback runs at the *end* of parsing, by which point
    // require_subcommand(1) above has already failed, so `nodehammer --version`
    // answered "A subcommand is required" and never printed anything. CLI11's
    // version flag is checked while parsing and short-circuits, which is what
    // makes it work in a build that requires a subcommand.
    //
    // It is also what makes the answer identical with and without the viewer:
    // the flag is handled before the empty-args branch below, so asking for the
    // version never depends on which subcommands exist.
    app.set_version_flag("-V,--version",
                         std::string{"nodehammer "} + std::string{nodehammer::VERSION},
                         "Print version and exit");

    // A mutable copy, and the registrars below capture *this* rather than the
    // caller's object. `-q` has to be able to write somewhere the command
    // bodies read, and the front door's own settings are exactly that place:
    // one `CliOptions`, whether the answer came from an embedder or from the
    // command line. It outlives the parse, which is all a `Narrator` needs.
    CliOptions effective = options;

    // The stderr narration, switchable from the command line in both
    // directions — because the default differs by front door. Somebody who
    // typed the command gets commentary and silences it with `-q`; a program
    // that called `cli::run` gets silence and asks for commentary with `-v`,
    // without having to reach a member it may not own the construction of.
    //
    // Narration only. What a caller might parse is on stdout and has no switch;
    // diagnostics are on stderr and have none either. See cli_common.hpp.
    app.add_flag("-q,--quiet,!-v,!--verbose", effective.quiet,
                 "Silence progress and summaries on stderr (-v to restore them)");

    // So that `-q` and `-v` are accepted after the command as well as before
    // it. CLI11 copies this to every subcommand at construction
    // (`App_inl.hpp:57`), so it reaches `project pack` two levels down without
    // each registrar remembering to ask — which is the only way a global flag
    // can be typed where people actually type it. Set before the registrars for
    // that reason.
    app.fallthrough();

    auto registry = ir::ImporterRegistry::makeDefault();
    registerImporterOptions(app, registry);
    registerCmdConvert(app, effective, registry);
    registerCmdInspect(app, effective, registry);
    registerCmdConfig(app, effective, registry);
    registerCmdUpgrade(app, effective);

    // Before `extra`: the native half extends the subcommand this registers, so
    // it has to exist first. Absent under Emscripten, where there is no host to
    // serve from and the whole web half is excluded from the build.
#ifndef __EMSCRIPTEN__
    registerCmdEvents(app, effective);
    registerCmdProject(app, effective, registry);
    registerCmdViewer(app, effective, registry);
    registerCmdSkills(app, effective, registry);
#endif
    for (const auto registrar : extra) {
        registrar(app, effective, registry);
    }

    // No arguments at all: print the help and succeed.
    //
    // Printed rather than re-parsed as `{"--help"}` — a second parse to reach
    // text CLI11 will hand over directly is work for its own sake.
    //
    // Deliberately not "open the viewer". That default belongs to the
    // executable, which is where a bare invocation can mean a double-click, and
    // it is expressed there (src/cli/main.cpp). Expressing it here would need
    // NH_WITH_VIEWER, which under a shared build is not even *true* in this
    // file: the define is applied to nodehammer_lib and to neither
    // nodehammer_shared nor the shared core objects, so the core is compiled
    // once, without it, for both.
    // Flush before returning, on every path.
    //
    // The commands print through the C streams, and stdout is block-buffered
    // whenever it is not a terminal. A process gets away with that because exit
    // flushes; a *function* does not. Without this, `run` returns with its
    // output still sitting in a FILE buffer, to be emitted later -- after the
    // caller has read the exit code, after it has printed something of its own,
    // or after it has redirected the descriptor somewhere else entirely.
    //
    // Found by pytest's capfd, which swaps file descriptor 1 for the duration of
    // a test: everything the command printed to stdout arrived after the swap
    // was undone, so the capture was empty and the text turned up at the end of
    // the run instead. stderr is unbuffered and was never affected, which is
    // what made it look like a capture quirk rather than a missing flush.
    const auto flushed = [](int code) {
        std::fflush(stdout);
        std::fflush(stderr);
        return code;
    };

    if (args.empty()) {
        std::print("{}", app.help());
        return flushed(0);
    }

    return flushed(parseAndDispatch(app, args));
}

} // namespace detail

} // namespace nodehammer::cli

namespace nodehammer {
int runCli(std::span<const std::string_view> args, const CliOptions &options) {
    return cli::detail::runWith(args, options, {});
}

} // namespace nodehammer
