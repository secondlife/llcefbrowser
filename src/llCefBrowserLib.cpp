/**
 *
 * @file llCefBrowserLib.cpp
 * @brief Implementation of llCefBrowserLib's process-wide CEF bootstrap and message loop pump.
 *
 * $LicenseInfo:firstyear=2023&license=viewerlgpl$
 * Second Life Viewer Source Code
 * Copyright (C) 2023, Linden Research, Inc.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 * Linden Research, Inc., 945 Battery Street, San Francisco, CA  94111  USA
 * $/LicenseInfo$
 */

#include "llCefBrowserLib.h"
#include "llCefBrowser.h"
#include "llCefBrowserJavaScriptBridge.h"
#include "llCefBrowserLibInitOptionsAccess.h"
#include "llCefBrowserMessageRouterAccess.h"
#include "llCefBrowserVersion.h"
#include "include/cef_app.h"
#include "include/cef_render_process_handler.h"
#include "include/cef_v8.h"
#include "include/wrapper/cef_message_router.h"
#if defined(__APPLE__)
#include "include/cef_browser_process_handler.h" // LLBrowserProcessHandler below
#endif

#if defined(WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include "include/wrapper/cef_library_loader.h"
#endif

#include <memory>
#include <unordered_map>

namespace {

    CefRefPtr<CefMessageRouterBrowserSide> mMessageRouter;
    llCefBrowserJavaScriptBridge* mJavaScriptBridge = nullptr;
    std::unordered_map<int64_t, CefRefPtr<CefMessageRouterBrowserSide::Callback>> mPendingQueries;
    llCefBrowserLibInitOptions mInitOptions;

    llCefBrowser* GetLLBrowser(CefRefPtr<CefBrowser> browser)
    {
        if (browser && browser->GetHost())
        {
            if (CefRefPtr<CefClient> client = browser->GetHost()->GetClient())
            {
                // Safe: every browser this library creates is handed an
                // llCefBrowser as its CefClient (see llCefBrowserManagerImpl::
                // CreateBrowser) - this cast never sees any other CefClient
                // implementation.
                return static_cast<llCefBrowser*>(client.get());
            }
        }
        return nullptr;
    }

    cef_log_severity_t ToCefLogSeverity(llCefLogSeverity severity)
    {
        switch (severity)
        {
            case llCefLogSeverity::Verbose:
                return LOGSEVERITY_VERBOSE;
            case llCefLogSeverity::Info:
                return LOGSEVERITY_INFO;
            case llCefLogSeverity::Warning:
                return LOGSEVERITY_WARNING;
            case llCefLogSeverity::Error:
                return LOGSEVERITY_ERROR;
            case llCefLogSeverity::Fatal:
                return LOGSEVERITY_FATAL;
            case llCefLogSeverity::Disable:
                return LOGSEVERITY_DISABLE;
            case llCefLogSeverity::Default:
            default:
                return LOGSEVERITY_DEFAULT;
        }
    }

    // Adds one llCefBrowserLibInitOptions::extraCommandLineSwitches entry
    // ("name" or "name=value", leading dashes optional) to commandLine. The
    // feature-list switches are merged with a value already present, since a
    // second copy of a switch replaces the first and would silently drop the
    // features this library disables itself (see disable-features below).
    void AppendExtraSwitch(CefRefPtr<CefCommandLine> commandLine, const std::string& entry)
    {
        const size_t start = entry.find_first_not_of('-');
        if (start == std::string::npos)
        {
            return;
        }

        const size_t equals = entry.find('=', start);
        const std::string name = entry.substr(start, equals == std::string::npos ? std::string::npos : equals - start);
        if (name.empty())
        {
            return;
        }

        if (equals == std::string::npos)
        {
            commandLine->AppendSwitch(name);
            return;
        }

        std::string value = entry.substr(equals + 1);

        static const char* const kFeatureListSwitches[] =
        {
            "enable-features",
            "disable-features",
            "enable-blink-features",
            "disable-blink-features"
        };
        for (const char* featureListSwitch : kFeatureListSwitches)
        {
            if (name == featureListSwitch && commandLine->HasSwitch(name))
            {
                const std::string existing = commandLine->GetSwitchValue(name).ToString();
                if (! existing.empty())
                {
                    value = value.empty() ? existing : existing + "," + value;
                }
                commandLine->RemoveSwitch(name);
                break;
            }
        }

        commandLine->AppendSwitchWithValue(name, value);
    }

    llCefBrowserHandle HandleForBrowser(CefRefPtr<CefBrowser> browser)
    {
        if (llCefBrowser* llBrowser = GetLLBrowser(browser))
        {
            return llBrowser->GetHandle();
        }
        return llCefBrowserHandle::Invalid();
    }

    // Browser-process side of the JS bridge. Forwards window.cefQuery(...)
    // calls to whatever llCefBrowserJavaScriptBridge the application has registered via
    // llCefBrowserLib::SetJavaScriptBridge().
    class JsBridgeRouterHandler : public CefMessageRouterBrowserSide::Handler
    {
        public:
            bool OnQuery(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                         int64_t queryId, const CefString & request, bool persistent,
                         CefRefPtr<Callback> callback) override {
                llCefBrowser* llBrowser = GetLLBrowser(browser);

                // Fires regardless of whether a llCefBrowserJavaScriptBridge is
                // registered or ends up handling this request - an independent,
                // simpler observation path alongside the full bridge.
                if (llBrowser)
                {
                    llBrowser->NotifyOnQuery(request.ToString());
                }

                if (! mJavaScriptBridge) return false;

                // Registered before invoking the application's bridge - a bridge
                // that responds synchronously (the common case; see
                // llCefBrowserJavaScriptBridge::OnQuery) calls RespondToQuery()
                // from inside the OnQuery() call below, which needs to find this
                // entry already present to do anything.
                mPendingQueries[queryId] = callback;

                const llCefBrowserHandle handle = llBrowser ? llBrowser->GetHandle() : llCefBrowserHandle::Invalid();
                const bool handled = mJavaScriptBridge->OnQuery(handle, queryId, request.ToString(), persistent);
                if (! handled)
                {
                    // Never responded to and never will be - CEF's own router
                    // reports the failure to the page, so nothing here needs to
                    // outlive this call.
                    mPendingQueries.erase(queryId);
                }
                return handled;
            }

            void OnQueryCanceled(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                 int64_t queryId) override {
                mPendingQueries.erase(queryId);
                if (mJavaScriptBridge)
                {
                    mJavaScriptBridge->OnQueryCanceled(HandleForBrowser(browser), queryId);
                }
            }
    };

    std::unique_ptr<JsBridgeRouterHandler> mHandler;

    // Renderer-process side of the JS bridge. CEF re-executes the same
    // executable as a renderer (and GPU/utility) subprocess, and queries
    // LLDefaultApp::GetRenderProcessHandler() in that context - this class is
    // where window.cefQuery actually gets injected into the page's JS context.
    // It's inert (never touched) when running as the main browser process.
    class LLRenderProcessHandler : public CefRenderProcessHandler
    {
        public:
            void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                  CefRefPtr<CefV8Context> context) override {
                EnsureRouter();
                mRendererRouter->OnContextCreated(browser, frame, context);
            }

            void OnContextReleased(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                   CefRefPtr<CefV8Context> context) override {
                if (mRendererRouter)
                {
                    mRendererRouter->OnContextReleased(browser, frame, context);
                }
            }

            bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                          CefProcessId sourceProcess,
                                          CefRefPtr<CefProcessMessage> message) override {
                return mRendererRouter &&
                mRendererRouter->OnProcessMessageReceived(browser, frame, sourceProcess, message);
            }

        private:
            void EnsureRouter()
            {
                if (! mRendererRouter)
                {
                    // Default CefMessageRouterConfig (js_query_function=
                    // "cefQuery", js_cancel_function="cefQueryCancel") - must
                    // match the browser-side config in Initialize() below. Both
                    // sides use the same untouched defaults, so they agree
                    // automatically without needing to share state across the
                    // process boundary.
                    CefMessageRouterConfig config;
                    mRendererRouter = CefMessageRouterRendererSide::Create(config);
                }
            }

            CefRefPtr<CefMessageRouterRendererSide> mRendererRouter;
            IMPLEMENT_REFCOUNTING(LLRenderProcessHandler);
    };

#if defined(__APPLE__)
    // See settings.external_message_pump below (Initialize()) for why this exists only on
    // macOS -- the 2026-12-16 QA frame-consistency investigation found DoMessageLoopWork()
    // costing a consistent ~12ms/call there (vs. sub-ms on Windows at the same live-instance
    // count) because CEF's *default* (non-external-pump) UI message pump on macOS integrates
    // with Cocoa's own native, blocking -[NSApplication run] event loop -- confirmed via a
    // live `sample` capture showing the main thread spending ~72% of its time blocked in
    // mach_msg, inside -[NSApplication nextEventMatchingMask:untilDate:inMode:dequeue:] ->
    // _CFRunLoopRunSpecificWithOptions -> __CFRunLoopServiceMachPort. external_message_pump
    // switches CEF onto a lightweight internal pump instead (bounded, no native-run-loop
    // integration) -- see CefSettings.external_message_pump's own doc comment for why this
    // combination (an existing app loop driving CefDoMessageLoopWork() directly, same as
    // this process already does) is exactly its intended use case.
    //
    // This override is deliberately a no-op: the contract only asks that a
    // CefDoMessageLoopWork() call happen by around the requested delay, not that it happen
    // at exactly that time, and llcefproducer's own main loop already calls
    // DoMessageLoopWork() on every ~1ms tick regardless, for its own unrelated IPC/heartbeat/
    // repaint-check reasons -- comfortably within any delay CEF would ever request. Honouring
    // the specific delay (e.g. via a CFRunLoopTimer) would need restructuring that loop's own
    // scheduling, for no measurable benefit here given it already polls far more often than
    // needed; just providing a handler (CefApp::GetBrowserProcessHandler() otherwise returns
    // nullptr) is enough to switch CEF onto the cheap pump.
    class LLBrowserProcessHandler : public CefBrowserProcessHandler
    {
        public:
            void OnScheduleMessagePumpWork(int64_t delay_ms) override {}

        private:
            IMPLEMENT_REFCOUNTING(LLBrowserProcessHandler);
    };
#endif

    // Shared by both ExecuteSubProcess() (renderer/GPU/utility processes) and
    // Initialize() (main browser process) - CEF only ever calls
    // GetRenderProcessHandler() in a process where it's meaningful.
    class LLDefaultApp : public CefApp
    {
        public:
            CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override {
                if (! mRenderProcessHandler)
                {
                    mRenderProcessHandler = new LLRenderProcessHandler();
                }
                return mRenderProcessHandler;
            }

#if defined(__APPLE__)
            // Only meaningful in the main browser process (same as
            // GetRenderProcessHandler() only mattering in a renderer process) -- see
            // LLBrowserProcessHandler above.
            CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override {
                if (! mBrowserProcessHandler)
                {
                    mBrowserProcessHandler = new LLBrowserProcessHandler();
                }
                return mBrowserProcessHandler;
            }
#endif

            void OnBeforeCommandLineProcessing(const CefString & processType,
                                               CefRefPtr<CefCommandLine> commandLine) override {
                // Windowless/OSR browsers have no real OS window, so this host never calls
                // WasHidden(false) or anything else that would tell Chromium's occlusion/
                // backgrounding heuristics the view is actually on-screen and in use. Left
                // alone, Chromium can judge the renderer "backgrounded" and heavily throttle
                // requestAnimationFrame/JS timers/CSS animations to save power - which shows
                // up as smooth-scroll and other animations stalling for hundreds of ms to
                // multiple seconds, exactly as if the page itself were slow, even though a
                // real windowed browser tab (always unambiguously visible) never throttles
                // and runs the identical page instantly. disable-background-timer-throttling
                // in particular is read by Blink's own scheduler inside the renderer process,
                // so unlike the browser-process-only switches below, these three must be
                // applied for every process type, not just processType.empty().
                commandLine->AppendSwitch("disable-backgrounding-occluded-windows");
                commandLine->AppendSwitch("disable-renderer-backgrounding");
                commandLine->AppendSwitch("disable-background-timer-throttling");

                if (processType.empty())
                {
                    // CEF's Chrome-runtime opens its own default browser window at startup
                    // unless told not to - harmless with a single CefRequestContext (it's a
                    // normal "Default" profile, so nothing visibly goes wrong), but adding a
                    // second one (see llCefBrowserManagerImpl's uiContext/primContext split)
                    // gave Chrome's own profile manager two profiles to pick from at startup,
                    // and it picked the wrong one - "Requested load of chrome://newtab/ for
                    // incorrect profile type", followed by a real, visible native Chrome
                    // window. This app creates every browser itself via CreateBrowser(); tell
                    // Chrome-runtime not to create one of its own at all, regardless of how
                    // many contexts/profiles exist.
                    commandLine->AppendSwitch("no-startup-window");

                    // On Linux, Chromium can show a modal "Chromium - Additional Terms"
                    // first-run dialog that blocks all media from playing until dismissed -
                    // this app creates every browser itself and has no user-facing UI to
                    // show or dismiss that dialog, so media silently never starts. Per the
                    // Chromium docs: "If you need to completely suppress promotional,
                    // first-run, or profile-selection screens inherited from the Chromium
                    // base, append the following switches." This only seems to surface on
                    // Linux, but it's harmless to apply on every platform.
                    commandLine->AppendSwitch("no-first-run");

                    // Chrome's own built-in login prompt UI intercepts HTTP auth challenges
                    // before CefRequestHandler::GetAuthCredentials ever gets a chance to
                    // run - a known CEF behavior (see chromiumembedded/cef#3603) that
                    // otherwise makes that callback silently never fire, regardless of
                    // whether the browser itself renders windowless/Alloy-style. Disabling
                    // it here, once, for the browser process only (process_type is empty
                    // there - this switch would be meaningless, and per the docs
                    // potentially unsafe, to apply to renderer/GPU/utility processes).
                    commandLine->AppendSwitch("disable-chrome-login-prompt");

                    // Hides the browser permission infobar or popup dialog asking for camera or microphone access.
                    // Uses Defaults: Automatically selects your system's default media input devices.
                    commandLine->AppendSwitch("use-fake-ui-for-media-stream");

                    // macOS: Prevents Password Prompts: It stops the OS from throwing biometric or
                    // password authentication prompts during automated tests.
                    commandLine->AppendSwitch("use-mock-keychain");

                    // Disables browser media restrictions, allowing audio and video to play automatically
                    // without requiring a user click or tap - required for media which cannot be
                    // interacted with
                    commandLine->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");

                    // WebRTC's local-IP-hiding privacy feature (on by default) obfuscates a
                    // page's real local IP during ICE candidate gathering by minting a random
                    // ".local" mDNS hostname and binding a UDP socket (mDNS, typically port
                    // 5353) to answer queries for it - the first time any page negotiates a
                    // WebRTC connection (voice/video chat, etc.), that bind triggers a one-time
                    // Windows Firewall "allow this app on public/private networks?" prompt, with
                    // no relation to code signing or this app's own network usage. This is a
                    // known, common Chromium/CEF-wide behavior, not specific to us - see
                    // https://issues.chromium.org/issues/40078674 and the CEF forum thread
                    // "how to disable enable-webrtc-hide-local-ips-with-mdns". Disabling it here
                    // means real local IPs are exposed to the remote peer during ICE negotiation
                    // instead of mDNS-obfuscated - an acceptable tradeoff for a windowless
                    // embedded browser with no user-facing privacy UI of its own to explain the
                    // firewall prompt otherwise.

                    // GatherProcessRequirementMetrics (enabled by default upstream)
                    // makes ProcessRequirement::MaybeGatherMetrics() post a
                    // base::ThreadPool background task that constructs a
                    // SecRequirementRef via AsSecRequirement() and dereferences it via
                    // .get() with no null check, even though construction can return
                    // null - a real Chromium bug (base/mac/process_requirement.cc),
                    // confirmed via a live debugger session against a crash that only
                    // reproduced under real Developer ID + hardened runtime signing,
                    // never ad-hoc (this app's single-executable, self-re-exec
                    // subprocess model - no separate per-role Helper.app bundles,
                    // since CEF's own sandbox is off - is the likely reason the
                    // requirement construction fails here specifically). We have no
                    // use for this telemetry anyway (see the phone-home switches
                    // below), so disabling the feature that gathers it sidesteps the
                    // bug entirely.
                    commandLine->AppendSwitchWithValue("disable-features",
                        "WebRtcHideLocalIpsWithMdns,"
                        "GatherProcessRequirementMetrics");

                    // Stop background "phone home" network traffic this embedding has no
                    // use for: periodic component-update checks (e.g. Widevine CDM) against
                    // update.googleapis.com, and the Safe Browsing hash-prefix list's own
                    // separate auto-update/client-side-phishing-detection network calls. Real,
                    // purpose-built switches rather than base::Feature names deliberately -
                    // Safe Browsing is gated by a profile pref, not a Feature, so
                    // "--disable-features=SafeBrowsing" would silently be a no-op.
                    commandLine->AppendSwitch("disable-component-update");
                    commandLine->AppendSwitch("safebrowsing-disable-auto-update");
                    commandLine->AppendSwitch("disable-client-side-phishing-detection");

                    // DIAGNOSTIC result, not kept: --jitless (js-flags=--jitless) was
                    // tested here and did NOT fix the SIGTRAP/EXC_BREAKPOINT crash below -
                    // V8 JIT compilation itself isn't the mechanism, ruling that theory
                    // out. See the anti-throttling switches above, temporarily disabled
                    // below, for the next hypothesis being tested.

                    if (mInitOptions.noSandbox)
                    {
                        // Linux-specific in effect (harmless no-op elsewhere, since Windows/
                        // macOS Chromium has no zygote concept at all) -- the zygote pre-fork
                        // mechanism is a distinct concept from sandboxing itself: no_sandbox
                        // (--no-sandbox) tells spawned processes not to sandbox themselves,
                        // but doesn't by itself stop the browser process from still trying to
                        // launch a zygote to pre-fork them from. Confirmed via a real failure
                        // under WSL2 (2026-09-23): with no_sandbox on but no-zygote unset, the
                        // GPU process's zygote-forked launch never completed its ping
                        // handshake ("Did not receive ping from zygote child" in
                        // zygote_communication_linux.cc), and CEF gave up on GPU entirely
                        // ("GPU process isn't usable. Goodbye.") after 6 retries -- the whole
                        // producer then exited, breaking all media for that slot.
                        // --no-zygote skips the zygote-forking path altogether, launching
                        // subprocesses via a plain fork/exec instead -- consistent with
                        // sandboxing already being off, and avoids this zygote-handshake
                        // failure mode entirely rather than depending on it working.
                        commandLine->AppendSwitch("no-zygote");
                    }

                    // Fixed for the process lifetime -- mInitOptions is already
                    // populated here since Initialize() sets it before calling
                    // CefInitialize(), which is what triggers this callback.
                    if (! mInitOptions.proxyServer.empty())
                    {
                        commandLine->AppendSwitchWithValue("proxy-server", mInitOptions.proxyServer);
                    }
                    if (mInitOptions.noProxyServer)
                    {
                        commandLine->AppendSwitch("no-proxy-server");
                    }

                    if (mInitOptions.remoteDebuggingPort > 0)
                    {
                        // Chromium's DevTools frontend enforces an Origin check on its
                        // remote-debugging WebSocket connections (a real fix, not specific
                        // to us - see chromiumembedded/cef#3852 and the underlying Chromium
                        // change). Without this, the DevTools HTML page itself loads fine at
                        // http://localhost:<port>/... but every actual protocol message is
                        // rejected, which is indistinguishable from the outside from "nothing
                        // rendered" - a blank/black page, no error shown. "*" is fine here:
                        // this only ever binds to localhost (CEF's remote_debugging_port has
                        // no option to bind elsewhere), so it's not exposing anything over
                        // the network that wasn't already reachable by anyone on this machine.
                        commandLine->AppendSwitchWithValue("remote-allow-origins", "*");
                    }

                    // The application's own extra switches last, so they can add to
                    // or override everything above - see
                    // llCefBrowserLibInitOptions::extraCommandLineSwitches.
                    for (const std::string& entry : mInitOptions.extraCommandLineSwitches)
                    {
                        AppendExtraSwitch(commandLine, entry);
                    }
                }
            }

        private:
            CefRefPtr<CefRenderProcessHandler> mRenderProcessHandler;
#if defined(__APPLE__)
            CefRefPtr<CefBrowserProcessHandler> mBrowserProcessHandler;
#endif
            IMPLEMENT_REFCOUNTING(LLDefaultApp);
    };

}  // namespace

CefRefPtr<CefMessageRouterBrowserSide> LLGetSharedMessageRouter()
{
    return mMessageRouter;
}

const llCefBrowserLibInitOptions& LLGetInitOptions()
{
    return mInitOptions;
}

namespace llCefBrowserLib {

    bool LoadCefLibrary()
    {
#if defined(__APPLE__)
        // Deliberately leaked: must stay loaded for the entire process
        // lifetime, and this is called once, for good, before anything else
        // in this library runs.
        static CefScopedLibraryLoader* loader = new CefScopedLibraryLoader();
        return loader->LoadInMain();
#else
        return true;
#endif
    }

    int ExecuteSubProcess(int argc, char** argv)
    {
#if defined(WIN32)
        CefMainArgs mainArgs(::GetModuleHandle(nullptr));
#else
        CefMainArgs mainArgs(argc, argv);
#endif
        CefRefPtr<CefApp> app = new LLDefaultApp();
        return CefExecuteProcess(mainArgs, app, nullptr);
    }

    bool Initialize(const llCefBrowserLibInitOptions& options)
    {
        mInitOptions = options;  // retained for llCefBrowserManagerImpl::CreateBrowser; see LLGetInitOptions()

#if defined(WIN32)
        CefMainArgs mainArgs(::GetModuleHandle(nullptr));
#else
        CefMainArgs mainArgs(0, nullptr);
#endif

        CefSettings settings;
        settings.windowless_rendering_enabled = true;
        settings.multi_threaded_message_loop = false;  // single-threaded pump model
#if defined(__APPLE__)
        // See LLBrowserProcessHandler's own comment, above, for why this is macOS-only.
        settings.external_message_pump = true;
#endif
        settings.no_sandbox = options.noSandbox;
        settings.command_line_args_disabled = options.commandLineArgsDisabled;

        if (! options.resourcesDirPath.empty())
        {
            CefString(&settings.resources_dir_path).FromString(options.resourcesDirPath);
        }
        if (! options.frameworkDirPath.empty())
        {
            CefString(&settings.framework_dir_path).FromString(options.frameworkDirPath);
        }
        if (! options.mainBundlePath.empty())
        {
            CefString(&settings.main_bundle_path).FromString(options.mainBundlePath);
        }
        if (! options.browserSubprocessPath.empty())
        {
            CefString(&settings.browser_subprocess_path).FromString(options.browserSubprocessPath);
        }

        if (! options.rootCachePath.empty())
        {
            CefString(&settings.root_cache_path).FromString(options.rootCachePath);
        }
        if (! options.cachePath.empty())
        {
            CefString(&settings.cache_path).FromString(options.cachePath);
        }
        settings.persist_session_cookies = options.persistSessionCookies;

        if (! options.userAgent.empty())
        {
            CefString(&settings.user_agent).FromString(options.userAgent);
        }
        else if (! options.userAgentProduct.empty())
        {
            CefString(&settings.user_agent_product).FromString(options.userAgentProduct);
        }
        if (! options.locale.empty())
        {
            CefString(&settings.locale).FromString(options.locale);
        }
        if (! options.acceptLanguageList.empty())
        {
            CefString(&settings.accept_language_list).FromString(options.acceptLanguageList);
        }

        if (! options.logFile.empty())
        {
            CefString(&settings.log_file).FromString(options.logFile);
        }
        settings.log_severity = ToCefLogSeverity(options.logSeverity);

        if (! options.javascriptFlags.empty())
        {
            CefString(&settings.javascript_flags).FromString(options.javascriptFlags);
        }
        settings.remote_debugging_port = options.remoteDebuggingPort;
        settings.uncaught_exception_stack_size = options.uncaughtExceptionStackSize;
        settings.background_color = options.backgroundColor;

        if (! options.cookieableSchemesList.empty())
        {
            CefString(&settings.cookieable_schemes_list).FromString(options.cookieableSchemesList);
        }
        settings.cookieable_schemes_exclude_defaults = options.cookieableSchemesExcludeDefaults;

        CefRefPtr<CefApp> app = new LLDefaultApp();
        if (! CefInitialize(mainArgs, settings, app, nullptr))
        {
            return false;
        }

        // Same defaults as LLRenderProcessHandler::EnsureRouter() above.
        CefMessageRouterConfig config;
        mMessageRouter = CefMessageRouterBrowserSide::Create(config);
        mHandler = std::make_unique<JsBridgeRouterHandler>();
        mMessageRouter->AddHandler(mHandler.get(), false);

        return true;
    }

    void DoMessageLoopWork()
    {
        CefDoMessageLoopWork();
    }

    void Shutdown()
    {
        if (mMessageRouter && mHandler)
        {
            mMessageRouter->RemoveHandler(mHandler.get());
        }
        mHandler.reset();
        mMessageRouter = nullptr;
        mJavaScriptBridge = nullptr;
        mPendingQueries.clear();
        CefShutdown();
    }

    void SetJavaScriptBridge(llCefBrowserJavaScriptBridge* bridge)
    {
        mJavaScriptBridge = bridge;
    }

    void RespondToQuery(int64_t queryId, bool success, const std::string& response, int errorCode)
    {
        auto it = mPendingQueries.find(queryId);
        if (it == mPendingQueries.end())
        {
            return;    // unknown, already-answered, or canceled
        }

        CefRefPtr<CefMessageRouterBrowserSide::Callback> callback = it->second;
        mPendingQueries.erase(it);

        if (success)
        {
            callback->Success(response);
        }
        else
        {
            callback->Failure(errorCode, response);
        }
    }

    std::string GetVersion()
    {
        return std::to_string(LLCEFBROWSER_VERSION_MAJOR) + "." +
               std::to_string(LLCEFBROWSER_VERSION_MINOR) + " (" +
               LLCEFBROWSER_VERSION_GITHASH + ")";
    }

    std::string GetCefVersion()
    {
        return std::to_string(CEF_VERSION_MAJOR) + "." +
               std::to_string(CEF_VERSION_MINOR) + "." +
               std::to_string(CEF_VERSION_PATCH);
    }

    std::string GetChromiumVersion()
    {
        return std::to_string(CHROME_VERSION_MAJOR) + "." +
               std::to_string(CHROME_VERSION_MINOR) + "." +
               std::to_string(CHROME_VERSION_BUILD) + "." +
               std::to_string(CHROME_VERSION_PATCH);
    }

    std::string GetRootCachePath()
    {
        return mInitOptions.rootCachePath;
    }

    std::string GetLogFilePath()
    {
        return mInitOptions.logFile;
    }

}  // namespace llCefBrowserLib
