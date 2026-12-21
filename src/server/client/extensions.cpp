module clice;

import :feature.code_actions;
import :feature.counterparts;
import :feature.protocol;
import :feature.query;
import :server.client;
import :server.extension;
import :server.master;
import :server.served_project;
import :settings.configuration;
import :support.json;
import :support.logging;

namespace clice {

ext::ListConfigurationsResult list_configurations(const Project& project) {
    ext::ListConfigurationsResult result;
    for(auto tag: project.settings.configurations()) {
        result.configurations.push_back(tag.str());
    }
    result.active = project.rules.configuration().str();
    if(!project.resolved_databases.empty()) {
        auto& build = result.build.emplace();
        // A key without resolved paths is the configuration whose index
        // the build shares.
        if(project.database_key.resolved.empty()) {
            build.configuration = project.database_key.configuration;
        }
        for(auto database: llvm::split(project.resolved_databases, '\n')) {
            build.databases.push_back(feature::to_uri(database));
        }
    }
    result.selected = read_selected_configuration(project.settings.cache_dir);
    result.default_configuration = project.settings.fallback_configuration().str();
    return result;
}

/// Select the build configuration `name` for the project's next start;
/// refused while the command line's --configuration (`pinned`) decides it.
static ext::SwitchConfigurationResult select_configuration(const Project& project,
                                                           llvm::StringRef name,
                                                           llvm::StringRef pinned) {
    auto refuse = [&](std::string reason) {
        LOG_WARN("Cannot select configuration {}: {}", name, reason);
        return ext::SwitchConfigurationResult{.reason = std::move(reason)};
    };
    if(!project.settings.declares(name)) {
        return refuse(std::format("no rule declares the configuration {}", name));
    }
    if(project.settings.declares(pinned)) {
        return refuse(
            std::format("the server runs with --configuration {}, which pins it", pinned));
    }
    if(auto written = write_selected_configuration(project.settings.cache_dir, name); !written) {
        return refuse(std::format("the selection cannot be saved: {}", written.error().message()));
    }
    LOG_INFO("Selected configuration {}; it becomes active at the next start", name);
    return {.success = true};
}

async::task<ext::SwitchContextResult>
    LSPClient::switch_context(const ext::SwitchContextParams& params) {
    auto path = feature::to_path(params.uri);
    auto context_path = feature::to_path(params.context_uri);
    if(!path || !context_path) {
        co_return ext::SwitchContextResult{};
    }
    co_return co_await server.switch_context(server.files.intern(*path),
                                             server.files.intern(*context_path),
                                             params);
}

ext::SwitchContextResult LSPClient::reset_context(const ext::ResetContextParams& params) {
    auto path = feature::to_path(params.uri);
    if(!path) {
        return {};
    }
    return server.reset_context(server.files.intern(*path));
}

std::shared_ptr<ServedProject> LSPClient::project_for(const std::optional<std::string>& uri) {
    if(uri) {
        return resolve_uri(*uri).project;
    }
    auto& projects = server.projects;
    auto it =
        ranges::find_if(projects, [](auto& project) { return !project->project.root.empty(); });
    return it != projects.end() ? *it : projects.front();
}

ext::SwitchConfigurationResult
    LSPClient::switch_configuration(const ext::SwitchConfigurationParams& params) {
    auto project = project_for(params.uri);
    auto result =
        select_configuration(project->project, params.name, server.requested_configuration);
    if(!result.success) {
        return result;
    }
    // A selection replaces the last one; back on the active configuration,
    // there is nothing left to apply.
    auto topic = std::format("selection of {}", project->project.root.str());
    if(params.name == project->project.rules.configuration()) {
        server.withdraw_restart(topic);
    } else {
        server.ask_restart({
            .file = project->settings_file().str(),
            .message = std::format("Build configuration {} selected", params.name),
            .topic = std::move(topic),
        });
    }
    return result;
}

/// The one argument of `params`, the parameters of the request its command
/// stands for.
template <typename Params>
static std::expected<Params, ipc::Error> argument_of(const protocol::ExecuteCommandParams& params) {
    Params decoded;
    if(!params.arguments || params.arguments->size() != 1 ||
       !codec::dyn::from_dyn<ipc::lsp_format>(params.arguments->front(), decoded)) {
        return std::unexpected(ipc::Error{
            protocol::ErrorCode::InvalidParams,
            std::format("{} takes one argument, the parameters of its request", params.command)});
    }
    return decoded;
}

LSPClient::RawResult LSPClient::execute_command(protocol::ExecuteCommandParams params) {
    // A client with no UI for these tells the user nothing of the result;
    // the server does.
    auto tell = [this](protocol::MessageType type, std::string message) {
        peer.send_notification(
            protocol::ShowMessageParams{.type = type, .message = std::move(message)});
    };
    if(params.command == switch_context_command || params.command == reset_context_command) {
        ext::SwitchContextResult result;
        if(params.command == switch_context_command) {
            auto argument = argument_of<ext::SwitchContextParams>(params);
            if(!argument) {
                co_await async::fail(std::move(argument.error()));
            }
            result = co_await switch_context(*argument);
        } else {
            auto argument = argument_of<ext::ResetContextParams>(params);
            if(!argument) {
                co_await async::fail(std::move(argument.error()));
            }
            result = reset_context(*argument);
        }
        if(result.stale) {
            tell(protocol::MessageType::Warning,
                 "clice: the contexts changed meanwhile; ask for the actions again");
        } else if(!result.success) {
            tell(protocol::MessageType::Warning, "clice: cannot switch the compilation context");
        }
        co_return to_raw(result);
    }
    if(params.command == feature::show_notice_command) {
        auto argument = argument_of<protocol::ShowMessageParams>(params);
        if(!argument) {
            co_await async::fail(std::move(argument.error()));
        }
        peer.send_notification(std::move(*argument));
        co_return codec::raw_value{"null"};
    }
    if(params.command == switch_configuration_command) {
        auto argument = argument_of<ext::SwitchConfigurationParams>(params);
        if(!argument) {
            co_await async::fail(std::move(argument.error()));
        }
        auto result = switch_configuration(*argument);
        if(!result.success) {
            tell(protocol::MessageType::Warning,
                 std::format("clice: cannot switch the build configuration: {}", *result.reason));
        }
        co_return to_raw(result);
    }
    co_await async::fail(ipc::Error{protocol::ErrorCode::InvalidParams,
                                    std::format("no command {}", params.command)});
}

void LSPClient::register_extensions() {
    on_request<ext::QueryContextParams>(
        "clice/queryContext",
        [this](RequestContext& ctx, const ext::QueryContextParams& params) -> RawResult {
            this->server.pool.user_activity();
            auto path = feature::to_path(params.uri);
            if(!path) {
                co_return to_raw(ext::QueryContextResult{});
            }
            co_return to_raw(this->server.query_contexts(this->server.files.intern(*path), params));
        });

    on_request<ext::CurrentContextParams>(
        "clice/currentContext",
        [this](RequestContext& ctx, const ext::CurrentContextParams& params) -> RawResult {
            this->server.pool.user_activity();
            auto document = resolve_uri(params.uri);
            if(document.project->broken()) {
                co_return to_raw(ext::CurrentContextResult{});
            }
            auto path_id = document.ticket.session ? document.path_id : Fid();
            co_return to_raw(co_await this->server.current_context(path_id));
        });

    on_request<ext::SwitchContextParams>(
        "clice/switchContext",
        [this](RequestContext& ctx, const ext::SwitchContextParams& params) -> RawResult {
            this->server.pool.user_activity();
            co_return to_raw(co_await switch_context(params));
        });

    on_request<ext::ResetContextParams>(
        "clice/resetContext",
        [this](RequestContext& ctx, const ext::ResetContextParams& params) -> RawResult {
            this->server.pool.user_activity();
            co_return to_raw(reset_context(params));
        });

    on_request<ext::ShowOtherContextsParams>(
        "clice/showOtherContexts",
        [this](RequestContext& ctx, const ext::ShowOtherContextsParams& params) -> RawResult {
            auto path = feature::to_path(params.uri);
            if(!path) {
                co_return to_raw(ext::SwitchContextResult{});
            }
            co_return to_raw(
                this->server.show_other_contexts(this->server.files.intern(*path), params.show));
        });

    on_request<ext::ListConfigurationsParams>(
        "clice/listConfigurations",
        [this](RequestContext& ctx, const ext::ListConfigurationsParams& params) -> RawResult {
            co_return to_raw(list_configurations(project_for(params.uri)->project));
        });

    on_request<ext::SwitchConfigurationParams>(
        "clice/switchConfiguration",
        [this](RequestContext& ctx, const ext::SwitchConfigurationParams& params) -> RawResult {
            co_return to_raw(switch_configuration(params));
        });

    on_request<ext::IndexingParams>(
        "clice/indexing",
        [this](RequestContext& ctx, const ext::IndexingParams& params) -> RawResult {
            llvm::SmallVector<std::shared_ptr<ServedProject>, 4> targets;
            if(params.uri) {
                targets.push_back(project_for(params.uri));
            } else {
                bool has_folder = ranges::any_of(this->server.projects, [](auto& project) {
                    return !project->project.root.empty();
                });
                for(auto& project: this->server.projects) {
                    if(project->broken() || (has_folder && project->project.root.empty())) {
                        continue;
                    }
                    targets.push_back(project);
                }
            }
            using Action = ext::IndexingAction;
            switch(params.action) {
                case Action::Status: break;
                case Action::Pause: {
                    for(auto& served: targets) {
                        served->project.background_index.set_manual_pause(true);
                    }
                    break;
                }
                case Action::Resume: {
                    for(auto& served: targets) {
                        served->project.background_index.set_manual_pause(false);
                    }
                    break;
                }
                case Action::Toggle: {
                    bool any_manual = ranges::any_of(targets, [](auto& served) {
                        return served->project.background_index.manual_paused();
                    });
                    for(auto& served: targets) {
                        served->project.background_index.set_manual_pause(!any_manual);
                    }
                    break;
                }
                case Action::Reindex: {
                    for(auto& served: targets) {
                        served->look_for_database(/*force=*/true);
                        if(served->broken() || !served->project.background_index.started() ||
                           served->project.background_index.lease_count() > 0) {
                            continue;
                        }
                        auto& project = served->project;
                        project.file_table.disk.look_flags();
                        served->reload_databases(/*force=*/true);
                        if(project.databases_moved()) {
                            continue;
                        }
                        auto& background = project.background_index;
                        for(auto member: project.members()) {
                            background.enqueue(member, ReindexKind::Check);
                        }
                        background.start_one_off();
                    }
                    break;
                }
            }
            ext::IndexingResult result;
            for(auto& served: targets) {
                auto& background = served->project.background_index;
                result.manual = result.manual || background.manual_paused();
                result.leases += static_cast<std::uint32_t>(background.lease_count());
                result.running = result.running || background.running();
                result.queued += static_cast<std::uint32_t>(background.queue().queued());
            }
            result.paused = result.manual || result.leases > 0;
            co_return to_raw(result);
        });

    on_request<protocol::ExecuteCommandParams>(
        [this](RequestContext& ctx, const protocol::ExecuteCommandParams& params) -> RawResult {
            this->server.pool.user_activity();
            co_return co_await execute_command(params).or_fail();
        });

    on_request<ext::CounterpartsParams>(
        "clice/counterparts",
        [this](RequestContext& ctx, const ext::CounterpartsParams& params) -> RawResult {
            this->server.pool.user_activity();
            auto resolved = resolve_uri(params.uri);
            ext::CounterpartsResult result;
            if(resolved.path.empty()) {
                co_return to_raw(result);
            }
            auto& project = resolved.project->project;
            auto query = resolved.project->query();
            feature::query::Context context{
                .query = query,
                .root = project.root,
                .documentation = project.settings.documentation,
            };
            auto found = feature::counterparts(context,
                                               project.dep_graph,
                                               project.members(),
                                               Spelling::absolute(resolved.path));
            // A buffer not on disk yet has no counterparts to offer.
            if(!found) {
                co_return to_raw(result);
            }
            for(auto& candidate: found->candidates) {
                result.candidates.push_back({.uri = feature::to_uri(candidate.path),
                                             .reasons = std::move(candidate.reasons)});
            }
            if(found->preferred) {
                result.preferred = feature::to_uri(*found->preferred);
            }
            co_return to_raw(result);
        });
}

}  // namespace clice
