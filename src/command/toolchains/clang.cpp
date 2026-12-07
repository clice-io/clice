module clice;

import :command.argument;
import :command.toolchains.clang;
import :support.logging;
import :vfs.file_system;

namespace clice {

namespace {

/// The errors clang's driver reports. The first says why it built no job
/// when it builds none; it builds one despite most, leaving out what it
/// could not read (a whole `-march` naming an extension it does not know).
struct DriverErrors : clang::DiagnosticConsumer {
    std::vector<std::string> messages;

    void HandleDiagnostic(clang::DiagnosticsEngine::Level level,
                          const clang::Diagnostic& info) override {
        if(level >= clang::DiagnosticsEngine::Error) {
            llvm::SmallString<128> text;
            info.FormatDiagnostic(text);
            messages.push_back(text.str().str());
        }
    }
};

/// Whether a cc1 job compiles SYCL code for a device. A SYCL compilation
/// runs one for each device target before the host's, and clice reads the
/// host's: the SYCL headers' device code calls SPIR-V builtins only Intel's
/// clang declares. CUDA's device jobs are not SYCL's: a CUDA command keeps
/// its first job.
template <typename Args>
bool is_sycl_device_job(const Args& args) {
    return ranges::any_of(args, [](llvm::StringRef arg) { return arg == "-fsycl-is-device"; });
}

}  // namespace

std::expected<Job, std::string> query_driver(llvm::ArrayRef<std::string> args,
                                             llvm::StringRef cwd,
                                             std::vector<std::string>* errors,
                                             llvm::StringRef target) {
    clang::DiagnosticOptions options;
    DriverErrors driver_errors;
    clang::DiagnosticsEngine engine(new clang::DiagnosticIDs(),
                                    options,
                                    &driver_errors,
                                    /*ShouldOwnClient=*/false);
    auto failure = [&](llvm::StringRef what) {
        return driver_errors.messages.empty() ? std::format("{} for {}", what.str(), args.front())
                                              : std::format("{} for {}: {}",
                                                            what.str(),
                                                            args.front(),
                                                            driver_errors.messages[0]);
    };

    llvm::SmallVector<const char*, 256> list;
    list.emplace_back(args.front().c_str());
    list.emplace_back("-fsyntax-only");
    for(auto& argument: args.drop_front()) {
        list.emplace_back(argument.c_str());
    }
    llvm::ArrayRef<const char*> arguments = list;

    /// Note that clang use the `DriverExecutable` to determine the driver mode when
    /// --driver-mode is not found in the arguments, and `TargetTriple` is used when
    /// non --target argument is found in the arguments list. See
    /// `clang::driver::BuildCompilation`. We use default arguments because we will
    /// inject related commands before querying.
    auto view = llvm::makeIntrusiveRefCnt<vfs::View>();
    if(!cwd.empty()) {
        [[maybe_unused]] auto error = view->setCurrentWorkingDirectory(cwd);
    }
    clang::driver::Driver driver(
        /*DriverExecutable=*/arguments[0],
        /*TargetTriple=*/target.empty() ? llvm::sys::getDefaultTargetTriple() : target.str(),
        /*Diags=*/engine,
        /*Title=*/"clang LLVM compiler",
        /*VFS=*/view);
    driver.setCheckInputsExist(false);
    driver.setProbePrecompiled(false);

    std::unique_ptr<clang::driver::Compilation> compilation(driver.BuildCompilation(arguments));
    if(!compilation) {
        return std::unexpected(failure("Failed to build compilation"));
    }

    auto clang_jobs = views::filter(compilation->getJobs(), [](const clang::driver::Command& job) {
        return job.getCreator().getName() == llvm::StringRef("clang");
    });
    auto cmd = ranges::find_if(clang_jobs, [](const clang::driver::Command& job) {
        return !is_sycl_device_job(job.getArguments());
    });
    if(cmd == clang_jobs.end()) {
        cmd = clang_jobs.begin();
    }
    if(cmd == clang_jobs.end()) {
        return std::unexpected(failure("No clang job found"));
    }

    if(errors) {
        *errors = std::move(driver_errors.messages);
    } else {
        for(auto& message: driver_errors.messages) {
            LOG_WARN("clang's driver, reading the command of {}: {}", args.front(), message);
        }
    }
    Job job{.args = {arguments[0]}};
    job.args.insert(job.args.end(), cmd->getArguments().begin(), cmd->getArguments().end());
    return job;
}

bool names_standard(llvm::ArrayRef<Arg> args) {
    return ranges::any_of(args, [](const Arg& arg) {
        return effective_option(arg) == clang_options::OPT_std_EQ;
    });
}

std::vector<std::string> flags_for_clang(llvm::ArrayRef<std::string> flags, CompilerFamily family) {
    if(family != CompilerFamily::GCC && family != CompilerFamily::MSVC &&
       family != CompilerFamily::NVCC) {
        return flags.vec();
    }
    // Both options are single tokens; as the value of another option
    // (`-Xpreprocessor -Werror`) they stay that option's.
    std::vector<std::string> result;
    std::size_t next = 0;
    // The last of a switch and its negation decides.
    bool sdl_checks = false;
    bool control_flow_guard = false;
    bool utf8 = false;
    auto parse_options = cli::ParseOptions{.visibility = family_visibility(family)};
    for(auto& parsed: clang_options::table().parse(flags, parse_options)) {
        if(!parsed) {
            continue;
        }
        auto id = parsed->id;
        bool cl = family == CompilerFamily::MSVC;
        bool modules = family == CompilerFamily::GCC && id == clang_options::OPT_fmodules;
        bool runtime_checks =
            cl && (id == clang_options::OPT__SLASH_RTC || id == clang_options::OPT__SLASH_GZ);
        bool cl_switch =
            cl && (id == clang_options::OPT__SLASH_sdl || id == clang_options::OPT__SLASH_sdl_ ||
                   id == clang_options::OPT__SLASH_guard || id == clang_options::OPT__SLASH_utf8);
        if(cl_switch) {
            if(id == clang_options::OPT__SLASH_guard) {
                llvm::StringRef value = parsed->values[0];
                control_flow_guard = value == "cf" || (control_flow_guard && value != "cf-");
            } else if(id == clang_options::OPT__SLASH_utf8) {
                utf8 = true;
            } else {
                sdl_checks = id == clang_options::OPT__SLASH_sdl;
            }
        }
        llvm::StringRef warning =
            id == clang_options::OPT_W_Joined ? llvm::StringRef(parsed->values[0]) : "";
        llvm::StringRef level = family == CompilerFamily::GCC && id == clang_options::OPT_O
                                    ? llvm::StringRef(parsed->values[0])
                                    : "";
        bool size_level =
            level.consume_front("s") && !level.empty() && ranges::all_of(level, llvm::isDigit);
        if(!modules && !runtime_checks && !cl_switch && !size_level && warning != "error" &&
           !warning.starts_with("error=")) {
            continue;
        }
        result.insert(result.end(), flags.begin() + next, flags.begin() + parsed->index);
        next = parsed->index + 1;
        if(warning.consume_front("error=")) {
            result.push_back("-W" + warning.str());
        }
        if(size_level) {
            result.push_back("-Os");
        }
        if(runtime_checks) {
            result.push_back("-D__MSVC_RUNTIME_CHECKS");
        }
    }
    result.insert(result.end(), flags.begin() + next, flags.end());
    if(sdl_checks) {
        result.push_back("-D_GUARDOVERFLOW_CRT_ALLOCATORS=1");
    }
    if(control_flow_guard) {
        result.push_back("-D_CONTROL_FLOW_GUARD=1");
    }
    if(utf8) {
        result.push_back("-D_UTF8=1");
    }
    return result;
}

std::vector<std::string> clang_argv(llvm::ArrayRef<std::string> args,
                                    llvm::ArrayRef<std::string> mode) {
    // LIMITATION: code relying on deferred template parsing (a template body
    // naming what is declared below it, which clang-cl accepts) reports false
    // errors on MSVC targets until the user adds -fdelayed-template-parsing.
    //
    // Before C++20, clang defers template bodies on MSVC targets so that
    // code written for MSVC's lookup rules compiles, but a deferred body has
    // no AST: every feature inside it goes blind. Placed before the
    // command's own flags, this one keeps that default out of the cc1
    // command and leaves deferral to a command asking for it
    // (`-fdelayed-template-parsing`, clang-cl's `/Zc:twoPhase-`), which
    // every compile of the file then follows.
    std::vector<std::string> clang_args = {args[0]};
    clang_args.insert(clang_args.end(), mode.begin(), mode.end());
    clang_args.push_back("-fno-delayed-template-parsing");
    clang_args.insert(clang_args.end(), args.begin() + 1, args.end());
    return clang_args;
}

std::expected<Job, std::string> ask_clang(llvm::ArrayRef<std::string> args,
                                          llvm::ArrayRef<std::string> mode,
                                          llvm::StringRef cwd,
                                          llvm::StringRef target) {
    return query_driver(clang_argv(args, mode), cwd, nullptr, target);
}

TargetNames::TargetNames(llvm::StringRef triple) :
    engine(new clang::DiagnosticIDs(), diagnostic_options, new clang::IgnoringDiagConsumer()) {
    if(!triple.empty()) {
        target_options.Triple = triple.str();
        target = clang::TargetInfo::CreateTargetInfo(engine, target_options);
    }
}

bool TargetNames::knows(unsigned id, llvm::StringRef name) {
    if(!target) {
        return true;
    }
    switch(id) {
        case clang_options::OPT_target_cpu: return target->isValidCPUName(name);
        case clang_options::OPT_tune_cpu: return target->isValidTuneCPUName(name);
        case clang_options::OPT_target_abi: return target->setABI(name.str());
        default: return true;
    }
}

std::string standard_from_macros(llvm::StringRef cplusplus,
                                 llvm::StringRef stdc_version,
                                 bool strict) {
    auto value = [](llvm::StringRef macro) {
        std::uint64_t number = 0;
        macro.rtrim("lLuU").getAsInteger(10, number);
        return number;
    };
    auto pick = [](std::uint64_t number,
                   std::initializer_list<std::pair<std::uint64_t, llvm::StringRef>> table,
                   llvm::StringRef newest) {
        for(auto [bound, name]: table) {
            if(number <= bound) {
                return name;
            }
        }
        return newest;
    };
    if(!cplusplus.empty()) {
        auto year = pick(value(cplusplus),
                         {
                             {199711, "98"},
                             {201103, "11"},
                             {201402, "14"},
                             {201703, "17"},
                             {202002, "20"},
                             {202302, "23"},
                             {202400, "26"}
        },
                         "2d");
        return (strict ? "c++" : "gnu++") + year.str();
    }
    if(stdc_version.empty()) {
        return {};
    }
    auto year = pick(value(stdc_version),
                     {
                         {199901, "99"},
                         {201112, "11"},
                         {201710, "17"},
                         {202311, "23"}
    },
                     "2y");
    return (strict ? "c" : "gnu") + year.str();
}

std::vector<std::string> parse_clang_job(llvm::StringRef output) {
    llvm::SmallVector<llvm::StringRef> lines;
    output.split(lines, '\n', -1, false);
    std::vector<std::string> job;
    for(llvm::StringRef line: lines) {
        line = line.trim();
        if(!line.starts_with('"')) {
            continue;
        }
        auto args = split_command(line, sys::cmd::Quoting::POSIX);

        // A multi-call llvm (LLVM_TOOL_LLVM_DRIVER_BUILD, as in xclang) runs
        // cc1 as `llvm clang -cc1`: the tool's name comes before -cc1.
        auto is_cc1 = [&](std::size_t i) {
            return i < args.size() && args[i] == "-cc1";
        };
        std::size_t cc1 = is_cc1(1) ? 1 : is_cc1(2) ? 2 : 0;
        if(cc1 == 0) {
            continue;
        }
        args.erase(args.begin() + 1, args.begin() + cc1);
        if(!is_sycl_device_job(args)) {
            return args;
        }
        if(job.empty()) {
            job = std::move(args);
        }
    }
    return job;
}

}  // namespace clice
