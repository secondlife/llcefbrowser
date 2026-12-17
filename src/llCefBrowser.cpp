/**
 *
 * @file llCefBrowser.cpp
 * @brief Implementation of llCefBrowser's CEF client/handler callbacks for a single offscreen browser instance.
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

#include "llCefBrowser.h"
#include "llCefBrowserLibInitOptionsAccess.h"
#include "llCefBrowserManagerImpl.h"
#include "llCefBrowserMessageRouterAccess.h"
#include "include/cef_parser.h"
#include "include/cef_string_visitor.h"
#include "include/cef_task.h"
#include "include/wrapper/cef_helpers.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>

#if defined(WIN32)
#include <windows.h>
#endif

namespace {

    // Plain CefTask instead of a closure helper - the closure-wrapping APIs
    // (base::Bind/BindOnce/OnceClosure) have shifted shape across CEF releases,
    // while the raw CefTask interface has stayed stable for a long time.
    class InvalidateTask : public CefTask {
        public:
            explicit InvalidateTask(CefRefPtr<CefBrowser> browser) : mBrowser(browser) {}

            void Execute() override {
                if (mBrowser && mBrowser->GetHost()) {
                    mBrowser->GetHost()->Invalidate(PET_VIEW);
                }
            }

        private:
            CefRefPtr<CefBrowser> mBrowser;
            IMPLEMENT_REFCOUNTING(InvalidateTask);
    };

    // Runs the app's auth-request callback on the UI thread - see
    // llCefBrowser::GetAuthCredentials() and DispatchAuthRequest().
    class AuthRequestTask : public CefTask {
        public:
            AuthRequestTask(CefRefPtr<llCefBrowser> browser, int64_t requestId, std::string originUrl,
                            std::string host, int port, std::string realm, std::string scheme, bool isProxy)
                : mBrowser(browser), mRequestId(requestId), mOriginUrl(std::move(originUrl)),
                  mHost(std::move(host)), mPort(port), mRealm(std::move(realm)), mScheme(std::move(scheme)),
                  mIsProxy(isProxy) {}

            void Execute() override {
                mBrowser->DispatchAuthRequest(mRequestId, mOriginUrl, mHost, mPort, mRealm, mScheme, mIsProxy);
            }

        private:
            CefRefPtr<llCefBrowser> mBrowser;
            int64_t mRequestId;
            std::string mOriginUrl;
            std::string mHost;
            int mPort;
            std::string mRealm;
            std::string mScheme;
            bool mIsProxy;
            IMPLEMENT_REFCOUNTING(AuthRequestTask);
    };

    // See llCefBrowser::OnRenderProcessTerminated().
    class RendererCrashReloadTask : public CefTask {
        public:
            explicit RendererCrashReloadTask(CefRefPtr<llCefBrowser> browser) : mBrowser(browser) {}

            void Execute() override {
                if (mBrowser) {
                    mBrowser->ReloadAfterRendererCrash();
                }
            }

        private:
            CefRefPtr<llCefBrowser> mBrowser;
            IMPLEMENT_REFCOUNTING(RendererCrashReloadTask);
    };

    constexpr int kRendererCrashFirstDelaySeconds = 2;
    constexpr int kRendererCrashMaxDelaySeconds = 60;
    constexpr int kRendererCrashResetSeconds = 300;

    // See llCefBrowser::TriggerBeginFrame()'s own comment -- reposts itself onto
    // CEF's own UI-thread task queue, mirroring cefclient's own
    // OsrRenderHandlerWin::TriggerBeginFrame() mechanism exactly. Holds a strong
    // CefRefPtr<llCefBrowser> (that class is itself ref-counted) rather than a
    // weak pointer the way cefclient does -- TriggerBeginFrame() already
    // self-terminates the chain via its own mCefBrowser null-check once the
    // browser closes, so there's nothing a weak reference would additionally
    // protect against here.
    class BeginFrameTimerTask : public CefTask {
        public:
            BeginFrameTimerTask(CefRefPtr<llCefBrowser> browser, double delayUs, unsigned int generation)
                : mBrowser(browser), mDelayUs(delayUs), mGeneration(generation) {}

            void Execute() override {
                if (mBrowser) {
                    mBrowser->TriggerBeginFrame(mDelayUs, mGeneration);
                }
            }

        private:
            CefRefPtr<llCefBrowser> mBrowser;
            double mDelayUs;
            unsigned int mGeneration;
            IMPLEMENT_REFCOUNTING(BeginFrameTimerTask);
    };

    // The smallest rectangle covering both a and b; an empty rectangle
    // (width or height <= 0) covers nothing.
    llCefRect UnionRect(const llCefRect& a, const llCefRect& b)
    {
        if (a.width <= 0 || a.height <= 0)
        {
            return b;
        }
        if (b.width <= 0 || b.height <= 0)
        {
            return a;
        }
        const int left = std::min(a.x, b.x);
        const int top = std::min(a.y, b.y);
        const int right = std::max(a.x + a.width, b.x + b.width);
        const int bottom = std::max(a.y + a.height, b.y + b.height);
        return llCefRect{left, top, right - left, bottom - top};
    }

}  // namespace

llCefBrowser::llCefBrowser(llCefBrowserHandle handle, int width, int height, llCefBrowserManagerImpl* manager,
                           std::string initialUrl, bool isUI)
    // Clamped to a minimum of 1: a 0/negative size here would flow straight
    // into mPixels' w*h*4 byte-count calculation and underflow to a huge
    // allocation.
    : mHandle(handle), mManager(manager), mWidth(std::max(width, 1)), mHeight(std::max(height, 1)),
      mIsUI(isUI), mInitialUrl(std::move(initialUrl))
{
    mPixels.Resize(mWidth, mHeight);
}

void llCefBrowser::GetViewRect(CefRefPtr<CefBrowser> browser, CefRect& rect)
{
    CEF_REQUIRE_UI_THREAD();
    rect = CefRect(0, 0, mWidth > 0 ? mWidth : 1, mHeight > 0 ? mHeight : 1);
}

bool llCefBrowser::GetScreenInfo(CefRefPtr<CefBrowser> browser, CefScreenInfo& screen_info)
{
    CEF_REQUIRE_UI_THREAD();
    // Without an explicit value here, CEF falls back to querying the OS's own
    // display DPI for device_scale_factor, which this app has no use for (see
    // mRenderScale's own comment) and which SetSize()/CheckResizeWatchdog()'s
    // mPendingWidth/mPendingHeight math below already accounts for instead -
    // on any machine where the OS's own scale isn't exactly 1.0, falling back
    // to it would make CEF deliver OnPaint buffers at a size that never
    // matches what was asked for, so the resize confirmation is missed and it
    // retries forever - a permanent, visible flicker every 500ms.
    screen_info.device_scale_factor = mRenderScale;
    screen_info.rect = CefRect(0, 0, mWidth > 0 ? mWidth : 1, mHeight > 0 ? mHeight : 1);
    screen_info.available_rect = screen_info.rect;
    return true;
}

// See this method's own declaration in llCefBrowser.h for why.
bool llCefBrowser::GetRootScreenRect(CefRefPtr<CefBrowser> browser, CefRect& rect)
{
    CEF_REQUIRE_UI_THREAD();
    GetViewRect(browser, rect);
    return true;
}

// See this method's own declaration in llCefBrowser.h for why.
bool llCefBrowser::GetScreenPoint(CefRefPtr<CefBrowser> browser, int viewX, int viewY,
                                   int& screenX, int& screenY)
{
    CEF_REQUIRE_UI_THREAD();
    screenX = viewX;
    screenY = viewY;
    return true;
}

void llCefBrowser::OnPaint(CefRefPtr<CefBrowser> browser,
                           PaintElementType type,
                           const RectList& dirtyRects,
                           const void* buffer,
                           int width, int height)
{
    CEF_REQUIRE_UI_THREAD();
    if (type == PET_POPUP)
    {
        if (! mPopupVisible)
        {
            // A popup paint can still arrive after OnPopupShow(false). Keeping
            // it would leave a stale popup in mPopupBuffer, composited onto the
            // page as soon as the next popup is shown and before that popup's
            // own first paint arrives.
            return;
        }

        const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
        const uint8_t* src = static_cast<const uint8_t*>(buffer);
        mPopupBuffer.assign(src, src + bytes);
        mPopupWidth = width;
        mPopupHeight = height;

        if (mPopupVisible && ! mViewBuffer.empty())
        {
            // Only the popup's own area changes - the page under it doesn't.
            const llCefRect nothing;
            CompositePopup(&nothing);
        }
        return;
    }

    // The union of the rectangles CEF repainted, reported through
    // CopyLatestFrame(). An empty list (not expected from CEF) counts as
    // the whole view.
    llCefRect viewChanged;
    for (const CefRect& r : dirtyRects)
    {
        viewChanged = UnionRect(viewChanged, llCefRect{r.x, r.y, r.width, r.height});
    }
    const llCefRect* changed = dirtyRects.empty() ? nullptr : &viewChanged;

    // PET_VIEW: buffer is always the full current frame at width x height,
    // regardless of what dirtyRects reports changed.
    //
    // FIX (2026-11-11): mViewBuffer only needs to stay current while a popup
    // is actually visible -- it exists purely so CompositePopup() has an
    // up-to-date base frame to blit the popup onto. This used to be an
    // unconditional mViewBuffer.assign() on every single call, duplicating
    // WriteFrame()'s own full-frame copy below even when no popup was ever
    // shown (by far the common case). A one-off CEF trace capture identified
    // CefRenderWidgetHostViewOSR::OnPaint as the single largest cost on the
    // browser-process UI thread once several browsers are alive at once
    // (~46% of a 5s window at 9-10 live browsers) -- this redundant copy was
    // roughly doubling that cost for the overwhelmingly common no-popup
    // case. See the Viewer-side investigation notes for the full trace.
    //
    // OnPopupShow(true) seeds mViewBuffer from the last frame written, since
    // it is not kept current while no popup is visible.
    if (mPopupVisible)
    {
        const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
        const uint8_t* src = static_cast<const uint8_t*>(buffer);
        mViewBuffer.assign(src, src + bytes);
        mViewBufferWidth = width;
        mViewBufferHeight = height;

        if (! mPopupBuffer.empty())
        {
            CompositePopup(changed);
        }
        else
        {
            WriteFrame(buffer, width, height, changed);
        }
    }
    else
    {
        WriteFrame(buffer, width, height, changed);
    }

    if (width == mPendingWidth && height == mPendingHeight)
    {
        // The resize we were waiting on has been confirmed - stop the
        // watchdog from retrying it.
        mPendingWidth = -1;
        mPendingHeight = -1;
    }
}

void llCefBrowser::OnPopupShow(CefRefPtr<CefBrowser> browser, bool show)
{
    CEF_REQUIRE_UI_THREAD();
    if (show)
    {
        if (! mPopupVisible)
        {
            // mViewBuffer is only kept current while a popup is visible (see
            // OnPaint()), so whatever it holds now is the page as it was when the
            // previous popup closed - possibly long ago. Seed it with the last frame
            // written instead (popup-free, since no popup was showing), so the
            // popup's first PET_POPUP paint isn't composited onto stale content if
            // no PET_VIEW repaint happens to arrive first.
            if (! mPixels.Peek(mViewBuffer, mViewBufferWidth, mViewBufferHeight))
            {
                mViewBuffer.clear();
                mViewBufferWidth = 0;
                mViewBufferHeight = 0;
            }
        }
        mPopupVisible = true;
        return;
    }

    const bool wasVisible = mPopupVisible;
    mPopupVisible = false;
    mPopupBuffer.clear();
    mPopupWidth = 0;
    mPopupHeight = 0;

    if (wasVisible)
    {
        // The last frame written still has the popup composited into it, and CEF
        // does not reliably repaint the view once a popup closes - on a page with
        // nothing else changing, the closed dropdown stayed on screen until
        // something else repainted. mViewBuffer is the current page without the
        // popup (kept up to date while it was visible), so put that back right
        // away, and ask CEF for a fresh view paint as well (as cefclient does).
        // Only where the popup was drawn differs from the last frame written.
        if (! mViewBuffer.empty())
        {
            WriteFrame(mViewBuffer.data(), mViewBufferWidth, mViewBufferHeight, &mLastPopupRect);
        }
        mLastPopupRect = llCefRect{};
        if (browser)
        {
            browser->GetHost()->Invalidate(PET_VIEW);
        }
    }
}

void llCefBrowser::OnPopupSize(CefRefPtr<CefBrowser> browser, const CefRect& rect)
{
    CEF_REQUIRE_UI_THREAD();
    if (rect.width <= 0 || rect.height <= 0)
    {
        return;
    }

    // CEF reports where the popup would ideally sit, not necessarily a
    // position that keeps it fully inside the view - clamp the origin so
    // the popup stays inside the view (CompositePopup() clips against the
    // view buffer's actual size on top of this). Clamped against the view
    // size, not mViewBufferWidth/mViewBufferHeight: those only track
    // frames painted while a popup is visible, so on a browser's first popup
    // they are still 0 here, which pinned the popup to the view's top-left
    // corner.
    int x = rect.x;
    int y = rect.y;
    if (x < 0)
    {
        x = 0;
    }
    if (y < 0)
    {
        y = 0;
    }
    if (x + rect.width > mWidth)
    {
        x = mWidth - rect.width;
    }
    if (y + rect.height > mHeight)
    {
        y = mHeight - rect.height;
    }
    if (x < 0)
    {
        x = 0;
    }
    if (y < 0)
    {
        y = 0;
    }

    mPopupX = x;
    mPopupY = y;
}

void llCefBrowser::CompositePopup(const llCefRect* viewChanged)
{
    std::vector<uint8_t> composited = mViewBuffer;

    // Clip against the view bounds in case mPopupX/mPopupY (from the last
    // OnPopupSize) and mPopupWidth/mPopupHeight (from the last
    // OnPaint(PET_POPUP)) ever disagree with each other or with the
    // current view size - e.g. a resize landing between the two calls.
    const int copyWidth = std::min(mPopupWidth, mViewBufferWidth - mPopupX);
    const int copyHeight = std::min(mPopupHeight, mViewBufferHeight - mPopupY);

    if (copyWidth > 0 && copyHeight > 0 &&
            static_cast<size_t>(mPopupWidth) * mPopupHeight * 4 <= mPopupBuffer.size())
    {
        for (int row = 0; row < copyHeight; ++row)
        {
            const uint8_t* src = mPopupBuffer.data() + static_cast<size_t>(row) * mPopupWidth * 4;
            uint8_t* dst = composited.data() +
                           (static_cast<size_t>(mPopupY + row) * mViewBufferWidth + mPopupX) * 4;
            std::memcpy(dst, src, static_cast<size_t>(copyWidth) * 4);
        }
    }

    // What changed since the last frame written: whatever the page itself
    // repainted, plus where the popup is now and where it was last drawn (it
    // may have moved or shrunk since).
    const llCefRect popupRect = (copyWidth > 0 && copyHeight > 0) ?
                                llCefRect{mPopupX, mPopupY, copyWidth, copyHeight} : llCefRect{};
    llCefRect changed;
    if (viewChanged)
    {
        changed = UnionRect(UnionRect(*viewChanged, popupRect), mLastPopupRect);
    }
    mLastPopupRect = popupRect;

    WriteFrame(composited.data(), mViewBufferWidth, mViewBufferHeight, viewChanged ? &changed : nullptr);
}

void llCefBrowser::WriteFrame(const void* buffer, int w, int h, const llCefRect* changed)
{
    mPixels.Write(buffer, w, h, changed);
    if (mOnPageChanged)
    {
        mOnPageChanged();
    }
}

bool llCefBrowser::OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
        CefProcessId sourceProcess,
        CefRefPtr<CefProcessMessage> message)
{
    CEF_REQUIRE_UI_THREAD();
    CefRefPtr<CefMessageRouterBrowserSide> router = LLGetSharedMessageRouter();
    if (router && router->OnProcessMessageReceived(browser, frame, sourceProcess, message))
    {
        return true;
    }
    return false;
}

namespace {

    // Hardcoded rather than exposed via the public API - this set rarely
    // changes, so there's no need for callers to be able to register their
    // own schemes.
    bool IsCustomScheme(const std::string& url)
    {
        static const char* kCustomSchemes[] = { "secondlife" };

        CefURLParts parts;
        if (! CefParseURL(url, parts))
        {
            return false;
        }

        const std::string scheme = CefString(&parts.scheme).ToString();
        for (const char* candidate : kCustomSchemes)
        {
            if (scheme == candidate)
            {
                return true;
            }
        }
        return false;
    }

}  // namespace

bool llCefBrowser::OnBeforeBrowse(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                  CefRefPtr<CefRequest> request, bool userGesture,
                                  bool isRedirect)
{
    CEF_REQUIRE_UI_THREAD();
    CefRefPtr<CefMessageRouterBrowserSide> router = LLGetSharedMessageRouter();
    if (router)
    {
        router->OnBeforeBrowse(browser, frame);
    }

    const std::string url = request->GetURL().ToString();
    if (IsCustomScheme(url))
    {
        if (mOnCustomSchemeURL)
        {
            mOnCustomSchemeURL(url, userGesture, isRedirect);
        }
        return true;  // stop CEF from following this link
    }

    // Main-frame navigations of our own browser only (not iframes, not the
    // DevTools browser that shares this client). Notification only - the
    // navigation always goes ahead.
    if (mOnBeforeBrowse && frame && frame->IsMain() && mCefBrowser && browser->IsSame(mCefBrowser))
    {
        mOnBeforeBrowse(url, userGesture, isRedirect);
    }

    return false;  // don't block navigation
}

bool llCefBrowser::OnBeforePopup(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                 int popup_id, const CefString& target_url,
                                 const CefString& target_frame_name,
                                 CefLifeSpanHandler::WindowOpenDisposition target_disposition, bool user_gesture,
                                 const CefPopupFeatures& popupFeatures, CefWindowInfo& windowInfo,
                                 CefRefPtr<CefClient>& client, CefBrowserSettings& settings,
                                 CefRefPtr<CefDictionaryValue>& extra_info,
                                 bool* no_javascript_access)
{
    CEF_REQUIRE_UI_THREAD();

    // We don't support real multi-window/tab popups either way, but what should
    // happen to the click differs by mIsUI:
    //
    // - Prim media has no concept of a second "tab" to put a popup in, so a
    //   target="_blank" link, an arbitrary new named target, or a window.open()
    //   call should just navigate this same browser in place.
    // - UI media (a 2D floater) DOES have somewhere sensible for it to go: the
    //   Viewer's own web_content floater, or the system browser, depending on
    //   the user's "Preferred browser" preference (see LLWeb::loadURL() in
    //   llweb.cpp, which already implements exactly this and predates the
    //   embedded browser entirely - it's the same call the old CEF media
    //   plugin always used). Forward it up via mOnOpenPopup, same as before
    //   this override existed, and let the app decide.
    if (mIsUI)
    {
        if (mOnOpenPopup)
        {
            mOnOpenPopup(target_url.ToString(), target_frame_name.ToString());
        }
    }
    else if (mCefBrowser)
    {
        mCefBrowser->GetMainFrame()->LoadURL(target_url);
    }

    return true;  // cancel the popup either way - never a real new CEF window/tab
}

bool llCefBrowser::StartDragging(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDragData> drag_data,
                                 DragOperationsMask allowed_ops, int x, int y)
{
    CEF_REQUIRE_UI_THREAD();

    if (! mCefBrowser)
    {
        return false;
    }

    mIsDragging = true;
    mDragAllowedOps = allowed_ops;

    CefMouseEvent event;
    event.x = x;
    event.y = y;
    event.modifiers = mHeldMouseButtons;
    mCefBrowser->GetHost()->DragTargetDragEnter(drag_data, event, allowed_ops);

    return true;  // we're handling it - see DragSourceEndedAt/DragSourceSystemDragEnded below
}

void llCefBrowser::UpdateDragCursor(CefRefPtr<CefBrowser> browser, DragOperation operation)
{
    // No drag-specific cursor glyph (copy/move/link) for now - the regular
    // OnCursorChange callback still covers ordinary cursor changes. Not part of
    // the HTML5 drag-and-drop bug this was added for; fine to leave as a no-op
    // until someone actually asks for it.
}

bool llCefBrowser::GetAuthCredentials(CefRefPtr<CefBrowser> browser, const CefString& originUrl,
                                      bool isProxy, const CefString& host, int port,
                                      const CefString& realm, const CefString& scheme,
                                      CefRefPtr<CefAuthCallback> callback)
{
    // Unlike every other override in this class, CEF really does call
    // this one on its own IO thread rather than the UI thread - this
    // assert (matching Dullahan's own GetAuthCredentials, a known-working
    // reference for this exact callback) makes that explicit rather than
    // silently assuming it.
    CEF_REQUIRE_IO_THREAD();

    // Copy under the lock rather than holding it across the call below -
    // mOnAuthRequest can be reassigned from the UI thread at any time (see
    // SetOnAuthRequestCallback), and the app's own callback body is
    // arbitrary code that shouldn't run while this lock is held.
    std::function<void(int64_t, const std::string&, const std::string&, int, const std::string&, const std::string&, bool)> onAuthRequest;
    {
        std::lock_guard<std::mutex> lock(mOnAuthRequestMutex);
        onAuthRequest = mOnAuthRequest;
    }

    if (! onAuthRequest)
    {
        callback->Cancel();
        return false;  // no app handler registered - let CEF show its own dialog
    }

    int64_t requestId;
    {
        // Registered before invoking the app's callback, same reasoning as
        // OnFileDialog's mPendingFileDialogs -- an app that responds inline
        // (calls RespondToAuthRequest before onAuthRequest() returns) needs
        // this entry to already exist to find anything. In practice the app
        // needs a real human to type credentials, so this will virtually
        // always resolve later rather than inline, but the ordering is kept
        // correct for that case regardless.
        std::lock_guard<std::mutex> lock(mPendingAuthRequestsMutex);
        requestId = mNextAuthRequestId++;
        mPendingAuthRequests[requestId] = callback;
    }

    // Posted to the UI thread rather than called here: every other callback
    // runs on the UI thread, and apps rely on that - SLCefProducer's handler
    // sends the request over the same single-writer llshmframe command ring
    // its UI-thread callbacks and main loop write to, and reads a Slot the
    // main loop can free at any time. If the post fails (UI thread already
    // shutting down), cancel rather than leave the request hanging.
    CefRefPtr<llCefBrowser> self(this);
    if (! CefPostTask(TID_UI, new AuthRequestTask(self, requestId, originUrl.ToString(), host.ToString(), port,
                                                  realm.ToString(), scheme.ToString(), isProxy)))
    {
        RespondToAuthRequest(requestId, false, std::string(), std::string());
    }
    return true;  // we're handling this ourselves, resolved later via RespondToAuthRequest
}

void llCefBrowser::DispatchAuthRequest(int64_t requestId, const std::string& originUrl, const std::string& host,
                                       int port, const std::string& realm, const std::string& scheme, bool isProxy)
{
    CEF_REQUIRE_UI_THREAD();

    // The browser may have been closed, or the callback unregistered, while
    // the task was queued - the app may already have forgotten this handle,
    // so cancel the request instead of reporting it.
    std::function<void(int64_t, const std::string&, const std::string&, int, const std::string&, const std::string&, bool)> onAuthRequest;
    {
        std::lock_guard<std::mutex> lock(mOnAuthRequestMutex);
        onAuthRequest = mOnAuthRequest;
    }
    if (! mCefBrowser || mCloseRequested || ! onAuthRequest)
    {
        RespondToAuthRequest(requestId, false, std::string(), std::string());
        return;
    }

    onAuthRequest(requestId, originUrl, host, port, realm, scheme, isProxy);
}

void llCefBrowser::RespondToAuthRequest(int64_t requestId, bool proceed, const std::string& username,
                                        const std::string& password)
{
    CefRefPtr<CefAuthCallback> callback;
    {
        std::lock_guard<std::mutex> lock(mPendingAuthRequestsMutex);
        auto it = mPendingAuthRequests.find(requestId);
        if (it == mPendingAuthRequests.end())
        {
            return;  // unknown, or already responded to
        }
        callback = it->second;
        mPendingAuthRequests.erase(it);
    }

    if (proceed)
    {
        callback->Continue(username, password);
    }
    else
    {
        callback->Cancel();
    }
}

void llCefBrowser::OnRenderProcessTerminated(CefRefPtr<CefBrowser> browser, TerminationStatus status,
                                             int error_code, const CefString& error_string)
{
    CEF_REQUIRE_UI_THREAD();
    if (! mCefBrowser || ! browser->IsSame(mCefBrowser) || mCloseRequested)
    {
        // Not our own browser (the DevTools popup shares this client), or
        // ours is being closed - nothing to report or reload.
        return;
    }

    // Pending JS queries for this browser can never be answered now.
    if (CefRefPtr<CefMessageRouterBrowserSide> router = LLGetSharedMessageRouter())
    {
        router->OnRenderProcessTerminated(browser);
    }

    // Reported for every termination, including one that happens while a
    // reload from an earlier one is still pending.
    if (mOnRenderProcessTerminated)
    {
        mOnRenderProcessTerminated(static_cast<int>(status), error_code);
    }

    if (mRendererReloadPending)
    {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (mRendererCrashCount > 0 && now - mLastRendererCrash > std::chrono::seconds(kRendererCrashResetSeconds))
    {
        mRendererCrashCount = 0;    // stable for a good while since the last one - start over
    }
    mLastRendererCrash = now;

    int delaySeconds = kRendererCrashFirstDelaySeconds;
    for (int i = 0; i < mRendererCrashCount && delaySeconds < kRendererCrashMaxDelaySeconds; ++i)
    {
        delaySeconds *= 2;
    }
    delaySeconds = std::min(delaySeconds, kRendererCrashMaxDelaySeconds);
    ++mRendererCrashCount;

    mRendererReloadPending = true;
    CefRefPtr<llCefBrowser> self(this);
    CefPostDelayedTask(TID_UI, new RendererCrashReloadTask(self), static_cast<int64_t>(delaySeconds) * 1000);
}

void llCefBrowser::ReloadAfterRendererCrash()
{
    CEF_REQUIRE_UI_THREAD();
    mRendererReloadPending = false;
    if (mCefBrowser && ! mCloseRequested)
    {
        mCefBrowser->Reload();
    }
}

void llCefBrowser::OnAfterCreated(CefRefPtr<CefBrowser> browser)
{
    CEF_REQUIRE_UI_THREAD();
    if (mCefBrowser)
    {
        // Not our own browser -- ShowDevTools() reuses this object as the
        // CefClient for its DevTools popup, so CEF calls this a second time
        // for that browser too. The first call (mCefBrowser still null) is
        // always the real one; anything after that must be foreign, and
        // must never touch mCefBrowser/mCloseRequested bookkeeping.
        return;
    }
    mCefBrowser = browser;

    // Windowless/OSR browsers have no real OS window, so CEF has no way to
    // observe visibility itself -- it relies entirely on this explicit
    // signal. Left uncalled, CEF's own occlusion tracking appears to default
    // toward "not visible," independently throttling animation/timer
    // scheduling regardless of the disable-backgrounding-* command-line
    // switches (which target specific known throttling behaviors, not this
    // more fundamental visibility state). Browsers start visible, so this
    // signals visible right away unless the app already called SetHidden(true)
    // while creation was still in flight.
    mCefBrowser->GetHost()->WasHidden(mHidden);

    if (mCloseRequested)
    {
        // A destroy request arrived while creation was still in flight;
        // honor it now instead of leaving this browser running forever.
        mCefBrowser->GetHost()->CloseBrowser(true);
        return;
    }

    if (! mInitialUrl.empty())
    {
        // CreateBrowser() is deliberately called with an empty url (see
        // llCefBrowserManagerImpl::CreateBrowser()) rather than this one --
        // Chromium's NavigationController flags the very first navigation
        // entry a freshly created WebContents gets as an "initial entry"
        // (so a user can't navigate "back" into a pre-content/about:blank
        // state), and that flag isn't cleared by the next real navigation:
        // it REPLACES the still-initial entry instead of appending after
        // it, so CanGoBack() stays false until a second subsequent
        // navigation. Loading the real URL here, as the first navigation
        // against an already-created (and therefore already-"initial"-
        // entried) browser, makes it the first REAL entry instead, so
        // CanGoBack() goes true after just one subsequent navigation, as
        // expected.
        mCefBrowser->GetMainFrame()->LoadURL(mInitialUrl);
        mInitialUrl.clear();
    }
}

void llCefBrowser::RequestClose()
{
    if (mCefBrowser)
    {
        mCefBrowser->GetHost()->CloseBrowser(true);
    }
    else
    {
        mCloseRequested = true;
    }
}

void llCefBrowser::OnBeforeClose(CefRefPtr<CefBrowser> browser)
{
    CEF_REQUIRE_UI_THREAD();
    if (! mCefBrowser || ! browser->IsSame(mCefBrowser))
    {
        // Not our own browser closing (the DevTools popup, or a stray
        // notification after our own browser already closed) -- ignore.
        // Letting this fall through to NotifyBrowserClosed() below would
        // recycle this handle's slot while the real browser is still alive,
        // orphaning it permanently.
        return;
    }
    if (CefRefPtr<CefMessageRouterBrowserSide> router = LLGetSharedMessageRouter())
    {
        router->OnBeforeClose(browser);
    }
    mCefBrowser = nullptr;
    // Phase 2 of destruction: CEF guarantees no further callbacks into this
    // object after OnBeforeClose returns, so it is now safe to recycle the
    // slot and let the CefRefPtr drop to zero.
    mManager->NotifyBrowserClosed(mHandle);
}

namespace {

    CefBrowserHost::MouseButtonType ToCefMouseButton(llCefMouseButton button)
    {
        switch (button)
        {
            case llCefMouseButton::Middle:
                return MBT_MIDDLE;
            case llCefMouseButton::Right:
                return MBT_RIGHT;
            case llCefMouseButton::Left:
            default:
                return MBT_LEFT;
        }
    }

    uint32_t ToCefMouseButtonFlag(llCefMouseButton button)
    {
        switch (button)
        {
            case llCefMouseButton::Middle:
                return EVENTFLAG_MIDDLE_MOUSE_BUTTON;
            case llCefMouseButton::Right:
                return EVENTFLAG_RIGHT_MOUSE_BUTTON;
            case llCefMouseButton::Left:
            default:
                return EVENTFLAG_LEFT_MOUSE_BUTTON;
        }
    }

    // CEF -> ours, the opposite direction from the two mouse-button helpers
    // above: CEF hands us its enum, we translate to the CEF-free public type.
    // Anything not explicitly listed (a newer/older CEF version's addition, or
    // a genuinely custom cursor image) falls through to Custom rather than
    // failing to compile against a different cef_cursor_type_t.
    llCefCursorType ToCursorType(cef_cursor_type_t type)
    {
        switch (type)
        {
            case CT_POINTER:
                return llCefCursorType::Pointer;
            case CT_CROSS:
                return llCefCursorType::Cross;
            case CT_HAND:
                return llCefCursorType::Hand;
            case CT_IBEAM:
                return llCefCursorType::IBeam;
            case CT_WAIT:
                return llCefCursorType::Wait;
            case CT_HELP:
                return llCefCursorType::Help;
            case CT_EASTRESIZE:
                return llCefCursorType::EastResize;
            case CT_NORTHRESIZE:
                return llCefCursorType::NorthResize;
            case CT_NORTHEASTRESIZE:
                return llCefCursorType::NorthEastResize;
            case CT_NORTHWESTRESIZE:
                return llCefCursorType::NorthWestResize;
            case CT_SOUTHRESIZE:
                return llCefCursorType::SouthResize;
            case CT_SOUTHEASTRESIZE:
                return llCefCursorType::SouthEastResize;
            case CT_SOUTHWESTRESIZE:
                return llCefCursorType::SouthWestResize;
            case CT_WESTRESIZE:
                return llCefCursorType::WestResize;
            case CT_NORTHSOUTHRESIZE:
                return llCefCursorType::NorthSouthResize;
            case CT_EASTWESTRESIZE:
                return llCefCursorType::EastWestResize;
            case CT_NORTHEASTSOUTHWESTRESIZE:
                return llCefCursorType::NorthEastSouthWestResize;
            case CT_NORTHWESTSOUTHEASTRESIZE:
                return llCefCursorType::NorthWestSouthEastResize;
            case CT_COLUMNRESIZE:
                return llCefCursorType::ColumnResize;
            case CT_ROWRESIZE:
                return llCefCursorType::RowResize;
            case CT_MIDDLEPANNING:
                return llCefCursorType::MiddlePanning;
            case CT_EASTPANNING:
                return llCefCursorType::EastPanning;
            case CT_NORTHPANNING:
                return llCefCursorType::NorthPanning;
            case CT_NORTHEASTPANNING:
                return llCefCursorType::NorthEastPanning;
            case CT_NORTHWESTPANNING:
                return llCefCursorType::NorthWestPanning;
            case CT_SOUTHPANNING:
                return llCefCursorType::SouthPanning;
            case CT_SOUTHEASTPANNING:
                return llCefCursorType::SouthEastPanning;
            case CT_SOUTHWESTPANNING:
                return llCefCursorType::SouthWestPanning;
            case CT_WESTPANNING:
                return llCefCursorType::WestPanning;
            case CT_MOVE:
                return llCefCursorType::Move;
            case CT_VERTICALTEXT:
                return llCefCursorType::VerticalText;
            case CT_CELL:
                return llCefCursorType::Cell;
            case CT_CONTEXTMENU:
                return llCefCursorType::ContextMenu;
            case CT_ALIAS:
                return llCefCursorType::Alias;
            case CT_PROGRESS:
                return llCefCursorType::Progress;
            case CT_NODROP:
                return llCefCursorType::NoDrop;
            case CT_COPY:
                return llCefCursorType::Copy;
            case CT_NONE:
                return llCefCursorType::None;
            case CT_NOTALLOWED:
                return llCefCursorType::NotAllowed;
            case CT_ZOOMIN:
                return llCefCursorType::ZoomIn;
            case CT_ZOOMOUT:
                return llCefCursorType::ZoomOut;
            case CT_GRAB:
                return llCefCursorType::Grab;
            case CT_GRABBING:
                return llCefCursorType::Grabbing;
            default:
                return llCefCursorType::Custom;
        }
    }

    llCefFileDialogMode ToFileDialogMode(cef_file_dialog_mode_t mode)
    {
        switch (mode)
        {
            case FILE_DIALOG_OPEN_MULTIPLE:
                return llCefFileDialogMode::OpenMultiple;
            case FILE_DIALOG_OPEN_FOLDER:
                return llCefFileDialogMode::OpenFolder;
            case FILE_DIALOG_SAVE:
                return llCefFileDialogMode::Save;
            case FILE_DIALOG_OPEN:
            default:
                return llCefFileDialogMode::Open;
        }
    }

    std::vector<std::string> ToStringVector(const std::vector<CefString>& in)
    {
        std::vector<std::string> out;
        out.reserve(in.size());
        for (const auto& s : in)
        {
            out.push_back(s.ToString());
        }
        return out;
    }

    llCefJSDialogType ToJSDialogType(cef_jsdialog_type_t type)
    {
        switch (type)
        {
            case JSDIALOGTYPE_CONFIRM:
                return llCefJSDialogType::Confirm;
            case JSDIALOGTYPE_PROMPT:
                return llCefJSDialogType::Prompt;
            case JSDIALOGTYPE_ALERT:
            default:
                return llCefJSDialogType::Alert;
        }
    }

}  // namespace

bool llCefBrowser::OnCursorChange(CefRefPtr<CefBrowser> browser, CefCursorHandle cursor,
                                  cef_cursor_type_t type, const CefCursorInfo& customCursorInfo)
{
    CEF_REQUIRE_UI_THREAD();
    if (mOnCursorChanged)
    {
        mOnCursorChanged(ToCursorType(type));
    }
    return false;
}

void llCefBrowser::OnAddressChange(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                   const CefString& url)
{
    CEF_REQUIRE_UI_THREAD();
    if (! frame || ! frame->IsMain())
    {
        return;    // ignore iframe/subframe navigation
    }
    if (mOnAddressChange)
    {
        mOnAddressChange(url.ToString());
    }
}

void llCefBrowser::OnTitleChange(CefRefPtr<CefBrowser> browser, const CefString& title)
{
    CEF_REQUIRE_UI_THREAD();
    if (mOnTitleChange)
    {
        mOnTitleChange(title.ToString());
    }
}

void llCefBrowser::OnStatusMessage(CefRefPtr<CefBrowser> browser, const CefString& value)
{
    CEF_REQUIRE_UI_THREAD();
    if (mOnStatusMessage)
    {
        mOnStatusMessage(value.ToString());
    }
}

bool llCefBrowser::OnConsoleMessage(CefRefPtr<CefBrowser> browser, cef_log_severity_t level,
                                    const CefString& message, const CefString& source, int line)
{
    CEF_REQUIRE_UI_THREAD();
    if (mOnConsoleMessage)
    {
        mOnConsoleMessage(message.ToString(), source.ToString(), line);
    }
    return false;  // still let it reach CEF's own console/log output
}

bool llCefBrowser::OnTooltip(CefRefPtr<CefBrowser> browser, CefString& text)
{
    CEF_REQUIRE_UI_THREAD();
    if (mOnTooltip)
    {
        mOnTooltip(text.ToString());
    }
    return false;  // still let CEF display the tooltip itself
}

void llCefBrowser::OnLoadStart(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                               TransitionType transitionType)
{
    CEF_REQUIRE_UI_THREAD();
    if (! frame || ! frame->IsMain())
    {
        return;    // ignore iframe/subframe loads
    }

    // CEF resets zoom on every navigation - undo that by reapplying
    // whatever was last requested via SetPageZoom() (1.0/100% by default,
    // a no-op) right as the new page starts loading.
    // Temporary diagnostic for the QA-reported login-page giant-zoom bug --
    // tagged "EmbeddedZoom" so it's easy to find in the Media Monitor panel
    // (this process's stdout/stderr, not secondlife.log).
    std::cerr << "EmbeddedZoom OnLoadStart: requested=" << mRequestedPageZoom
              << " cef-zoom-before=" << mCefBrowser->GetHost()->GetZoomLevel() << std::endl;
    ApplyPageZoom();

    if (mOnLoadStart)
    {
        mOnLoadStart();
    }
}

void llCefBrowser::ApplyPageZoom()
{
    if (! mCefBrowser)
    {
        return;
    }

    if (mRequestedPageZoom == 1.0f)
    {
        // Reset to CEF's own default exactly, rather than relying on the
        // formula below to land on precisely 0.0 despite floating-point
        // rounding.
        if (mCefBrowser->GetHost()->GetZoomLevel() != 0.0)
        {
            mCefBrowser->GetHost()->SetZoomLevel(0.0);
        }
        return;
    }

    // CEF/Chromium's zoom level is logarithmic, not a direct percentage -
    // this is the standard conversion (same one Dullahan's own
    // requestPageZoom() uses) mapping a 1.0-centered scale factor onto
    // it, empirically tuned so 1.0 lands on zoom level 0.0.
    const double cefZoomLevel = 5.46149645 * std::log(mRequestedPageZoom * 100.0) - 25.1511206;
    if (std::fabs(mCefBrowser->GetHost()->GetZoomLevel() - cefZoomLevel) > 0.001)
    {
        mCefBrowser->GetHost()->SetZoomLevel(cefZoomLevel);
        // Temporary diagnostic, see OnLoadStart's matching log line -- reads
        // the level straight back from CEF rather than trusting the value we
        // just sent it, to find out whether CEF itself retained/applied
        // something other than what was requested.
        std::cerr << "EmbeddedZoom ApplyPageZoom: requested=" << mRequestedPageZoom
                  << " computed-level=" << cefZoomLevel
                  << " cef-zoom-after=" << mCefBrowser->GetHost()->GetZoomLevel() << std::endl;
    }
}

namespace {

    // Captures the app's callback (and byte limit) by value rather than
    // reaching back into llCefBrowser when Visit() fires - GetSource() is
    // asynchronous, so this outlives the OnLoadEnd call that created it, and
    // stays valid even if the browser itself is torn down in the meantime.
    class PageSourceVisitor : public CefStringVisitor {
        public:
            PageSourceVisitor(std::function<void(const std::string&)> callback, size_t maxBytes)
                : mCallback(std::move(callback)), mMaxBytes(maxBytes) {}

            void Visit(const CefString& string) override {
                CEF_REQUIRE_UI_THREAD();
                std::string source = string.ToString();
                if (source.size() > mMaxBytes) {
                    source.resize(mMaxBytes);
                }
                mCallback(source);
            }

        private:
            std::function<void(const std::string&)> mCallback;
            size_t mMaxBytes;
            IMPLEMENT_REFCOUNTING(PageSourceVisitor);
    };

}  // namespace

void llCefBrowser::OnLoadEnd(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                             int httpStatusCode)
{
    CEF_REQUIRE_UI_THREAD();
    if (! frame || ! frame->IsMain())
    {
        return;    // ignore iframe/subframe loads
    }
    if (mOnLoadEnd)
    {
        mOnLoadEnd(httpStatusCode);
    }

    if (mOnPageSourceRetrieved)
    {
        frame->GetSource(new PageSourceVisitor(mOnPageSourceRetrieved, mMaxSourceBytes));
    }
}

void llCefBrowser::OnLoadingStateChange(CefRefPtr<CefBrowser> browser, bool isLoading,
                                        bool canGoBack, bool canGoForward)
{
    CEF_REQUIRE_UI_THREAD();
    // Per CEF's own doc comment on this method: it fires "before any calls to
    // OnLoadStart and after all calls to OnLoadError and/or OnLoadEnd" -- i.e.
    // its canGoBack/canGoForward parameters are the first point at which
    // Chromium's NavigationController has actually finished updating for this
    // navigation. Querying CefBrowser::CanGoBack()/CanGoForward() reactively
    // from inside OnLoadEnd itself (the previous approach here) samples that
    // state slightly too early, before this callback's own update -- confirmed
    // the hard way: CanGoBack() read false from OnLoadEnd for a navigation that
    // should have made it true. Trust these parameters directly instead of
    // re-querying the browser.
    if (mOnLoadingStateChange)
    {
        mOnLoadingStateChange(isLoading, canGoBack, canGoForward);
    }
}

void llCefBrowser::OnLoadError(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                               ErrorCode errorCode, const CefString& errorText,
                               const CefString& failedUrl)
{
    CEF_REQUIRE_UI_THREAD();
    if (! frame || ! frame->IsMain())
    {
        return;    // ignore iframe/subframe failures
    }

    // ERR_ABORTED fires here for every canceled navigation, not just
    // genuine failures - including the exact case where OnBeforeBrowse
    // itself returned true (e.g. a recognized custom scheme URL). Per
    // CefRequestHandler::OnBeforeBrowse's own docs: "If the navigation is
    // canceled CefLoadHandler::OnLoadError will be called with an
    // errorCode value of ERR_ABORTED" - expected, not an error worth
    // surfacing, and standard practice to filter out in every CEF client.
    if (errorCode == ERR_ABORTED)
    {
        return;
    }

    if (mOnLoadError)
    {
        mOnLoadError(static_cast<int>(errorCode), errorText.ToString(), failedUrl.ToString());
    }
}

bool llCefBrowser::GetAudioParameters(CefRefPtr<CefBrowser> browser, CefAudioParameters& params)
{
    CEF_REQUIRE_UI_THREAD();

    // Declines (no capture, no cost) unless an app callback is actually registered --
    // copy under the lock rather than holding it, same reasoning as GetAuthCredentials.
    bool capture;
    {
        std::lock_guard<std::mutex> lock(mOnAudioMutex);
        capture = bool(mOnAudioStreamStarted) || bool(mOnAudioStreamPacket) || bool(mOnAudioStreamStopped) ||
                  bool(mOnAudioStreamError);
    }
    if (!capture)
    {
        return false;
    }

    // `params` already carries CEF's own defaults -- left untouched; this app has no
    // need to override sample rate/channel layout/buffer size for v1.
    return true;
}

void llCefBrowser::OnAudioStreamStarted(CefRefPtr<CefBrowser> browser, const CefAudioParameters& params,
                                         int channels)
{
    // Genuinely CEF's own dedicated audio-capture thread, not the UI thread -- no
    // CEF-provided CEF_REQUIRE_*_THREAD assert macro exists for it (unlike IO/UI/
    // renderer), so there's nothing to assert here beyond this comment.
    std::function<void(int, int, int)> onAudioStreamStarted;
    {
        std::lock_guard<std::mutex> lock(mOnAudioMutex);
        mAudioChannels = channels;
        onAudioStreamStarted = mOnAudioStreamStarted;
    }
    if (onAudioStreamStarted)
    {
        onAudioStreamStarted(params.sample_rate, params.frames_per_buffer, channels);
    }
}

void llCefBrowser::OnAudioStreamPacket(CefRefPtr<CefBrowser> browser, const float** data,
                                       int frames, int64_t pts)
{
    // Same audio-capture thread as OnAudioStreamStarted -- see its own comment.
    std::function<void(const float* const*, int, int64_t, int)> onAudioStreamPacket;
    int channels;
    {
        std::lock_guard<std::mutex> lock(mOnAudioMutex);
        onAudioStreamPacket = mOnAudioStreamPacket;
        channels = mAudioChannels;
    }
    if (onAudioStreamPacket)
    {
        onAudioStreamPacket(data, frames, pts, channels);
    }
}

void llCefBrowser::OnAudioStreamStopped(CefRefPtr<CefBrowser> browser)
{
    CEF_REQUIRE_UI_THREAD();
    std::function<void()> onAudioStreamStopped;
    {
        std::lock_guard<std::mutex> lock(mOnAudioMutex);
        onAudioStreamStopped = mOnAudioStreamStopped;
    }
    if (onAudioStreamStopped)
    {
        onAudioStreamStopped();
    }
}

void llCefBrowser::OnAudioStreamError(CefRefPtr<CefBrowser> browser, const CefString& message)
{
    // UI thread during setup, the audio-capture thread during capture -- no
    // CEF_REQUIRE_*_THREAD assert for the latter case, same as OnAudioStreamStarted/Packet.
    std::function<void(const std::string&)> onAudioStreamError;
    {
        std::lock_guard<std::mutex> lock(mOnAudioMutex);
        onAudioStreamError = mOnAudioStreamError;
    }
    if (onAudioStreamError)
    {
        onAudioStreamError(message.ToString());
    }
}

bool llCefBrowser::OnBeforeDownload(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> downloadItem,
                                    const CefString& suggestedName,
                                    CefRefPtr<CefBeforeDownloadCallback> callback)
{
    CEF_REQUIRE_UI_THREAD();

    const bool show_file_dialog = true;
    callback->Continue(suggestedName, show_file_dialog);
    return true;
}

void llCefBrowser::OnDownloadUpdated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefDownloadItem> downloadItem,
                                     CefRefPtr<CefDownloadItemCallback> callback)
{
    CEF_REQUIRE_UI_THREAD();

    llCefDownloadState state;
    if (downloadItem->IsInProgress())
    {
        state = llCefDownloadState::InProgress;
    }
    else if (downloadItem->IsComplete())
    {
        state = llCefDownloadState::Complete;
    }
    else if (downloadItem->IsCanceled())
    {
        state = llCefDownloadState::Cancelled;
    }
    else if (downloadItem->IsInterrupted())
    {
        state = llCefDownloadState::Failed;
    }
    else
    {
        return;  // not started yet - nothing to report
    }

    const uint32_t id = downloadItem->GetId();
    const std::string fullPath = downloadItem->GetFullPath().ToString();

    auto it = mDownloads.find(id);
    const bool changed = (it == mDownloads.end() || it->second.state != state || it->second.fullPath != fullPath);
    // Kept after a download ends too (one small entry per download for the
    // life of the browser), so a repeated final update isn't reported twice;
    // an interrupted download that CEF resumes is reported as InProgress again.
    mDownloads[id] = DownloadInfo{state, fullPath};

    if (changed && mOnDownloadUpdated)
    {
        mOnDownloadUpdated(fullPath, state);
    }
}

bool llCefBrowser::OnFileDialog(CefRefPtr<CefBrowser> browser, FileDialogMode mode,
                                const CefString& title, const CefString& defaultFilePath,
                                const std::vector<CefString>& acceptFilters,
                                const std::vector<CefString>& acceptExtensions,
                                const std::vector<CefString>& acceptDescriptions,
                                CefRefPtr<CefFileDialogCallback> callback)
{
    CEF_REQUIRE_UI_THREAD();
    if (! mOnFileDialog)
    {
        return false;    // no app handler registered - let CEF show its own dialog
    }

    // Registered before invoking the app's callback, same reasoning as the
    // JS bridge's pending-query map: an app that responds inline/
    // synchronously (call RespondToFileDialog before returning from its
    // callback) needs this entry to already exist to find anything.
    const int64_t dialogId = mNextFileDialogId++;
    mPendingFileDialogs[dialogId] = callback;

    mOnFileDialog(dialogId, ToFileDialogMode(mode), title.ToString(),
                  defaultFilePath.ToString(), ToStringVector(acceptFilters));
    return true;  // we're handling this ourselves
}

void llCefBrowser::RespondToFileDialog(int64_t dialogId, const std::vector<std::string>& filePaths)
{
    auto it = mPendingFileDialogs.find(dialogId);
    if (it == mPendingFileDialogs.end())
    {
        return;    // unknown, or already responded to
    }

    CefRefPtr<CefFileDialogCallback> callback = it->second;
    mPendingFileDialogs.erase(it);

    if (filePaths.empty())
    {
        callback->Cancel();
        return;
    }

    std::vector<CefString> paths;
    paths.reserve(filePaths.size());
    for (const auto& p : filePaths)
    {
        paths.push_back(p);
    }
    callback->Continue(paths);
}

bool llCefBrowser::OnJSDialog(CefRefPtr<CefBrowser> browser, const CefString& originUrl,
                              JSDialogType dialogType, const CefString& messageText,
                              const CefString& defaultPromptText, CefRefPtr<CefJSDialogCallback> callback,
                              bool& suppressMessage)
{
    CEF_REQUIRE_UI_THREAD();
    if (! mOnJSDialog)
    {
        return false;    // no app handler registered - let CEF show its own dialog
    }

    suppressMessage = mOnJSDialog(originUrl.ToString(), ToJSDialogType(dialogType),
                                  messageText.ToString(), defaultPromptText.ToString());
    return false;  // never take over rendering ourselves - only veto via suppressMessage
}

bool llCefBrowser::OnBeforeUnloadDialog(CefRefPtr<CefBrowser> browser, const CefString& messageText,
                                        bool isReload, CefRefPtr<CefJSDialogCallback> callback)
{
    CEF_REQUIRE_UI_THREAD();
    if (! mOnBeforeUnload)
    {
        return false;    // no app handler registered - let CEF show its own dialog
    }

    if (mOnBeforeUnload(messageText.ToString(), isReload))
    {
        callback->Continue(true, CefString());
        return true;  // handled - auto-proceed with the unload/reload, no dialog shown
    }
    return false;  // let CEF show its own default dialog
}

void llCefBrowser::SendMouseClickEvent(int x, int y, llCefMouseButton button, bool mouseUp, int clickCount)
{
    if (! mCefBrowser)
    {
        return;
    }

    const uint32_t buttonFlag = ToCefMouseButtonFlag(button);
    if (mouseUp)
    {
        mHeldMouseButtons &= ~buttonFlag;
    }
    else
    {
        mHeldMouseButtons |= buttonFlag;
    }

    CefMouseEvent event;
    event.x = x;
    event.y = y;
    event.modifiers = mHeldMouseButtons;

    if (mIsDragging)
    {
        // Once StartDragging() has fired, CEF expects this gesture to keep arriving via
        // DragTarget* calls, not ordinary clicks - see StartDragging's own comment. Left
        // mouse-up is what ends it: drop the data into the page, then tell CEF the source
        // side ended too (both are required - see DragSourceEndedAt's doc comment). Any
        // other click while mid-drag is swallowed; CEF isn't expecting it either way.
        if (mouseUp && button == llCefMouseButton::Left)
        {
            mCefBrowser->GetHost()->DragTargetDrop(event);
            mCefBrowser->GetHost()->DragSourceEndedAt(x, y, mDragAllowedOps);
            mCefBrowser->GetHost()->DragSourceSystemDragEnded();
            mIsDragging = false;
        }
        return;
    }

    mCefBrowser->GetHost()->SendMouseClickEvent(event, ToCefMouseButton(button), mouseUp, clickCount);
}

void llCefBrowser::SendMouseMoveEvent(int x, int y, bool mouseLeave)
{
    if (! mCefBrowser)
    {
        return;
    }

    // Stamping the currently-held button(s) onto every move event is what
    // lets CEF recognize a drag (scrollbar thumb, text selection, slider) -
    // without it, each move looks like an ordinary hover with nothing
    // pressed, no matter what SendMouseClickEvent last reported.
    CefMouseEvent event;
    event.x = x;
    event.y = y;
    event.modifiers = mHeldMouseButtons;

    if (mIsDragging)
    {
        // See StartDragging's own comment - every move during a recognized HTML5 drag
        // has to go through DragTargetDragOver instead, or the dragged element just
        // freezes in place no matter how many ordinary move events arrive.
        mCefBrowser->GetHost()->DragTargetDragOver(event, mDragAllowedOps);
        return;
    }

    mCefBrowser->GetHost()->SendMouseMoveEvent(event, mouseLeave);
}

void llCefBrowser::SendMouseWheelEvent(int x, int y, int deltaY)
{
    if (! mCefBrowser)
    {
        return;
    }

    CefMouseEvent event;
    event.x = x;
    event.y = y;
    mCefBrowser->GetHost()->SendMouseWheelEvent(event, 0, deltaY);
}

namespace {

    // Translates our own CEF-free llCefKeyModifier bitmask into CEF's actual
    // cef_event_flags_t bitmask -- deliberately not the same bit positions, so a
    // future CEF version bump can only ever require a change here, never in any
    // caller (see llCefKeyModifier's own comment in llCefBrowserHandle.h).
    uint32_t ToCefKeyModifiers(uint32_t modifiers)
    {
        uint32_t cef_modifiers = 0;
        if (modifiers & llCefKeyModShift)    cef_modifiers |= EVENTFLAG_SHIFT_DOWN;
        if (modifiers & llCefKeyModControl)  cef_modifiers |= EVENTFLAG_CONTROL_DOWN;
        if (modifiers & llCefKeyModAlt)      cef_modifiers |= EVENTFLAG_ALT_DOWN;
        if (modifiers & llCefKeyModCommand)  cef_modifiers |= EVENTFLAG_COMMAND_DOWN;
        if (modifiers & llCefKeyModCapsLock) cef_modifiers |= EVENTFLAG_CAPS_LOCK_ON;
        if (modifiers & llCefKeyModNumLock)  cef_modifiers |= EVENTFLAG_NUM_LOCK_ON;
        if (modifiers & llCefKeyModIsKeyPad) cef_modifiers |= EVENTFLAG_IS_KEY_PAD;
        if (modifiers & llCefKeyModIsLeft)   cef_modifiers |= EVENTFLAG_IS_LEFT;
        if (modifiers & llCefKeyModIsRight)  cef_modifiers |= EVENTFLAG_IS_RIGHT;
        return cef_modifiers;
    }

}  // namespace

// Platform-neutral: every field here is already translated by the caller (see
// llCefBrowserManager::SendKeyEvent's own comment) from whatever native event its
// platform produced, so building the CefKeyEvent itself needs no #ifdef at all --
// unlike the Win32-only code this replaced, this function is identical on every
// platform CEF itself supports.
void llCefBrowser::SendKeyEvent(llCefKeyEventType type, uint32_t modifiers, int windows_key_code,
                                int native_key_code, uint32_t character, uint32_t unmodified_character,
                                bool is_system_key)
{
    if (! mCefBrowser)
    {
        return;
    }

    CefKeyEvent event;
    event.windows_key_code = windows_key_code;
    event.native_key_code = native_key_code;
    event.is_system_key = is_system_key;
    event.character = static_cast<char16_t>(character);
    event.unmodified_character = static_cast<char16_t>(unmodified_character);
    event.modifiers = ToCefKeyModifiers(modifiers);

    switch (type)
    {
        case llCefKeyEventType::RawKeyDown: event.type = KEYEVENT_RAWKEYDOWN; break;
        case llCefKeyEventType::KeyUp:      event.type = KEYEVENT_KEYUP;     break;
        case llCefKeyEventType::Char:       event.type = KEYEVENT_CHAR;      break;
    }

    mCefBrowser->GetHost()->SendKeyEvent(event);
}

void llCefBrowser::SetFocus(bool focus)
{
    if (! mCefBrowser)
    {
        return;
    }
    mCefBrowser->GetHost()->SetFocus(focus);
}

void llCefBrowser::SetAudioMuted(bool mute)
{
    if (! mCefBrowser)
    {
        return;
    }
    mCefBrowser->GetHost()->SetAudioMuted(mute);
}

void llCefBrowser::ShowDevTools()
{
    if (! mCefBrowser)
    {
        return;
    }

    CefWindowInfo windowInfo;
#if defined(WIN32)
    // An ordinary top-level popup, not windowless - DevTools gets its own
    // natively-rendered window rather than being folded into this
    // browser's offscreen texture.
    windowInfo.SetAsPopup(nullptr, "Developer Tools");
#endif
    CefBrowserSettings settings;
    // Reusing this object as the DevTools browser's CefClient is safe even
    // though it also implements CefRenderHandler: GetRenderHandler() is
    // only ever consulted for windowless browsers, and windowInfo above
    // makes the DevTools browser a normal windowed one.
    mCefBrowser->GetHost()->ShowDevTools(windowInfo, this, settings, CefPoint());
}

void llCefBrowser::ExecuteJavaScript(const std::string& code)
{
    if (! mCefBrowser)
    {
        return;
    }

    CefRefPtr<CefFrame> frame = mCefBrowser->GetMainFrame();
    if (frame)
    {
        frame->ExecuteJavaScript(code, frame->GetURL(), 0);
    }
}

void llCefBrowser::CheckResizeWatchdog()
{
    if (mPendingWidth < 0)
    {
        return;    // nothing pending - last resize was confirmed
    }
    if (! mCefBrowser || mHidden)
    {
        // A hidden browser doesn't paint, so a resize can't be confirmed
        // until it is shown again - SetHidden(false) restarts the timer.
        return;
    }

    const auto elapsed = std::chrono::steady_clock::now() - mResizeRequestedAt;
    if (elapsed > std::chrono::milliseconds(500))
    {
        mResizeRequestedAt = std::chrono::steady_clock::now();
        CefRefPtr<CefBrowser> browser = mCefBrowser;
        browser->GetHost()->WasResized();
        CefPostTask(TID_UI, new InvalidateTask(browser));
    }
}

void llCefBrowser::RequestRepaint()
{
    if (!mCefBrowser || mHidden)
    {
        // Hidden: no repaint work at all until SetHidden(false).
        return;
    }

    // See llCefBrowserLibInitOptions::externalBeginFrameEnabled's own comment
    // -- an explicit, named toggle between the two repaint-driving
    // mechanisms, kept specifically so they can still be A/B tested.
    if (LLGetInitOptions().externalBeginFrameEnabled)
    {
        // Mirrors cefclient's own Invalidate(): starts TriggerBeginFrame()'s
        // self-rescheduling loop if it isn't already running, and is a no-op
        // otherwise -- see that method's own comment for why this exists as
        // a materially different mechanism from the plain Invalidate()-based
        // path below, not just the same rate limit calling a different CEF
        // method.
        if (mBeginFramePending)
        {
            return;
        }
        // Once started, the loop keeps itself going at this rate however often (or
        // rarely) this method is called again -- SetRepaintRate() is what changes it.
        const double delayUs = 1000000.0 / mRepaintFps;
        // The first begin frame is sent at once; later ones follow the
        // steady interval (see TriggerBeginFrame()).
        mNextBeginFrameTime = {};
        TriggerBeginFrame(delayUs, mBeginFrameGeneration);
        return;
    }

    // See this method's own header comment -- rate-limited here, centrally,
    // regardless of how often or from how many places it's called.
    const auto now = std::chrono::steady_clock::now();
    if (mLastRepaintRequest.time_since_epoch().count() != 0 &&
        now - mLastRepaintRequest < std::chrono::duration<double>(1.0 / mRepaintFps))
    {
        return;
    }
    mLastRepaintRequest = now;

    mCefBrowser->GetHost()->Invalidate(PET_VIEW);
}

void llCefBrowser::SetRepaintRate(int fps)
{
    if (fps <= 0)
    {
        fps = kDefaultRepaintFps;
    }
    fps = std::min(fps, kDefaultRepaintFps);
    if (fps == mRepaintFps)
    {
        return;
    }
    mRepaintFps = fps;

    if (mBeginFramePending)
    {
        // Restart the running loop at the new rate rather than waiting out the old
        // interval (up to a whole second at 1fps) -- the old loop's pending task sees
        // the generation change and stops.
        ++mBeginFrameGeneration;
        mBeginFramePending = false;
        RequestRepaint();
    }
}

void llCefBrowser::SetHidden(bool hidden)
{
    if (hidden == mHidden)
    {
        // Only real changes reach CEF - an app that calls this every frame
        // with the same value costs nothing.
        return;
    }
    mHidden = hidden;

    if (hidden)
    {
        // Stop the begin-frame loop: its pending task sees the generation
        // change and doesn't reschedule. RequestRepaint() does nothing while
        // hidden, so nothing starts it again until SetHidden(false).
        ++mBeginFrameGeneration;
        mBeginFramePending = false;
    }

    if (! mCefBrowser)
    {
        return;  // applied in OnAfterCreated()
    }

    // Audio and scripts keep running while hidden; only painting stops.
    mCefBrowser->GetHost()->WasHidden(hidden);

    if (! hidden)
    {
        // Repaint at once so the app gets the current page without waiting
        // for the page to change, and give a resize requested while hidden a
        // fresh timeout (see CheckResizeWatchdog()).
        // RequestRepaint() restarts the begin-frame loop when
        // externalBeginFrameEnabled is on; the first begin frame is sent
        // straight away.
        mResizeRequestedAt = std::chrono::steady_clock::now();
        mCefBrowser->GetHost()->Invalidate(PET_VIEW);
        RequestRepaint();
    }
}

void llCefBrowser::TriggerBeginFrame(double delayUs, unsigned int generation)
{
    if (generation != mBeginFrameGeneration)
    {
        return; // superseded by SetRepaintRate() or SetHidden() restarting the loop
    }

    // Mirrors cefclient's own OsrRenderHandlerWin::TriggerBeginFrame() as
    // closely as possible -- see RequestRepaint()'s own comment for why this
    // exists: it's the one confirmed, real mechanical difference between
    // this library's SendExternalBeginFrame()-driving (which breaks DOM
    // hit-testing on WebGL canvas content, e.g. Google Maps POI markers) and
    // cefclient's own OSR+EBF sample (which doesn't), after ruling out GPU
    // shared-texture rendering as the explanation (cefclient's own
    // shared_texture_enabled defaults to false) -- cefclient drives this via
    // a precisely-timed, self-rescheduling CefPostDelayedTask on CEF's own
    // UI-thread task queue, not an external caller polling elapsed wall-clock
    // time in its own render loop the way this library's callers
    // (SLCefProducer.cpp, the examples) all do. Not yet confirmed whether
    // this is actually the fix -- this exists specifically to test that.
    if (!mCefBrowser)
    {
        // Browser closed since this was scheduled -- let the chain die here
        // rather than rescheduling against a gone browser.
        mBeginFramePending = false;
        return;
    }

    // Begin frames are due on a fixed timeline (one every delayUs), and each
    // task is posted for the next due time rather than delayUs after this
    // one ran. A delayed task only runs at the first pump after it is due,
    // and with the host pumping on the default 15.6 ms Windows timer a
    // 16.7 ms delay measured from the previous run usually fires at the
    // second pump (about 31 ms), which held a 60 fps loop to about 36 fps.
    // On a fixed timeline a late frame doesn't push the later ones back.
    // If the loop falls more than one interval behind (a long stall, or the
    // first frame), it restarts from now instead of sending a burst.
    const auto now = std::chrono::steady_clock::now();
    const auto interval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
        std::chrono::duration<double, std::micro>(delayUs));
    if (mNextBeginFrameTime == std::chrono::steady_clock::time_point{} || now - mNextBeginFrameTime > interval)
    {
        mNextBeginFrameTime = now;
    }
    mNextBeginFrameTime += interval;
    // Rounded down: a task never runs before its delay, so this can only be
    // up to 1 ms early, and the timeline itself doesn't drift.
    const int64_t waitMs = std::max<int64_t>(0,
        std::chrono::duration_cast<std::chrono::milliseconds>(mNextBeginFrameTime - now).count());

    mBeginFramePending = true;

    CefRefPtr<llCefBrowser> self(this);
    CefPostDelayedTask(TID_UI, new BeginFrameTimerTask(self, delayUs, generation), waitMs);

    mCefBrowser->GetHost()->SendExternalBeginFrame();
}

void llCefBrowser::SetSize(int w, int h, bool clearImmediately)
{
    // Same underflow hazard as the constructor - see there.
    w = std::max(w, 1);
    h = std::max(h, 1);
    mWidth = w;
    mHeight = h;
    // The physical pixels OnPaint will actually deliver -- mWidth/mHeight is
    // the DIP viewport (GetViewRect()), scaled by mRenderScale (GetScreenInfo())
    // to get the real backing-store size CEF renders. Equal to w/h themselves
    // whenever mRenderScale is still its 1.0 default.
    const int pendingPixelWidth = std::max(1, (int)std::lround(w * (double)mRenderScale));
    const int pendingPixelHeight = std::max(1, (int)std::lround(h * (double)mRenderScale));
    mPendingWidth = pendingPixelWidth;
    mPendingHeight = pendingPixelHeight;
    mResizeRequestedAt = std::chrono::steady_clock::now();
    if (clearImmediately)
    {
        // Opt-in: forces a blank frame at the new size right away so no
        // old-size content can ever be mistakenly displayed at the wrong
        // dimensions. Trade-off: this is what shows up as a black flash
        // until CEF's real repaint lands, since it happens on every call
        // regardless of how soon that repaint arrives.
        mPixels.ResetForResize(pendingPixelWidth, pendingPixelHeight);
    }
    // Otherwise: mWidth/mHeight are updated for GetViewRect, but the pixel
    // buffer is left untouched - CopyLatestFrame() keeps returning the old
    // frame (at the old size) until CEF's OnPaint delivers a real one at
    // the new dimensions, at which point llCefBrowserPixelBuffer::Write() resizes
    // itself automatically. Your GL-side code must still detect that size
    // change and reallocate texture storage rather than relying solely on
    // glTexSubImage2D.
    if (mCefBrowser)
    {
        CefRefPtr<CefBrowser> browser = mCefBrowser;
        browser->GetHost()->WasResized();
        // Deferred rather than called immediately: firing Invalidate() in
        // the same call stack as WasResized() races CEF's internal resize
        // IPC. If the render process hasn't processed the resize yet when
        // it services this invalidate, it repaints at the OLD size - and
        // that repaint consumes CEF's "one repaint owed" bookkeeping, so
        // the real resize's own repaint (still in flight from
        // WasResized()) never gets separately triggered. Posting this to
        // run on the next UI-thread tick gives the resize IPC a chance to
        // land first. browser is captured by the task (CefRefPtr) so it
        // stays alive until Execute() runs even if the browser starts
        // closing in the meantime.
        CefPostTask(TID_UI, new InvalidateTask(browser));
    }
}

void llCefBrowser::SetRenderScale(float scale)
{
    // Downscale only -- this exists to cut rendering cost for low-priority
    // media, not to upscale/sharpen anything above the page's own 1:1
    // rendering. See mRenderScale's own comment for what this does and why
    // (distinct from both the DIP viewport in mWidth/mHeight, which this
    // never touches, and from mRequestedPageZoom/SetPageZoom, the page's own
    // content zoom).
    scale = std::clamp(scale, 0.25f, 1.0f);
    if (scale == mRenderScale)
    {
        return;
    }
    mRenderScale = scale;

    // Same resize-confirmation bookkeeping as SetSize() -- changing the scale
    // changes the physical pixel size CEF is expected to deliver via OnPaint
    // just as much as an actual resize would, even though mWidth/mHeight (and
    // so the DIP viewport GetViewRect() reports) are untouched.
    const int pendingPixelWidth = std::max(1, (int)std::lround(mWidth * (double)mRenderScale));
    const int pendingPixelHeight = std::max(1, (int)std::lround(mHeight * (double)mRenderScale));
    mPendingWidth = pendingPixelWidth;
    mPendingHeight = pendingPixelHeight;
    mResizeRequestedAt = std::chrono::steady_clock::now();

    if (mCefBrowser)
    {
        // Same WasResized()+deferred-Invalidate() dance as SetSize(), and for
        // the same reason -- see that call's own comment.
        CefRefPtr<CefBrowser> browser = mCefBrowser;
        browser->GetHost()->WasResized();
        CefPostTask(TID_UI, new InvalidateTask(browser));
    }
}
