/**
 *
 * @file llCefBrowserManager.h
 * @brief Public API for creating, controlling, and destroying offscreen browser instances via opaque handles.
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

#pragma once
#include "llCefBrowserHandle.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// Public API. Every method here is safe to call from an application that
// has never included a single CEF header - all CEF types and includes are
// confined to this library's own .cpp files via the pimpl pattern below.
class llCefBrowserManager {
    public:
        // uiCachePath/primCachePath: two independent cache directories, each
        // backing its own CefRequestContext (and therefore its own cookie
        // jar) - see CreateBrowser's own comment for why. Pass an empty
        // string for either to make that context in-memory-only/non-
        // persistent; pass the same path for both if the isolation doesn't
        // matter to your application (every browser then behaves as under
        // the old single-context design).
        llCefBrowserManager(const std::string& uiCachePath, const std::string& primCachePath);
        ~llCefBrowserManager();

        llCefBrowserManager(const llCefBrowserManager&) = delete;
        llCefBrowserManager& operator=(const llCefBrowserManager&) = delete;

        // Must be called on the CEF UI thread (the main thread, in
        // single-threaded-message-loop mode, alongside llCefBrowserLib::
        // DoMessageLoopWork()). Returns a handle immediately; the real browser
        // is created asynchronously underneath. isUI selects which of the two
        // cache/cookie contexts this browser uses: true for 2D floater/UI
        // media, false for in-world/prim media -- keeps a cookie set on one
        // (e.g. the Viewer's OpenID login cookie, via SetCookie()) invisible
        // to the other, since prim-hosted content may be controlled by an
        // untrusted third party.
        llCefBrowserHandle CreateBrowser(const std::string& url, int width, int height, bool isUI = true);

        // Requests destruction. Safe to call rapidly and repeatedly.
        void DestroyBrowser(llCefBrowserHandle handle);

        // Destroys the most recently created still-active browser. Returns
        // false if there are no active browsers left.
        bool DestroyLastBrowser();

        // Destroys every currently-live browser. Call before
        // llCefBrowserLib::Shutdown().
        void DestroyAll();

        bool IsValid(llCefBrowserHandle handle) const;

        // Opaque per-browser scratch storage, not read or written by this
        // library itself - a place to stash whatever the caller needs to find
        // again given just a handle (a GL/graphics-API texture id, a pointer to
        // your own per-browser struct, etc.), instead of maintaining a separate
        // side table keyed by handle. Not owned: if it points to allocated
        // memory, freeing it is the caller's responsibility, including before
        // the browser is destroyed if that would otherwise leak it. Starts as
        // nullptr for every newly created handle, including a recycled slot.
        void SetUserData(llCefBrowserHandle handle, void* userData);
        void* GetUserData(llCefBrowserHandle handle);

        // The cache directory this manager was constructed with, exactly as
        // passed to the constructor above (empty for in-memory-only mode).
        // Useful for diagnostics/UI (e.g. an About box) where the original
        // value isn't in scope anymore.
        const std::string& GetCachePath() const;

        // The size last requested via CreateBrowser/ResizeBrowser - not
        // necessarily what's currently rendered; see CopyLatestFrame.
        int GetWidth(llCefBrowserHandle handle) const;
        int GetHeight(llCefBrowserHandle handle) const;

        // Requests a new size for an existing browser.
        //
        // clearImmediately: false (default) leaves the old frame in place
        // until a real repaint at the new size arrives - avoids a black flash,
        // at the cost of possibly showing old-size content briefly if your
        // texture-upload code doesn't reallocate storage on a size mismatch.
        // true forces an immediate blank frame at the new size instead.
        void ResizeBrowser(llCefBrowserHandle handle, int width, int height, bool clearImmediately = false);

        // Requests a new compositor frame right now. By default (see
        // llCefBrowserLibInitOptions::externalBeginFrameEnabled, an explicit, named
        // toggle for this) this calls CefBrowserHost::Invalidate(), which does NOT
        // require any special browser-creation setting -- CEF composites via its own
        // internal timer regardless, so calling this is purely an optional latency
        // improvement, not a prerequisite for a browser to render at all. Setting that
        // option to true switches this to CefBrowserHost::SendExternalBeginFrame()
        // instead (only valid with that mode enabled, under which CEF does NOT
        // composite on its own) -- kept available as a real alternative rather than
        // deleted, specifically so the two can still be A/B tested with everything
        // else held identical; see that option's own comment for why Invalidate() is
        // the default.
        //
        // With externalBeginFrameEnabled on, Tick() already calls this for every live
        // handle every tick, which keeps the begin-frame loop running. With it off,
        // Tick() doesn't (each call repaints the whole view; CEF's own timer already
        // paints what changed). Call it yourself, in addition, only when you want a
        // repaint sooner than
        // wherever in your own loop Tick() happens to run -- typically right after
        // processing that tick's input, for lower-latency input-driven repainting (see
        // SLCefProducer.cpp's own call site) rather than Tick()-cadence repainting.
        // Idempotent: calling it twice in the same tick is harmless.
        void RequestRepaint(llCefBrowserHandle handle);

        // How often this browser repaints, in frames per second (clamped to 1..60;
        // 0 or less restores the default 60). With externalBeginFrameEnabled (the
        // default), this is the rate of the begin-frame loop RequestRepaint() starts --
        // that loop otherwise runs at a fixed 60fps for every browser, however rarely
        // RequestRepaint() itself is called, so this is what actually lowers a
        // background browser's real paint rate. With it off, it caps how often
        // RequestRepaint() reaches CefBrowserHost::Invalidate() instead; it doesn't
        // lower the paint rate in that mode, because CEF's own windowless_frame_rate
        // timer still paints every change. Only a timer interval changes: no CEF
        // setting is touched.
        void SetRepaintRate(llCefBrowserHandle handle, int fps);

        // Tells the browser whether its page is currently visible to the user
        // (CefBrowserHost::WasHidden()). While hidden, the page doesn't paint:
        // RequestRepaint() and Tick() do no repaint work for it, the begin-frame
        // loop stops, and no new frames reach CopyLatestFrame() or
        // SetOnPageChangedCallback(). Audio, video playback and scripts keep
        // running (timers may be throttled by Chromium as for a background tab).
        // Unhiding repaints at once. Browsers start visible; only a change of
        // state is passed on to CEF, so calling this repeatedly with the same
        // value is cheap. May be called before the browser has finished being
        // created - the state is applied once it has.
        void SetHidden(llCefBrowserHandle handle, bool hidden);

        // Pulls the newest rendered frame (tightly-packed BGRA32) if one has
        // arrived since the last successful call. Returns false (dst
        // untouched) otherwise.
        //
        // dirty (optional): set to the union of the rectangles CEF painted since
        // this browser's previous successful CopyLatestFrame(), in frame pixels
        // (origin top-left) - so an application that keeps its own copy of the
        // previous frame (e.g. a texture) only needs to update that part. It is
        // the whole frame for the first frame, after a size change, or whenever
        // the changed area isn't known, and empty (width/height 0) when frames
        // were produced but no pixels changed. dst always receives the whole
        // frame regardless. Left untouched when this returns false.
        bool CopyLatestFrame(llCefBrowserHandle handle, std::vector<uint8_t>& dst, int& w, int& h,
                             llCefRect* dirty = nullptr);

        // Navigation transport controls, mirroring CefBrowser's own
        // CanGoBack/GoBack/CanGoForward/GoForward/IsLoading/Reload/
        // ReloadIgnoreCache/StopLoad. All are no-ops (false/no-op) if the
        // underlying CefBrowser doesn't exist yet (async creation still in
        // flight) or the handle is invalid.
        bool CanGoBack(llCefBrowserHandle handle) const;
        void GoBack(llCefBrowserHandle handle);
        bool CanGoForward(llCefBrowserHandle handle) const;
        void GoForward(llCefBrowserHandle handle);
        bool IsLoading(llCefBrowserHandle handle) const;

        // ignoreCache: false reloads normally (may serve cached resources);
        // true bypasses the cache entirely, like a hard refresh.
        void Reload(llCefBrowserHandle handle, bool ignoreCache);

        void StopLoad(llCefBrowserHandle handle);

        // Navigates the main frame to a new URL, as if the user had typed it
        // into an address bar. A no-op under the same conditions as the
        // transport controls above.
        void Navigate(llCefBrowserHandle handle, const std::string& url);

        // Edit commands, mirroring CefFrame's Undo/Redo/Cut/Copy/Paste/Delete/
        // SelectAll - applied to the browser's currently focused frame (not
        // always the main frame; matters when an editable field lives inside
        // an iframe). No-ops if the underlying CefBrowser doesn't exist yet
        // or there's no focused frame.
        //
        // The CanX() checks always return true: CEF exposes no actual
        // capability query for any of these (Dullahan's own editCan*()
        // methods do the same, for the same reason) - they're fire-and-forget
        // commands the renderer applies to whatever's focused, so e.g. Copy
        // with nothing selected or Paste with an empty clipboard is already a
        // safe no-op on CEF's side regardless of what CanCopy()/CanPaste()
        // would report.
        bool CanUndo(llCefBrowserHandle handle) const;
        void Undo(llCefBrowserHandle handle);
        bool CanRedo(llCefBrowserHandle handle) const;
        void Redo(llCefBrowserHandle handle);
        bool CanCopy(llCefBrowserHandle handle) const;
        void Copy(llCefBrowserHandle handle);
        bool CanCut(llCefBrowserHandle handle) const;
        void Cut(llCefBrowserHandle handle);
        bool CanPaste(llCefBrowserHandle handle) const;
        void Paste(llCefBrowserHandle handle);
        bool CanDelete(llCefBrowserHandle handle) const;
        void Delete(llCefBrowserHandle handle);
        bool CanSelectAll(llCefBrowserHandle handle) const;
        void SelectAll(llCefBrowserHandle handle);

        // zoomLevel is a plain scale factor, not CEF's own logarithmic "zoom
        // level" units - 1.0 is 100% (default), 0.25 is 25%, 4.0 is 400%;
        // clamped to that [0.25, 4.0] range.
        //
        // CEF resets zoom on every navigation, so this is remembered and
        // silently reapplied after every subsequent page load for this
        // browser (right as it starts loading) rather than needing to be set
        // again yourself each time.
        void SetPageZoom(llCefBrowserHandle handle, float zoomLevel);

        // Renders at a lower device-scale-factor than the browser's own CSS/DIP
        // viewport (clamped to [0.25, 1.0] -- downscale only), cutting the actual
        // pixel count CEF rasterizes/delivers via OnPaint without changing
        // anything the page itself measures: innerWidth, clientWidth, media
        // queries, and any container-size-driven content (video/map/canvas)
        // all see exactly the same viewport as at scale 1.0. Intended for
        // reducing render cost for low-priority/off-screen media gracefully --
        // unlike resizing the viewport itself (ResizeBrowser) or SetPageZoom,
        // which both change what the page sees and can make it redraw
        // completely different content. 1.0 (the default) is a no-op.
        void SetRenderScale(llCefBrowserHandle handle, float scale);

        // Cookies belong to a context's cookie store specifically (see the
        // constructor's uiCachePath/primCachePath and CreateBrowser's isUI)
        // rather than to any individual browser, so these don't take a
        // handle. GetCookies/DeleteAllCookies below only ever reach the UI
        // store; SetCookie can optionally mirror into the prim store too -
        // see its own comment.

        // Sets a cookie on the UI store, and -- only if alsoPrimContext is also true --
        // additionally (best-effort, not reflected in callback) mirrors the same
        // cookie into the prim store. Fire-and-forget by default; callback (optional)
        // reports whether CEF actually accepted it on the UI store - it can fail for a
        // malformed URL or disallowed characters (e.g. ';' in the value). Always fires
        // exactly once if provided, even when CEF rejects the request synchronously.
        void SetCookie(const std::string& url, const std::string& name, const std::string& value,
                       const std::string& domain, const std::string& path, bool httpOnly, bool secure,
                       std::function<void(bool success)> callback = nullptr, bool alsoPrimContext = false);

        // Fetches every cookie in the shared store. Asynchronous - CEF's own
        // underlying API (VisitAllCookies) has no synchronous form. callback
        // fires once with the complete list, ordered by longest path then
        // earliest creation date (CEF's own documented order). One known
        // limitation inherited from CEF: if the store is reachable but
        // genuinely has zero cookies, CEF may never invoke the visitor at
        // all, in which case this callback won't fire either.
        void GetCookies(std::function<void(const std::vector<llCefCookie>& cookies)> callback);

        // Deletes every cookie in the shared store. Fire-and-forget by
        // default; callback (optional) reports how many were actually
        // deleted. Always fires exactly once if provided, even when CEF
        // rejects the request synchronously.
        void DeleteAllCookies(std::function<void(int numDeleted)> callback = nullptr);

        // Deletes cookies matching the given url's host (CEF's own matching
        // rule: a domain cookie whose scope covers that host, or a host-only
        // cookie for that exact host) from the UI store, and -- only if
        // alsoPrimContext is also true -- the prim store too (mirrors
        // SetCookie's own alsoPrimContext convention). Pass an empty url to
        // delete every cookie in scope, same as DeleteAllCookies but able to
        // also reach the prim store in one call. Fire-and-forget by default;
        // callback (optional) reports how many were deleted from the UI
        // store specifically (matches DeleteAllCookies' own contract -- the
        // prim-store deletion this triggers, if any, is best-effort and not
        // reflected in the count). Always fires exactly once if provided,
        // even when CEF rejects the request synchronously.
        void DeleteCookiesForUrl(const std::string& url, bool alsoPrimContext,
                                  std::function<void(int numDeleted)> callback = nullptr);

        // Fired once whenever a new frame (view or popup) has just been
        // written and is ready for CopyLatestFrame() - a signal only, no pixel
        // data attached, so registering this doesn't cost you an extra copy of
        // the frame on top of what CopyLatestFrame() already gives you. Lets
        // an application move from polling CopyLatestFrame() every tick to
        // pulling it only when there's actually something new. Overwrites any
        // previously registered callback for this handle; pass nullptr to
        // unregister. Invoked on the CEF UI thread, same as
        // llCefBrowserLib::DoMessageLoopWork().
        void SetOnPageChangedCallback(llCefBrowserHandle handle, std::function<void()> callback);

        // Fired whenever CEF changes the cursor shape the page wants shown
        // (e.g. hovering a link switches to Hand, a text field to IBeam).
        // Overwrites any previously registered callback for this handle; pass
        // nullptr to unregister.
        void SetOnCursorChangedCallback(llCefBrowserHandle handle, std::function<void(llCefCursorType)> callback);

        // Fired whenever the main frame's URL changes (navigation, redirect,
        // pushState/replaceState, etc.) - not for sub-frame/iframe navigation.
        // Overwrites any previously registered callback for this handle; pass
        // nullptr to unregister.
        void SetOnAddressChangeCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        // Fired when the main frame's page title changes.
        void SetOnTitleChangeCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        // Fired when CEF wants to show a status-bar-style message (e.g. a
        // hovered link's target URL).
        void SetOnStatusMessageCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        // Fired for every console.log/warn/error call from page JS. Always
        // lets the message continue to CEF's own console/log output as well -
        // this is an additional observer, not a replacement.
        void SetOnConsoleMessageCallback(llCefBrowserHandle handle, std::function<void(const std::string& message, const std::string& source, int line)> callback);

        // Fired when the page is about to show a tooltip. Always lets CEF
        // display the tooltip itself - this is notification only, it can't
        // suppress or change the text.
        void SetOnTooltipCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        // Fired once the main frame has committed a navigation and starts
        // loading - not for sub-frame/iframe loads, and not for same-page
        // navigations (fragments, history state, etc.).
        void SetOnLoadStartCallback(llCefBrowserHandle handle, std::function<void()> callback);

        // Fired once the main frame finishes loading, with the HTTP status
        // code. Not for sub-frame/iframe loads.
        void SetOnLoadEndCallback(llCefBrowserHandle handle, std::function<void(int httpStatusCode)> callback);

        // Fired whenever the browser's overall loading state changes - once
        // when a navigation starts, once when it finishes (completion,
        // cancellation, or failure). isLoading is true for the first of that
        // pair, false for the second. canGoBack/canGoForward are the
        // authoritative values at that exact moment - prefer these over a
        // separate CanGoBack()/CanGoForward() query from inside
        // SetOnLoadEndCallback: per CEF's own contract this callback always
        // fires after OnLoadEnd/OnLoadError, so a CanGoBack() queried from
        // inside OnLoadEnd itself can read the state as it was *before* this
        // navigation finished updating it.
        void SetOnLoadingStateChangeCallback(llCefBrowserHandle handle, std::function<void(bool isLoading, bool canGoBack, bool canGoForward)> callback);

        // Fired when the main frame's navigation fails or is canceled.
        // errorCode is CEF/Chromium's raw net error code (see
        // net/base/net_error_list.h in Chromium's source for the meaning of
        // specific values) - exposed as a plain int rather than a full
        // CEF-free mirror of every net error, since most callers only care
        // about a handful of them. Not for sub-frame/iframe failures.
        void SetOnLoadErrorCallback(llCefBrowserHandle handle, std::function<void(int errorCode, const std::string& errorText, const std::string& failedUrl)> callback);

        // Fired whenever page JS calls window.cefQuery(...), with the request
        // string as payload. Independent of llCefBrowserJavaScriptBridge/
        // SetJavaScriptBridge entirely - fires regardless of whether a bridge
        // is registered, or whether it ends up handling the request. Useful
        // for simple observation/logging without implementing a full bridge.
        void SetOnQueryCallback(llCefBrowserHandle handle, std::function<void(const std::string&)> callback);

        // Called when the page wants to show a file chooser (<input
        // type=file>, a save dialog via the File System Access API, etc.).
        // Registering this callback tells CEF "we'll show our own UI" for
        // every file dialog this browser requests; leave it unregistered to
        // let CEF display its own default native dialog instead.
        // acceptFilters are MIME types and/or file extensions (e.g.
        // "image/*", ".png") the page wants to restrict selection to.
        //
        // This one is asynchronous rather than signal-only: once the user has
        // picked file(s) or canceled, call RespondToFileDialog with the same
        // dialogId - inline before returning from this callback (the common
        // case), or later, e.g. once your own async dialog UI closes.
        void SetOnFileDialogCallback(llCefBrowserHandle handle, std::function<void(int64_t dialogId, llCefFileDialogMode mode, const std::string& title, const std::string& defaultFilePath, const std::vector<std::string>& acceptFilters)> callback);

        // Completes a pending file dialog request from
        // SetOnFileDialogCallback. Pass an empty filePaths to indicate the
        // user canceled. A no-op if dialogId is unknown (e.g. already
        // responded to).
        void RespondToFileDialog(llCefBrowserHandle handle, int64_t dialogId, const std::vector<std::string>& filePaths);

        // Called when a server (or proxy) requests HTTP authentication
        // (Basic/Digest/NTLM), rather than CEF showing its own native
        // credentials dialog. Registering this callback tells CEF "we'll
        // supply credentials ourselves" for every auth request this browser
        // encounters; leave it unregistered to let CEF display its own
        // default dialog instead. realm/scheme describe what the server is
        // asking for (e.g. scheme "basic", realm "My Realm") - typically
        // shown to the user in a credentials prompt alongside host:port.
        //
        // CEF asks for credentials on its own IO thread, but this callback is
        // always invoked on the UI thread, like every other callback in this
        // API (the request is forwarded there), so it can safely touch the
        // same state as the others. Notify-only (no out-params, no return
        // value): same asynchronous shape as SetOnFileDialogCallback, since
        // answering this usually means a real human typing credentials. Call
        // RespondToAuthRequest with the same requestId once you have an
        // answer - inline before returning from this callback if you
        // genuinely can, or later, e.g. once your own credentials-prompt UI
        // closes.
        void SetOnAuthRequestCallback(llCefBrowserHandle handle, std::function<void(int64_t requestId, const std::string& originUrl, const std::string& host, int port, const std::string& realm, const std::string& scheme, bool isProxy)> callback);

        // Completes a pending auth request from SetOnAuthRequestCallback.
        // proceed=false (or an unknown/already-answered requestId) cancels
        // the request, same as returning false used to under the old
        // synchronous API.
        void RespondToAuthRequest(llCefBrowserHandle handle, int64_t requestId, bool proceed,
                                   const std::string& username, const std::string& password);

        // Fired when navigation targets a URL whose scheme is one of a
        // small, fixed set this library recognizes as "custom" (e.g.
        // "secondlife://") - that set is hardcoded in llCefBrowser.cpp
        // rather than exposed here, since it rarely changes. When it fires,
        // CEF is told to stop following the link (userGesture/isRedirect
        // describe how the navigation was triggered) - the app is expected
        // to handle the URL itself.
        void SetOnCustomSchemeURLCallback(llCefBrowserHandle handle, std::function<void(const std::string& url, bool userGesture, bool isRedirect)> callback);

        // Fired when the page tries to open a link in a new window/tab
        // (target="_blank", rel="noopener", window.open(), etc.) via
        // CefLifeSpanHandler::OnBeforePopup. This library never creates the
        // popup browser itself - it always returns true from OnBeforePopup
        // to cancel it, and reports targetUrl/targetFrameName here instead so
        // the app can decide what "opening a link" should mean (a new panel,
        // a new physical browser window, dispatched as a SLURL, etc).
        // Overwrites any previously registered callback for this handle;
        // pass nullptr to unregister.
        void SetOnOpenPopupCallback(llCefBrowserHandle handle, std::function<void(const std::string& targetUrl, const std::string& targetFrameName)> callback);

        // Fired once per main-frame load with the page's HTML source,
        // truncated to at most maxBytes bytes. Retrieved via
        // CefFrame::GetSource() right after the main frame's OnLoadEnd fires
        // - see SetOnLoadEndCallback, which fires first for the same load.
        // Overwrites any previously registered callback (and maxBytes) for
        // this handle; pass nullptr to unregister.
        void SetOnPageSourceRetrievedCallback(llCefBrowserHandle handle, std::function<void(const std::string& source)> callback, size_t maxBytes = 2048);

        // Fired when the page calls alert()/confirm()/prompt(). Return true
        // to suppress the dialog entirely - CEF shows nothing, useful for
        // detecting/blocking spammy repeated dialogs (e.g. an alert() loop in
        // onbeforeunload) - or false to let CEF display its own default
        // dialog. Unlike SetOnFileDialogCallback, this library never takes
        // over rendering a custom dialog itself; the only choice offered is
        // suppress-or-default, matching this callback's own documented
        // purpose in CEF.
        void SetOnJSDialogCallback(llCefBrowserHandle handle, std::function<bool(const std::string& originUrl, llCefJSDialogType dialogType, const std::string& messageText, const std::string& defaultPromptText)> callback);

        // Fired when the page is about to navigate away or reload with
        // unsaved changes (the "Leave site? Changes you made may not be
        // saved" prompt). Return true to suppress that dialog and proceed
        // with the navigation/reload automatically; return false to let CEF
        // display its own default dialog.
        void SetOnBeforeUnloadCallback(llCefBrowserHandle handle, std::function<bool(const std::string& messageText, bool isReload)> callback);

        // Fired on the UI thread as a file download progresses
        // (CefDownloadHandler::OnDownloadUpdated): with InProgress once the
        // download is under way (and again if its destination path becomes
        // known or changes), then once with Complete, Cancelled or Failed when
        // it ends. fullPath is where the file is being saved - empty if no path
        // was chosen yet (e.g. the user cancelled the save dialog that
        // SetOnFileDialogCallback showed). Only state changes are reported, not
        // every progress update. Overwrites any previously registered callback
        // for this handle; pass nullptr to unregister.
        void SetOnDownloadUpdatedCallback(llCefBrowserHandle handle, std::function<void(const std::string& fullPath, llCefDownloadState state)> callback);

        // Fired on the UI thread when the main frame is about to navigate
        // (CefRequestHandler::OnBeforeBrowse), with the target URL, whether the
        // navigation was started by a user gesture (e.g. a click) rather than by
        // the page itself, and whether it is a redirect. Notification only: the
        // navigation always proceeds. Not fired for iframes, or for URLs that
        // SetOnCustomSchemeURLCallback intercepts (those are cancelled and go to
        // that callback instead). Overwrites any previously registered callback
        // for this handle; pass nullptr to unregister.
        void SetOnBeforeBrowseCallback(llCefBrowserHandle handle, std::function<void(const std::string& url, bool userGesture, bool isRedirect)> callback);

        // Fired on the UI thread when the page's render process terminates
        // unexpectedly (crashed, was killed, ran out of memory, ...), from
        // CefRequestHandler::OnRenderProcessTerminated. status is a
        // cef_termination_status_t value (TS_ABNORMAL_TERMINATION,
        // TS_PROCESS_WAS_KILLED, TS_PROCESS_CRASHED, TS_PROCESS_OOM, ...) passed
        // as a plain int so this header stays CEF-free; errorCode is the
        // process exit code or a platform crash code. Independently of this
        // callback, the library reloads the page after a short delay (2s,
        // doubling for each further crash within 5 minutes, up to 60s) since a
        // windowless browser otherwise keeps showing its last frame forever.
        // Not fired for a browser that is being destroyed. Overwrites any
        // previously registered callback for this handle; pass nullptr to
        // unregister.
        void SetOnRenderProcessTerminatedCallback(llCefBrowserHandle handle, std::function<void(int status, int errorCode)> callback);

        // Raw PCM audio capture, straight from CEF's own CefAudioHandler -- below the
        // DOM/JS layer entirely, unlike any other callback in this file. Capture only
        // actually starts if at least one of these four is registered (see
        // llCefBrowser::GetAudioParameters) -- registering none of them costs nothing.
        //
        // OnAudioStreamStarted: fires once per capture start (sampleRate, framesPerBuffer,
        // channels) -- may fire more than once per browser's lifetime (e.g. after a
        // navigation restarts capture); OnAudioStreamStopped always follows.
        void SetOnAudioStreamStartedCallback(llCefBrowserHandle handle, std::function<void(int sampleRate, int framesPerBuffer, int channels)> callback);

        // OnAudioStreamPacket: fires on CEF's own dedicated audio-capture thread, not the
        // UI thread like every other callback in this file -- the app callback must be
        // safe to invoke from there. `data` is planar (one pointer per channel, matching
        // CEF's own layout with zero repacking); `frames` is the per-channel frame count,
        // not a total sample count; `channels` is cached from the preceding
        // OnAudioStreamStarted purely for convenience.
        void SetOnAudioStreamPacketCallback(llCefBrowserHandle handle, std::function<void(const float* const* data, int frames, int64_t pts, int channels)> callback);

        // OnAudioStreamStopped: UI thread.
        void SetOnAudioStreamStoppedCallback(llCefBrowserHandle handle, std::function<void()> callback);

        // OnAudioStreamError: UI thread during setup, the audio-capture thread during
        // capture -- CEF stops the stream immediately after either way. For logging only.
        void SetOnAudioStreamErrorCallback(llCefBrowserHandle handle, std::function<void(const std::string& message)> callback);

        // x/y are in browser view pixels (the same space as width/height passed
        // to CreateBrowser/ResizeBrowser), origin top-left. mouseUp: false for
        // button-down, true for button-up. clickCount lets multi-click (e.g.
        // double-click) selection work on the page.
        void SendMouseClickEvent(llCefBrowserHandle handle, int x, int y, llCefMouseButton button, bool mouseUp, int clickCount = 1);

        // x/y are in browser view pixels, same space as SendMouseClickEvent.
        // Pass mouseLeave = true once when the cursor exits the browser's view
        // so CEF can clear hover state; x/y are ignored by CEF in that case.
        void SendMouseMoveEvent(llCefBrowserHandle handle, int x, int y, bool mouseLeave = false);

        // x/y are in browser view pixels, same space as SendMouseClickEvent.
        // deltaY is in the same units as CEF's own wheel delta (a multiple of
        // ~30-120 per notch is typical, positive = scroll up/content moves down)
        // - scale your platform's raw wheel offset up before passing it in.
        void SendMouseWheelEvent(llCefBrowserHandle handle, int x, int y, int deltaY);

        // Builds and forwards a CEF key event from a platform-neutral description of it -
        // no CEF header, and no platform-specific type, appears in this signature.
        // windows_key_code carries a Windows-VK-shaped code regardless of caller platform
        // (CEF's own convention: even a mac/Linux embedder populates this the same way a
        // Windows one would); native_key_code is that platform's own raw key code, passed
        // through unmodified; character/unmodified_character are only meaningful when
        // type == llCefKeyEventType::Char. The caller is responsible for translating its
        // own native event into these fields (see LLWindowWin32/LLWindowMacOSX's own
        // getCefKeyEventData() in the Second Life Viewer for a worked example per platform).
        void SendKeyEvent(llCefBrowserHandle handle, llCefKeyEventType type, uint32_t modifiers,
                           int windows_key_code, int native_key_code, uint32_t character,
                           uint32_t unmodified_character, bool is_system_key);

        // Tells CEF whether this browser has keyboard focus. Call with true
        // when your window/control gains focus and false when it loses it -
        // CEF uses this to drive things like caret blink and focus-dependent
        // page JS (focus/blur events), independent of whether you're also
        // sending it key events.
        void SetFocus(llCefBrowserHandle handle, bool focus);

        // Binary mute/unmute of this browser's audio output. There is no
        // continuous volume level in CEF's public API - audio mixing happens
        // inside Chromium's own audio service, not exposed to the embedder as
        // a per-browser gain multiplier - so this is on/off only, not a dial.
        void SetAudioMuted(llCefBrowserHandle handle, bool mute);

        // Opens the CEF DevTools in their own separate, ordinarily-rendered
        // native window (not routed through this browser's offscreen texture).
        // A no-op if the browser doesn't exist yet or DevTools are already open
        // for it.
        void ShowDevTools(llCefBrowserHandle handle);

        // Runs script in the browser's main frame. Fire-and-forget - there is
        // no return value; use the existing JS-bridge (window.cefQuery, see
        // llCefBrowserJavaScriptBridge) if the page needs to report a result
        // back.
        void ExecuteJavaScript(llCefBrowserHandle handle, const std::string& code);

        size_t LiveBrowserCount() const;

        // Invokes fn(handle) once for every currently active browser. Use the
        // handle with the accessors above - the public API never hands out a
        // reference to any CEF-facing type.
        void ForEachBrowser(const std::function<void(llCefBrowserHandle)>& fn);

        // Call once per frame, alongside llCefBrowserLib::DoMessageLoopWork().
        // Detects and recovers browsers whose most recent resize request never
        // got a confirming repaint from CEF within a timeout, and, with
        // externalBeginFrameEnabled on, keeps each visible browser's begin-frame
        // loop running (see RequestRepaint()).
        void Tick();

    private:
        class Impl;
        std::unique_ptr<Impl> mImpl;
};
