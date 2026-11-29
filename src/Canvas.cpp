/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

#include "utils/BaseUtil.h"
#include "utils/BitManip.h"
#include "utils/WinDynCalls.h"
#include "utils/Dpi.h"
#include "utils/FileUtil.h"
#include "utils/Timer.h"
#include "utils/UITask.h"
#include "utils/WinUtil.h"
#include "utils/ScopedWin.h"
#include <algorithm>

#include "wingui/UIModels.h"
#include "wingui/Layout.h"
#include "wingui/WinGui.h"

#include "wingui/FrameRateWnd.h"

#include "Settings.h"
#include "AppSettings.h"
#include "DisplayMode.h"
#include "AppColors.h"
#include "Annotation.h"
#include "DocController.h"
#include "EngineBase.h"
#include "EngineAll.h"

#include "DisplayModel.h"
#include "Theme.h"
#include "GlobalPrefs.h"
#include "RenderCache.h"
#include "ProgressUpdateUI.h"
#include "TextSelection.h"
#include "TextSearch.h"
#include "SumatraConfig.h"
#include "WindowTab.h"
#include "SumatraPDF.h"
#include "EditAnnotations.h"
#include "Notifications.h"
#include "MainWindow.h"
#include "resource.h"
#include "Commands.h"
#include "Canvas.h"
#include "Caption.h"
#include "Menu.h"
#include "uia/Provider.h"
#include "SearchAndDDE.h"
#include "Selection.h"
#include "HomePage.h"
#include "Tabs.h"
#include "Toolbar.h"
#include "Translations.h"

#include "utils/Log.h"

// if set instead of trying to render pages we don't have, we simply do nothing
// this reduces the flickering when going quickly through pages but creates
// impression of lag
bool gNoFlickerRender = true;

Kind kNotifAnnotation = "notifAnnotation";

// Resize handle positions that used in resizing annotations
enum class ResizeHandle {
    None = 0,
    TopLeft,
    Top,
    TopRight,
    Right,
    BottomRight,
    Bottom,
    BottomLeft,
    Left
};

// Size of resize handle hit area (in pixels)
constexpr int kResizeHandleSize = 8;

// Smooth scrolling factor. This is a value between 0 and 1.
// Each step, we scroll the needed delta times this factor.
// Therefore, a higher factor makes smooth scrolling faster.
static const double gSmoothScrollingFactor = 0.2;

// these can be global, as the mouse wheel can't affect more than one window at once
static int gDeltaPerLine = 0;
// set when WM_MOUSEWHEEL has been passed on (to prevent recursion)
static bool gWheelMsgRedirect = false;

void UpdateDeltaPerLine() {
    ULONG ulScrollLines;
    BOOL ok = SystemParametersInfo(SPI_GETWHEELSCROLLLINES, 0, &ulScrollLines, 0);
    if (!ok) {
        return;
    }
    // ulScrollLines usually equals 3 or 0 (for no scrolling) or -1 (for page scrolling)
    // WHEEL_DELTA equals 120, so gDeltaPerLine will be 40
    gDeltaPerLine = 0;
    if (ulScrollLines == (ULONG)-1) {
        gDeltaPerLine = -1;
    } else if (ulScrollLines != 0) {
        gDeltaPerLine = WHEEL_DELTA / ulScrollLines;
    }
    // logf("SPI_GETWHEELSCROLLLINES: ulScrollLines=%d, gDeltaPerLine=%d\n", (int)ulScrollLines, gDeltaPerLine);
}

///// methods needed for FixedPageUI canvases with document loaded /////

static void OnVScroll(MainWindow* win, WPARAM wp) {
    ReportIf(!win->AsFixed());

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    GetScrollInfo(win->hwndCanvas, SB_VERT, &si);

    int currPos = si.nPos;
    auto* ctrl = win->ctrl;
    bool isSinglePageMode = gGlobalPrefs->scrollbarInSinglePage && (ctrl->GetDisplayMode() == DisplayMode::SinglePage);

    if (isSinglePageMode) {
        // In SinglePage mode, scrollbar position directly corresponds to page number
        USHORT msg = LOWORD(wp);
        int targetPage = currPos + 1; // Convert 0-based position to 1-based page number

        switch (msg) {
            case SB_TOP:
                targetPage = 1;
                break;
            case SB_BOTTOM:
                targetPage = ctrl->PageCount();
                break;
            case SB_LINEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_LINEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_HALF_PAGEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_HALF_PAGEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_PAGEUP:
                targetPage = std::max(1, targetPage - 1);
                break;
            case SB_PAGEDOWN:
                targetPage = std::min(ctrl->PageCount(), targetPage + 1);
                break;
            case SB_THUMBTRACK:
                targetPage = si.nTrackPos + 1;
                break;
        }

        // Navigate to the target page
        if (targetPage != ctrl->CurrentPageNo()) {
            ctrl->GoToPage(targetPage, true);
        }
        return;
    }

    // Original logic for other display modes
    int lineHeight = DpiScale(win->hwndCanvas, 16);
    bool isFitPage = (kZoomFitPage == ctrl->GetZoomVirtual());
    if (!IsContinuous(ctrl->GetDisplayMode()) && isFitPage) {
        lineHeight = 1;
    }

    USHORT msg = LOWORD(wp);
    switch (msg) {
        case SB_TOP:
            si.nPos = si.nMin;
            break;
        case SB_BOTTOM:
            si.nPos = si.nMax;
            break;
        case SB_LINEUP:
            si.nPos -= lineHeight;
            break;
        case SB_LINEDOWN:
            si.nPos += lineHeight;
            break;
        case SB_HALF_PAGEUP:
            si.nPos -= si.nPage / 2;
            break;
        case SB_HALF_PAGEDOWN:
            si.nPos += si.nPage / 2;
            break;
        case SB_PAGEUP:
            si.nPos -= si.nPage;
            break;
        case SB_PAGEDOWN:
            si.nPos += si.nPage;
            break;
        case SB_THUMBTRACK:
            si.nPos = si.nTrackPos;
            break;
    }

    // Set the position and then retrieve it.  Due to adjustments
    // by Windows it may not be the same as the value set.
    si.fMask = SIF_POS;
    SetScrollInfo(win->hwndCanvas, SB_VERT, &si, TRUE);
    GetScrollInfo(win->hwndCanvas, SB_VERT, &si);

    // If the position has changed or we're dealing with a touchpad scroll event,
    // scroll the window and update it
    if (si.nPos != currPos || msg == SB_THUMBTRACK) {
        if (gGlobalPrefs->smoothScroll) {
            win->scrollTargetY = si.nPos;
            SetTimer(win->hwndCanvas, kSmoothScrollTimerID, USER_TIMER_MINIMUM, nullptr);
        } else {
            win->AsFixed()->ScrollYTo(si.nPos);
        }
    }
}

static void OnHScroll(MainWindow* win, WPARAM wp) {
    ReportIf(!win->AsFixed());

    SCROLLINFO si{};
    si.cbSize = sizeof(si);
    si.fMask = SIF_ALL;
    GetScrollInfo(win->hwndCanvas, SB_HORZ, &si);

    int currPos = si.nPos;
    USHORT msg = LOWORD(wp);
    switch (msg) {
        case SB_LEFT:
            si.nPos = si.nMin;
            break;
        case SB_RIGHT:
            si.nPos = si.nMax;
            break;
        case SB_LINELEFT:
            si.nPos -= DpiScale(win->hwndCanvas, 16);
            break;
        case SB_LINERIGHT:
            si.nPos += DpiScale(win->hwndCanvas, 16);
            break;
        case SB_PAGELEFT:
            si.nPos -= si.nPage;
            break;
        case SB_PAGERIGHT:
            si.nPos += si.nPage;
            break;
        case SB_THUMBTRACK:
            si.nPos = si.nTrackPos;
            break;
    }

    // Set the position and then retrieve it.  Due to adjustments
    // by Windows it may not be the same as the value set.
    si.fMask = SIF_POS;
    SetScrollInfo(win->hwndCanvas, SB_HORZ, &si, TRUE);
    GetScrollInfo(win->hwndCanvas, SB_HORZ, &si);

    // If the position has changed or we're dealing with a touchpad scroll event,
    // scroll the window and update it
    if (si.nPos != currPos || msg == SB_THUMBTRACK) {
        win->AsFixed()->ScrollXTo(si.nPos);
    }
}

static void DrawMovePattern(MainWindow* win, Point pt, Size size) {
    HWND hwnd = win->hwndCanvas;
    HDC hdc = GetDC(hwnd);
    auto [x, y] = pt;
    auto [dx, dy] = size;
    x += win->annotationBeingMovedOffset.x;
    y += win->annotationBeingMovedOffset.y;
    SetBrushOrgEx(hdc, x, y, nullptr);
    HBRUSH hbrushOld = (HBRUSH)SelectObject(hdc, win->brMovePattern);
    PatBlt(hdc, x, y, dx, dy, PATINVERT);
    SelectObject(hdc, hbrushOld);
    ReleaseDC(hwnd, hdc);
}

static void StartMouseDrag(MainWindow* win, int x, int y, bool right = false) {
    SetCapture(win->hwndCanvas);
    win->mouseAction = MouseAction::Dragging;
    win->dragRightClick = right;
    win->dragPrevPos = Point(x, y);
    if (GetCursor()) {
        SetCursor(gCursorDrag);
    }
}

// Get the resize handle at the given point for the selected annotation
static ResizeHandle GetResizeHandleAt(MainWindow* win, Point pt, Annotation* annot) {
    if (!annot) {
        return ResizeHandle::None;
    }

    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        return ResizeHandle::None;
    }

    int pageNo = annot->pageNo;
    if (!dm->PageVisible(pageNo)) {
        return ResizeHandle::None;
    }

    Rect rect = dm->CvtToScreen(pageNo, GetRect(annot));
    int hs = kResizeHandleSize;

    bool nearLeft = pt.x >= rect.x - hs && pt.x <= rect.x + hs;
    bool nearRight = pt.x >= rect.x + rect.dx - hs && pt.x <= rect.x + rect.dx + hs;
    bool nearTop = pt.y >= rect.y - hs && pt.y <= rect.y + hs;
    bool nearBottom = pt.y >= rect.y + rect.dy - hs && pt.y <= rect.y + rect.dy + hs;
    bool betweenX = pt.x >= rect.x + hs && pt.x <= rect.x + rect.dx - hs;
    bool betweenY = pt.y >= rect.y + hs && pt.y <= rect.y + rect.dy - hs;

    // clang-format off
    // corners have priority over edges
    if (nearLeft  && nearTop)    return ResizeHandle::TopLeft;
    if (nearRight && nearTop)    return ResizeHandle::TopRight;
    if (nearRight && nearBottom) return ResizeHandle::BottomRight;
    if (nearLeft  && nearBottom) return ResizeHandle::BottomLeft;
    // edges
    if (betweenX  && nearTop)    return ResizeHandle::Top;
    if (nearRight && betweenY)   return ResizeHandle::Right;
    if (betweenX  && nearBottom) return ResizeHandle::Bottom;
    if (nearLeft  && betweenY)   return ResizeHandle::Left;
    // clang-format on

    return ResizeHandle::None;
}

// Get the appropriate cursor for a resize handle
static LPWSTR GetCursorForResizeHandle(ResizeHandle handle) {
    switch (handle) {
        case ResizeHandle::TopLeft:
        case ResizeHandle::BottomRight:
            return IDC_SIZENWSE;
        case ResizeHandle::TopRight:
        case ResizeHandle::BottomLeft:
            return IDC_SIZENESW;
        case ResizeHandle::Top:
        case ResizeHandle::Bottom:
            return IDC_SIZENS;
        case ResizeHandle::Left:
        case ResizeHandle::Right:
            return IDC_SIZEWE;
        default:
            return IDC_ARROW;
    }
}

// return true if this was annotation dragging
static bool StopDraggingAnnotation(MainWindow* win, int x, int y, bool aborted) {
    Annotation* annot = win->annotationBeingDragged;
    if (!annot) {
        return false;
    }
    DrawMovePattern(win, win->dragPrevPos, win->annotationBeingMovedSize);

    win->annotationBeingDragged = nullptr;
    if (aborted) {
        return true;
    }

    DisplayModel* dm = win->AsFixed();
    x += win->annotationBeingMovedOffset.x;
    y += win->annotationBeingMovedOffset.y;
    Point pt{x, y};
    int pageNo = dm->GetPageNoByPoint(pt);
    // we can only move annotation within the same page
    if (pageNo == PageNo(annot)) {
        Rect rScreen{x, y, 1, 1};
        RectF r = dm->CvtFromScreen(rScreen, pageNo);
        RectF ar = GetRect(annot);
        r.dx = ar.dx;
        r.dy = ar.dy;
        // logf("prev rect: x=%.2f, y=%.2f, dx=%.2f, dy=%.2f\n", ar.x, ar.y, ar.dx, ar.dy);
        // logf(" new rect: x=%.2f, y=%.2f, dx=%.2f, dy=%.2f\n", r.x, r.y, r.dx, r.dy);
        SetRect(annot, r);
        NotifyAnnotationsChanged(win->CurrentTab()->editAnnotsWindow);
        MainWindowRerender(win);
        ToolbarUpdateStateForWindow(win, true);
    }
    return true;
}

static void StopMouseDrag(MainWindow* win, int x, int y, bool aborted) {
    if (GetCapture() != win->hwndCanvas) {
        return;
    }

    if (GetCursor()) {
        SetCursorCached(IDC_ARROW);
    }
    ReleaseCapture();

    if (StopDraggingAnnotation(win, x, y, aborted)) {
        return;
    }

    if (aborted) {
        return;
    }

    Size drag(x - win->dragPrevPos.x, y - win->dragPrevPos.y);
    win->MoveDocBy(drag.dx, -2 * drag.dy);
}

void CancelDrag(MainWindow* win) {
    auto pt = win->dragPrevPos;
    auto [x, y] = pt;
    StopMouseDrag(win, x, y, true);
    win->mouseAction = MouseAction::None;
    win->linkOnLastButtonDown = nullptr;
    win->annotationBeingDragged = nullptr;
    win->annotationBeingResized = false;
    SetCursorCached(IDC_ARROW);
}

bool IsDragDistance(int x1, int x2, int y1, int y2) {
    int dx = abs(x1 - x2);
    int dragDx = GetSystemMetrics(SM_CXDRAG);
    if (dx > dragDx) {
        return true;
    }

    int dy = abs(y1 - y2);
    int dragDy = GetSystemMetrics(SM_CYDRAG);
    return dy > dragDy;
}

static bool gShowAnnotationNotification = true;

// Forward declaration
static RectF CalculateResizedRect(MainWindow* win, int x, int y);

static void OnMouseMove(MainWindow* win, int x, int y, WPARAM) {
    DisplayModel* dm = win->AsFixed();
    // ReportIf(!dm); // can happen if reload fails, we delete DisplayModel
    if (!dm) return;

    if (win->InPresentation()) {
        if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
            // logf("OnMouseMove: hiding cursor because black screen or white screen\n");
            SetCursor((HCURSOR) nullptr);
            return;
        }

        bool showingCursor = (GetCursor() != nullptr);
        bool sameAsLastPos = win->dragPrevPos.Eq(x, y);
        // logf("OnMouseMove(): win->InPresentation() (%d, %d) showingCursor: %d, same as last pos: %d\n", x,
        // y,
        //     (int)showingCursor, (int)sameAsLastPos);
        if (!sameAsLastPos) {
            // shortly display the cursor if the mouse has moved and the cursor is hidden
            if (!showingCursor) {
                // logf("OnMouseMove: temporary showing cursor\n");
                if (win->mouseAction == MouseAction::None) {
                    SetCursorCached(IDC_ARROW);
                } else {
                    SendMessageW(win->hwndCanvas, WM_SETCURSOR, 0, 0);
                }
            }
            if (win->dragPrevPos.Eq(-2, -3)) {
                // hack: hide cursor immediately. see EnterFullScreen
                SetTimer(win->hwndCanvas, kHideCursorTimerID, 1, nullptr);
            } else {
                // logf("OnMouseMove: starting kHideCursorTimerID\n");
                SetTimer(win->hwndCanvas, kHideCursorTimerID, kHideCursorDelayInMs, nullptr);
            }
        }
    }

    Point pos{x, y};
    NotificationWnd* cursorPosNotif = GetNotificationForGroup(win->hwndCanvas, kNotifCursorPos);

    if (win->dragStartPending) {
        if (!IsDragDistance(x, win->dragStart.x, y, win->dragStart.y)) {
            return;
        }
        win->dragStartPending = false;
        win->linkOnLastButtonDown = nullptr;
    }

    Point prevPos = win->dragPrevPos;
    switch (win->mouseAction) {
        case MouseAction::None: {
            Annotation* annot = dm->GetAnnotationAtPos(pos, nullptr);
            Annotation* prev = win->annotationUnderCursor;
            if (annot != prev) {
#if 0
                TempStr name = annot ? AnnotationReadableNameTemp(annot->type) : (TempStr) "none";
                TempStr prevName = prev ? AnnotationReadableNameTemp(prev->type) : (TempStr) "none";
                logf("different annot under cursor. prev: %s, new: %s\n", prevName, name);
#endif
                if (gShowAnnotationNotification) {
                    if (annot) {
                        // auto r = annot->bounds;
                        // logf("new pos: %d-%d, size: %d-%d\n", (int)r.x, (int)r.y, (int)r.dx, (int)r.dy);
                        RemoveNotificationsForGroup(win->hwndCanvas, kNotifAnnotation);
                        NotificationCreateArgs args;
                        args.hwndParent = win->hwndCanvas;
                        args.groupId = kNotifAnnotation;
                        args.timeoutMs = 3000;
                        args.delayInMs = 1000;
                        args.noClose = true;
                        TempStr name = annot ? AnnotationReadableNameTemp(annot->type) : (TempStr) "none";
                        const char* fmt = _TRA("%s annotation. Ctrl+click to edit.");
                        args.msg = str::FormatTemp(fmt, name);
                        ShowNotification(args);
                    }
                }
            }
            if (!annot) {
                RemoveNotificationsForGroup(win->hwndCanvas, kNotifAnnotation);
            }
            win->annotationUnderCursor = annot;
            break;
        }

        case MouseAction::Scrolling: {
            win->annotationUnderCursor = nullptr;
            win->yScrollSpeed = (y - win->dragStart.y) / SMOOTHSCROLL_SLOW_DOWN_FACTOR;
            win->xScrollSpeed = (x - win->dragStart.x) / SMOOTHSCROLL_SLOW_DOWN_FACTOR;
            break;
        }
        case MouseAction::SelectingText:
            if (GetCursor()) {
                SetCursorCached(IDC_IBEAM);
            }
            [[fallthrough]];
        case MouseAction::Selecting: {
            win->annotationUnderCursor = nullptr;
            win->selectionRect.dx = x - win->selectionRect.x;
            win->selectionRect.dy = y - win->selectionRect.y;
            win->selectionMeasure = dm->CvtFromScreen(win->selectionRect).Size();
            OnSelectionEdgeAutoscroll(win, x, y);
            ScheduleRepaint(win, 0);
            break;
        }
        case MouseAction::Dragging: {
            Annotation* annot = win->annotationBeingDragged;
            if (annot) {
                if (win->annotationBeingResized) {
                    // During resize, calculate and apply new rectangle in real-time
                    win->dragPrevPos = pos;
                    // Keep the resize cursor active during resize
                    SetCursorCached(GetCursorForResizeHandle((ResizeHandle)win->resizeHandle));

                    // Calculate and apply the new rectangle based on current mouse position
                    RectF newRect = CalculateResizedRect(win, x, y);
                    SetRect(annot, newRect);

                    MainWindowRerender(win);
                } else {
                    Size size = win->annotationBeingMovedSize;
                    DrawMovePattern(win, prevPos, size);
                    DrawMovePattern(win, pos, size);
                }
            } else {
                win->MoveDocBy(win->dragPrevPos.x - x, win->dragPrevPos.y - y);
            }
            break;
        }
    }
    win->dragPrevPos = pos;

    if (cursorPosNotif) {
        UpdateCursorPositionHelper(win, pos, cursorPosNotif);
    }
}

static void StartAnnotationDrag(MainWindow* win, Annotation* annot, Point& pt) {
    win->annotationBeingDragged = annot;
    DisplayModel* dm = win->AsFixed();
    CreateMovePatternLazy(win);
    RectF r = GetRect(annot);
    int pageNo = PageNo(annot);
    Rect rScreen = dm->CvtToScreen(pageNo, r);
    win->annotationBeingMovedSize = {rScreen.dx, rScreen.dy};
    int offsetX = rScreen.x - pt.x;
    int offsetY = rScreen.y - pt.y;
    win->annotationBeingMovedOffset = Point{offsetX, offsetY};
    DrawMovePattern(win, pt, win->annotationBeingMovedSize);
}

// Helper function to calculate new rectangle during resize
static RectF CalculateResizedRect(MainWindow* win, int x, int y) {
    DisplayModel* dm = win->AsFixed();
    Annotation* annot = win->annotationBeingDragged;
    int pageNo = PageNo(annot);

    // Convert screen coordinates to page coordinates
    Rect screenPt{x, y, 1, 1};
    RectF pagePt = dm->CvtFromScreen(screenPt, pageNo);

    RectF orig = win->annotationOriginalRect;
    RectF r = orig;

    Point startPt = win->dragStart;
    Rect startScreen{startPt.x, startPt.y, 1, 1};
    RectF startPage = dm->CvtFromScreen(startScreen, pageNo);

    float deltaX = pagePt.x - startPage.x;
    float deltaY = pagePt.y - startPage.y;

    const float minSize = 10.0F;
    auto handle = (ResizeHandle)win->resizeHandle;

    bool moveLeft =
        handle == ResizeHandle::TopLeft || handle == ResizeHandle::Left || handle == ResizeHandle::BottomLeft;
    bool moveRight =
        handle == ResizeHandle::TopRight || handle == ResizeHandle::Right || handle == ResizeHandle::BottomRight;
    bool moveTop = handle == ResizeHandle::TopLeft || handle == ResizeHandle::Top || handle == ResizeHandle::TopRight;
    bool moveBottom =
        handle == ResizeHandle::BottomLeft || handle == ResizeHandle::Bottom || handle == ResizeHandle::BottomRight;

    if (moveLeft) {
        r.x = orig.x + deltaX;
        r.dx = orig.dx - deltaX;
        if (r.dx < minSize) {
            r.x = orig.x + orig.dx - minSize;
            r.dx = minSize;
        }
    }
    if (moveRight) {
        r.dx = orig.dx + deltaX;
        r.dx = std::max(r.dx, minSize);
    }
    if (moveTop) {
        r.y = orig.y + deltaY;
        r.dy = orig.dy - deltaY;
        if (r.dy < minSize) {
            r.y = orig.y + orig.dy - minSize;
            r.dy = minSize;
        }
    }
    if (moveBottom) {
        r.dy = orig.dy + deltaY;
        r.dy = std::max(r.dy, minSize);
    }

    return r;
}

static void StartAnnotationResize(MainWindow* win, Annotation* annot, Point& pt, ResizeHandle handle) {
    win->annotationBeingDragged = annot;
    win->annotationBeingResized = true;
    win->resizeHandle = (int)handle;
    win->dragStart = pt;
    RectF r = GetRect(annot);
    win->annotationOriginalRect = r;
    SetCapture(win->hwndCanvas);
    win->mouseAction = MouseAction::Dragging;
    win->dragPrevPos = pt;
}

static bool StopAnnotationResize(MainWindow* win, int x, int y, bool aborted) {
    if (!win->annotationBeingResized) {
        return false;
    }

    Annotation* annot = win->annotationBeingDragged;
    win->annotationBeingResized = false;
    win->annotationBeingDragged = nullptr;

    // Release mouse capture and reset cursor
    if (GetCapture() == win->hwndCanvas) {
        ReleaseCapture();
    }
    SetCursorCached(IDC_ARROW);

    if (aborted || !annot) {
        return true;
    }

    // The annotation has already been updated during mouse move,
    // just notify and update toolbar
    NotifyAnnotationsChanged(win->CurrentTab()->editAnnotsWindow);
    MainWindowRerender(win);
    ToolbarUpdateStateForWindow(win, true);

    return true;
}

static void OnMouseLeftButtonDown(MainWindow* win, int x, int y, WPARAM key) {
    // lf("Left button clicked on %d %d", x, y);
    if (IsRightDragging(win)) {
        return;
    }

    if (MouseAction::Scrolling == win->mouseAction) {
        win->mouseAction = MouseAction::None;
        return;
    }

    if (win->mouseAction != MouseAction::None) {
        // this can be MouseAction::SelectingText (4)
        // can't reproduce it so far
        logf("OnMouseLeftButtonDown: win->mouseAction=%d\n", (int)win->mouseAction);
        // ReportIf(win->mouseAction != MouseAction::Idle);
        win->mouseAction = MouseAction::None;
        return;
    }

    HwndSetFocus(win->hwndFrame);
    DisplayModel* dm = win->AsFixed();
    ReportIf(!dm);
    Point pt{x, y};

    WindowTab* tab = win->CurrentTab();
    Annotation* annot = dm->GetAnnotationAtPos(pt, tab->selectedAnnotation);
    bool isMoveableAnnot = annot && AnnotationCanBeMoved(annot->type);
    if (isMoveableAnnot) {
        if (annot == tab->selectedAnnotation) {
            // dragging the selected annotation. do nothing here, just start dragging in mouse move
        } else if (tab->editAnnotsWindow || tab->selectedAnnotation) {
            // clicking on a different annotation while edit annotations window is open. or
            // other annotation is selected, select the clicked annotation and start dragging yet
            SetSelectedAnnotation(tab, annot);
        } else {
            isMoveableAnnot = false;
        }
    }

    // Check if we're clicking on a resize handle of the selected annotation
    // must check selectedAnnotation directly (not annot) because resize handles
    // extend beyond annotation bounds and GetAnnotationAtPos() won't find them
    ResizeHandle resizeHandle = ResizeHandle::None;
    if (tab->selectedAnnotation && AnnotationCanBeResized(tab->selectedAnnotation->type)) {
        resizeHandle = GetResizeHandleAt(win, pt, tab->selectedAnnotation);
    }

    if (resizeHandle != ResizeHandle::None) {
        StartAnnotationResize(win, tab->selectedAnnotation, pt, resizeHandle);
    } else if (isMoveableAnnot) {
        StartAnnotationDrag(win, annot, pt);
    } else {
        ReportIf(win->linkOnLastButtonDown);
        IPageElement* pageEl = dm->GetElementAtPos(pt, nullptr);
        if (pageEl) {
            if (pageEl->Is(kindPageElementDest)) {
                win->linkOnLastButtonDown = pageEl;
            }
        }
    }

    win->dragStartPending = true;
    win->dragStart = pt;

    // - without modifiers, clicking on text starts a text selection
    //   and clicking somewhere else starts a drag
    // - pressing Shift forces dragging
    // - pressing Ctrl forces a rectangular selection
    // - pressing Ctrl+Shift forces text selection
    // - not having CopySelection permission forces dragging
    bool isShift = IsShiftPressed();
    bool isCtrl = IsCtrlPressed();
    bool canCopy = HasPermission(Perm::CopySelection);
    bool isOverText = win->AsFixed()->IsOverText(pt);
    if (resizeHandle != ResizeHandle::None || isMoveableAnnot || !canCopy || (isShift || !isOverText) && !isCtrl) {
        StartMouseDrag(win, x, y);
    } else {
        OnSelectionStart(win, x, y, key);
    }
}

static void OnMouseLeftButtonUp(MainWindow* win, int x, int y, WPARAM key) {
    DisplayModel* dm = win->AsFixed();
    ReportIf(!dm);
    auto ma = win->mouseAction;
    if (MouseAction::None == ma || IsRightDragging(win)) {
        return;
    }

    if (MouseAction::Scrolling == ma) {
        win->mouseAction = MouseAction::None;
        // TODO: I'm seeing this in crash reports. Can we get button up without button down?
        // maybe when down happens on a different hwnd? How can I add more logging.
        // logfa("OnMouseLeftButtonUp: unexpected MouseAction::Scrolling (%d)\n", ma);
        // ReportIf(true);
        return;
    }

    // TODO: should IsDrag() ever be true here? We should get mouse move first
    bool didDragMouse = !win->dragStartPending || IsDragDistance(x, win->dragStart.x, y, win->dragStart.y);
    if (MouseAction::Dragging == ma) {
        if (win->annotationBeingResized) {
            StopAnnotationResize(win, x, y, !didDragMouse);
            // Trigger cursor update after resize
            SendMessageW(win->hwndCanvas, WM_SETCURSOR, 0, 0);
        } else {
            StopMouseDrag(win, x, y, !didDragMouse);
        }
    } else {
        OnSelectionStop(win, x, y, !didDragMouse);
        if (MouseAction::Selecting == ma && win->showSelection) {
            win->selectionMeasure = dm->CvtFromScreen(win->selectionRect).Size();
        }
    }

    win->mouseAction = MouseAction::None;

    Point pt(x, y);
    int pageNo = dm->GetPageNoByPoint(pt);
    PointF ptPage = dm->CvtFromScreen(pt, pageNo);

    // TODO: win->linkHandler->GotoLink might spin the event loop
    IPageElement* link = win->linkOnLastButtonDown;
    win->linkOnLastButtonDown = nullptr;

    WindowTab* tab = win->CurrentTab();
    if (didDragMouse) {
        // no-op
        return;
    }

    if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
        /* return from white/black screens in presentation mode */
        win->ChangePresentationMode(PM_ENABLED);
        return;
    }

    if (IsCtrlPressed() && win->annotationUnderCursor) {
        ShowEditAnnotationsWindow(tab, win->annotationUnderCursor);
        return;
    }

    if (win->annotationUnderCursor && (tab->selectedAnnotation || tab->editAnnotsWindow)) {
        SetSelectedAnnotation(tab, win->annotationUnderCursor);
        return;
    }

    if (link && link->GetRect().Contains(ptPage)) {
        /* follow an active link */
        IPageDestination* dest = link->AsLink();
        // highlight the clicked link (as a reminder of the last action once the user returns)
        Kind kind = nullptr;
        if (dest) {
            kind = dest->GetKind();
        }
        if ((kindDestinationLaunchURL == kind || kindDestinationLaunchFile == kind)) {
            DeleteOldSelectionInfo(win, true);
            tab->selectionOnPage = SelectionOnPage::FromRectangle(dm, dm->CvtToScreen(pageNo, link->GetRect()));
            win->showSelection = tab->selectionOnPage != nullptr;
            ScheduleRepaint(win, 0);
        }
        SetCursorCached(IDC_ARROW);
        win->ctrl->HandleLink(dest, win->linkHandler);
        // win->linkHandler->GotoLink(dest);
        return;
    }

    if (win->showSelection) {
        /* if we had a selection and this was just a click, hide the selection */
        ClearSearchResult(win);
        return;
    }

    if (win->fwdSearchMark.show && gGlobalPrefs->forwardSearch.highlightPermanent) {
        /* if there's a permanent forward search mark, hide it */
        win->fwdSearchMark.show = false;
        ScheduleRepaint(win, 0);
        return;
    }

    if (PM_ENABLED == win->presentation) {
        /* in presentation mode, change pages on left/right-clicks */
        if ((key & MK_SHIFT)) {
            tab->ctrl->GoToPrevPage();
        } else {
            tab->ctrl->GoToNextPage();
        }
        return;
    }
}

bool gDisableInteractiveInverseSearch = false;

static void OnMouseLeftButtonDblClk(MainWindow* win, int x, int y, WPARAM key) {
    // lf("Left button clicked on %d %d", x, y);
    auto isLeft = bit::IsMaskSet(key, (WPARAM)MK_LBUTTON);
    if (gGlobalPrefs->enableTeXEnhancements && !gDisableInteractiveInverseSearch && isLeft) {
        bool dontSelect = OnInverseSearch(win, x, y);
        if (dontSelect) {
            return;
        }
    }

    DisplayModel* dm = win->AsFixed();
    // note: before 3.5 double-click used to turn 2 pages
    // OnMouseLeftButtonDown(win, x, y, key);
    Point mousePos = Point(x, y);
    bool isOverText = dm->IsOverText(mousePos);

    if (isLeft && (win->presentation || win->isFullScreen)) {
        // in fullscreen we allow to exit by tapping in upper right corner
        constexpr int kCornerSize = 64;
        Rect r = ClientRect(win->hwndCanvas);
        if (!isOverText && (x >= (r.dx - kCornerSize)) && (y < kCornerSize)) {
            ExitFullScreen(win);
            return;
        }
    }

    int elementPageNo = -1;
    IPageElement* pageEl = dm->GetElementAtPos(mousePos, &elementPageNo);
    if (isOverText) {
        int pageNo = dm->GetPageNoByPoint(mousePos);
        if (win->ctrl->ValidPageNo(pageNo)) {
            PointF pt = dm->CvtFromScreen(mousePos, pageNo);
            dm->textSelection->SelectWordAt(pageNo, pt.x, pt.y);
            UpdateTextSelection(win, false);
            ScheduleRepaint(win, 0);
        }
        return;
    }

    if (!pageEl) {
        return;
    }
    if (pageEl->Is(kindPageElementDest)) {
        // speed up navigation in a file where navigation links are in a fixed position
        OnMouseLeftButtonDown(win, x, y, key);
    } else if (pageEl->Is(kindPageElementImage)) {
        // select an image that could be copied to the clipboard
        Rect rc = dm->CvtToScreen(elementPageNo, pageEl->GetRect());

        DeleteOldSelectionInfo(win, true);
        win->CurrentTab()->selectionOnPage = SelectionOnPage::FromRectangle(dm, rc);
        win->showSelection = win->CurrentTab()->selectionOnPage != nullptr;
        ScheduleRepaint(win, 0);
    }
}

static void OnMouseMiddleButtonDown(MainWindow* win, int x, int y, WPARAM) {
    // Handle message by recording placement then moving document as mouse moves.

    switch (win->mouseAction) {
        case MouseAction::None:
            win->mouseAction = MouseAction::Scrolling;

            win->dragStartPending = true;
            // record current mouse position, the farther the mouse is moved
            // from this position, the faster we scroll the document
            win->dragStart = Point(x, y);
            SetCursorCached(IDC_SIZEALL);
            break;

        case MouseAction::Scrolling:
            win->mouseAction = MouseAction::None;
            break;
    }
}

static void OnMouseMiddleButtonUp(MainWindow* win, int x, int y, WPARAM) {
    switch (win->mouseAction) {
        case MouseAction::Scrolling:
            if (!win->dragStartPending) {
                win->mouseAction = MouseAction::None;
                SetCursorCached(IDC_ARROW);
                break;
            }
    }
}

static void OnMouseRightButtonDown(MainWindow* win, int x, int y) {
    // lf("Right button clicked on %d %d", x, y);
    if (MouseAction::Scrolling == win->mouseAction) {
        win->mouseAction = MouseAction::None;
    } else if (win->mouseAction != MouseAction::None) {
        return;
    }
    ReportIf(!win->AsFixed());

    HwndSetFocus(win->hwndFrame);

    win->dragStartPending = true;
    win->dragStart = Point(x, y);

    StartMouseDrag(win, x, y, true);
}

static void OnMouseRightButtonUp(MainWindow* win, int x, int y, WPARAM key) {
    ReportIf(!win->AsFixed());
    if (!IsRightDragging(win)) {
        return;
    }

    int isDragXOrY = IsDragDistance(x, win->dragStart.x, y, win->dragStart.y);
    bool didDragMouse = !win->dragStartPending || isDragXOrY;
    StopMouseDrag(win, x, y, !didDragMouse);

    win->mouseAction = MouseAction::None;

    if (didDragMouse) {
        /* pass */;
    } else if (PM_ENABLED == win->presentation) {
        if ((key & MK_CONTROL)) {
            OnWindowContextMenu(win, x, y);
        } else if ((key & MK_SHIFT)) {
            win->ctrl->GoToNextPage();
        } else {
            win->ctrl->GoToPrevPage();
        }
    }
    /* return from white/black screens in presentation mode */
    else if (PM_BLACK_SCREEN == win->presentation || PM_WHITE_SCREEN == win->presentation) {
        win->ChangePresentationMode(PM_ENABLED);
    } else {
        OnWindowContextMenu(win, x, y);
    }
}

static void OnMouseRightButtonDblClick(MainWindow* win, int x, int y, WPARAM key) {
    if (win->presentation && !(key & ~MK_RBUTTON)) {
        // in presentation mode, right clicks turn the page,
        // make two quick right clicks (AKA one double-click) turn two pages
        OnMouseRightButtonDown(win, x, y);
        return;
    }
}

#ifdef DRAW_PAGE_SHADOWS
#define BORDER_SIZE 1
#define SHADOW_OFFSET 4
static void PaintPageFrameAndShadow(HDC hdc, Rect& bounds, Rect& pageRect, bool presentation) {
    // Frame info
    Rect frame = bounds;
    frame.Inflate(BORDER_SIZE, BORDER_SIZE);

    // Shadow info
    Rect shadow = frame;
    shadow.Offset(SHADOW_OFFSET, SHADOW_OFFSET);
    if (frame.x < 0) {
        // the left of the page isn't visible, so start the shadow at the left
        int diff = std::min(-pageRect.x, SHADOW_OFFSET);
        shadow.x -= diff;
        shadow.dx += diff;
    }
    if (frame.y < 0) {
        // the top of the page isn't visible, so start the shadow at the top
        int diff = std::min(-pageRect.y, SHADOW_OFFSET);
        shadow.y -= diff;
        shadow.dy += diff;
    }

    // Draw shadow
    if (!presentation) {
        AutoDeleteBrush brush = CreateSolidBrush(COL_PAGE_SHADOW);
        FillRect(hdc, &shadow.ToRECT(), brush);
    }

    // Draw frame
    ScopedGdiObj<HPEN> pe(CreatePen(PS_SOLID, 1, presentation ? TRANSPARENT : COL_PAGE_FRAME));
    AutoDeleteBrush brush = CreateSolidBrush(gCurrentTheme->window.backgroundColor);
    SelectObject(hdc, pe);
    SelectObject(hdc, brush);
    Rectangle(hdc, frame.x, frame.y, frame.x + frame.dx, frame.y + frame.dy);
}
#else
static void PaintPageFrameAndShadow(HDC hdc, Rect& bounds, Rect&, bool) {
    AutoDeletePen pen(CreatePen(PS_NULL, 0, 0));
    COLORREF bgCol;
    ThemeDocumentColors(bgCol);
    AutoDeleteBrush brush(CreateSolidBrush(bgCol));
    ScopedSelectPen restorePen(hdc, pen);
    ScopedSelectObject restoreBrush(hdc, brush);
    Rectangle(hdc, bounds.x, bounds.y, bounds.x + bounds.dx + 1, bounds.y + bounds.dy + 1);
}
#endif

/* debug code to visualize links (can block while rendering) */
static void DebugShowLinks(DisplayModel* dm, HDC hdc) {
    if (!gGlobalPrefs->showLinks) {
        return;
    }

    Rect viewPortRect(Point(), dm->GetViewPort().Size());

    ScopedSelectObject autoPen(hdc, CreatePen(PS_SOLID, 1, RGB(0x00, 0x00, 0xff)), true);

    for (int pageNo = dm->PageCount(); pageNo >= 1; --pageNo) {
        PageInfo* pageInfo = dm->GetPageInfo(pageNo);
        if (!pageInfo || !pageInfo->shown || 0.0 == pageInfo->visibleRatio) {
            continue;
        }

        Vec<IPageElement*> els = dm->GetEngine()->GetElements(pageNo);

        for (auto& el : els) {
            if (el->Is(kindPageElementImage)) {
                continue;
            }
            Rect rect = dm->CvtToScreen(pageNo, el->GetRect());
            Rect isect = viewPortRect.Intersect(rect);
            if (!isect.IsEmpty()) {
                isect.Inflate(2, 2);
                DrawRect(hdc, isect);
            }
        }
    }

    if (false && dm->GetZoomVirtual() == kZoomFitContent) {
        // also display the content box when fitting content
        for (int pageNo = dm->PageCount(); pageNo >= 1; --pageNo) {
            PageInfo* pageInfo = dm->GetPageInfo(pageNo);
            if (!pageInfo->shown || 0.0 == pageInfo->visibleRatio) {
                continue;
            }

            auto cbbox = dm->GetEngine()->PageContentBox(pageNo);
            Rect rect = dm->CvtToScreen(pageNo, cbbox);
            DrawRect(hdc, rect);
        }
    }
}

// cf. https://web.archive.org/web/20140201011540/http://forums.fofou.org/sumatrapdf/topic?id=3183580&comments=15
static void GetGradientColor(COLORREF a, COLORREF b, float perc, TRIVERTEX* tv) {
    u8 ar, ag, ab;
    u8 br, bg, bb;
    UnpackColor(a, ar, ag, ab);
    UnpackColor(b, br, bg, bb);

    tv->Red = (COLOR16)((ar + perc * (br - ar)) * 256);
    tv->Green = (COLOR16)((ag + perc * (bg - ag)) * 256);
    tv->Blue = (COLOR16)((ab + perc * (bb - ab)) * 256);
}

// Draw a border around selected annotation
static bool gDrawOldStyleAnnotationRect = false;

NO_INLINE static void PaintCurrentEditAnnotationMark(WindowTab* tab, HDC hdc, DisplayModel* dm) {
    if (!tab) {
        return;
    }
    Annotation* annot = tab->selectedAnnotation;
    if (!annot) {
        return;
    }
    int pageNo = annot->pageNo;
    if (!dm->PageVisible(pageNo)) {
        // CvtToScreen() might not work if page is not visible because
        // it might not have zoom etc. calculated yet
        return;
    }
    bool canResize = AnnotationCanBeResized(annot->type);

    Rect rect = dm->CvtToScreen(pageNo, GetRect(annot));
    if (!tab->didScrollToSelectedAnnotation) {
        dm->ScrollScreenToRect(pageNo, rect);
        tab->didScrollToSelectedAnnotation = true;
    }
    rect.Inflate(4, 4);

    Gdiplus::Graphics gs(hdc);

    if (gDrawOldStyleAnnotationRect) {
        Gdiplus::Color col = GdiRgbFromCOLORREF(0xff3333); // blue
        Gdiplus::Color colHatch2((Gdiplus::ARGB)Gdiplus::Color::Yellow);
        Gdiplus::HatchBrush br(Gdiplus::HatchStyleCross, colHatch2, col);
        Gdiplus::Pen pen(&br, 4);
        gs.DrawRectangle(&pen, rect.x, rect.y, rect.dx, rect.dy);
    } else {
        Gdiplus::Color gray(180, 128, 128, 128);
        Gdiplus::Pen pen(gray, 2);
        pen.SetDashStyle(Gdiplus::DashStyleDot);
        gs.DrawRectangle(&pen, rect.x, rect.y, rect.dx, rect.dy);
    }

    if (!canResize) {
        return;
    }

    // Draw resize handles
    Gdiplus::SolidBrush handleBrush(Gdiplus::Color(255, 255, 255, 255)); // White
    Gdiplus::Pen handlePen(Gdiplus::Color(255, 0, 0, 0), 1);             // Black
    int hs = 6;                                                          // handle size
    int hh = hs / 2;                                                     // half handle

    int left = rect.x - hh;
    int midX = rect.x + rect.dx / 2 - hh;
    int right = rect.x + rect.dx - hh;
    int top = rect.y - hh;
    int midY = rect.y + rect.dy / 2 - hh;
    int bottom = rect.y + rect.dy - hh;

    auto drawHandle = [&](int x, int y) {
        gs.FillRectangle(&handleBrush, x, y, hs, hs);
        gs.DrawRectangle(&handlePen, x, y, hs, hs);
    };

    // corners
    drawHandle(left, top);
    drawHandle(right, top);
    drawHandle(right, bottom);
    drawHandle(left, bottom);
    // edges
    drawHandle(midX, top);
    drawHandle(right, midY);
    drawHandle(midX, bottom);
    drawHandle(left, midY);
}

static bool DrawDocument(MainWindow* win, HDC hdc, RECT* rcArea) {
    ReportIf(!win->AsFixed());
    if (!win->AsFixed()) {
        return false;
    }
    DisplayModel* dm = win->AsFixed();
    // logf("DrawDocument RenderCache:\n");

    bool isImage = dm->GetEngine()->IsImageCollection();
    // draw comic books and single images on a black background
    // (without frame and shadow)
    bool paintOnBlackWithoutShadow = win->presentation || isImage;
    COLORREF colDocBg;
    COLORREF colDocTxt = ThemeDocumentColors(colDocBg);
    if (isImage) {
        colDocBg = 0x0;
        colDocTxt = 0xffffff;
    }

    bool shouldPaint = false;
    auto* gcols = gGlobalPrefs->fixedPageUI.gradientColors;
    auto nGCols = gcols->size();
    if (paintOnBlackWithoutShadow) {
        AutoDeleteBrush brush = CreateSolidBrush(WIN_COL_BLACK);
        FillRect(hdc, rcArea, brush);
    } else if (0 == nGCols) {
        auto col = ThemeMainWindowBackgroundColor();
        AutoDeleteBrush brush = CreateSolidBrush(col);
        FillRect(hdc, rcArea, brush);
    } else {
        COLORREF colors[3];
        colors[0] = ParseColor(gcols->at(0), WIN_COL_WHITE);
        if (nGCols == 1) {
            colors[1] = colors[2] = colors[0];
        } else if (nGCols == 2) {
            colors[2] = ParseColor(gcols->at(1), WIN_COL_WHITE);
            colors[1] =
                RGB((GetRed(colors[0]) + GetRed(colors[2])) / 2, (GetGreen(colors[0]) + GetGreen(colors[2])) / 2,
                    (GetBlue(colors[0]) + GetBlue(colors[2])) / 2);
        } else {
            colors[1] = ParseColor(gcols->at(1), WIN_COL_WHITE);
            colors[2] = ParseColor(gcols->at(2), WIN_COL_WHITE);
        }
        Size size = dm->GetCanvasSize();
        float percTop = 1.0F * dm->GetViewPort().y / size.dy;
        float percBot = 1.0F * dm->GetViewPort().BR().y / size.dy;
        if (!IsContinuous(dm->GetDisplayMode())) {
            percTop += dm->CurrentPageNo() - 1;
            percTop /= dm->PageCount();
            percBot += dm->CurrentPageNo() - 1;
            percBot /= dm->PageCount();
        }
        Size vp = dm->GetViewPort().Size();
        TRIVERTEX tv[4] = {{0, 0}, {vp.dx, vp.dy / 2}, {0, vp.dy / 2}, {vp.dx, vp.dy}};
        GRADIENT_RECT gr[2] = {{0, 1}, {2, 3}};

        COLORREF col0 = colors[0];
        COLORREF col1 = colors[1];
        COLORREF col2 = colors[2];
        if (percTop < 0.5F) {
            GetGradientColor(col0, col1, 2 * percTop, &tv[0]);
        } else {
            GetGradientColor(col1, col2, 2 * (percTop - 0.5F), &tv[0]);
        }

        if (percBot < 0.5f) {
            GetGradientColor(col0, col1, 2 * percBot, &tv[3]);
        } else {
            GetGradientColor(col1, col2, 2 * (percBot - 0.5F), &tv[3]);
        }

        bool needCenter = percTop < 0.5F && percBot > 0.5F;
        if (needCenter) {
            GetGradientColor(col1, col1, 0, &tv[1]);
            GetGradientColor(col1, col1, 0, &tv[2]);
            tv[1].y = tv[2].y = (LONG)((0.5F - percTop) / (percBot - percTop) * vp.dy);
        } else {
            gr[0].LowerRight = 3;
        }
        // TODO: disable for less than about two screen heights?
        ULONG nMesh = 1;
        if (needCenter) {
            nMesh = 2;
        }
        GradientFill(hdc, tv, dimof(tv), gr, nMesh, GRADIENT_FILL_RECT_V);
    }

    bool rendering = false;
    Rect screen(Point(), dm->GetViewPort().Size());

    bool isRtl = IsUIRtl();
    for (int pageNo = 1; pageNo <= dm->PageCount(); ++pageNo) {
        PageInfo* pageInfo = dm->GetPageInfo(pageNo);
        if (!pageInfo || 0.0F == pageInfo->visibleRatio) {
            continue;
        }
        ReportIf(!pageInfo->shown);
        if (!pageInfo->shown) {
            continue;
        }

        Rect bounds = pageInfo->pageOnScreen.Intersect(screen);
        // don't paint the frame background for images
        if (!dm->GetEngine()->IsImageCollection()) {
            Rect r = pageInfo->pageOnScreen;
            auto presMode = win->presentation;
            PaintPageFrameAndShadow(hdc, bounds, r, presMode);
        }

        bool renderOutOfDateCue = false;
        int renderDelay = gRenderCache->Paint(hdc, bounds, dm, pageNo, pageInfo, &renderOutOfDateCue);
        if (renderDelay == 0 || renderDelay == RENDER_DELAY_FAILED) {
            shouldPaint = true;
        }
        if (renderDelay != 0) {
            HFONT fontRightTxt = CreateSimpleFont(hdc, "MS Shell Dlg", 14);
            HGDIOBJ hPrevFont = SelectObject(hdc, fontRightTxt);
            if (renderDelay != RENDER_DELAY_FAILED) {
                if (renderDelay < REPAINT_MESSAGE_DELAY_IN_MS) {
                    ScheduleRepaint(win, REPAINT_MESSAGE_DELAY_IN_MS / 4);
                } else {
                    SetTextColor(hdc, colDocTxt);
                    DrawCenteredText(hdc, bounds, _TRA("Please wait - rendering..."), isRtl);
                }
                rendering = true;
            } else {
#if 0
                AutoDeletePen pen(CreatePen(PS_SOLID, 2, RGB(0xff, 0, 0)));
                ScopedSelectPen restorePen(hdc, pen);
                auto x = bounds.x;
                auto y = bounds.y;
                Rectangle(hdc, x, y, x + bounds.dx, y + bounds.dy);
#endif
                auto prevCol = SetTextColor(hdc, colDocTxt);
                DrawCenteredText(hdc, bounds, _TRA("Couldn't render the page"), isRtl);
                SetTextColor(hdc, prevCol);
            }
            SelectObject(hdc, hPrevFont);
            continue;
        }

        if (!renderOutOfDateCue) {
            continue;
        }

        HDC bmpDC = CreateCompatibleDC(hdc);
        if (!bmpDC) {
            continue;
        }
        SelectObject(bmpDC, gBitmapReloadingCue);
        int size = DpiScale(win->hwndFrame, 16);
        int cx = std::min(bounds.dx, 2 * size);
        int cy = std::min(bounds.dy, 2 * size);
        int x = bounds.x + bounds.dx - std::min((cx + size) / 2, cx);
        int y = bounds.y + std::max((cy - size) / 2, 0);
        int dxDest = std::min(cx, size);
        int dyDest = std::min(cy, size);
        StretchBlt(hdc, x, y, dxDest, dyDest, bmpDC, 0, 0, 16, 16, SRCCOPY);
        DeleteDC(bmpDC);
    }

    WindowTab* tab = win->CurrentTab();
    PaintCurrentEditAnnotationMark(tab, hdc, dm);

    if (win->showSelection) {
        PaintSelection(win, hdc);
    }

    if (win->fwdSearchMark.show) {
        PaintForwardSearchMark(win, hdc);
    }

    if (!rendering) {
        DebugShowLinks(dm, hdc);
    }
    return shouldPaint;
}

// touchpad fork: while pinch-zooming, paints a stretched snapshot instead of the document
static bool DManipPaintVisual(MainWindow* win, HDC hdc);

static void OnPaintDocument(MainWindow* win) {
    auto t = TimeGet();
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(win->hwndCanvas, &ps);

    switch (win->presentation) {
        case PM_BLACK_SCREEN:
            FillRect(hdc, &ps.rcPaint, GetStockBrush(BLACK_BRUSH));
            break;
        case PM_WHITE_SCREEN:
            FillRect(hdc, &ps.rcPaint, GetStockBrush(WHITE_BRUSH));
            break;
        default:
            if (DManipPaintVisual(win, hdc)) {
                break;
            }
            bool shouldPaint = DrawDocument(win, win->buffer->GetDC(), &ps.rcPaint);
            if (!gNoFlickerRender || shouldPaint) {
                win->buffer->Flush(hdc);
            }
    }

    EndPaint(win->hwndCanvas, &ps);
    if (gShowFrameRate) {
        win->frameRateWnd->ShowFrameRateDur(TimeSinceInMs(t));
    }
}

static void SetTextOrArrorCursor(DisplayModel* dm, Point pt) {
    if (dm->IsOverText(pt)) {
        SetCursorCached(IDC_IBEAM);
    } else {
        SetCursorCached(IDC_ARROW);
    }
}

// TODO: this gets called way too often
static LRESULT OnSetCursorMouseNone(MainWindow* win, HWND hwnd) {
    DisplayModel* dm = win->AsFixed();
    Point pt = HwndGetCursorPos(hwnd);
    if (!dm || !GetCursor() || pt.IsEmpty()) {
        win->DeleteToolTip();
        return FALSE;
    }
    if (GetNotificationForGroup(win->hwndCanvas, kNotifCursorPos)) {
        SetCursorCached(IDC_CROSS);
        return TRUE;
    }

    WindowTab* tab = win->CurrentTab();
    Annotation* selected = tab->selectedAnnotation;

    // Check if hovering over resize handle of selected annotation
    if (selected && AnnotationCanBeResized(selected->type)) {
        ResizeHandle handle = GetResizeHandleAt(win, pt, selected);
        if (handle != ResizeHandle::None) {
            SetCursorCached(GetCursorForResizeHandle(handle));
            return TRUE;
        }
    }

    Annotation* annot = dm->GetAnnotationAtPos(pt, selected);
    if (annot && (selected || tab->editAnnotsWindow)) {
        SetCursorCached(IDC_HAND);
        return TRUE;
    }

    int pageNo = 0;
    IPageElement* pageEl = dm->GetElementAtPos(pt, &pageNo);
    if (!pageEl) {
        SetTextOrArrorCursor(dm, pt);
        win->DeleteToolTip();
        return TRUE;
    }
    char* text = pageEl->GetValue();
    if (!dm->ValidPageNo(pageNo)) {
        const char* kind = pageEl->GetKind();
        logf("OnSetCursorMouseIdle: page element '%s' of kind '%s' on invalid page %d\n", text, kind, pageNo);
        ReportIf(true);
        return TRUE;
    }
    auto r = pageEl->GetRect();
    Rect rc = dm->CvtToScreen(pageNo, r);
    win->ShowToolTip(text, rc, true);

    bool isLink = pageEl->Is(kindPageElementDest);

    if (isLink) {
        SetCursorCached(IDC_HAND);
    } else {
        SetTextOrArrorCursor(dm, pt);
    }
    return TRUE;
}

static LRESULT OnSetCursor(MainWindow* win, HWND hwnd) {
    ReportIf(win->hwndCanvas != hwnd);
    if (win->mouseAction != MouseAction::None) {
        win->DeleteToolTip();
    }

    switch (win->mouseAction) {
        case MouseAction::Dragging:
            if (win->annotationBeingResized) {
                SetCursorCached(GetCursorForResizeHandle((ResizeHandle)win->resizeHandle));
            } else {
                SetCursor(gCursorDrag);
            }
            return TRUE;
        case MouseAction::Scrolling:
            SetCursorCached(IDC_SIZEALL);
            return TRUE;
        case MouseAction::SelectingText:
            SetCursorCached(IDC_IBEAM);
            return TRUE;
        case MouseAction::Selecting:
            break;
        case MouseAction::None:
            return OnSetCursorMouseNone(win, hwnd);
    }
    return win->presentation ? TRUE : FALSE;
}

float ScaleZoomBy(MainWindow* win, float factor) {
    auto zoomVirt = win->ctrl->GetZoomVirtual(true);
    return factor * zoomVirt;
}

static bool gWheelZoomRelative = true;

// we guess this is part of continous zoom action if WM_MOUSEWHEEL
bool IsFirstWheelMsg(LARGE_INTEGER& lastTime) {
    auto currTime = TimeGet();
    auto elapsedMs = TimeDiffMs(lastTime, currTime);
    // 150 ms is a heuristic based on looking at logs
    if (elapsedMs < 150.0) {
        // logf("IsFirstWheelMsg: no, elapsed: %.f\n", (float)elapsedMs);
        lastTime = currTime;
        return false;
    }
    // logf("IsFirstWheelMsg: yes, elapsed: %.f\n", (float)elapsedMs);
    lastTime = currTime;
    return true;
}

// this does zooming via mouse wheel (with ctrl or right mouse buttone)
static void ZoomByMouseWheel(MainWindow* win, WPARAM wp) {
    // don't show the context menu when zooming with the right mouse-button down
    win->dragStartPending = false;
    // Kill the smooth scroll timer when zooming
    // We don't want to move to the new updated y offset after zooming
    KillTimer(win->hwndCanvas, kSmoothScrollTimerID);

    short delta = GET_WHEEL_DELTA_WPARAM(wp);
    Point pt = HwndGetCursorPos(win->hwndCanvas);
    float newZoom;
    float factor = 0;
    if (!gWheelZoomRelative) {
        // before 3.6 we were scrolling by steps
        newZoom = win->ctrl->GetNextZoomStep(delta < 0 ? kZoomMin : kZoomMax);
        bool smartZoom = false; // Note: if true will prioritze selection
        SmartZoom(win, newZoom, &pt, smartZoom);
        return;
    }

    static LARGE_INTEGER lastWheelMsgTime{};
    static int accumDelta = 0;
    static float initialZoomVritual = 0;

    if (IsFirstWheelMsg(lastWheelMsgTime)) {
        initialZoomVritual = win->ctrl->GetZoomVirtual(true);
        accumDelta = 0;
    }

    // special case the value coming from pinch gensture on thinkpad touchpad
    // WHEEL_DELTA is 120, which is too fast, so we slow down zooming
    // 10 is heuristic
    if (delta == WHEEL_DELTA) {
        delta = 10;
    } else if (delta == -WHEEL_DELTA) {
        delta = -10;
    }

    accumDelta += delta;
    // calc zooming factor as centered around 1.f (1 is no change, > 1 is zoom in, < 1 is zoom out)
    // from delta values that are centered around 0
    bool negative = accumDelta < 0;

    factor = (float)std::abs(accumDelta) / 100.F;
    factor = 1.F + factor;
    if (negative) {
        factor = 1.F / factor;
    }
    newZoom = initialZoomVritual * factor;
    bool smartZoom = false; // Note: if true will prioritze selection
    SmartZoom(win, newZoom, &pt, smartZoom);

    // logf("delta: %d, accumDelta: %d, factor: %f, newZoom: %f\n", delta, accumDelta, factor, newZoom);
}

static LRESULT CanvasOnMouseWheel(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    // Scroll the ToC sidebar, if it's visible and the cursor is in it
    if (win->tocVisible && IsCursorOverWindow(win->tocTreeView->hwnd) && !gWheelMsgRedirect) {
        // Note: hwndTocTree's window procedure doesn't always handle
        //       WM_MOUSEWHEEL and when it's bubbling up, we'd return
        //       here recursively - prevent that
        gWheelMsgRedirect = true;
        LRESULT res = SendMessageW(win->tocTreeView->hwnd, msg, wp, lp);
        gWheelMsgRedirect = false;
        return res;
    }

    DisplayModel* dm = win->AsFixed();

    // Note: not all mouse drivers correctly report the Ctrl key's state
    // isCtrl is also set if this is pinch gestore from touchpad (on thinkpad x1 at least).
    bool isCtrl = (LOWORD(wp) & MK_CONTROL) || IsCtrlPressed();
    bool isAlt = (LOWORD(wp) & MK_ALT) || IsAltPressed();
    bool isRightButton = (LOWORD(wp) & MK_RBUTTON);
    bool isZooming = isCtrl || isRightButton;
    if (isZooming) {
        ZoomByMouseWheel(win, wp);
        return 0;
    }

    bool hScroll = (LOWORD(wp) & MK_SHIFT) || IsShiftPressed();
    bool vScroll = !hScroll;
    bool isCont = !IsContinuous(win->ctrl->GetDisplayMode());

    // logf("delta: %d, accumDelta: %d, hscroll: %d, continuous: %d, gDeltaPerLine: %d\n", (int)delta,
    // win->wheelAccumDelta,
    //      (int)hScroll, (int)isCont, gDeltaPerLine);

    // Alt speeds up scrolling but also triggers showing menu
    // this will suppress next menu trigger to avoid accidental triggering of menu
    if (isAlt) {
        gSupressNextAltMenuTrigger = true;
    }

    short delta = GET_WHEEL_DELTA_WPARAM(wp);
    // Handle page-by-page navigation for non-continuous modes and SinglePage mode
    bool isSinglePageMode =
        gGlobalPrefs->scrollbarInSinglePage && (win->ctrl->GetDisplayMode() == DisplayMode::SinglePage);

    // For SinglePage mode with content requiring scrolling, use continuous scrolling behavior
    if (isSinglePageMode && vScroll) {
        if (dm && dm->NeedVScroll()) {
            // Content is larger than viewport, use continuous scrolling
            // Fall through to the default scrolling behavior below
        } else {
            // Content fits in viewport, use page-by-page navigation
            int pageFlipDelta = WHEEL_DELTA; // One wheel click = one page
            win->wheelAccumDelta += delta;
            if (win->wheelAccumDelta >= pageFlipDelta) {
                win->ctrl->GoToPrevPage();
                win->wheelAccumDelta -= pageFlipDelta;
                return 0;
            }
            if (win->wheelAccumDelta <= -pageFlipDelta) {
                win->ctrl->GoToNextPage();
                win->wheelAccumDelta += pageFlipDelta;
                return 0;
            }
            return 0;
        }
    }

    // Handle page-by-page navigation for other non-continuous modes (but not SinglePage mode)
    if (vScroll && !isCont && !isSinglePageMode) {
        int pageFlipDelta = WHEEL_DELTA * 3; // Three wheel clicks = one page (original behavior)

        float zoomVirt = win->ctrl->GetZoomVirtual();
        // in fit content we might show vert scrollbar but we want to flip the whole page on mouse wheel
        bool flipPage = zoomVirt == kZoomFitContent;
        if (dm && !dm->NeedVScroll()) {
            // if page/pages fully fit in window, flip the whole page
            // logf("  flipping page because !dm->NeedVScroll()\n");
            flipPage = true;
        }

        // int scrolLPos = GetScrollPos(win->hwndCanvas, SB_VERT);
        //  Note: pre 3.6 didn't care about horizontallScroll and kZoomFitPage was handled below
        if (flipPage) {
            win->wheelAccumDelta += delta;
            if (win->wheelAccumDelta >= pageFlipDelta) {
                win->ctrl->GoToPrevPage();
                win->wheelAccumDelta -= pageFlipDelta;
                return 0;
            }
            if (win->wheelAccumDelta <= -pageFlipDelta) {
                win->ctrl->GoToNextPage();
                win->wheelAccumDelta += pageFlipDelta;
                return 0;
            }
            return 0;
        }
    }

    if (gDeltaPerLine == 0) {
        return 0;
    }

    // For SinglePage mode with zoomed content, use continuous scrolling with page transitions
    if (isSinglePageMode && vScroll && dm) {
        if (dm->NeedVScroll()) {
            // Use continuous scrolling that handles page transitions at boundaries
            SCROLLINFO si{};
            si.cbSize = sizeof(si);
            si.fMask = SIF_PAGE;
            GetScrollInfo(win->hwndCanvas, hScroll ? SB_HORZ : SB_VERT, &si);
            int scrollBy = -MulDiv(si.nPage, delta * 30, WHEEL_DELTA);
            // on sensitive touchpads delta can be very small
            if (scrollBy == 0) return 0;
            if (hScroll) {
                dm->ScrollXBy(scrollBy);
            } else {
                dm->ScrollYBy(scrollBy, true);
            }
            return 0;
        }
    }

    if (gDeltaPerLine < 0 && dm) {
        // scroll by (fraction of a) page
        SCROLLINFO si{};
        si.cbSize = sizeof(si);
        si.fMask = SIF_PAGE;
        GetScrollInfo(win->hwndCanvas, hScroll ? SB_HORZ : SB_VERT, &si);
        int scrollBy = -MulDiv(si.nPage, delta, WHEEL_DELTA);
        // on sensitive touchpads delta can be very small
        if (scrollBy == 0) return 0;
        if (hScroll) {
            dm->ScrollXBy(scrollBy);
        } else {
            dm->ScrollYBy(scrollBy, true);
        }
        return 0;
    }

    // alt while scrolling will scroll by half a page per tick
    // usefull for browsing long files
    if (isAlt) {
        wp = (delta > 0) ? SB_HALF_PAGEUP : SB_HALF_PAGEDOWN;
        SendMessageW(win->hwndCanvas, WM_VSCROLL, wp, 0);
        return 0;
    }

    if (gGlobalPrefs->fastScrollOverScrollbar) {
        // scroll faster if the cursor is over the scroll bar
        if (IsCursorOverWindow(win->hwndCanvas)) {
            Point pt = HwndGetCursorPos(win->hwndCanvas);
            if (pt.x > win->canvasRc.dx) {
                wp = (delta > 0) ? SB_HALF_PAGEUP : SB_HALF_PAGEDOWN;
                SendMessageW(win->hwndCanvas, WM_VSCROLL, wp, 0);
                return 0;
            }
        }
    }

    win->wheelAccumDelta += delta;
    int prevScrollPos = GetScrollPos(win->hwndCanvas, SB_VERT);

    UINT scrollMsg = hScroll ? WM_HSCROLL : WM_VSCROLL;
    bool didScrollByLine = false;
    if (win->wheelAccumDelta < 0) {
        WPARAM scrollWp = hScroll ? SB_LINERIGHT : SB_LINEDOWN;
        while (win->wheelAccumDelta <= -gDeltaPerLine) {
            SendMessageW(win->hwndCanvas, scrollMsg, scrollWp, 0);
            win->wheelAccumDelta += gDeltaPerLine;
            // logf("  line down\n");
            didScrollByLine = true;
        }
    } else {
        WPARAM scrollWp = hScroll ? SB_LINELEFT : SB_LINEUP;
        while (win->wheelAccumDelta >= gDeltaPerLine) {
            SendMessageW(win->hwndCanvas, scrollMsg, scrollWp, 0);
            win->wheelAccumDelta -= gDeltaPerLine;
            // logf("  line up\n");
            didScrollByLine = true;
        }
    }
    // in non-continuous mode flip page if necessary
    if (!vScroll || !isCont) {
        return 0;
    }
    if (!didScrollByLine) {
        // we haven't reached accumulated delta to scroll by line
        return 0;
    }

    int currScrollPos = GetScrollPos(win->hwndCanvas, SB_VERT);
    bool didScroll = (currScrollPos != prevScrollPos);
    if (didScroll) {
        // we don't flip a page if we did scroll by line
        return 0;
    }
    // logf("  flip page: delta: %d, accumDelta: %d\n", (int)delta, (int)win->wheelAccumDelta);
    if (delta > 0) {
        win->ctrl->GoToPrevPage(true);
    } else {
        win->ctrl->GoToNextPage();
    }

    return 0;
}

static LRESULT CanvasOnMouseHWheel(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    // Scroll the ToC sidebar, if it's visible and the cursor is in it
    if (win->tocVisible && IsCursorOverWindow(win->tocTreeView->hwnd) && !gWheelMsgRedirect) {
        // Note: hwndTocTree's window procedure doesn't always handle
        //       WM_MOUSEHWHEEL and when it's bubbling up, we'd return
        //       here recursively - prevent that
        gWheelMsgRedirect = true;
        LRESULT res = SendMessageW(win->tocTreeView->hwnd, msg, wp, lp);
        gWheelMsgRedirect = false;
        return res;
    }

    short delta = GET_WHEEL_DELTA_WPARAM(wp);
    win->wheelAccumDelta += delta;

    while (win->wheelAccumDelta >= gDeltaPerLine) {
        SendMessageW(win->hwndCanvas, WM_HSCROLL, SB_LINERIGHT, 0);
        win->wheelAccumDelta -= gDeltaPerLine;
    }
    while (win->wheelAccumDelta <= -gDeltaPerLine) {
        SendMessageW(win->hwndCanvas, WM_HSCROLL, SB_LINELEFT, 0);
        win->wheelAccumDelta += gDeltaPerLine;
    }

    return TRUE;
}

static u32 LowerU64(ULONGLONG v) {
    u32 res = (u32)v;
    return res;
}

const char* GiFlagsToStr(DWORD flags) {
    switch (flags) {
        case 0:
            return "";
        case GF_BEGIN:
            return "GF_BEGIN";
        case GF_INERTIA:
            return "GF_INERTIA";
        case GF_END:
            return "GF_END";
        case GF_INERTIA | GF_END:
            return "GF_INERTIA  | GF_END";
    }
    return "unknown";
}

static LRESULT OnGesture(MainWindow* win, UINT msg, WPARAM wp, LPARAM lp) {
    DisplayModel* dm = win->AsFixed();
    if (!dm || !touch::SupportsGestures()) {
        return DefWindowProc(win->hwndFrame, msg, wp, lp);
    }

    HGESTUREINFO hgi = (HGESTUREINFO)lp;
    GESTUREINFO gi{};
    gi.cbSize = sizeof(GESTUREINFO);
    TouchState& touchState = win->touchState;

    BOOL ok = touch::GetGestureInfo(hgi, &gi);
    if (!ok) {
        touch::CloseGestureInfoHandle(hgi);
        return 0;
    }

    switch (gi.dwID) {
        case GID_ZOOM: {
            auto curr = (float)LowerU64(gi.ullArguments);
            bool isBegin = gi.dwFlags & GF_BEGIN;
            if (!isBegin) {
                auto prev = (float)touchState.zoomIntermediate;
                float factor = curr / prev;
                Point pt{gi.ptsLocation.x, gi.ptsLocation.y};
                HwndScreenToClient(win->hwndCanvas, pt);
                float newZoom = ScaleZoomBy(win, factor);
                SmartZoom(win, newZoom, &pt, false);
            }
            touchState.zoomIntermediate = curr;
            break;
        }

        case GID_PAN:
            // Flicking left or right changes the page,
            // panning moves the document in the scroll window
            if (gi.dwFlags == GF_BEGIN) {
                touchState.panStarted = true;
                touchState.panPos = gi.ptsLocation;
                touchState.panScrollOrigX = GetScrollPos(win->hwndCanvas, SB_HORZ);
                // logf("OnGesture: GID_PAN, GF_BEGIN, scrollX: %d\n", touchState.panScrollOrigX);
            } else if (touchState.panStarted) {
                int deltaX = touchState.panPos.x - gi.ptsLocation.x;
                int deltaY = touchState.panPos.y - gi.ptsLocation.y;
                touchState.panPos = gi.ptsLocation;

                // on left / right flick, go to next / prev page
                // unless we can pan/scroll the document
                bool isFlickX = (gi.dwFlags & GF_INERTIA) && (abs(deltaX) > abs(deltaY)) && (abs(deltaX) > 26);
                // logf("OnGesture: GID_PAN, flags: %d (%s), dx: %d, dy: %d, isFlick: %d\n", gi.dwFlags,
                // GiFlagsToStr(gi.dwFlags), deltaX, deltaY, (int)isFlickX);
                bool flipPage = false;
                if (!dm->NeedHScroll()) {
                    // if the page is fully visible
                    flipPage = true;
                    // logf("flipPage becaues !dm->NeedHScroll()");
                }
                if (deltaX > 0 && !dm->CanScrollRight()) {
                    flipPage = true;
                    // logf("flipPage becaues deltaX > 0 && !dm->CanScrollRight()");
                }
                if (deltaX < 0 && !dm->CanScrollLeft()) {
                    flipPage = true;
                    // logf("flipPage becaues deltaX < 0 && !dm->CanScrollLeft()");
                }

                if (isFlickX && flipPage) {
                    if (deltaX < 0) {
                        win->ctrl->GoToPrevPage();
                        // TODO: scroll to show the right-hand part
                        int x = dm->canvasSize.dx - dm->viewPort.dx;
                        // logf("x: %d\n");
                        dm->ScrollXTo(x);
                    } else if (deltaX > 0) {
                        win->ctrl->GoToNextPage();
                        dm->ScrollXTo(0);
                    }
                    // When we switch pages prevent further pan movement
                    // caused by the inertia
                    touchState.panStarted = false;
                } else {
                    // pan / scroll
                    bool canScrollRightBefore = dm->CanScrollRight();
                    bool canScrollLeftBefore = dm->CanScrollLeft();
                    win->MoveDocBy(deltaX, deltaY);

                    // if pan to the rigth edge, we want to "sticK" to it
                    // and only flip page on the next flick motion
                    bool stopPanning = false;
                    if (canScrollRightBefore != dm->CanScrollRight()) {
                        stopPanning = true;
                        // logf("stopPanning because canScrollRightBefore != dm->CanScrollRight()\n");
                    }
                    if (canScrollLeftBefore != dm->CanScrollLeft()) {
                        stopPanning = true;
                        // logf("stopPanning because canScrollLeftBefore != dm->CanScrollLeft()\n");
                    }
                    if (stopPanning) {
                        touchState.panStarted = false;
                    }
                }
            }
            break;

        case GID_ROTATE:
            // Rotate the PDF 90 degrees in one direction
            if (gi.dwFlags == GF_END && dm) {
                // This is in radians
                double rads = GID_ROTATE_ANGLE_FROM_ARGUMENT(LowerU64(gi.ullArguments));
                // The angle from the rotate is the opposite of the Sumatra rotate, thus the negative
                double degrees = -rads * 180 / M_PI;

                // Playing with the app, I found that I often didn't go quit a full 90 or 180
                // degrees. Allowing rotate without a full finger rotate seemed more natural.
                if (degrees < -120 || degrees > 120) {
                    dm->RotateBy(180);
                } else if (degrees < -45) {
                    dm->RotateBy(-90);
                } else if (degrees > 45) {
                    dm->RotateBy(90);
                }
            }
            break;

        case GID_TWOFINGERTAP:
            // Two-finger tap toggles fullscreen mode
            ToggleFullScreen(win);
            break;

        case GID_PRESSANDTAP:
            // Toggle between Fit Page, Fit Width and Fit Content (same as 'z')
            if (gi.dwFlags == GF_BEGIN) {
                win->ToggleZoom();
            }
            break;

        default:
            // A gesture was not recognized
            break;
    }

    touch::CloseGestureInfoHandle(hgi);
    return 0;
}

// ---------------------------------------------------------------------------
// Precision touchpad scrolling through DirectManipulation (touchpad fork).
//
// Windows delivers 1:1 touchpad panning and inertia ("fling") only to apps
// that hand the touchpad contact over to DirectManipulation. Otherwise the
// touchpad is turned into legacy WM_MOUSEWHEEL messages, which Sumatra scrolls
// in 16px line steps.
//
// The approach follows Chromium's DirectManipulationHelper (BSD license):
// a "fake" viewport with MANUALUPDATE, SetContact() for PT_TOUCHPAD pointers
// on DM_POINTERHITTEST, Update() once per display frame while a manipulation
// is running, and the deltas of the content transform applied as scroll
// offsets (or as zoom while pinching).
// ---------------------------------------------------------------------------

#include <directmanipulation.h>
#include <dxgi.h>
#pragma comment(lib, "dxgi.lib")

enum class DManipGesture {
    None,
    Scroll,
    Fling,
    Pinch
};

struct DManip;

class DManipHandler : public IDirectManipulationViewportEventHandler,
                      public IDirectManipulationInteractionEventHandler {
  public:
    explicit DManipHandler(DManip* o) : owner(o) {}
    DManip* owner = nullptr; // cleared when detached

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDirectManipulationViewportEventHandler)) {
            *ppv = static_cast<IDirectManipulationViewportEventHandler*>(this);
        } else if (riid == __uuidof(IDirectManipulationInteractionEventHandler)) {
            *ppv = static_cast<IDirectManipulationInteractionEventHandler*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement(&refs); }
    IFACEMETHODIMP_(ULONG) Release() override {
        LONG n = InterlockedDecrement(&refs);
        if (n == 0) {
            delete this;
        }
        return (ULONG)n;
    }

    IFACEMETHODIMP OnViewportStatusChanged(IDirectManipulationViewport* viewport, DIRECTMANIPULATION_STATUS current,
                                           DIRECTMANIPULATION_STATUS previous) override;
    IFACEMETHODIMP OnViewportUpdated(IDirectManipulationViewport*) override { return S_OK; }
    IFACEMETHODIMP OnContentUpdated(IDirectManipulationViewport* viewport,
                                    IDirectManipulationContent* content) override;
    IFACEMETHODIMP OnInteraction(IDirectManipulationViewport2* viewport,
                                 DIRECTMANIPULATION_INTERACTION_TYPE interaction) override;

  private:
    LONG refs = 1;
};

struct DManip {
    HWND hwnd = nullptr;
    IDirectManipulationManager* manager = nullptr;
    IDirectManipulationUpdateManager* updateManager = nullptr;
    IDirectManipulationViewport* viewport = nullptr;
    DManipHandler* handler = nullptr;
    DWORD cookie = 0;
    int vpDx = 1000;
    int vpDy = 1000;
    // content transform seen last time, relative to the start of the gesture
    float lastScale = 1.f;
    float lastX = 0.f;
    float lastY = 0.f;
    // sub-pixel scroll remainder, so slow movements are not lost
    float remX = 0.f;
    float remY = 0.f;
    DManipGesture gesture = DManipGesture::None;
    float pinchStartZoom = 0.f;
    Point pinchPt;
    // rendering is paused while pinching (the old bitmaps are just stretched),
    // and resumed once when the fingers are lifted
    DisplayModel* pausedDm = nullptr;
    // while pinching, a snapshot of the last real frame is stretched around pinchPt, and the
    // (expensive) zoom of the document is only applied now and then and when the fingers lift
    bool visualActive = false;
    HDC snapDC = nullptr;
    HBITMAP snapBmp = nullptr;
    HGDIOBJ snapPrevBmp = nullptr;
    int snapDx = 0;
    int snapDy = 0;
    float snapZoom = 0.f;
    float targetZoom = 0.f;
    double lastCommitMs = 0;
    double lastPinchMs = 0;
    // where the document point under the fingers is in the snapshot
    PointF anchor;
    // layout the snapshot was taken with
    Rect snapViewPort;
    // bounding box of all pages in the snapshot (screen coordinates)
    RectF snapPages;
    // after the fingers are lifted, animate from their zoom and position to the real layout
    bool animActive = false;
    double animStartMs = 0;
    float animK0 = 1.f;
    PointF animP0;
    // frame ticks: on while a manipulation runs, plus a few frames after it ends
    bool interacting = false;
    int tailFrames = 0;
    volatile LONG ticking = 0;
    volatile LONG tickPending = 0;
};

constexpr int kMaxDManips = 32;
static DManip* gDManips[kMaxDManips];
static SRWLOCK gDManipLock = SRWLOCK_INIT;
static UINT gDManipTickMsg = 0;
static HANDLE gDManipWake = nullptr;
static HANDLE gDManipThread = nullptr;

static DManip* DManipFind(HWND hwnd) {
    // only the UI thread adds/removes entries, so no lock is needed for reading here
    for (DManip* d : gDManips) {
        if (d && d->hwnd == hwnd) {
            return d;
        }
    }
    return nullptr;
}

static bool DManipFloatEq(float f1, float f2) {
    const float eps = 0.00001f;
    return fabsf(f1 - f2) < eps * std::max(std::max(fabsf(f1), fabsf(f2)), eps);
}

static FILE* gDManipLog = nullptr;

// debug aid: if a file named "dmanip-debug" exists next to the exe, log the manipulation events
static void DManipLog(const char* fmt, ...);

static double DManipNowMs() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static void DManipLog(const char* fmt, ...) {
    if (!gDManipLog) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    fprintf(gDManipLog, "%10.1f ", DManipNowMs());
    vfprintf(gDManipLog, fmt, args);
    fputc('\n', gDManipLog);
    fflush(gDManipLog);
    va_end(args);
}

// Background thread: once per display refresh, post a tick message to every canvas
// with a running manipulation. The UI thread then calls IDirectManipulationUpdateManager::Update().
static DWORD WINAPI DManipTickThread(void*) {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    IDXGIFactory1* factory = nullptr;
    IDXGIOutput* output = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&factory))) {
        IDXGIAdapter1* adapter = nullptr;
        if (SUCCEEDED(factory->EnumAdapters1(0, &adapter))) {
            adapter->EnumOutputs(0, &output);
            adapter->Release();
        }
    }
    double frameMs = 1000.0 / 60.0;
    {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) {
            frameMs = 1000.0 / (double)dm.dmDisplayFrequency;
        }
    }
    int vblankMisses = 0;
    for (;;) {
        bool any = false;
        AcquireSRWLockShared(&gDManipLock);
        for (DManip* d : gDManips) {
            if (d && d->ticking) {
                any = true;
                if (InterlockedExchange(&d->tickPending, 1) == 0) {
                    PostMessageW(d->hwnd, gDManipTickMsg, 0, 0);
                }
            }
        }
        ReleaseSRWLockShared(&gDManipLock);
        if (!any) {
            WaitForSingleObject(gDManipWake, INFINITE);
            continue;
        }
        // wait for the next vertical blank; fall back to a timer if that doesn't work
        double t0 = DManipNowMs();
        bool waited = false;
        if (output && vblankMisses < 10) {
            HRESULT hr = output->WaitForVBlank();
            double dt = DManipNowMs() - t0;
            if (SUCCEEDED(hr) && dt > 2.0) {
                waited = true;
                vblankMisses = 0;
            } else {
                vblankMisses++;
            }
        }
        if (!waited) {
            double left = frameMs - (DManipNowMs() - t0);
            if (left > 0.5 && timer) {
                LARGE_INTEGER due;
                due.QuadPart = -(LONGLONG)(left * 10000.0);
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
            } else if (left > 0.5) {
                Sleep((DWORD)left);
            }
        }
    }
}

static void DManipStartTicking(DManip* d) {
    d->interacting = true;
    d->tailFrames = 0;
    if (InterlockedExchange(&d->ticking, 1) == 0) {
        SetEvent(gDManipWake);
    }
}

static void DManipStopTicking(DManip* d) {
    // keep updating for a few more frames so that the viewport reset is processed
    d->interacting = false;
    d->tailFrames = 6;
}

static MainWindow* DManipWin(DManip* d) {
    MainWindow* win = FindMainWindowByHwnd(d->hwnd);
    if (!win || !IsMainWindowValid(win) || win->isBeingClosed) {
        return nullptr;
    }
    return win;
}

static void DManipEndSpringBack(DManip* d);

static void DManipApplyScroll(DManip* d, float dx, float dy) {
    MainWindow* win = DManipWin(d);
    DisplayModel* dm = win ? win->AsFixed() : nullptr;
    if (!dm) {
        return;
    }
    // the content moved by (dx, dy), so the view moves the other way
    d->remX -= dx;
    d->remY -= dy;
    int ix = (int)d->remX;
    int iy = (int)d->remY;
    d->remX -= (float)ix;
    d->remY -= (float)iy;
    if (ix == 0 && iy == 0) {
        return;
    }
    KillTimer(win->hwndCanvas, kSmoothScrollTimerID);
    if (d->animActive) {
        DManipEndSpringBack(d);
    }
    if (iy != 0 && dm->NeedVScroll()) {
        dm->ScrollYBy(iy, false);
    }
    if (ix != 0 && dm->NeedHScroll()) {
        dm->ScrollXBy(ix);
    }
    win->scrollTargetY = dm->yOffset();
}

static void DManipFreeSnapshot(DManip* d) {
    d->visualActive = false;
    d->animActive = false;
    if (d->snapDC) {
        SelectObject(d->snapDC, d->snapPrevBmp);
        DeleteDC(d->snapDC);
        d->snapDC = nullptr;
    }
    if (d->snapBmp) {
        DeleteObject(d->snapBmp);
        d->snapBmp = nullptr;
    }
    d->snapDx = d->snapDy = 0;
}

// copies the last painted frame from the canvas double buffer
static bool DManipTakeSnapshot(DManip* d, MainWindow* win) {
    if (!win->buffer) {
        return false;
    }
    Rect rc = ClientRect(win->hwndCanvas);
    if (rc.dx <= 0 || rc.dy <= 0) {
        return false;
    }
    if (!d->snapDC || d->snapDx != rc.dx || d->snapDy != rc.dy) {
        DManipFreeSnapshot(d);
        HDC hdcWin = GetDC(win->hwndCanvas);
        d->snapDC = CreateCompatibleDC(hdcWin);
        d->snapBmp = CreateCompatibleBitmap(hdcWin, rc.dx, rc.dy);
        ReleaseDC(win->hwndCanvas, hdcWin);
        if (!d->snapDC || !d->snapBmp) {
            DManipFreeSnapshot(d);
            return false;
        }
        d->snapPrevBmp = SelectObject(d->snapDC, d->snapBmp);
        d->snapDx = rc.dx;
        d->snapDy = rc.dy;
    }
    return BitBlt(d->snapDC, 0, 0, rc.dx, rc.dy, win->buffer->GetDC(), 0, 0, SRCCOPY);
}

// paints the document as it is now (zoom and scroll position) into the canvas double buffer,
// without showing it, and makes that the snapshot
static bool DManipSnapshotRealFrame(DManip* d, MainWindow* win) {
    DisplayModel* dm = win->AsFixed();
    if (!dm || !win->buffer) {
        return false;
    }
    Rect rc = ClientRect(win->hwndCanvas);
    RECT area = {0, 0, rc.dx, rc.dy};
    DrawDocument(win, win->buffer->GetDC(), &area);
    if (!DManipTakeSnapshot(d, win)) {
        return false;
    }
    d->snapZoom = win->ctrl->GetZoomVirtual(true);
    d->snapViewPort = dm->GetViewPort();
    float l = 0, t = 0, r = 0, b = 0;
    bool first = true;
    int nPages = dm->PageCount();
    for (int pageNo = 1; pageNo <= nPages; pageNo++) {
        PageInfo* pi = dm->GetPageInfo(pageNo);
        if (!pi || !pi->shown) {
            continue;
        }
        float x0 = (float)(pi->pos.x - d->snapViewPort.x);
        float y0 = (float)(pi->pos.y - d->snapViewPort.y);
        float x1 = x0 + pi->pos.dx;
        float y1 = y0 + pi->pos.dy;
        if (first) {
            l = x0, t = y0, r = x1, b = y1;
            first = false;
        } else {
            l = std::min(l, x0), t = std::min(t, y0), r = std::max(r, x1), b = std::max(b, y1);
        }
    }
    d->snapPages = RectF(l, t, r - l, b - t);
    return true;
}

// with TouchpadPinchOvershoot = false, keep the stretched snapshot where the document would be laid
// out at this zoom: centered when it's smaller than the window, otherwise not past its ends
// (mirrors DisplayModel::Relayout() and the scroll limits)
static void DManipConstrainToLayout(DManip* d, DisplayModel* dm, PointF A, PointF& P, float k) {
    if (d->snapPages.dx <= 0 || d->snapPages.dy <= 0) {
        return;
    }
    WindowMargin m = dm->GetEngine()->IsImageCollection() ? gGlobalPrefs->comicBookUI.windowMargin
                                                          : gGlobalPrefs->fixedPageUI.windowMargin;
    float W = (float)d->snapDx;
    float H = (float)d->snapDy;
    float l = P.x + (d->snapPages.x - A.x) * k - m.left;
    float r = P.x + (d->snapPages.x + d->snapPages.dx - A.x) * k + m.right;
    float t = P.y + (d->snapPages.y - A.y) * k - m.top;
    float b = P.y + (d->snapPages.y + d->snapPages.dy - A.y) * k + m.bottom;
    if (r - l <= W) {
        P.x += (W - (r - l)) / 2.f - l;
    } else if (l > 0.f) {
        P.x -= l;
    } else if (r < W) {
        P.x += W - r;
    }
    if (b - t <= H) {
        P.y += (H - (b - t)) / 2.f - t;
    } else if (t > 0.f) {
        P.y -= t;
    } else if (b < H) {
        P.y += H - b;
    }
}

constexpr double kDManipSpringBackMs = 180.0;

// where the snapshot goes on screen: its point `anchor` lands on `dest`, and it's scaled by `k`
static void DManipVisualTransform(DManip* d, DisplayModel* dm, PointF& anchor, PointF& dest, float& k) {
    anchor = d->anchor;
    if (d->animActive) {
        // spring back from where the fingers left the page to the real layout
        float t = (float)((DManipNowMs() - d->animStartMs) / kDManipSpringBackMs);
        t = limitValue(t, 0.f, 1.f);
        float e = 1.f - (1.f - t) * (1.f - t) * (1.f - t);
        k = d->animK0 + (1.f - d->animK0) * e;
        dest.x = d->animP0.x + (anchor.x - d->animP0.x) * e;
        dest.y = d->animP0.y + (anchor.y - d->animP0.y) * e;
        return;
    }
    k = d->targetZoom / d->snapZoom;
    dest.x = (float)d->pinchPt.x;
    dest.y = (float)d->pinchPt.y;
    if (!gGlobalPrefs->touchpadPinchOvershoot) {
        DManipConstrainToLayout(d, dm, anchor, dest, k);
    }
}

static bool DManipPaintVisual(MainWindow* win, HDC hdc) {
    DManip* d = DManipFind(win->hwndCanvas);
    if (!d || !d->visualActive || !d->snapDC || d->snapZoom <= 0.f || !win->buffer) {
        return false;
    }
    DisplayModel* dm = win->AsFixed();
    Rect vp = dm ? dm->GetViewPort() : Rect();
    if (!dm || vp.x != d->snapViewPort.x || vp.y != d->snapViewPort.y || vp.dx != d->snapViewPort.dx ||
        vp.dy != d->snapViewPort.dy || fabsf(win->ctrl->GetZoomVirtual(true) - d->snapZoom) > 0.001f) {
        // something else changed the layout: the snapshot is stale
        DManipFreeSnapshot(d);
        return false;
    }
    double t0 = gDManipLog ? DManipNowMs() : 0;
    HDC buf = win->buffer->GetDC();
    PointF A, P;
    float k = 1.f;
    DManipVisualTransform(d, dm, A, P, k);
    int x = (int)floorf(P.x - A.x * k + 0.5f);
    int y = (int)floorf(P.y - A.y * k + 0.5f);
    int dx = (int)floorf(d->snapDx * k + 0.5f);
    int dy = (int)floorf(d->snapDy * k + 0.5f);
    if (x > 0 || y > 0 || x + dx < d->snapDx || y + dy < d->snapDy) {
        // the snapshot doesn't cover the window. Around it, draw the pages where they'll be,
        // from whatever bitmaps of them are cached (pages with nothing cached get a blank sheet
        // and a render request)
        AutoDeleteBrush brush = CreateSolidBrush(ThemeMainWindowBackgroundColor());
        RECT all = {0, 0, d->snapDx, d->snapDy};
        FillRect(buf, &all, brush);
        COLORREF pageBg = WIN_COL_WHITE;
        ThemeDocumentColors(pageBg);
        AutoDeleteBrush pageBrush = CreateSolidBrush(pageBg);
        int nPages = dm->PageCount();
        int requested = 0;
        for (int pageNo = 1; pageNo <= nPages; pageNo++) {
            PageInfo* pi = dm->GetPageInfo(pageNo);
            if (!pi || !pi->shown) {
                continue;
            }
            // position in the snapshot, then transformed like the snapshot
            float px = (float)(pi->pos.x - vp.x);
            float py = (float)(pi->pos.y - vp.y);
            Rect r;
            r.x = (int)floorf(P.x + (px - A.x) * k + 0.5f);
            r.y = (int)floorf(P.y + (py - A.y) * k + 0.5f);
            r.dx = (int)floorf(pi->pos.dx * k + 0.5f);
            r.dy = (int)floorf(pi->pos.dy * k + 0.5f);
            if (r.dx <= 0 || r.dy <= 0 || r.x >= d->snapDx || r.y >= d->snapDy || r.x + r.dx <= 0 || r.y + r.dy <= 0) {
                continue;
            }
            RECT rc = {r.x, r.y, r.x + r.dx, r.y + r.dy};
            FillRect(buf, &rc, pageBrush);
            if (!gRenderCache->PaintStalePage(buf, dm, pageNo, r) && requested < 4) {
                gRenderCache->RequestRendering(dm, pageNo);
                requested++;
            }
        }
    }
    int prevMode = SetStretchBltMode(buf, HALFTONE);
    POINT prevOrg;
    SetBrushOrgEx(buf, 0, 0, &prevOrg);
    StretchBlt(buf, x, y, dx, dy, d->snapDC, 0, 0, d->snapDx, d->snapDy, SRCCOPY);
    SetStretchBltMode(buf, prevMode);
    SetBrushOrgEx(buf, prevOrg.x, prevOrg.y, nullptr);
    win->buffer->Flush(hdc);
    DManipLog("  visual paint k=%.3f anim=%d (%.1f ms)", k, (int)d->animActive, gDManipLog ? DManipNowMs() - t0 : 0);
    return true;
}

static void DManipEndSpringBack(DManip* d) {
    if (!d->animActive) {
        return;
    }
    DManipFreeSnapshot(d);
    MainWindow* win = DManipWin(d);
    if (win) {
        InvalidateRect(win->hwndCanvas, nullptr, FALSE);
    }
}

// Applies targetZoom (within the zoom limits) to the document, keeping the document point under
// the fingers as close to the fingers as the layout allows. The snapshot is replaced with the
// new real frame, drawn so that nothing jumps on screen. The final commit then animates to the
// real layout, e.g. back to a centered page or back within the zoom limits.
static void DManipCommitZoom(DManip* d, MainWindow* win, bool final) {
    DisplayModel* dm = win->AsFixed();
    if (!dm) {
        DManipFreeSnapshot(d);
        return;
    }
    double t0 = gDManipLog ? DManipNowMs() : 0;
    float currZoom = win->ctrl->GetZoomVirtual(true);
    float visualZoom = d->targetZoom; // can be beyond the zoom limits (rubber band)
    float z = limitValue(visualZoom, kZoomMin, kZoomMax);

    // the document point under the fingers is at `anchor` in the current layout
    Point a = {(int)floorf(d->anchor.x + 0.5f), (int)floorf(d->anchor.y + 0.5f)};
    int pageNo = dm->GetPageNoByPoint(a);
    if (pageNo < 1 || pageNo > dm->PageCount()) {
        pageNo = dm->CurrentPageNo();
    }
    PointF docPt = dm->CvtFromScreen(a, pageNo);

    if (currZoom > 0.f && fabsf(z / currZoom - 1.f) >= 0.001f) {
        KillTimer(win->hwndCanvas, kSmoothScrollTimerID);
        if (final) {
            SmartZoom(win, z, &a, false);
        } else {
            win->ctrl->SetZoomVirtual(z, &a);
        }
    }
    // move that point to the fingers, as far as the layout allows
    Point now = dm->CvtToScreen(pageNo, docPt);
    int ddx = now.x - d->pinchPt.x;
    int ddy = now.y - d->pinchPt.y;
    if (ddx != 0 && dm->NeedHScroll()) {
        dm->ScrollXBy(ddx);
    }
    if (ddy != 0 && dm->NeedVScroll()) {
        dm->ScrollYBy(ddy, false);
    }
    now = dm->CvtToScreen(pageNo, docPt);

    if (!DManipSnapshotRealFrame(d, win)) {
        DManipFreeSnapshot(d);
        return;
    }
    d->anchor.x = (float)now.x;
    d->anchor.y = (float)now.y;
    d->visualActive = true;
    if (final) {
        d->animK0 = visualZoom / d->snapZoom;
        d->animP0.x = (float)d->pinchPt.x;
        d->animP0.y = (float)d->pinchPt.y;
        // without overshoot the page already is where it's laid out
        bool needsAnim = gGlobalPrefs->touchpadPinchOvershoot &&
                         (fabsf(d->animK0 - 1.f) > 0.005f || fabsf(d->animP0.x - d->anchor.x) >= 1.f ||
                          fabsf(d->animP0.y - d->anchor.y) >= 1.f);
        if (needsAnim) {
            d->animActive = true;
            d->animStartMs = DManipNowMs();
        } else {
            DManipFreeSnapshot(d);
        }
    } else {
        d->targetZoom = visualZoom;
        d->lastCommitMs = DManipNowMs();
    }
    DManipLog("  commit%s %.2f -> %.2f (visual %.2f) anchor=%.0f,%.0f (%.1f ms)", final ? " final" : "", currZoom, z,
              visualZoom, d->anchor.x, d->anchor.y, gDManipLog ? DManipNowMs() - t0 : 0);
}

static void DManipBeginPinch(DManip* d) {
    MainWindow* win = DManipWin(d);
    DisplayModel* dm = win ? win->AsFixed() : nullptr;
    if (!dm) {
        d->pinchStartZoom = 0.f;
        return;
    }
    // a new pinch during the spring back animation starts from the real layout
    d->animActive = false;
    d->visualActive = false;
    d->pinchStartZoom = win->ctrl->GetZoomVirtual(true);
    d->pinchPt = HwndGetCursorPos(d->hwnd);
    d->targetZoom = d->pinchStartZoom;
    d->anchor.x = (float)d->pinchPt.x;
    d->anchor.y = (float)d->pinchPt.y;
    if (DManipSnapshotRealFrame(d, win)) {
        d->visualActive = true;
    }
    d->lastCommitMs = DManipNowMs();
    // re-rendering at every intermediate zoom makes sharp and stretched frames alternate,
    // which shimmers; like iOS, only stretch while pinching and render once at the end
    // (pages that come into view without any bitmap are still rendered, see RenderCache)
    if (!dm->pinchZooming) {
        dm->pinchZooming = true;
        d->pausedDm = dm;
    }
    DManipLog("pinch begin zoom=%.2f pt=%d,%d", d->pinchStartZoom, d->pinchPt.x, d->pinchPt.y);
}

static void DManipEndPinch(DManip* d) {
    DisplayModel* dm = d->pausedDm;
    if (!dm) {
        return;
    }
    d->pausedDm = nullptr;
    MainWindow* win = DManipWin(d);
    // only touch the DisplayModel if it's still the one shown (it can't have been freed then)
    if (!win || win->AsFixed() != dm) {
        DManipFreeSnapshot(d);
        return;
    }
    if (d->visualActive) {
        DManipCommitZoom(d, win, true);
    }
    dm->pinchZooming = false;
    dm->RenderVisibleParts();
    ScheduleRepaint(win, 0);
    DManipLog("pinch end zoom=%.2f", win->ctrl->GetZoomVirtual(true));
}

// beyond the zoom limits, the zoom follows the fingers with growing resistance
static float DManipRubberBandZoom(float zoom) {
    if (zoom < kZoomMin) {
        return kZoomMin * powf(zoom / kZoomMin, 0.35f);
    }
    if (zoom > kZoomMax) {
        return kZoomMax * powf(zoom / kZoomMax, 0.35f);
    }
    return zoom;
}

static void DManipApplyPinch(DManip* d, float scale) {
    MainWindow* win = DManipWin(d);
    if (!win || !win->AsFixed() || d->pinchStartZoom <= 0.f) {
        return;
    }
    float newZoom = d->pinchStartZoom * scale;
    newZoom =
        gGlobalPrefs->touchpadPinchOvershoot ? DManipRubberBandZoom(newZoom) : limitValue(newZoom, kZoomMin, kZoomMax);
    d->targetZoom = newZoom;
    d->lastPinchMs = DManipNowMs();
    if (d->visualActive) {
        // only stretch the snapshot; re-zoom the document when the shrunk snapshot leaves a
        // visible empty border around it, or when it got too blurry (enlarged a lot), unless the
        // zoom is already at its limit
        float s = newZoom / d->snapZoom;
        float clamped = limitValue(newZoom, kZoomMin, kZoomMax);
        bool canChange = fabsf(clamped / d->snapZoom - 1.f) >= 0.01f;
        if (canChange && (s < 0.8f || s > 1.8f) && DManipNowMs() - d->lastCommitMs >= 120.0) {
            DManipCommitZoom(d, win, false);
        } else {
            InvalidateRect(win->hwndCanvas, nullptr, FALSE);
        }
        return;
    }
    newZoom = limitValue(newZoom, kZoomMin, kZoomMax);
    float currZoom = win->ctrl->GetZoomVirtual(true);
    if (currZoom > 0.f && fabsf(newZoom / currZoom - 1.f) < 0.005f) {
        return;
    }
    KillTimer(win->hwndCanvas, kSmoothScrollTimerID);
    double t0 = gDManipLog ? DManipNowMs() : 0;
    SmartZoom(win, newZoom, &d->pinchPt, false);
    DManipLog("  zoom %.2f -> %.2f (%.1f ms)", currZoom, newZoom, gDManipLog ? DManipNowMs() - t0 : 0);
}

IFACEMETHODIMP DManipHandler::OnViewportStatusChanged(IDirectManipulationViewport* viewport,
                                                      DIRECTMANIPULATION_STATUS current,
                                                      DIRECTMANIPULATION_STATUS previous) {
    DManip* d = owner;
    if (!d || !viewport || current == previous) {
        return S_OK;
    }
    DManipLog("status %d -> %d", (int)previous, (int)current);
    if (current == DIRECTMANIPULATION_INERTIA) {
        if (previous == DIRECTMANIPULATION_RUNNING && d->gesture == DManipGesture::Scroll) {
            d->gesture = DManipGesture::Fling;
        }
        return S_OK;
    }
    if (current == DIRECTMANIPULATION_RUNNING) {
        // fingers touched down again during a fling: start a new sequence
        if (previous == DIRECTMANIPULATION_INERTIA) {
            d->gesture = DManipGesture::None;
        }
        return S_OK;
    }
    if (current != DIRECTMANIPULATION_READY) {
        return S_OK;
    }
    DManipEndPinch(d);
    // gesture finished: bring the content transform back to identity
    bool needReset = d->lastScale != 1.f || d->lastX != 0.f || d->lastY != 0.f;
    d->lastScale = 1.f;
    d->lastX = 0.f;
    d->lastY = 0.f;
    d->remX = 0.f;
    d->remY = 0.f;
    d->gesture = DManipGesture::None;
    d->pinchStartZoom = 0.f;
    if (needReset) {
        viewport->ZoomToRect(0.f, 0.f, (float)d->vpDx, (float)d->vpDy, FALSE);
    }
    return S_OK;
}

IFACEMETHODIMP DManipHandler::OnContentUpdated(IDirectManipulationViewport*, IDirectManipulationContent* content) {
    DManip* d = owner;
    if (!d || !content) {
        return S_OK;
    }
    float xf[6]{};
    HRESULT hr = content->GetContentTransform(xf, ARRAYSIZE(xf));
    if (FAILED(hr)) {
        return hr;
    }
    float scale = xf[0];
    float x = xf[4];
    float y = xf[5];
    if (scale == 0.f) {
        return S_OK;
    }
    if (DManipFloatEq(scale, d->lastScale) && x == d->lastX && y == d->lastY) {
        return S_OK;
    }
    DManipLog("content scale=%.4f x=%.1f y=%.1f gesture=%d", scale, x, y, (int)d->gesture);
    if (DManipFloatEq(scale, 1.f)) {
        if (d->gesture == DManipGesture::None) {
            d->gesture = DManipGesture::Scroll;
        }
    } else if (d->gesture != DManipGesture::Pinch) {
        // a pinch may start with a few scroll updates
        d->gesture = DManipGesture::Pinch;
        DManipBeginPinch(d);
    }
    if (d->gesture == DManipGesture::Scroll || d->gesture == DManipGesture::Fling) {
        DManipApplyScroll(d, x - d->lastX, y - d->lastY);
    } else if (d->gesture == DManipGesture::Pinch) {
        DManipApplyPinch(d, scale);
    }
    d->lastScale = scale;
    d->lastX = x;
    d->lastY = y;
    return S_OK;
}

IFACEMETHODIMP DManipHandler::OnInteraction(IDirectManipulationViewport2*,
                                            DIRECTMANIPULATION_INTERACTION_TYPE interaction) {
    DManip* d = owner;
    if (!d) {
        return S_OK;
    }
    DManipLog("interaction %d", (int)interaction);
    if (interaction == DIRECTMANIPULATION_INTERACTION_BEGIN) {
        DManipStartTicking(d);
    } else if (interaction == DIRECTMANIPULATION_INTERACTION_END) {
        DManipEndPinch(d);
        DManipStopTicking(d);
    }
    return S_OK;
}

static void DManipRelease(DManip* d) {
    DManipFreeSnapshot(d);
    if (d->handler) {
        d->handler->owner = nullptr;
    }
    if (d->viewport) {
        d->viewport->Stop();
        if (d->cookie) {
            d->viewport->RemoveEventHandler(d->cookie);
        }
        d->viewport->Abandon();
        d->viewport->Release();
    }
    if (d->manager) {
        d->manager->Deactivate(d->hwnd);
        d->manager->Release();
    }
    if (d->updateManager) {
        d->updateManager->Release();
    }
    if (d->handler) {
        d->handler->Release();
    }
    delete d;
}

void DManipAttach(HWND hwnd) {
    if (!hwnd || DManipFind(hwnd)) {
        return;
    }
    if (!gDManipTickMsg) {
        gDManipTickMsg = RegisterWindowMessageW(L"SumatraPDF_DManipTick");
    }
    auto d = new DManip();
    d->hwnd = hwnd;
    HRESULT hr =
        CoCreateInstance(__uuidof(DirectManipulationManager), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d->manager));
    if (SUCCEEDED(hr)) {
        hr = d->manager->GetUpdateManager(IID_PPV_ARGS(&d->updateManager));
    }
    if (SUCCEEDED(hr)) {
        hr = d->manager->CreateViewport(nullptr, hwnd, IID_PPV_ARGS(&d->viewport));
    }
    if (SUCCEEDED(hr)) {
        DIRECTMANIPULATION_CONFIGURATION cfg =
            DIRECTMANIPULATION_CONFIGURATION_INTERACTION | DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_X |
            DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_Y | DIRECTMANIPULATION_CONFIGURATION_TRANSLATION_INERTIA |
            DIRECTMANIPULATION_CONFIGURATION_RAILS_X | DIRECTMANIPULATION_CONFIGURATION_RAILS_Y |
            DIRECTMANIPULATION_CONFIGURATION_SCALING;
        hr = d->viewport->ActivateConfiguration(cfg);
    }
    if (SUCCEEDED(hr)) {
        hr = d->viewport->SetViewportOptions(DIRECTMANIPULATION_VIEWPORT_OPTIONS_MANUALUPDATE);
    }
    if (SUCCEEDED(hr)) {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        if (rc.right > 0 && rc.bottom > 0) {
            d->vpDx = rc.right;
            d->vpDy = rc.bottom;
        }
        RECT vp = {0, 0, d->vpDx, d->vpDy};
        hr = d->viewport->SetViewportRect(&vp);
    }
    if (SUCCEEDED(hr)) {
        // the default zoom boundaries may hold back pinching in; we only use the scale as a
        // relative factor, so allow a wide range
        IDirectManipulationPrimaryContent* content = nullptr;
        if (SUCCEEDED(d->viewport->GetPrimaryContent(IID_PPV_ARGS(&content)))) {
            content->SetZoomBoundaries(0.05f, 50.f);
            content->Release();
        }
        hr = d->manager->Activate(hwnd);
    }
    if (!gDManipLog) {
        TempStr marker = path::JoinTemp(GetSelfExeDirTemp(), "dmanip-debug");
        if (file::Exists(marker)) {
            TempStr logPath = path::JoinTemp(GetSelfExeDirTemp(), "dmanip_log.txt");
            gDManipLog = fopen(logPath, "a");
            DManipLog("--- log start");
        }
    }
    if (SUCCEEDED(hr)) {
        hr = d->viewport->Enable();
    }
    if (SUCCEEDED(hr)) {
        d->handler = new DManipHandler(d);
        hr = d->viewport->AddEventHandler(hwnd, d->handler, &d->cookie);
    }
    if (FAILED(hr)) {
        logf("DManipAttach: DirectManipulation setup failed: 0x%x\n", (unsigned)hr);
        DManipRelease(d);
        return;
    }
    d->updateManager->Update(nullptr);

    bool added = false;
    AcquireSRWLockExclusive(&gDManipLock);
    for (DManip*& slot : gDManips) {
        if (!slot) {
            slot = d;
            added = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&gDManipLock);
    if (!added) {
        DManipRelease(d);
        return;
    }
    if (!gDManipThread) {
        gDManipWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        gDManipThread = CreateThread(nullptr, 0, DManipTickThread, nullptr, 0, nullptr);
    }
}

void DManipDetach(HWND hwnd) {
    DManip* d = nullptr;
    AcquireSRWLockExclusive(&gDManipLock);
    for (DManip*& slot : gDManips) {
        if (slot && slot->hwnd == hwnd) {
            d = slot;
            slot = nullptr;
            break;
        }
    }
    ReleaseSRWLockExclusive(&gDManipLock);
    if (d) {
        DManipRelease(d);
    }
}

static void DManipOnSize(HWND hwnd, int dx, int dy) {
    DManip* d = DManipFind(hwnd);
    if (!d || dx <= 0 || dy <= 0 || (dx == d->vpDx && dy == d->vpDy)) {
        return;
    }
    d->vpDx = dx;
    d->vpDy = dy;
    d->viewport->Stop();
    RECT vp = {0, 0, dx, dy};
    d->viewport->SetViewportRect(&vp);
}

// returns true if the touchpad contact was handed to DirectManipulation
static bool DManipOnPointerHitTest(MainWindow* win, HWND hwnd, WPARAM wp) {
    DManip* d = DManipFind(hwnd);
    if (!d) {
        return false;
    }
    UINT32 pointerId = GET_POINTERID_WPARAM(wp);
    POINTER_INPUT_TYPE type = PT_POINTER;
    if (!GetPointerType(pointerId, &type) || type != PT_TOUCHPAD) {
        return false;
    }
    // non-continuous layouts flip pages on the wheel; keep the old behavior there
    DisplayModel* dm = win->AsFixed();
    if (!dm || !IsContinuous(dm->GetDisplayMode()) || win->presentation != PM_DISABLED) {
        return false;
    }
    if (FAILED(d->viewport->SetContact(pointerId))) {
        return false;
    }
    DManipLog("hittest: SetContact pointer %u", pointerId);
    DManipStartTicking(d);
    return true;
}

static void DManipOnTick(HWND hwnd) {
    DManip* d = DManipFind(hwnd);
    if (!d) {
        return;
    }
    InterlockedExchange(&d->tickPending, 0);
    d->updateManager->Update(nullptr);
    // fingers resting during a pinch: re-zoom for real, which fills the empty border around a
    // shrunk snapshot and sharpens an enlarged one
    if (d->animActive) {
        MainWindow* win = DManipWin(d);
        if (win) {
            InvalidateRect(win->hwndCanvas, nullptr, FALSE);
        }
        if (DManipNowMs() - d->animStartMs >= kDManipSpringBackMs) {
            DManipEndSpringBack(d);
        } else if (d->tailFrames < 2) {
            d->tailFrames = 2; // keep the frame ticks coming while animating
        }
    } else if (d->visualActive && d->snapZoom > 0.f && d->pausedDm) {
        double now = DManipNowMs();
        float s = limitValue(d->targetZoom, kZoomMin, kZoomMax) / d->snapZoom;
        if (fabsf(s - 1.f) > 0.02f && now - d->lastPinchMs > 80.0 && now - d->lastCommitMs > 120.0) {
            MainWindow* win = DManipWin(d);
            if (win && win->AsFixed()) {
                DManipCommitZoom(d, win, false);
            }
        }
    }
    if (!d->interacting) {
        if (d->tailFrames > 0) {
            d->tailFrames--;
        } else {
            // safety net: never leave rendering paused
            DManipEndPinch(d);
            InterlockedExchange(&d->ticking, 0);
        }
    }
}

static LRESULT WndProcCanvasFixedPageUI(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // DbgLogMsg("canvas:", hwnd, msg, wp, lp);

    if (!IsMainWindowValid(win)) {
        bool hwndValid = IsWindow(hwnd);
        logf("WndProcCanvasFixedPageUI: MainWindow win: 0x%p is no longer valid, msg: %d, hwnd valid: %d\n", win,
             (int)msg, (int)hwndValid);
        ReportIfFast(true);
        return 0;
    }

    int x = GET_X_LPARAM(lp);
    int y = GET_Y_LPARAM(lp);
    switch (msg) {
        case WM_PAINT:
            OnPaintDocument(win);
            return 0;

        case WM_MOUSEMOVE:
            OnMouseMove(win, x, y, wp);
            return 0;

        case WM_LBUTTONDOWN:
            OnMouseLeftButtonDown(win, x, y, wp);
            return 0;

        case WM_LBUTTONUP:
            OnMouseLeftButtonUp(win, x, y, wp);
            return 0;

        case WM_LBUTTONDBLCLK:
            OnMouseLeftButtonDblClk(win, x, y, wp);
            return 0;

        case WM_MBUTTONDOWN:
            SetTimer(hwnd, SMOOTHSCROLL_TIMER_ID, SMOOTHSCROLL_DELAY_IN_MS, nullptr);
            // TODO: Create window that shows location of initial click for reference
            OnMouseMiddleButtonDown(win, x, y, wp);
            return 0;

        case WM_MBUTTONUP:
            OnMouseMiddleButtonUp(win, x, y, wp);
            return 0;

        case WM_RBUTTONDOWN:
            OnMouseRightButtonDown(win, x, y);
            return 0;

        case WM_RBUTTONUP:
            OnMouseRightButtonUp(win, x, y, wp);
            return 0;

        case WM_RBUTTONDBLCLK:
            OnMouseRightButtonDblClick(win, x, y, wp);
            return 0;

        case WM_VSCROLL:
            OnVScroll(win, wp);
            return 0;

        case WM_HSCROLL:
            OnHScroll(win, wp);
            return 0;

        case WM_MOUSEWHEEL:
            return CanvasOnMouseWheel(win, msg, wp, lp);

        case WM_MOUSEHWHEEL:
            return CanvasOnMouseHWheel(win, msg, wp, lp);

        case WM_SETCURSOR:
            if (OnSetCursor(win, hwnd)) {
                return TRUE;
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_CONTEXTMENU:
            if (x == -1 || y == -1) {
                // if invoked with a keyboard (shift-F10) use current mouse position
                Point pt = HwndGetCursorPos(hwnd);
                x = pt.x;
                y = pt.y;
            }
            // super defensive
            if (x < 0) {
                x = 0;
            }
            if (y < 0) {
                y = 0;
            }
            OnWindowContextMenu(win, x, y);
            return 0;

        case WM_GESTURE:
            return OnGesture(win, msg, wp, lp);

        case DM_POINTERHITTEST:
            if (DManipOnPointerHitTest(win, hwnd, wp)) {
                return 0;
            }
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_NCPAINT: {
            if (gGlobalPrefs->fixedPageUI.hideScrollbars) {
                ShowScrollBar(win->hwndCanvas, SB_BOTH, false);
                goto def;
            }

            DisplayModel* dm = win->AsFixed();
            bool isSinglePage =
                gGlobalPrefs->scrollbarInSinglePage && (dm->GetDisplayMode() == DisplayMode::SinglePage);
            bool needH = dm->NeedHScroll();
            bool needV = dm->NeedVScroll() || isSinglePage;
            if (!needH && !needV) {
                ShowScrollBar(win->hwndCanvas, SB_BOTH, false);
                goto def;
            }

            // check whether scrolling is required in the horizontal and/or vertical axes
            int wBar = -1;
            if (needH && needV) {
                wBar = SB_BOTH;
            } else if (needH) {
                wBar = SB_HORZ;
            } else if (needV) {
                wBar = SB_VERT;
            }
            ShowScrollBar(win->hwndCanvas, wBar, true);
            // allow default processing to continue
        }
    }
def:
    return DefWindowProc(hwnd, msg, wp, lp);
}

///// methods needed for ChmUI canvases (should be subclassed by HtmlHwnd) /////

static LRESULT WndProcCanvasChmUI(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SETCURSOR:
            // TODO: make (re)loading a document always clear the infotip
            win->DeleteToolTip();
            return DefWindowProc(hwnd, msg, wp, lp);

        default:
            return DefWindowProc(hwnd, msg, wp, lp);
    }
}

///// methods needed for FixedPageUI canvases with loading error /////

static void OnPaintError(MainWindow* win) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(win->hwndCanvas, &ps);

    HFONT fontRightTxt = CreateSimpleFont(hdc, "MS Shell Dlg", 14);
    HGDIOBJ hPrevFont = SelectObject(hdc, fontRightTxt);
    auto bgCol = ThemeMainWindowBackgroundColor();
    AutoDeleteBrush bgBrush = CreateSolidBrush(bgCol);
    FillRect(hdc, &ps.rcPaint, bgBrush);
    // TODO: should this be "Error opening %s"?
    auto tab = win->CurrentTab();
    const char* filePath = tab->filePath;
    if (filePath) {
        TempStr msg = str::FormatTemp(_TRA("Loading %s ..."), filePath);
        DrawCenteredText(hdc, ClientRect(win->hwndCanvas), msg, IsUIRtl());
    }
    SelectObject(hdc, hPrevFont);

    EndPaint(win->hwndCanvas, &ps);
}

static LRESULT WndProcCanvasLoadError(MainWindow* win, HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT:
            OnPaintError(win);
            return 0;

        case WM_SETCURSOR:
            // TODO: make (re)loading a document always clear the infotip
            win->DeleteToolTip();
            return DefWindowProc(hwnd, msg, wp, lp);

        default:
            return DefWindowProc(hwnd, msg, wp, lp);
    }
}

///// methods needed for all types of canvas /////

struct RepaintTaskData {
    MainWindow* win = nullptr;
    int delayInMs = 0;
};

static void RepaintTask(RepaintTaskData* d) {
    AutoDelete delData(d);

    auto win = d->win;
    if (!IsMainWindowValid(win)) {
        return;
    }
    if (!d->delayInMs) {
        WndProcCanvas(win->hwndCanvas, WM_TIMER, REPAINT_TIMER_ID, 0);
    } else if (!win->delayedRepaintTimer) {
        win->delayedRepaintTimer = SetTimer(win->hwndCanvas, REPAINT_TIMER_ID, (uint)d->delayInMs, nullptr);
    }
}

void ScheduleRepaint(MainWindow* win, int delayInMs) {
    // logf("ScheduleRepaint RenderCache:\n");
    auto data = new RepaintTaskData;
    data->win = win;
    data->delayInMs = delayInMs;
    auto fn = MkFunc0<RepaintTaskData>(RepaintTask, data);
    // even though RepaintAsync is mostly called from the UI thread,
    // we depend on the repaint message to happen asynchronously
    uitask::Post(fn, nullptr);
}

static void OnTimer(MainWindow* win, HWND hwnd, WPARAM timerId) {
    Point pt;

    if (!win || !IsMainWindowValid(win) || win->isBeingClosed) {
        return;
    }

    switch (timerId) {
        case REPAINT_TIMER_ID:
            win->delayedRepaintTimer = 0;
            KillTimer(hwnd, REPAINT_TIMER_ID);
            win->RedrawAllIncludingNonClient();
            break;

        case SMOOTHSCROLL_TIMER_ID:
            if (MouseAction::Scrolling == win->mouseAction) {
                win->MoveDocBy(win->xScrollSpeed, win->yScrollSpeed);
            } else if (MouseAction::Selecting == win->mouseAction || MouseAction::SelectingText == win->mouseAction) {
                pt = HwndGetCursorPos(win->hwndCanvas);
                if (NeedsSelectionEdgeAutoscroll(win, pt.x, pt.y)) {
                    OnMouseMove(win, pt.x, pt.y, MK_CONTROL);
                }
            } else {
                KillTimer(hwnd, SMOOTHSCROLL_TIMER_ID);
                win->yScrollSpeed = 0;
                win->xScrollSpeed = 0;
            }
            break;

        case kHideCursorTimerID:
            // logf("got kHideCursorTimerID\n");
            KillTimer(hwnd, kHideCursorTimerID);
            if (win->InPresentation()) {
                // logf("hiding cursor because win->presentations\n");
                SetCursor((HCURSOR) nullptr);
            }
            break;

        case HIDE_FWDSRCHMARK_TIMER_ID:
            win->fwdSearchMark.hideStep++;
            if (1 == win->fwdSearchMark.hideStep) {
                SetTimer(hwnd, HIDE_FWDSRCHMARK_TIMER_ID, HIDE_FWDSRCHMARK_DECAYINTERVAL_IN_MS, nullptr);
            } else if (win->fwdSearchMark.hideStep >= HIDE_FWDSRCHMARK_STEPS) {
                KillTimer(hwnd, HIDE_FWDSRCHMARK_TIMER_ID);
                win->fwdSearchMark.show = false;
                ScheduleRepaint(win, 0);
            } else {
                ScheduleRepaint(win, 0);
            }
            break;

        case AUTO_RELOAD_TIMER_ID: {
            KillTimer(hwnd, AUTO_RELOAD_TIMER_ID);
            auto tab = win->CurrentTab();
            if (tab && tab->reloadOnFocus) {
                if (tab->ignoreNextAutoReload) {
                    tab->ignoreNextAutoReload = false;
                } else {
                    ReloadDocument(win, true);
                }
            }
            break;
        }

        case kSmoothScrollTimerID:
            DisplayModel* dm = win->AsFixed();
            // window might have been closed while the timer was running
            if (!dm) {
                return;
            }

            int current = dm->yOffset();
            int target = win->scrollTargetY;
            int delta = target - current;

            if (delta == 0) {
                KillTimer(hwnd, kSmoothScrollTimerID);
            } else {
                // logf("Smooth scrolling from %d to %d (delta %d)\n", current, target, delta);

                double step = delta * gSmoothScrollingFactor;

                // Round away from zero
                int dy = step < 0 ? (int)floor(step) : (int)ceil(step);
                dm->ScrollYTo(current + dy);
            }
            break;
    }
}

static void GetDropFilesResolved(HDROP hDrop, bool dragFinish, StrVec& files) {
    int nFiles = DragQueryFile(hDrop, DRAGQUERY_NUMFILES, nullptr, 0);
    WCHAR pathW[MAX_PATH]{};
    char* path = nullptr;
    for (int i = 0; i < nFiles; i++) {
        DragQueryFile(hDrop, i, pathW, dimof(pathW));
        path = ToUtf8Temp(pathW);
        if (str::EndsWithI(path, ".lnk")) {
            char* resolved = ResolveLnkTemp(path);
            if (resolved) {
                path = resolved;
            }
        }
        files.Append(path);
    }
    if (dragFinish) {
        DragFinish(hDrop);
    }
}

static void OnDropFiles(MainWindow* win, HDROP hDrop, bool dragFinish) {
    StrVec files;
    bool isShift = IsShiftPressed();

    GetDropFilesResolved(hDrop, dragFinish, files);
    for (char* path : files) {
        // The first dropped document may override the current window
        LoadArgs args(path, win);
        if (isShift && !win) {
            win = CreateAndShowMainWindow(nullptr);
            args.win = win;
        }
        StartLoadDocument(&args);
    }
}

LRESULT CALLBACK WndProcCanvas(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // messages that don't require win

    MainWindow* win = FindMainWindowByHwnd(hwnd);
    if (gDManipTickMsg && msg == gDManipTickMsg) {
        DManipOnTick(hwnd);
        return 0;
    }
    switch (msg) {
        case WM_DESTROY:
            DManipDetach(hwnd);
            return DefWindowProc(hwnd, msg, wp, lp);

        case WM_DROPFILES:
            ReportIf(lp != 0 && lp != 1);
            OnDropFiles(win, (HDROP)wp, !lp);
            return 0;

            // https://docs.microsoft.com/en-us/windows/win32/winmsg/wm-erasebkgnd
        case WM_ERASEBKGND:
            // return non-zero to indicate we erased
            // helps to avoid flicker
            return 1;
    }

    if (!win) {
        return DefWindowProc(hwnd, msg, wp, lp);
    }

    // messages that require win
    switch (msg) {
        case WM_TIMER:
            OnTimer(win, hwnd, wp);
            return 0;

        case WM_SIZE:
            DManipOnSize(hwnd, LOWORD(lp), HIWORD(lp));
            if (!IsIconic(win->hwndFrame)) {
                win->UpdateCanvasSize();
            }
            return 0;

        case WM_GETOBJECT:
            // TODO: should we check for UiaRootObjectId, as in
            // http://msdn.microsoft.com/en-us/library/windows/desktop/ff625912.aspx ???
            // On the other hand
            // http://code.msdn.microsoft.com/windowsdesktop/UI-Automation-Clean-94993ac6/sourcecode?fileId=42883&pathId=2071281652
            // says that UiaReturnRawElementProvider() should be called regardless of lParam
            // Don't expose UIA automation in plugin mode yet. UIA is still too experimental
            if (gPluginMode) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            // disable UIAutomation in release builds until concurrency issues and
            // memory leaks have been figured out and fixed
            if (!gIsDebugBuild) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            if (!win->CreateUIAProvider()) {
                return DefWindowProc(hwnd, msg, wp, lp);
            }
            // TODO: should win->uiaProvider->Release() as in
            // http://msdn.microsoft.com/en-us/library/windows/desktop/gg712214.aspx
            // and http://www.code-magazine.com/articleprint.aspx?quickid=0810112&printmode=true ?
            // Maybe instead of having a single provider per win, we should always create a new one
            // like in this sample:
            // http://code.msdn.microsoft.com/windowsdesktop/UI-Automation-Clean-94993ac6/sourcecode?fileId=42883&pathId=2071281652
            // currently win->uiaProvider refCount is really out of wack in MainWindow::~MainWindow
            // from logging it seems that UiaReturnRawElementProvider() increases refCount by 1
            // and since WM_GETOBJECT is called many times, it accumulates
            return UiaReturnRawElementProvider(hwnd, wp, lp, win->uiaProvider);

        default:
            // TODO: achieve this split through subclassing or different window classes
            if (win->AsFixed()) {
                return WndProcCanvasFixedPageUI(win, hwnd, msg, wp, lp);
            }

            if (win->AsChm()) {
                return WndProcCanvasChmUI(win, hwnd, msg, wp, lp);
            }

            if (win->IsCurrentTabAbout()) {
                return WndProcCanvasAbout(win, hwnd, msg, wp, lp);
            }

            return WndProcCanvasLoadError(win, hwnd, msg, wp, lp);
    }
}
