/**
 *
 * @file llCefBrowser.h
 * @brief Per-browser CEF client/handler implementation backing one llCefBrowserManager handle.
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
#include "include/cef_client.h"
#include "include/cef_context_menu_handler.h"
#include "llCefBrowserHandle.h"
#include "llCefBrowserPixelBuffer.h"
#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

class llCefBrowserManagerImpl;

// One CEF offscreen browser. Owned exclusively via CefRefPtr (never mix
// unique_ptr with IMPLEMENT_REFCOUNTING types) and referenced from the
// outside world only through its llCefBrowserHandle.
class llCefBrowser : public CefClient,
    public CefRenderHandler,
    public CefLifeSpanHandler,
    public CefRequestHandler,
    public CefDisplayHandler,
    public CefLoadHandler,
    public CefDialogHandler,
    public CefJSDialogHandler,
    public CefDownloadHandler,
    public CefContextMenuHandler,
    public CefAudioHandler {
    public:
        // initialUrl is deliberately NOT passed to CefBrowserHost::CreateBrowser()
        // itself -- see OnAfterCreated()'s own comment for why; loaded as a
        // follow-up LoadURL() instead, once the real CefBrowser exists.
        llCefBrowser(llCefBrowserHandle handle, int width, int height, llCefBrowserManagerImpl* manager,
                     std::string initialUrl, bool isUI);

        // Opaque per-browser scratch storage for whatever the app wants to find
        // again given just a handle - see llCefBrowserManager::SetUserData.
        // Plain field: written once from the app/GL thread at creation time,
        // read from the same thread during rendering, so no synchronization is
        // required in the intended single-threaded-message-loop usage. Not
        // owned by this class - nothing here frees it.
        void* userData = nullptr;

        // --- CefClient ---
        CefRefPtr<CefRenderHandler> GetRenderHandler() override {
            return this;
        }
        CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override {
            return this;
        }
        CefRefPtr<CefRequestHandler> GetRequestHandler() override {
            return this;
        }
        CefRefPtr<CefDisplayHandler> GetDisplayHandler() override {
            return this;
        }
        CefRefPtr<CefLoadHandler> GetLoadHandler() override {
            return this;
        }
        CefRefPtr<CefDialogHandler> GetDialogHandler() override {
            return this;
        }
        CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override {
            return this;
        }
        CefRefPtr<CefDownloadHandler> GetDownloadHandler() override {
            return this;
        }
        CefRefPtr<CefAudioHandler> GetAudioHandler() override {
            return this;
        }
        CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override {
            return this;
        }
        bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                      CefProcessId sourceProcess,
                                      CefRefPtr<CefProcessMessage> message) override;

        // --- CefContextMenuHandler ---
        //
        // FIX (2026-11-16): unimplemented until now, which left CEF's own
        // default native context menu in play on every right-click, on top of
        // the Viewer's own complete, working custom menu (menu_media_ctrl.xml,
        // wired through gEditMenuHandler -- see that file and
        // LLMediaCtrl::handleRightMouseDown()'s own comment). For a windowless/
        // OSR browser with no real backing NSWindow at all, CEF's attempt to
        // show its own native menu on macOS specifically crashed the entire
        // producer process outright: `-[NSApplication isHandlingSendEvent]:
        // unrecognized selector sent to instance ...`, an NSInvalidArgument
        // exception inside AppKit's own context-menu/event-reentrancy
        // tracking, consistent with a known class of CEF-on-macOS-OSR issue
        // where NSMenu's modal tracking loop assumes a real window-backed app
        // structure that a windowless browser doesn't have. Confirmed QA repro
        // (right-click -> Copy on a web page, e.g. join.secondlife.com): the
        // whole producer terminated and relaunched fresh, which is what
        // actually produced the "page refreshed, typed text gone" symptom --
        // not one page reloading, the entire producer restarting and every
        // slot reconnecting from scratch. Clearing the model here suppresses
        // CEF's own native menu entirely, leaving the Viewer's own custom one
        // (which already works, including Cut/Copy/Paste) as the only menu
        // shown, on every platform.
        void OnBeforeContextMenu(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                  CefRefPtr<CefContextMenuParams> params,
                                  CefRefPtr<CefMenuModel> model) override {
            model->Clear();
        }

        // --- CefRenderHandler ---
        void GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
        bool GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& screen_info) override;

        // DIAGNOSTIC (2026-11-12): both left at CEF's own default (unimplemented,
        // returns false) until now -- investigating the Google Maps POI hit-test
        // bug under external_begin_frame_enabled. GetRootScreenRect() returning
        // false already falls back to GetViewRect() per CEF's own doc comment, so
        // implementing it explicitly shouldn't change anything; GetScreenPoint()
        // returning false provides no view-to-screen translation at all, which --
        // for a windowless/OSR browser with no real OS window -- may leave some
        // downstream Viz/compositor hit-test-region code consuming an
        // uninitialized or default screenX/screenY for GPU-composited content
        // (e.g. a WebGL canvas) specifically, rather than failing gracefully, the
        // way it evidently does for plain DOM elements. Implemented here as a
        // trivial passthrough -- screen space treated as identical to view space,
        // the standard convention for a headless/embedded OSR browser with no
        // real screen position at all.
        bool GetRootScreenRect(CefRefPtr<CefBrowser> browser, CefRect& rect) override;
        bool GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY,
                             int& screenX, int& screenY) override;
        void OnPaint(CefRefPtr<CefBrowser> browser,
                     PaintElementType type,
                     const RectList& dirtyRects,
                     const void* buffer,
                     int width, int height) override;

        // Popup layer (<select> dropdowns, autocomplete, date pickers, etc.) -
        // CEF paints these as a separate PET_POPUP surface rather than folding
        // them into the main PET_VIEW frame. Composited directly into the same
        // BGRA32 buffer CopyLatestFrame() hands out, so from the outside a
        // browser with an open dropdown looks exactly like a normal windowed
        // one - no separate popup texture/rect in the public API.
        void OnPopupShow(CefRefPtr<CefBrowser> browser, bool show) override;
        void OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect) override;

        // HTML5 drag-and-drop (a draggable element, or the page's own built-in
        // image/text-selection drag) - windowless rendering has no native OS drag
        // loop for CEF to run, so these two plus the DragTarget*/DragSource* calls
        // from SendMouseMoveEvent/SendMouseClickEvent below are what stand in for
        // it. Without StartDragging returning true here, CEF aborts the drag the
        // instant it starts (see its own doc comment) regardless of what mouse
        // events follow - ordinary click-drag (scrollbars, text selection, via
        // mHeldMouseButtons) is unaffected either way, since that never goes
        // through this CEF subsystem at all.
        bool StartDragging(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDragData> drag_data,
                           DragOperationsMask allowed_ops, int x, int y) override;
        void UpdateDragCursor(CefRefPtr<CefBrowser> browser, DragOperation operation) override;

        // --- CefDisplayHandler ---
        // See llCefBrowserManager::SetOnAddressChangeCallback.
        void OnAddressChange(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                             const CefString& url) override;

        // See llCefBrowserManager::SetOnCursorChangedCallback. Return value:
        // false means "CEF may still apply its own default cursor handling" -
        // this callback is purely an observer here, so always false.
        bool OnCursorChange(CefRefPtr<CefBrowser> browser, CefCursorHandle cursor,
                            cef_cursor_type_t type, const CefCursorInfo& customCursorInfo) override;

        // See llCefBrowserManager::SetOnTitleChangeCallback.
        void OnTitleChange(CefRefPtr<CefBrowser> browser, const CefString& title) override;

        // See llCefBrowserManager::SetOnStatusMessageCallback.
        void OnStatusMessage(CefRefPtr<CefBrowser> browser, const CefString& value) override;

        // See llCefBrowserManager::SetOnConsoleMessageCallback. Return value:
        // false means "let the message continue to CEF's own console/log
        // output too" - this observer never suppresses it.
        bool OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level,
                              const CefString& message, const CefString& source, int line) override;

        // See llCefBrowserManager::SetOnTooltipCallback. Return value: false
        // means "let CEF display the tooltip itself" - this observer never
        // suppresses or edits it.
        bool OnTooltip(CefRefPtr<CefBrowser> browser, CefString& text) override;

        // --- CefLoadHandler ---
        // See llCefBrowserManager::SetOnLoadStartCallback. Filtered to the
        // main frame only - see the header comment on that method.
        void OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                         TransitionType transitionType) override;

        // See llCefBrowserManager::SetOnLoadEndCallback. Main frame only.
        void OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                       int httpStatusCode) override;

        // See llCefBrowserManager::SetOnLoadingStateChangeCallback.
        void OnLoadingStateChange(CefRefPtr<CefBrowser> browser, bool isLoading,
                                  bool canGoBack, bool canGoForward) override;

        // See llCefBrowserManager::SetOnLoadErrorCallback. Main frame only.
        void OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                         ErrorCode errorCode, const CefString& errorText,
                         const CefString& failedUrl) override;

        // --- CefAudioHandler ---
        // Raw PCM capture, gated entirely by whether an app callback is actually
        // registered (see SetOnAudioStreamStartedCallback below) -- CEF always asks via
        // GetAudioParameters before it ever calls the other three, so declining there is
        // enough to make the whole feature a true no-op when nothing wants it. Default
        // CefAudioParameters (left untouched when declining) match whatever CEF's own
        // audio pipeline would otherwise use.
        //
        // UI thread. True to allow capture (and optionally override params), false to
        // decline -- declines whenever no app callback is registered, so this costs
        // nothing for any browser that hasn't asked for audio capture.
        bool GetAudioParameters(CefRefPtr<CefBrowser> browser, CefAudioParameters& params) override;

        // Browser's own dedicated audio-capture thread, NOT the UI thread -- unlike
        // every handler above. May fire more than once per browser's lifetime (e.g.
        // after a navigation restarts capture); OnAudioStreamStopped always follows.
        void OnAudioStreamStarted(CefRefPtr<CefBrowser> browser, const CefAudioParameters& params,
                                   int channels) override;

        // Same audio-capture thread as OnAudioStreamStarted. `data` is planar (one
        // pointer per channel); `frames` is the per-channel frame count, not a total
        // sample count.
        void OnAudioStreamPacket(CefRefPtr<CefBrowser> browser, const float** data,
                                  int frames, int64_t pts) override;

        // UI thread.
        void OnAudioStreamStopped(CefRefPtr<CefBrowser> browser) override;

        // UI thread during setup, the audio-capture thread during capture -- CEF stops
        // the stream immediately after either way. Forwarded to the app callback for
        // logging only (see SetOnAudioStreamErrorCallback) -- not forwarded over the
        // wire protocol itself (see cefshm_protocol.h's own kAudioStreamStopped comment).
        void OnAudioStreamError(CefRefPtr<CefBrowser> browser, const CefString& message) override;

        // --- CefDialogHandler ---
        // See llCefBrowserManager::SetOnFileDialogCallback. Return value: true
        // means "we're handling this ourselves" (always the case once an app
        // callback is registered - see RespondToFileDialog); false lets CEF
        // show its own default native dialog instead.
        bool OnFileDialog(CefRefPtr<CefBrowser> browser, FileDialogMode mode,
                          const CefString& title, const CefString& defaultFilePath,
                          const std::vector<CefString>& acceptFilters,
                          const std::vector<CefString>& acceptExtensions,
                          const std::vector<CefString>& acceptDescriptions,
                          CefRefPtr<CefFileDialogCallback> callback) override;

        // --- CefDownloadHandler ---
        // A download's default handling (with no CefDownloadHandler at all) is to
        // silently cancel it for an Alloy-style browser -- windowless/OSR apps always
        // are Alloy-style, so without this override every download (e.g. a page's
        // <a download> blob-click) would just vanish with no callback and no error.
        // Instead, always route it through the exact same OnFileDialog/
        // SetOnFileDialogCallback flow used for genuine file dialogs (matching
        // Dullahan's own approach, a known-working reference for this): asking CEF to
        // show its file-dialog flow for this download, in FILE_DIALOG_SAVE mode, is
        // what makes CEF call OnFileDialog just below.
        bool OnBeforeDownload(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> downloadItem,
                              const CefString& suggestedName,
                              CefRefPtr<CefBeforeDownloadCallback> callback) override;

        // See llCefBrowserManager::SetOnDownloadUpdatedCallback. Reports state
        // changes only (tracked per download id in mDownloads), not every
        // progress update CEF sends.
        void OnDownloadUpdated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> downloadItem,
                               CefRefPtr<CefDownloadItemCallback> callback) override;

        // --- CefJSDialogHandler ---
        // See llCefBrowserManager::SetOnJSDialogCallback. Unlike OnFileDialog,
        // this never takes over rendering a custom dialog - always returns
        // false (use CEF's own default dialog implementation), with
        // suppressMessage as the only lever the app gets to pull.
        bool OnJSDialog(CefRefPtr<CefBrowser> browser, const CefString& originUrl,
                        JSDialogType dialogType, const CefString& messageText,
                        const CefString& defaultPromptText, CefRefPtr<CefJSDialogCallback> callback,
                        bool& suppressMessage) override;

        // See llCefBrowserManager::SetOnBeforeUnloadCallback.
        bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser> browser, const CefString& messageText,
                                  bool isReload, CefRefPtr<CefJSDialogCallback> callback) override;

        // --- CefLifeSpanHandler ---
        void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
        void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;

        // See llCefBrowserManager::SetOnOpenPopupCallback. Always returns
        // true (cancel) - this library never lets CEF create the popup
        // browser itself, since a windowless/OSR host has nowhere sensible
        // to put one.
        bool OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                           int popup_id, const CefString& target_url,
                           const CefString& target_frame_name,
                           CefLifeSpanHandler::WindowOpenDisposition target_disposition, bool user_gesture,
                           const CefPopupFeatures& popupFeatures, CefWindowInfo& windowInfo,
                           CefRefPtr<CefClient>& client, CefBrowserSettings& settings,
                           CefRefPtr<CefDictionaryValue>& extra_info,
                           bool* no_javascript_access) override;

        // --- CefRequestHandler ---
        // A crashed or killed renderer leaves a windowless browser showing its
        // last frame forever (there is no sad-tab page in OSR mode, and nothing
        // else restarts the renderer). Reloads the page after a short delay
        // instead, waiting longer each time if it keeps crashing - see
        // ReloadAfterRendererCrash(). Also cancels the message router's pending
        // queries for the browser and fires
        // llCefBrowserManager::SetOnRenderProcessTerminatedCallback.
        void OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status,
                                       int error_code, const CefString& error_string) override;

        // Called from the delayed task OnRenderProcessTerminated() posts.
        // Public for the same reason as TriggerBeginFrame().
        void ReloadAfterRendererCrash();

        // Lets the message router cancel any pending JS queries for a frame
        // that's navigating away, and - see
        // llCefBrowserManager::SetOnCustomSchemeURLCallback - intercepts
        // navigation to a small, hardcoded set of recognized non-http(s) URL
        // schemes (e.g. "secondlife://"), firing that callback and returning
        // true (stop following the link) instead of letting CEF attempt to
        // load it. Every other main-frame navigation is reported through
        // llCefBrowserManager::SetOnBeforeBrowseCallback and allowed.
        bool OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                            CefRefPtr<CefRequest> request, bool userGesture,
                            bool isRedirect) override;

        // See llCefBrowserManager::SetOnAuthRequestCallback. Unlike every
        // other override in this class, CEF calls this one on its own IO
        // thread rather than the UI thread. Resolved asynchronously, same
        // shape as OnFileDialog/mPendingFileDialogs below -- the app needs a
        // real human to type credentials, which can't happen inline on CEF's
        // IO thread, so the CefAuthCallback is held in mPendingAuthRequests
        // until a later RespondToAuthRequest() call (from the app's own
        // thread) resolves it. The app's callback itself is posted to the UI
        // thread rather than called here - see the definition.
        bool GetAuthCredentials(CefRefPtr<CefBrowser> browser, const CefString& originUrl,
                                bool isProxy, const CefString& host, int port,
                                const CefString& realm, const CefString& scheme,
                                CefRefPtr<CefAuthCallback> callback) override;

        // Invoked on the UI thread by the task GetAuthCredentials() posts: calls
        // the app's auth-request callback, or cancels the request if the browser
        // has been closed or the callback unregistered in the meantime. Public
        // for the same reason as TriggerBeginFrame().
        void DispatchAuthRequest(int64_t requestId, const std::string& originUrl, const std::string& host,
                                 int port, const std::string& realm, const std::string& scheme, bool isProxy);

        // See llCefBrowserManager::RespondToAuthRequest.
        void RespondToAuthRequest(int64_t requestId, bool proceed, const std::string& username,
                                   const std::string& password);

        llCefBrowserHandle GetHandle() const {
            return mHandle;
        }

        void SetSize(int w, int h, bool clearImmediately = false);

        // Requests a new compositor frame right now via CefBrowserHost::Invalidate(),
        // rather than waiting for CEF's own windowless_frame_rate-driven internal timer
        // to eventually get around to one. A no-op if the browser hasn't been created
        // yet.
        //
        // An earlier SendExternalBeginFrame()-based version of this same idea (requires
        // CefWindowInfo::external_begin_frame_enabled = true) was found (the Google Maps
        // POI click/hover investigation, 2026-11-09) to break DOM hit-testing/click on
        // WebGL canvas content, and three different calling-pattern fixes to it
        // (unrestricted, a flat rate cap, an OnPaint-acknowledgment gate) all failed to
        // fix that bug, arguing it's tied to the mode being enabled at all. Invalidate()
        // is documented by CEF as a general windowless-rendering repaint-request
        // mechanism with no stated dependency on external-begin-frame mode at all (see
        // cef_browser.h's own doc comments for both methods), and is now the default --
        // confirmed to fix the Maps click/hover bug via live testing.
        //
        // Both mechanisms are still available, as an explicit, named toggle
        // (llCefBrowserLibInitOptions::externalBeginFrameEnabled, see its own comment)
        // rather than one being deleted outright -- this method calls whichever one
        // that option selects, so the two can still be A/B tested with everything else
        // (this rate limit, this call site) held identical. See
        // llCefBrowserManagerImpl::CreateBrowser()'s external_begin_frame_enabled
        // comment for the full history before flipping that option back to true.
        //
        // Internally rate-limited to a flat 60fps regardless of how often this is
        // called, same reasoning as before: llCefBrowserManagerImpl::Tick() already
        // calls this unconditionally every main-loop tick as a mandatory safety net
        // (callers have historically forgotten to call it themselves), and a caller may
        // also call it explicitly right after processing input for lower latency --
        // between the two, real-world call rates have been measured as high as
        // ~1000/sec on a tight producer loop, far faster than any real display's vsync.
        // Pacing centrally here means neither caller -- nor Tick()'s own unconditional
        // call -- can flood it, without needing every call site to replicate its own
        // pacing correctly.
        void RequestRepaint();

        // See llCefBrowserManager::SetRepaintRate(). Restarts a running begin-frame
        // loop at the new rate right away, so a raised rate takes effect at once
        // rather than after one more interval at the old one.
        void SetRepaintRate(int fps);

        // See llCefBrowserManager::SetHidden(). Passed to CefBrowserHost::WasHidden()
        // only when the state actually changes. While hidden, RequestRepaint() does
        // nothing and a running begin-frame loop stops at its next turn; unhiding
        // asks for a repaint straight away (and restarts the loop). Remembered if the
        // CefBrowser doesn't exist yet and applied in OnAfterCreated().
        void SetHidden(bool hidden);

        // Mirrors cefclient's OsrRenderHandlerWin::TriggerBeginFrame() (see
        // that method's own comment in llCefBrowser.cpp for the real reason
        // this exists), except that frames are scheduled against a fixed
        // timeline (mNextBeginFrameTime). delayUs is in the same units
        // cefclient uses (microseconds), to directly test whether CEF-task-queue-scheduled
        // timing (vs. an external caller polling wall-clock time) is itself
        // the thing that makes SendExternalBeginFrame()-driven hit-testing
        // work correctly in cefclient's own OSR+EBF sample but not here.
        // Public (like CheckResizeWatchdog()) rather than private+friend,
        // matching this class's existing pattern for internal-only methods
        // meant to be called from this same .cpp's own CefTask helpers
        // (BeginFrameTimerTask here) -- llCefBrowser.h is itself an internal
        // header, not part of this library's external API surface.
        // generation: mBeginFrameGeneration when the loop was started -- a loop
        // superseded by SetRepaintRate() restarting it stops at its next turn.
        void TriggerBeginFrame(double delayUs, unsigned int generation);

        int GetWidth() const {
            return mWidth;
        }
        int GetHeight() const {
            return mHeight;
        }

        // Closes the browser now if it already exists, otherwise remembers the
        // request so OnAfterCreated closes it the moment CEF hands over the
        // CefBrowser instance. Without this, destroying a browser during its
        // async creation window silently drops the close and leaks a live,
        // orphaned CEF browser that nothing ever tells to shut down.
        void RequestClose();

        // Call periodically (e.g. once per frame, for every live browser) to
        // recover from CEF occasionally never delivering the follow-up repaint
        // for a requested resize - observed happening to roughly one browser
        // out of several resized on the same tick. If the size last requested
        // via SetSize hasn't been confirmed by a matching-size OnPaint within
        // the timeout, this re-issues the resize request.
        void CheckResizeWatchdog();

        // Pulls the newest frame if one has arrived since the last call - see
        // llCefBrowserManager::CopyLatestFrame for what dirty reports.
        bool CopyLatestFrame(std::vector<uint8_t>& dst, int& w, int& h, llCefRect* dirty) {
            return mPixels.CopyLatest(dst, w, h, dirty);
        }

        // Navigation transport controls - see llCefBrowserManager's methods
        // of the same name. All false/no-op if the underlying CefBrowser
        // doesn't exist yet (async creation still in flight).
        bool CanGoBack() const {
            return mCefBrowser && mCefBrowser->CanGoBack();
        }
        void GoBack() {
            if (mCefBrowser) {
                mCefBrowser->GoBack();
            }
        }
        bool CanGoForward() const {
            return mCefBrowser && mCefBrowser->CanGoForward();
        }
        void GoForward() {
            if (mCefBrowser) {
                mCefBrowser->GoForward();
            }
        }
        bool IsLoading() const {
            return mCefBrowser && mCefBrowser->IsLoading();
        }

        void Reload(bool ignoreCache) {
            if (! mCefBrowser) {
                return;
            }
            if (ignoreCache) {
                mCefBrowser->ReloadIgnoreCache();
            }
            else {
                mCefBrowser->Reload();
            }
        }

        void StopLoad() {
            if (mCefBrowser) {
                mCefBrowser->StopLoad();
            }
        }

        void Navigate(const std::string& url) {
            if (! mCefBrowser) {
                return;
            }
            CefRefPtr<CefFrame> frame = mCefBrowser->GetMainFrame();
            if (frame) {
                frame->LoadURL(url);
            }
        }

        // Edit commands - see llCefBrowserManager's methods of the same name.
        // Applied to the currently focused frame rather than the main frame,
        // since that's where an editable field actually is if it lives
        // inside an iframe.
        void Undo() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Undo();
            }
        }
        void Redo() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Redo();
            }
        }
        void Copy() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Copy();
            }
        }
        void Cut() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Cut();
            }
        }
        void Paste() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Paste();
            }
        }
        void Delete() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->Delete();
            }
        }
        void SelectAll() {
            if (CefRefPtr<CefFrame> f = FocusedFrame()) {
                f->SelectAll();
            }
        }

        // See llCefBrowserManager::SetRenderScale.
        void SetRenderScale(float scale);

        // See llCefBrowserManager::SetPageZoom.
        void SetPageZoom(float zoomLevel) {
            mRequestedPageZoom = std::clamp(zoomLevel, 0.25f, 4.0f);
            ApplyPageZoom();
        }

        // See llCefBrowserManager::SetOnPageChangedCallback.
        void SetOnPageChangedCallback(std::function<void()> callback) {
            mOnPageChanged = std::move(callback);
        }

        // See llCefBrowserManager::SetOnCursorChangedCallback.
        void SetOnCursorChangedCallback(std::function<void(llCefCursorType)> callback) {
            mOnCursorChanged = std::move(callback);
        }

        // See llCefBrowserManager::SetOnAddressChangeCallback.
        void SetOnAddressChangeCallback(std::function<void(const std::string&)> callback) {
            mOnAddressChange = std::move(callback);
        }

        // See llCefBrowserManager::SetOnTitleChangeCallback.
        void SetOnTitleChangeCallback(std::function<void(const std::string&)> callback) {
            mOnTitleChange = std::move(callback);
        }

        // See llCefBrowserManager::SetOnStatusMessageCallback.
        void SetOnStatusMessageCallback(std::function<void(const std::string&)> callback) {
            mOnStatusMessage = std::move(callback);
        }

        // See llCefBrowserManager::SetOnConsoleMessageCallback.
        void SetOnConsoleMessageCallback(std::function<void(const std::string&, const std::string&, int)> callback) {
            mOnConsoleMessage = std::move(callback);
        }

        // See llCefBrowserManager::SetOnTooltipCallback.
        void SetOnTooltipCallback(std::function<void(const std::string&)> callback) {
            mOnTooltip = std::move(callback);
        }

        // See llCefBrowserManager::SetOnLoadStartCallback.
        void SetOnLoadStartCallback(std::function<void()> callback) {
            mOnLoadStart = std::move(callback);
        }

        // See llCefBrowserManager::SetOnLoadEndCallback.
        void SetOnLoadEndCallback(std::function<void(int)> callback) {
            mOnLoadEnd = std::move(callback);
        }

        // See llCefBrowserManager::SetOnLoadingStateChangeCallback.
        void SetOnLoadingStateChangeCallback(std::function<void(bool, bool, bool)> callback) {
            mOnLoadingStateChange = std::move(callback);
        }

        // See llCefBrowserManager::SetOnLoadErrorCallback.
        void SetOnLoadErrorCallback(std::function<void(int, const std::string&, const std::string&)> callback) {
            mOnLoadError = std::move(callback);
        }

        // See llCefBrowserManager::SetOnQueryCallback.
        void SetOnQueryCallback(std::function<void(const std::string&)> callback) {
            mOnQuery = std::move(callback);
        }

        // Called by llCefBrowserLib's JS bridge router (JsBridgeRouterHandler::
        // OnQuery in llCefBrowserLib.cpp) when a window.cefQuery(...) request
        // arrives for this browser - public, unlike the rest of this class's
        // notify points, because it's fired from outside llCefBrowser itself
        // rather than from one of this class's own CEF handler overrides.
        void NotifyOnQuery(const std::string& request) {
            if (mOnQuery) {
                mOnQuery(request);
            }
        }

        // See llCefBrowserManager::SetOnFileDialogCallback.
        void SetOnFileDialogCallback(std::function<void(int64_t, llCefFileDialogMode, const std::string&, const std::string&, const std::vector<std::string>&)> callback) {
            mOnFileDialog = std::move(callback);
        }

        // See llCefBrowserManager::RespondToFileDialog.
        void RespondToFileDialog(int64_t dialogId, const std::vector<std::string>& filePaths);

        // See llCefBrowserManager::SetOnAuthRequestCallback. Locked, unlike
        // every other setter here - GetAuthCredentials reads mOnAuthRequest
        // from CEF's IO thread while this can be called from the UI thread
        // at any time, an unsynchronized std::function read/write race
        // every other callback (UI-thread-only on both ends) doesn't have.
        // Notify-only (no out-params, no return value) -- see
        // GetAuthCredentials' own comment: resolution happens later, via
        // RespondToAuthRequest, not inline from this call.
        void SetOnAuthRequestCallback(std::function<void(int64_t, const std::string&, const std::string&, int, const std::string&, const std::string&, bool)> callback) {
            std::lock_guard<std::mutex> lock(mOnAuthRequestMutex);
            mOnAuthRequest = std::move(callback);
        }

        // See llCefBrowserManager::SetOnCustomSchemeURLCallback.
        void SetOnCustomSchemeURLCallback(std::function<void(const std::string&, bool, bool)> callback) {
            mOnCustomSchemeURL = std::move(callback);
        }

        // See llCefBrowserManager::SetOnOpenPopupCallback.
        void SetOnOpenPopupCallback(std::function<void(const std::string&, const std::string&)> callback) {
            mOnOpenPopup = std::move(callback);
        }

        // See llCefBrowserManager::SetOnAudioStreamStartedCallback. Locked, same reason
        // as SetOnAuthRequestCallback above -- OnAudioStreamStarted/Packet/Error fire on
        // CEF's own audio-capture thread, not the UI thread this setter (and
        // GetAudioParameters, which reads whether ANY of these three is set to decide
        // whether to capture at all) run on.
        void SetOnAudioStreamStartedCallback(std::function<void(int, int, int)> callback) {
            std::lock_guard<std::mutex> lock(mOnAudioMutex);
            mOnAudioStreamStarted = std::move(callback);
        }

        void SetOnAudioStreamPacketCallback(std::function<void(const float* const*, int, int64_t, int)> callback) {
            std::lock_guard<std::mutex> lock(mOnAudioMutex);
            mOnAudioStreamPacket = std::move(callback);
        }

        void SetOnAudioStreamStoppedCallback(std::function<void()> callback) {
            std::lock_guard<std::mutex> lock(mOnAudioMutex);
            mOnAudioStreamStopped = std::move(callback);
        }

        // Not forwarded over the wire protocol (see cefshm_protocol.h's own comment on
        // kAudioStreamStopped) -- exists purely so the app can log it, e.g.
        // llcefproducer.cpp's own log_error().
        void SetOnAudioStreamErrorCallback(std::function<void(const std::string&)> callback) {
            std::lock_guard<std::mutex> lock(mOnAudioMutex);
            mOnAudioStreamError = std::move(callback);
        }

        // See llCefBrowserManager::SetOnPageSourceRetrievedCallback.
        void SetOnPageSourceRetrievedCallback(std::function<void(const std::string&)> callback, size_t maxBytes) {
            mOnPageSourceRetrieved = std::move(callback);
            mMaxSourceBytes = maxBytes;
        }

        // See llCefBrowserManager::SetOnJSDialogCallback.
        void SetOnJSDialogCallback(std::function<bool(const std::string&, llCefJSDialogType, const std::string&, const std::string&)> callback) {
            mOnJSDialog = std::move(callback);
        }

        // See llCefBrowserManager::SetOnBeforeUnloadCallback.
        void SetOnBeforeUnloadCallback(std::function<bool(const std::string&, bool)> callback) {
            mOnBeforeUnload = std::move(callback);
        }

        // See llCefBrowserManager::SetOnDownloadUpdatedCallback.
        void SetOnDownloadUpdatedCallback(std::function<void(const std::string&, llCefDownloadState)> callback) {
            mOnDownloadUpdated = std::move(callback);
        }

        // See llCefBrowserManager::SetOnBeforeBrowseCallback.
        void SetOnBeforeBrowseCallback(std::function<void(const std::string&, bool, bool)> callback) {
            mOnBeforeBrowse = std::move(callback);
        }

        // See llCefBrowserManager::SetOnRenderProcessTerminatedCallback.
        void SetOnRenderProcessTerminatedCallback(std::function<void(int, int)> callback) {
            mOnRenderProcessTerminated = std::move(callback);
        }

        // No-ops if the underlying CefBrowser doesn't exist yet (async creation
        // still in flight) - same "silently drop until ready" convention as the
        // rest of this class's setters.
        void SendMouseClickEvent(int x, int y, llCefMouseButton button, bool mouseUp, int clickCount);
        void SendMouseMoveEvent(int x, int y, bool mouseLeave);
        void SendMouseWheelEvent(int x, int y, int deltaY);

        // See llCefBrowserManager::SendKeyEvent's own comment for the field meanings.
        void SendKeyEvent(llCefKeyEventType type, uint32_t modifiers, int windows_key_code,
                          int native_key_code, uint32_t character, uint32_t unmodified_character,
                          bool is_system_key);

        void SetFocus(bool focus);

        // Binary mute/unmute of this browser's audio output -- see
        // CefBrowserHost::SetAudioMuted()'s own doc comment. There is no
        // continuous volume level in CEF's public API (audio mixing happens
        // inside Chromium's own audio service, not exposed as a per-browser
        // gain multiplier), so this is on/off only.
        void SetAudioMuted(bool mute);

        void ShowDevTools();
        void ExecuteJavaScript(const std::string& code);

    private:
        llCefBrowserHandle mHandle;
        llCefBrowserManagerImpl* mManager;  // non-owning; outlives every llCefBrowser
        CefRefPtr<CefBrowser> mCefBrowser;
        llCefBrowserPixelBuffer mPixels;
        int mWidth;
        int mHeight;

        // See SetRenderScale/GetScreenInfo -- CEF's own device_scale_factor,
        // distinct from mWidth/mHeight (the CSS/DIP viewport the page itself
        // measures, which this never touches) and from mRequestedPageZoom
        // (the page's own content zoom). 1.0 is the default (one CEF pixel
        // per DIP); below 1.0 asks CEF to actually rasterize fewer physical
        // pixels for the same unchanged DIP viewport.
        float mRenderScale = 1.0f;

        // Set once at construction from llCefBrowserManager::CreateBrowser's own isUI
        // param - true for a 2D UI floater (web_content, search, profile, etc.), false
        // for media on a prim. OnBeforePopup uses this to decide whether a popup click
        // has somewhere sensible to go (a new UI floater, or the system browser - see
        // mOnOpenPopup) or should just navigate in place (prim media has no concept of
        // a second "tab" to put it in).
        const bool mIsUI;

        bool mCloseRequested = false;

        // Renderer crash recovery - see OnRenderProcessTerminated(). The delay
        // doubles with each crash that follows the previous one within
        // kRendererCrashResetSeconds, up to kRendererCrashMaxDelaySeconds.
        int mRendererCrashCount = 0;
        std::chrono::steady_clock::time_point mLastRendererCrash;
        bool mRendererReloadPending = false;

        // See OnAfterCreated()'s own comment -- loaded there as a follow-up
        // LoadURL(), then cleared so it's a strictly one-shot initial
        // navigation.
        std::string mInitialUrl;

        // Tracks a resize we're still waiting to see confirmed by a
        // matching-size OnPaint. mPendingWidth < 0 means nothing pending.
        int mPendingWidth = -1;
        int mPendingHeight = -1;
        std::chrono::steady_clock::time_point mResizeRequestedAt;

        // Caps how often RequestRepaint() actually reaches CEF -- see that
        // method's own comment for why this has to live here rather than in
        // each caller. Only used when externalBeginFrameEnabled is false
        // (the Invalidate()-based path) -- see mBeginFramePending for the
        // true/SendExternalBeginFrame()-based path's own state instead.
        std::chrono::steady_clock::time_point mLastRepaintRequest;

        // True while TriggerBeginFrame()'s self-rescheduling CefPostDelayedTask
        // loop is running (externalBeginFrameEnabled == true only) -- mirrors
        // cefclient's own begin_frame_pending_ exactly, so RequestRepaint()
        // starting that loop is idempotent the same way cefclient's own
        // Invalidate() is. See TriggerBeginFrame()'s own comment for the full
        // mechanism and why this exists (an A/B-test-only, more faithful
        // replica of cefclient's precisely CEF-task-queue-scheduled timing,
        // instead of an external caller polling elapsed wall-clock time).
        bool mBeginFramePending = false;

        // When the begin-frame loop's next frame is due. Reset (epoch) when the
        // loop starts, so its first frame is sent at once. See TriggerBeginFrame().
        std::chrono::steady_clock::time_point mNextBeginFrameTime;

        // Frames per second RequestRepaint() drives this browser at -- see
        // SetRepaintRate(). kDefaultRepaintFps unless the app lowers it.
        static constexpr int kDefaultRepaintFps = 60;
        int mRepaintFps = kDefaultRepaintFps;

        // Bumped each time SetRepaintRate() restarts the begin-frame loop, so the
        // superseded loop's already-posted task stops instead of running on next to
        // the new one.
        unsigned int mBeginFrameGeneration = 0;

        // See SetHidden(). Browsers start visible.
        bool mHidden = false;

        // Bitmask of CEF EVENTFLAG_*_MOUSE_BUTTON values for buttons currently
        // held down, updated by SendMouseClickEvent and stamped onto every
        // subsequent SendMouseMoveEvent's CefMouseEvent::modifiers. Without
        // this, CEF sees move events with no button reported as down and never
        // recognizes a drag (scrollbar thumb, text selection, slider) - it just
        // sees an ordinary hover move.
        uint32_t mHeldMouseButtons = 0;

        // Set true for the duration of a CEF-recognized HTML5 drag (between
        // StartDragging() and the drop/cancel that ends it) - see StartDragging's
        // own comment. While true, SendMouseMoveEvent/SendMouseClickEvent route
        // through CefBrowserHost's DragTarget*/DragSource* calls instead of their
        // normal Send*MouseEvent ones, per CEF's windowless-drag contract.
        bool mIsDragging = false;
        DragOperationsMask mDragAllowedOps = DRAG_OPERATION_NONE;

        // Last full PET_VIEW frame, kept independently of mPixels - mPixels is
        // a pull-based producer/consumer handoff with no way to peek at what
        // was last written, but compositing the popup back on top after every
        // subsequent PET_VIEW repaint (which replaces the whole frame CEF-side)
        // needs a plain, always-current copy of the raw view content to source
        // from.
        std::vector<uint8_t> mViewBuffer;
        int mViewBufferWidth = 0;
        int mViewBufferHeight = 0;

        // Last PET_POPUP frame and where it belongs, in view coordinates.
        // mPopupX/mPopupY come from OnPopupSize (clamped so the popup's bitmap
        // still lands fully inside the view); mPopupWidth/mPopupHeight are
        // captured from the actual bitmap OnPaint(PET_POPUP) delivers.
        bool mPopupVisible = false;
        std::vector<uint8_t> mPopupBuffer;
        int mPopupX = 0;
        int mPopupY = 0;
        int mPopupWidth = 0;
        int mPopupHeight = 0;

        // Where CompositePopup() last drew the popup (clipped to the view), so
        // the area it leaves when it moves, shrinks or closes is reported as
        // changed too. Empty when no popup is drawn in the last frame written.
        llCefRect mLastPopupRect;

        // Composites mPopupBuffer onto a copy of mViewBuffer at
        // (mPopupX, mPopupY) and writes the result to mPixels. Called after
        // whichever of the two buffers just changed, as long as the popup is
        // currently shown.
        // viewChanged: the part of mViewBuffer that changed since the last
        // frame written (empty for a popup-only update), or nullptr if unknown.
        void CompositePopup(const llCefRect* viewChanged);

        // Null if the underlying CefBrowser doesn't exist yet or there's no
        // currently focused frame - used by the edit commands above.
        CefRefPtr<CefFrame> FocusedFrame() const {
            return mCefBrowser ? mCefBrowser->GetFocusedFrame() : nullptr;
        }

        // Requested zoom, in plain scale-factor units (see SetPageZoom) -
        // kept so it can be reapplied after every navigation, since CEF
        // itself resets zoom on each new page load.
        float mRequestedPageZoom = 1.0f;

        // Converts mRequestedPageZoom to CEF's own logarithmic zoom level and
        // applies it via CefBrowserHost::SetZoomLevel - a no-op if the
        // underlying CefBrowser doesn't exist yet, or if it's already at the
        // requested level. Called both from SetPageZoom() (an explicit
        // request) and OnLoadStart() (CEF's per-navigation reset, undone).
        void ApplyPageZoom();

        // See llCefBrowserManager::SetOnPageChangedCallback. Fired by
        // WriteFrame() - the single point every OnPaint/CompositePopup path
        // funnels through to reach mPixels - so every new-frame source
        // notifies the same way without duplicating the "fire it" logic at
        // each call site.
        std::function<void()> mOnPageChanged;
        // changed: see llCefBrowserPixelBuffer::Write().
        void WriteFrame(const void* buffer, int w, int h, const llCefRect* changed);

        std::function<void(llCefCursorType)> mOnCursorChanged;
        std::function<void(const std::string&)> mOnAddressChange;
        std::function<void(const std::string&)> mOnTitleChange;
        std::function<void(const std::string&)> mOnStatusMessage;
        std::function<void(const std::string&, const std::string&, int)> mOnConsoleMessage;
        std::function<void(const std::string&)> mOnTooltip;
        std::function<void()> mOnLoadStart;
        std::function<void(int)> mOnLoadEnd;
        // See SetOnLoadingStateChangeCallback -- (isLoading, canGoBack, canGoForward).
        std::function<void(bool, bool, bool)> mOnLoadingStateChange;
        std::function<void(int, const std::string&, const std::string&)> mOnLoadError;
        std::function<void(const std::string&)> mOnQuery;

        std::function<void(int64_t, llCefFileDialogMode, const std::string&, const std::string&, const std::vector<std::string>&)> mOnFileDialog;

        // Pending file dialog requests awaiting a RespondToFileDialog() call,
        // keyed by an id generated in OnFileDialog - mirrors the JS bridge's
        // gPendingQueries/RespondToQuery pattern in llCefBrowserLib.cpp, kept
        // here instead since this callback is per-browser rather than
        // process-wide.
        std::unordered_map<int64_t, CefRefPtr<CefFileDialogCallback>> mPendingFileDialogs;
        int64_t mNextFileDialogId = 1;

        // Invoked synchronously from GetAuthCredentials, on CEF's IO thread -
        // unlike every other std::function member here, which are only ever
        // invoked from the UI thread. mOnAuthRequestMutex guards read/write
        // of mOnAuthRequest itself against that cross-thread access; it does
        // not (and cannot, without risking deadlock) hold across the actual
        // app callback invocation.
        std::mutex mOnAuthRequestMutex;
        std::function<void(int64_t, const std::string&, const std::string&, int, const std::string&, const std::string&, bool)> mOnAuthRequest;

        // Pending auth requests awaiting a RespondToAuthRequest() call, keyed
        // by an id generated in GetAuthCredentials -- same shape as
        // mPendingFileDialogs above, but with its own mutex: GetAuthCredentials
        // writes this map from CEF's IO thread, RespondToAuthRequest reads/
        // erases it from whatever thread the app calls it on (the UI thread in
        // every known caller), a genuine cross-thread access mPendingFileDialogs
        // itself never has (both its ends are UI-thread-only).
        std::mutex mPendingAuthRequestsMutex;
        std::unordered_map<int64_t, CefRefPtr<CefAuthCallback>> mPendingAuthRequests;
        int64_t mNextAuthRequestId = 1;

        std::function<void(const std::string&, bool, bool)> mOnCustomSchemeURL;
        std::function<void(const std::string&, const std::string&)> mOnOpenPopup;

        // See mOnAuthRequestMutex above for why these are locked -- same reasoning,
        // same cross-thread shape (CEF's own audio-capture thread vs the UI thread).
        // mAudioChannels is cached from OnAudioStreamStarted purely so
        // OnAudioStreamPacket can hand it to the app callback without that callback
        // needing to separately track per-stream state itself -- read/written only
        // from the audio-capture thread (both calls happen there), so it doesn't need
        // its own lock.
        std::mutex mOnAudioMutex;
        std::function<void(int, int, int)> mOnAudioStreamStarted; // (sampleRate, framesPerBuffer, channels)
        std::function<void(const float* const*, int, int64_t, int)> mOnAudioStreamPacket; // (data, frames, pts, channels)
        std::function<void()> mOnAudioStreamStopped;
        std::function<void(const std::string&)> mOnAudioStreamError;
        int mAudioChannels = 0;

        std::function<void(const std::string&)> mOnPageSourceRetrieved;
        size_t mMaxSourceBytes = 2048;

        std::function<bool(const std::string&, llCefJSDialogType, const std::string&, const std::string&)> mOnJSDialog;
        std::function<bool(const std::string&, bool)> mOnBeforeUnload;
        // (fullPath, state) - see llCefBrowserManager::SetOnDownloadUpdatedCallback.
        std::function<void(const std::string&, llCefDownloadState)> mOnDownloadUpdated;

        // Last state and path reported for each download, keyed by CefDownloadItem::GetId() - see OnDownloadUpdated().
        struct DownloadInfo
        {
            llCefDownloadState state;
            std::string fullPath;
        };
        std::unordered_map<uint32_t, DownloadInfo> mDownloads;
        // (url, userGesture, isRedirect) - see llCefBrowserManager::SetOnBeforeBrowseCallback.
        std::function<void(const std::string&, bool, bool)> mOnBeforeBrowse;
        // (status, errorCode) - see llCefBrowserManager::SetOnRenderProcessTerminatedCallback.
        std::function<void(int, int)> mOnRenderProcessTerminated;

        IMPLEMENT_REFCOUNTING(llCefBrowser);
        DISALLOW_COPY_AND_ASSIGN(llCefBrowser);
};
