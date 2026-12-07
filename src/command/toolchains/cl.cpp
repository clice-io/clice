module clice;

import :command.argument;
import :command.table;
import :command.toolchains.cl;
import :command.toolchains.clang;
import :support.process;
import :vfs.path;

namespace clice {

namespace {

struct CLToolset {
    llvm::StringRef dir;
    llvm::StringRef arch;
};

std::optional<CLToolset> cl_toolset(llvm::StringRef driver) {
    auto arch = path::parent(driver);
    auto host = path::parent(arch);
    auto bin = path::parent(host);
    if(!llvm::StringRef(path::filename(host)).starts_with_insensitive("host") ||
       !llvm::StringRef(path::filename(bin)).equals_insensitive("bin")) {
        return std::nullopt;
    }
    return CLToolset{.dir = path::parent(bin), .arch = path::filename(arch)};
}

}  // namespace

CLOutput parse_cl_output(llvm::StringRef out) {
    CLOutput output;
    bool ix86 = false;
    bool x64 = false;
    bool arm64ec = false;
    bool arm64 = false;
    bool arm = false;
    llvm::SmallVector<llvm::StringRef> lines;
    out.split(lines, '\n', -1, false);
    for(llvm::StringRef line: lines) {
        auto [label, value] = line.trim().split(' ');
        value = value.trim();
        std::uint64_t number = 0;
        if(value.rtrim("lL").getAsInteger(10, number)) {
            continue;
        }
        if(label == "msvc_lang") {
            output.standard = standard_from_macros(value, "", true);
        } else if(label == "msc_full_ver") {
            output.version = std::format("{}.{}.{}",
                                         number / 10'000'000,
                                         number / 100'000 % 100,
                                         number % 100'000);
        } else if(label == "m_ix86") {
            ix86 = true;
        } else if(label == "m_x64" || label == "m_amd64") {
            x64 = true;
        } else if(label == "m_arm64ec") {
            arm64ec = true;
        } else if(label == "m_arm64") {
            arm64 = true;
        } else if(label == "m_arm") {
            arm = true;
        }
    }
    // ARM64EC also defines _M_X64 and _M_AMD64, so it precedes x64.
    if(arm64ec) {
        output.target = "arm64ec-pc-windows-msvc";
    } else if(x64) {
        output.target = "x86_64-pc-windows-msvc";
    } else if(arm64) {
        output.target = "aarch64-pc-windows-msvc";
    } else if(ix86) {
        output.target = "i686-pc-windows-msvc";
    } else if(arm) {
        output.target = "thumbv7a-pc-windows-msvc";
    }
    return output;
}

std::string cl_path_target(llvm::StringRef driver) {
    auto toolset = cl_toolset(driver);
    if(!toolset) {
        return {};
    }
    if(toolset->arch.equals_insensitive("x86")) {
        return "i686-pc-windows-msvc";
    }
    if(toolset->arch.equals_insensitive("x64")) {
        return "x86_64-pc-windows-msvc";
    }
    if(toolset->arch.equals_insensitive("arm64")) {
        return "aarch64-pc-windows-msvc";
    }
    if(toolset->arch.equals_insensitive("arm")) {
        return "thumbv7a-pc-windows-msvc";
    }
    return {};
}

std::vector<std::string> cl_driver_mode(llvm::StringRef driver, CompilerFamily family) {
    std::vector<std::string> mode = {"--driver-mode=cl"};
    if(family != CompilerFamily::MSVC || env_string("INCLUDE")) {
        return mode;
    }
    if(auto toolset = cl_toolset(driver)) {
        mode.insert(mode.end(), {"/vctoolsdir", std::string(toolset->dir)});
    }
    return mode;
}

std::string visual_studio_bin(llvm::StringRef program) {
#ifdef _WIN32
    bool cl = program.equals_insensitive("cl");
    if(!cl && !program.equals_insensitive("clang-cl")) {
        return {};
    }
    // LIMITATION: the newest toolset, even when the build pinned an older
    // one (-vcvars_ver) and several are installed: _MSC_VER and the STL
    // headers follow the newest.
    std::string toolchain;
    llvm::ToolsetLayout layout;
    if(!llvm::findVCToolChainViaSetupConfig(*llvm::vfs::getRealFileSystem(),
                                            std::nullopt,
                                            toolchain,
                                            layout)) {
        return {};
    }
    auto arch = llvm::Triple(llvm::sys::getProcessTriple()).getArch();
    if(cl) {
        return llvm::getSubDirectoryPath(llvm::SubDirectoryType::Bin, layout, toolchain, arch);
    }
    // <VS>/VC/Tools/MSVC/<version> is the toolset, <VS>/VC/Tools/Llvm/<arch>/bin
    // the clang-cl beside it.
    auto tools = path::parent(path::parent(toolchain));
    return path::join(tools, "Llvm", arch == llvm::Triple::aarch64 ? "ARM64" : "x64", "bin");
#else
    return {};
#endif
}

async::task<std::expected<Job, std::string>> ask_cl(llvm::ArrayRef<std::string> args,
                                                    const Command& command,
                                                    llvm::StringRef input,
                                                    std::string cwd) {
    auto family = command.family;
    if(auto error = fs::write_file(input, cl_query_source)) {
        co_return std::unexpected(
            std::format("Failed to write {}: {}", input.str(), error.message()));
    }
    // cl hears only the command's `/std:`, `/arm64EC` (and the driver mode
    // that makes a `clang` clang-cl): its other flags are spelled for clang's
    // cl mode (`/WX` arrives as -Werror, which cl rejects), and a standard or
    // version set in clang's spelling (a rule's `-std=c++23`) is clang's
    // to read, not cl's.
    std::vector<std::string> query = {args[0], "/nologo", "/EP"};
    // clang-cl shows the job it runs, which names its resource directory:
    // clang's own driver would take one of its own version beside it.
    if(family == CompilerFamily::ClangCL) {
        query.push_back("-v");
    }
    bool names_version = false;
    for(auto& arg: command.args) {
        if(arg.opt_id == clang_options::OPT__SLASH_std ||
           arg.opt_id == clang_options::OPT__SLASH_arm64EC ||
           arg.opt_id == clang_options::OPT_driver_mode) {
            render_driver_arg(arg, family, [&](std::string_view part) {
                query.emplace_back(part);
            });
        }
        auto id = effective_option(arg);
        names_version = names_version || id == clang_options::OPT_fms_compatibility_version ||
                        id == clang_options::OPT_fmsc_version;
    }
    query.push_back(input.str());
    auto output = co_await execute(std::move(query), cwd);
    if(!output) {
        co_return std::unexpected(std::move(output.error()));
    }
    if(!output->failure.empty()) {
        // cl reports its errors on stdout, clang-cl on stderr.
        auto last_line = llvm::StringRef(output->err.empty() ? output->out : output->err).rtrim();
        last_line = last_line.substr(last_line.rfind('\n') + 1);
        co_return std::unexpected(std::format("{}: {}", output->failure, last_line.str()));
    }
    auto parsed = parse_cl_output(output->out);

    auto mode = cl_driver_mode(args[0], family);
    if(!reads_clang_config(family)) {
        mode.push_back(no_clang_config.str());
    }
    auto clang_job = parse_clang_job(output->err);
    if(auto it = ranges::find(clang_job, "-resource-dir");
       it != clang_job.end() && std::next(it) != clang_job.end()) {
        mode.insert(mode.end(), {"-resource-dir", *std::next(it)});
    }
    std::vector<std::string> flags = {args[0]};
    auto taken = flags_for_clang(args.drop_front(), family);
    flags.insert(flags.end(), taken.begin(), taken.end());
    // Pass the queried target as the driver's default triple rather than
    // --target= in `mode`, so clang-cl config files (--config, clang-cl.cfg)
    // and command-line flags keep their native precedence over it.
    auto job = ask_clang(flags, mode, cwd, parsed.target);
    if(!job) {
        co_return job;
    }
    if(!names_standard(command.args) && !parsed.standard.empty()) {
        job->args.push_back("-std=" + parsed.standard);
    }
    if(family == CompilerFamily::MSVC && !names_version && !parsed.version.empty()) {
        job->args.push_back("-fms-compatibility-version=" + parsed.version);
    }
    co_return job;
}

}  // namespace clice
