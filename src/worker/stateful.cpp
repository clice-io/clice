module clice;

import :compile.compilation;
import :compile.inactive_regions;
import :compile.include_cleaner;
import :feature.code_actions;
import :feature.diagnostics;
import :feature.document_links;
import :feature.document_symbols;
import :feature.folding_ranges;
import :feature.hover;
import :feature.include_cleaner;
import :feature.inlay_hints;
import :feature.selection_ranges;
import :feature.semantic_tokens;
import :index.indexing;
import :index.indexing.tu_index;
import :support.json;
import :support.logging;
import :support.process;
import :support.text;
import :vfs.file_system;
import :worker.common;
import :worker.crash_report;
import :worker.preamble_index;
import :worker.protocol;
import :worker.stateful;
import :worker.test_hooks;

namespace clice {

using ipc::RequestResult;
using RequestContext = ipc::BincodePeer::RequestContext;

struct DocumentEntry {
    /// The AST of the last compile that completed; null while a compile
    /// runs, and after one that did not complete.
    std::unique_ptr<CompilationUnit> unit;

    /// The mapping of the PCH the AST loads, held while the document stays
    /// here: its next compile reads the same one (vfs::keep_mapped).
    std::shared_ptr<const llvm::MemoryBuffer> pch_mapping;

    // Signaled when the first compilation finishes. Feature handlers
    // co_await this before accessing the AST.
    async::event ast_ready{false};

    /// The bound of the PCH the AST loads.
    std::uint32_t pch_bound = 0;

    /// The conditional stack the PCH's preamble left open.
    std::vector<std::uint8_t> open_conditionals;

    /// The inactive regions of the PCH's preamble.
    std::vector<std::uint32_t> preamble_inactive_regions;

    /// Cached deserialized include-cleaner preamble data keyed by `.pch.idx`
    /// paths so edits sharing one preamble skip disk I/O while re-resolving
    /// `UniqueID`s against the current compile's `FileManager`.
    struct CachedPreambleIncludes {
        std::string preamble_path;
        std::string base_path;
        std::optional<PreambleIncludeData> base;
        std::optional<PreambleIncludeData> preamble;
    };

    std::optional<CachedPreambleIncludes> cached_preamble_includes;

    /// Include-cleaner findings computed for the current `unit`, reused by
    /// codeAction without re-walking the AST.
    feature::IncludeCleanerResults include_cleaner;

    /// The preamble share from the compile params, then the own scan past
    /// the PCH bound, seeded by the conditional stack the preamble left
    /// open.
    std::vector<std::uint32_t> inactive_regions() {
        auto regions = preamble_inactive_regions;
        auto scan = clice::inactive_regions(*unit, open_conditionals, pch_bound);
        regions.insert(regions.end(), scan.regions.begin(), scan.regions.end());
        return regions;
    }

    // Per-document serialization mutex
    async::mutex strand;
};

/// A request's hold on a document entry: keeps it alive through an Evict.
/// Taken as the request is dispatched, then moved into the task that
/// serves it; a moved-from hold holds nothing.
struct [[nodiscard]] EntryHold {
    std::shared_ptr<DocumentEntry> doc;

    explicit EntryHold(std::shared_ptr<DocumentEntry> entry) : doc(std::move(entry)) {}

    EntryHold(EntryHold&&) noexcept = default;
    EntryHold& operator=(EntryHold&&) = delete;

    ~EntryHold() {
        // The last hold on an evicted entry frees its AST: return the memory
        // as the eviction would have.
        if(doc && doc.use_count() == 1) {
            doc.reset();
            async::event_loop::current().schedule(release_free_memory_everywhere());
        }
    }
};

/// A compile's hold on its document, which wakes the AST waiters when
/// released: at every exit of the compile, and when a cancel read with the
/// request destroys its task before it starts. An unset ast_ready would
/// hang every later query for the document (they observe no unit and
/// return their missing value; the next Compile sets a real AST).
struct [[nodiscard]] CompileGuard {
    EntryHold hold;

    explicit CompileGuard(std::shared_ptr<DocumentEntry> entry) : hold(std::move(entry)) {}

    CompileGuard(CompileGuard&&) noexcept = default;
    CompileGuard& operator=(CompileGuard&&) = delete;

    ~CompileGuard() {
        if(hold.doc) {
            hold.doc->ast_ready.set();
        }
    }
};

/// The worker keeps the documents the master's pool sends it, until the
/// pool evicts them (WorkerPool, worker::EvictParams).
class StatefulWorker {
    ipc::BincodePeer& peer;

    llvm::StringMap<std::shared_ptr<DocumentEntry>> documents;

    /// A unit per thread of libuv's pool, which runs the requests' work: a
    /// request holding one finds a thread free, so its work starts as it
    /// reports it started (worker::StartedParams), but for the moment a
    /// collect of release_free_memory_everywhere takes.
    async::semaphore threads{static_cast<std::ptrdiff_t>(thread_pool_size())};

    /// The id the master gave the request it sends next
    /// (worker::NextRequestParams).
    std::uint64_t next_request = 0;

    /// Take a thread for the request the master knows by `id` and tell it
    /// the request's work starts.
    async::task<async::semaphore::guard> start_work(std::uint64_t id) {
        auto thread = co_await threads.scoped_acquire();
        peer.send_notification(worker::StartedParams{id});
        co_return std::move(thread);
    }

    std::shared_ptr<DocumentEntry> get_or_create(llvm::StringRef path) {
        auto [it, inserted] = documents.try_emplace(path, nullptr);
        if(inserted) {
            it->second = std::make_shared<DocumentEntry>();
            LOG_DEBUG("Created new document entry: {}", path.str());
        }
        return it->second;
    }

    /// Look up the document as the request is dispatched, then wait for its
    /// AST, lock its strand and run fn(doc) on the thread pool. Answers
    /// `missing` if the AST is unusable. `kind` discriminates the perf
    /// series: query kinds have very different costs and must not collapse
    /// into one distribution.
    template <typename Params, typename R, typename F>
    async::task<R, ipc::Error>
        with_ast_or(feature::RequestKind kind, const Params& params, R missing, F fn) {
        auto it = documents.find(params.path);
        assert(it != documents.end() && "the pool queries only documents it holds resident here");
        return serve_ast(kind,
                         EntryHold(it->second),
                         next_request,
                         params,
                         std::move(missing),
                         std::move(fn));
    }

    template <typename Params, typename R, typename F>
    async::task<R, ipc::Error> serve_ast(feature::RequestKind kind,
                                         EntryHold hold,
                                         std::uint64_t id,
                                         const Params& params,
                                         R missing,
                                         F fn) {
        auto& doc = *hold.doc;
        Timer timer;
        co_await doc.ast_ready.wait();
        auto strand = co_await doc.strand.scoped_lock();
        auto thread = co_await start_work(id);
        auto acquire_ms = timer.precise_ms();
        double compute_ms = 0;

        // The frame stays alive until fn returns even when the handler is
        // cancelled mid-await, so the by-reference captures are safe; the
        // hook just lets a cancelled query return its missing value instead
        // of walking the whole AST for a result nobody will read.
        std::atomic<bool> cancelled{false};
        auto result = co_await async::queue(
            [&]() -> R {
                if(cancelled.load(std::memory_order_relaxed)) {
                    return std::move(missing);
                }
                if(!doc.unit)
                    return std::move(missing);
                CrashScope crash_scope(worker::crash_tag(params));
                Timer compute_timer;
                auto value = fn(doc);
                compute_ms = compute_timer.precise_ms();
                return value;
            },
            [&] { cancelled.store(true, std::memory_order_relaxed); });

        LOG_PERF("query",
                 "kind={} path={} acquire_ms={:.2f} compute_ms={:.2f} total_ms={:.2f}",
                 feature::request_name(kind),
                 params.path,
                 acquire_ms,
                 compute_ms,
                 timer.precise_ms());
        co_return result;
    }

    RequestResult<worker::CompileParams> serve_compile(CompileGuard guard,
                                                       std::uint64_t id,
                                                       const worker::CompileParams& params);

public:
    explicit StatefulWorker(ipc::BincodePeer& peer) : peer(peer) {}

    void register_handlers();
};

RequestResult<worker::CompileParams>
    StatefulWorker::serve_compile(CompileGuard guard,
                                  std::uint64_t id,
                                  const worker::CompileParams& params) {
    auto doc = guard.hold.doc;
    auto strand = co_await doc->strand.scoped_lock();

    // The old AST describes the text this request just replaced: drop
    // it before the cancellable await, or a cancellation arriving while
    // the work is still queued would wake waiters with the previous
    // unit installed next to the new buffer — with_ast_or would serve
    // stale offsets as current. Waiters observe no unit and return their
    // missing value until a compile finishes.
    doc->unit.reset();
    doc->include_cleaner = {};

    // The parse itself is interruptible: CompilationParams::stop is
    // polled after every top-level declaration, so the queue hook
    // (fired when this frame is cancelled, as the master's interrupt
    // does) reaches into the middle of the AST build instead of
    // waiting for it to finish; an interrupted unit reports
    // !completed() and the phases after it are skipped like any other
    // incomplete compile.
    auto thread = co_await start_work(id);
    auto stop = std::make_shared<std::atomic_bool>(false);
    auto compile_result = co_await async::queue(
        [&]() -> worker::CompileResult {
            CrashScope crash_scope(worker::crash_tag(params));
            Timer timer;

            bool ic_ready = false;
            auto& ic_cache = doc->cached_preamble_includes;
            if(params.include_cleaner.enabled()) {
                bool needs_preamble = params.pch.second > 0;
                bool needs_base = !params.base_index_path.empty();
                bool cache_hit = ic_cache &&
                                 ic_cache->preamble_path == params.preamble_index_path &&
                                 ic_cache->base_path == params.base_index_path &&
                                 (!needs_preamble || ic_cache->preamble.has_value()) &&
                                 (!needs_base || ic_cache->base.has_value());
                if(cache_hit) {
                    ic_ready = true;
                } else {
                    std::optional<PreambleIncludeData> base_data;
                    std::optional<PreambleIncludeData> preamble_data;
                    bool base_ok =
                        !needs_base ||
                        (base_data = worker::read_preamble_include_data(params.base_index_path))
                            .has_value();
                    bool preamble_ok =
                        !needs_preamble || (!params.preamble_index_path.empty() &&
                                            (preamble_data = worker::read_preamble_include_data(
                                                 params.preamble_index_path))
                                                .has_value());
                    if(base_ok && preamble_ok) {
                        ic_cache = DocumentEntry::CachedPreambleIncludes{
                            .preamble_path = params.preamble_index_path,
                            .base_path = params.base_index_path,
                            .base = std::move(base_data),
                            .preamble = std::move(preamble_data),
                        };
                        ic_ready = true;
                    }
                }
            }

            CompilationParams cp{
                .kind = CompilationKind::Content,
                .input = {.arguments = params.arguments,
                          .directory = params.directory,
                          .project_root = params.project_root,
                          .vfs = llvm::makeIntrusiveRefCnt<vfs::View>(params.hidden)},
                .tidy = params.tidy,
                .skip_bodies = params.skip_bodies,
                .function_bodies = params.indexing.function_bodies,
                .preamble_inactive_regions = params.preamble_inactive_regions,
                .record_include_cleaner = ic_ready,
                .preamble_keep_blocks =
                    ic_ready && ic_cache->preamble ? ic_cache->preamble->open_keep_blocks : 0,
                .preamble_export_blocks =
                    ic_ready && ic_cache->preamble ? ic_cache->preamble->open_export_blocks : 0,
                .stop = stop,
            };
            auto pch_mapping = use_precompiled(cp.input, params.pch, params.pcms);
            cp.input.add_focus(params.path, params.bytes);
            cp.input.add_synthesized(params.synthesized);

            auto unit = compile(std::move(cp));

            worker::CompileResult result;
            result.version = params.version;

            // A failed parse whose diagnostics point at the consumed PCH: either a
            // diagnostic names the blob's path outright, or it is an
            // AST-deserialization error naming no other prebuilt input
            // (that family's messages do not reliably carry the path —
            // "malformed or corrupted precompiled file: 'Blob ends too
            // soon'"). The reader rejects a blob at setup, or finds it
            // corrupt halfway through, which is fatal. User-code failures
            // (missing include, bad flags) match neither, so the master never
            // rebuilds an innocent shared PCH over a failure it did not cause;
            // a header changed since the build names the blob, and the pair
            // is stale then. An anonymous read error with PCMs
            // in play is ambiguous; suspecting the PCH costs at most one
            // retracted pair per attempt and self-corrects on the retry.
            if((!unit->completed() || unit->fatal_error()) && !params.pch.first.empty()) {
                auto points_at_pch = [&](const Diagnostic& diag) {
                    llvm::StringRef message = diag.message;
                    if(message.contains(params.pch.first)) {
                        return true;
                    }
                    if(!diag.id.is_deserialization_error()) {
                        return false;
                    }
                    return ranges::none_of(params.pcms, [&](auto& entry) {
                        return message.contains(entry.second);
                    });
                };
                llvm::SmallVector<llvm::StringRef> said;
                for(auto& diag: unit->diagnostics()) {
                    if(points_at_pch(diag) || ranges::any_of(diag.notes, points_at_pch)) {
                        said.push_back(diag.message);
                        for(auto& note: diag.notes) {
                            said.push_back(note.message);
                        }
                    }
                }
                result.pch_consume_failure = llvm::join(said, "; ");
            }

            std::optional<std::string> index_error;
            if(unit->completed() && !stop->load(std::memory_order_relaxed)) {
                result.started_at = unit->started_at().count();
                result.deps = unit->deps();

                index_error =
                    send_index(index::build_tu_index(
                                   *unit,
                                   {.known_variants = params.indexing.known_variants,
                                    .known_instantiations = params.indexing.known_instantiations}),
                               params.indexing.output_path,
                               result);
            }

            if(unit->completed()) {
                auto diags = feature::diagnostics(*unit);
                feature::IncludeCleanerResults ic_results;
                if(ic_ready && !stop->load(std::memory_order_relaxed)) {
                    auto lang = unit->lang_options().CPlusPlus ? clang::tooling::stdlib::Lang::CXX
                                                               : clang::tooling::stdlib::Lang::C;
                    clang::include_cleaner::PragmaIncludes preamble_pragmas;
                    auto& fm = unit->preprocessor().getFileManager();
                    if(ic_cache->base) {
                        inject_pragmas(preamble_pragmas, ic_cache->base->pragmas, fm, lang);
                    }
                    if(ic_cache->preamble) {
                        inject_pragmas(preamble_pragmas, ic_cache->preamble->pragmas, fm, lang);
                    }
                    ic_results = feature::analyze_includes(*unit,
                                                           params.include_cleaner,
                                                           ic_cache->preamble ? &*ic_cache->preamble
                                                                              : nullptr,
                                                           preamble_pragmas);
                    diags.append_range(feature::include_cleaner_diagnostics(ic_results));
                }
                if(index_error) {
                    diags.push_back(feature::index_unavailable(*index_error));
                }
                LOG_INFO("Compiled {} in {} ms: {}{}",
                         params.path,
                         timer.ms(),
                         counted(diags.size(), "diagnostic", "diagnostics"),
                         unit->fatal_error() ? ", a fatal error among them" : "");
                result.diagnostics = std::move(diags);
                result.errors = feature::count_errors(*unit);
                doc->unit = std::move(unit);
                doc->include_cleaner = std::move(ic_results);
                doc->pch_mapping = std::move(pch_mapping);
                doc->pch_bound = params.pch.second;
                doc->open_conditionals = params.open_conditionals;
                doc->preamble_inactive_regions = params.preamble_inactive_regions;
                result.inactive_regions = doc->inactive_regions();
            } else {
                result.status = unit->setup_fail() ? worker::CompileStatus::SetupFail
                                                   : worker::CompileStatus::Cancelled;
                if(unit->setup_fail()) {
                    result.diagnostics = feature::diagnostics(*unit);
                }
                LOG_WARN("The compile of {} stopped after {} ms: {}",
                         params.path,
                         timer.ms(),
                         unit->setup_fail() ? "clang cannot start it" : "it was cancelled");
                // An incomplete unit can never serve a query, yet it pins
                // the consumed PCHs and PCMs — on Windows a mapped PCH cannot
                // be replaced on disk, so holding it would block the
                // master's rebuild of a retracted pair.
                unit.reset();
                doc->pch_mapping.reset();
            }
            return result;
        },
        [stop] { stop->store(true, std::memory_order_relaxed); });

    async::event_loop::current().schedule(release_free_memory_everywhere());
    co_return compile_result;
}

void StatefulWorker::register_handlers() {
    peer.on_notification(
        [this](const worker::NextRequestParams& params) { next_request = params.id; });

    // === Compile ===
    peer.on_request(
        [this](RequestContext& ctx,
               const worker::CompileParams& params) -> RequestResult<worker::CompileParams> {
            LOG_DEBUG("Compiling {} (version {})", params.path, params.version);
            CompileGuard guard(get_or_create(params.path));
            return serve_compile(std::move(guard), next_request, params);
        });

    // === DocumentLink ===
    peer.on_request([this](RequestContext& ctx, const worker::DocumentLinkParams& params)
                        -> RequestResult<worker::DocumentLinkParams> {
        return with_ast_or(feature::RequestKind::DocumentLink,
                           params,
                           std::vector<feature::DocumentLink>{},
                           [&](DocumentEntry& doc) { return feature::document_links(*doc.unit); });
    });

    // === FoldingRange ===
    peer.on_request([this](RequestContext& ctx, const worker::FoldingRangeParams& params)
                        -> RequestResult<worker::FoldingRangeParams> {
        return with_ast_or(
            feature::RequestKind::FoldingRange,
            params,
            std::optional<std::vector<feature::FoldingRange>>{},
            [&](DocumentEntry& doc) { return std::optional(feature::folding_ranges(*doc.unit)); });
    });

    // === SemanticTokens ===
    peer.on_request([this](RequestContext& ctx, const worker::SemanticTokensParams& params)
                        -> RequestResult<worker::SemanticTokensParams> {
        return with_ast_or(
            feature::RequestKind::SemanticTokens,
            params,
            std::optional<std::vector<feature::SemanticToken>>{},
            [&](DocumentEntry& doc) {
                auto regions = doc.inactive_regions();
                return std::optional(
                    feature::semantic_tokens(*doc.unit, regions, params.settings.semantic_tokens));
            });
    });

    // === DocumentSymbol ===
    peer.on_request([this](RequestContext& ctx, const worker::DocumentSymbolParams& params)
                        -> RequestResult<worker::DocumentSymbolParams> {
        return with_ast_or(feature::RequestKind::DocumentSymbol,
                           params,
                           std::optional<std::vector<feature::DocumentSymbol>>{},
                           [&](DocumentEntry& doc) {
                               auto regions = doc.inactive_regions();
                               return std::optional(
                                   feature::document_symbols(*doc.unit,
                                                             regions,
                                                             params.settings.document_symbols));
                           });
    });

    // === CodeAction ===
    peer.on_request(
        [this](RequestContext& ctx,
               const worker::CodeActionParams& params) -> RequestResult<worker::CodeActionParams> {
            return with_ast_or(feature::RequestKind::CodeAction,
                               params,
                               std::vector<feature::CodeAction>{},
                               [&](DocumentEntry& doc) {
                                   return feature::code_actions(*doc.unit,
                                                                params.range,
                                                                params.only,
                                                                &doc.include_cleaner);
                               });
        });

    // === SelectionRange ===
    peer.on_request([this](RequestContext& ctx, const worker::SelectionRangeParams& params)
                        -> RequestResult<worker::SelectionRangeParams> {
        return with_ast_or(feature::RequestKind::SelectionRange,
                           params,
                           std::vector<std::vector<LocalSourceRange>>{},
                           [&](DocumentEntry& doc) {
                               return feature::selection_ranges(*doc.unit, params.offsets);
                           });
    });

    // === InlayHint ===
    peer.on_request([this](RequestContext& ctx, const worker::InlayHintParams& params)
                        -> RequestResult<worker::InlayHintParams> {
        return with_ast_or(
            feature::RequestKind::InlayHint,
            params,
            std::vector<feature::InlayHint>{},
            [&](DocumentEntry& doc) {
                return feature::inlay_hints(*doc.unit, params.range, params.settings.inlay_hints);
            });
    });

    // === Evict ===
    peer.on_notification([this](const worker::EvictParams& params) {
        LOG_DEBUG("Evict notification: path={}", params.path);
        documents.erase(params.path);
        async::event_loop::current().schedule(release_free_memory_everywhere());
    });

    // === Hover ===
    peer.on_request(
        [this](RequestContext& ctx,
               const worker::HoverParams& params) -> RequestResult<worker::HoverParams> {
            return with_ast_or(feature::RequestKind::Hover,
                               params,
                               std::optional<feature::HoverInfo>{},
                               [&](DocumentEntry& doc) {
                                   return feature::hover_info(*doc.unit,
                                                              params.offset,
                                                              params.settings.hover,
                                                              params.settings.documentation);
                               });
        });
}

int run_stateful_worker_mode() {
    install_crash_report();

    async::event_loop loop;

    auto transport_result = ipc::StreamTransport::open_stdio(loop);
    if(!transport_result) {
        LOG_ERROR("Cannot talk to the master over stdin and stdout");
        return 1;
    }
    (*transport_result)->set_remote_max_payload(ipc::default_max_payload);

    ipc::BincodePeer peer(loop, std::move(*transport_result));
    install_test_hooks(peer, loop);
    log_where_told(peer);

    StatefulWorker worker(peer);
    worker.register_handlers();

    LOG_INFO("Stateful worker ready, waiting for requests");
    loop.schedule(peer.run());
    auto ret = loop.run();
    LOG_INFO("Stateful worker exiting with code {}", ret);
    return ret;
}

}  // namespace clice
