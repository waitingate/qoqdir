// The file list (filelist.h): the virtual ListView's rows, sorting, filtering and selection.
#include "filelist.h"

#include "shell.h"

#include <commoncontrols.h>
#include <vsstyle.h>
#include <windowsx.h>

#include <algorithm>
#include <unordered_set>

namespace {
const wchar_t* const kColumns[] = {L"Name", L"Date modified", L"Type", L"Size"};
constexpr int kColumnCount = 4;

// A row past its name is the row to a click, as all of it is, but a drag from there draws Windows' box that picks the
// files it touches, from where it was pressed, as in Explorer (5.4). Windows starts its box only on empty space: for
// that press the rows are their names alone, as they are without whole-row selection, and the box's start
// (LVN_MARQUEEBEGIN, App) makes them whole again, so that it picks the rows it touches anywhere. Only a press the mouse
// really holds is watched for a drag (DragDetect would wait for the mouse otherwise).
LRESULT CALLBACK listProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    // A scroll asked by message (a tab's place brought back) jumps: Windows glides one under a page, holding the window
    // 50 ms, unless the list is hidden, as WM_SETREDRAW hides other windows. Page Down and the scroll bar still glide.
    if (msg == LVM_SCROLL && (wp || lp)) {
        LONG_PTR style = GetWindowLongPtrW(h, GWL_STYLE);
        SetWindowLongPtrW(h, GWL_STYLE, style & ~LONG_PTR(WS_VISIBLE));
        LRESULT r = DefSubclassProc(h, msg, wp, lp);
        SetWindowLongPtrW(h, GWL_STYLE, style);
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME);
        return r;
    }
    if (msg == WM_LBUTTONDOWN && GetKeyState(VK_LBUTTON) < 0) {
        LVHITTESTINFO hit{};
        hit.pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (ListView_SubItemHitTest(h, &hit) >= 0 && hit.iSubItem > 0) {
            POINT screen = hit.pt;
            ClientToScreen(h, &screen);
            if (!DragDetect(h, screen)) {
                PostMessageW(h, WM_LBUTTONUP, wp & ~MK_LBUTTON, lp);   // the release DragDetect took, for the list
            } else {
                ListView_SetExtendedListViewStyleEx(h, LVS_EX_FULLROWSELECT, 0);
                LRESULT r = DefSubclassProc(h, msg, wp, lp);
                ListView_SetExtendedListViewStyleEx(h, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);   // had no box begun
                return r;
            }
        }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

// The column header's background and the line under its columns (5.2), drawn once Windows has drawn the header: it
// tells the list only before it draws. In the list's colours (setColors).
LRESULT CALLBACK headerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR colors) {
    LRESULT r = DefSubclassProc(h, msg, wp, lp);
    const auto& color = *reinterpret_cast<const FileList::Colors*>(colors);
    RECT rc{}, last{};
    if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && GetClientRect(h, &rc) &&
        Header_GetItemRect(h, Header_GetItemCount(h) - 1, &last)) {
        HDC dc = msg == WM_PAINT ? GetDC(h) : reinterpret_cast<HDC>(wp);
        // Windows paints it white over any colour put under it. Its pixels ANDed with the background's turn that white
        // into it and leave the dark names as they are; again over what is so already, they change nothing.
        if (color.header != CLR_NONE) {
            SetDCBrushColor(dc, color.header);
            HGDIOBJ was = SelectObject(dc, GetStockObject(DC_BRUSH));
            PatBlt(dc, 0, 0, rc.right, rc.bottom, 0x00A000C9);   // DPa: the pixels AND the brush
            SelectObject(dc, was);
        }
        RECT line{0, rc.bottom - 1, last.right, rc.bottom};
        SetDCBrushColor(dc, color.line);
        if (color.line != CLR_NONE) FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (msg == WM_PAINT) ReleaseDC(h, dc);
    }
    return r;
}
}  // namespace

// ---------------------------------------------------------------- contents

void FileList::create(HWND parent, int id, UINT askMsg, UINT iconMsg) {
    parent_ = parent;
    askMsg_ = askMsg;
    iconMsg_ = iconMsg;
    lv_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                              LVS_EDITLABELS | LVS_SHAREIMAGELISTS,
                          0, 0, 0, 0, parent, reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(lv_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetCallbackMask(lv_, LVIS_DROPHILITED);   // the drop highlight is kept here (dropFolder)
    setTheme(lv_, L"Explorer", nullptr);
    SetWindowSubclass(lv_, listProc, 1, 0);
    SetWindowSubclass(ListView_GetHeader(lv_), headerProc, 1, reinterpret_cast<DWORD_PTR>(&colors_));
    ListView_SetImageList(lv_, systemImageList(), LVSIL_SMALL);   // Windows' own icons, until spaceRows
    for (int i = 0; i < kColumnCount; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = i == 3 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        col.cx = 100;
        col.pszText = const_cast<wchar_t*>(kColumns[i]);
        ListView_InsertColumn(lv_, i, &col);
    }
    showSortArrow();
}

void FileList::setListing(Listing&& listing) {
    update(false, [&] {
        // A refresh keeps the icons it has, so rows don't flash their type's, and asks for those drawn again: a
        // program replaced by another gets its new icon. Another folder starts with none.
        bool sameFolder = samePath(listing.path, dir_);
        if (!sameFolder) ownIcons_.clear();
        if (!sameFolder || !shown_) ++visit_;
        asked_.clear();
        wanted_.clear();
        dir_ = std::move(listing.path);
        shown_ = true;
        items_ = std::move(listing.items);
        for (Item& it : items_)   // cached per extension, so this is quick; lets Type sort by what is shown
            if (!it.type) it.type = sharedTypeName(it);
        // Its read's worker sorted it, unless the sort has changed since.
        if (listing.sorted != std::pair(key_, asc_)) {
            ++arrivalSorts_;
            sortItems(items_, key_, asc_);
        }
    });
}

void FileList::clear() {
    setListing(Listing{});
    shown_ = false;
    ++visit_;
}

void FileList::wantIcon(const std::wstring& name) {
    if (!asked_.insert(name).second) return;
    wanted_.push_back(name);
    if (!std::exchange(askPosted_, true)) PostMessageW(parent_, askMsg_, 0, 0);   // once the list is drawn
}

// One read at a time for the folder shown, so scrolling asks for a screenful after another, not for each row; a read
// out for another folder doesn't hold this one up (it may be on a server that is off).
void FileList::readWantedIcons() {
    askPosted_ = false;
    if (wanted_.empty() || (readingFor_ && samePath(*readingFor_, dir_))) return;
    readingFor_ = dir_;
    inBackground([parent = parent_, msg = iconMsg_, dir = dir_, names = std::exchange(wanted_, {})] {
        post(parent, msg, 0, std::make_unique<IconBatch>(readOwnIcons(dir, names)));
    });
}

// A late batch for a folder no longer shown is of no use; the map never outgrows the folder shown.
void FileList::setIcons(const IconBatch& batch) {
    if (readingFor_ && samePath(*readingFor_, batch.dir)) readingFor_.reset();
    if (shows(batch.dir)) {
        for (const auto& [name, icon] : batch.icons) ownIcons_[name] = icon;
        InvalidateRect(lv_, nullptr, FALSE);
    }
    readWantedIcons();   // rows drawn meanwhile
}

void FileList::setFilter(std::wstring filter) {
    if (filter == filter_) return;
    update(true, [&] { filter_ = filter; });
}

void FileList::setShowHidden(bool show) {
    update(true, [&] { showHidden_ = show; });
}

void FileList::setSort(SortKey key, bool ascending) {
    update(true, [&] {
        key_ = key;
        asc_ = ascending;
        sortItems(items_, key_, asc_);
    });
    showSortArrow();
}

void FileList::update(bool keepSelection, const std::function<void()>& change) {
    std::vector<std::wstring> names;
    std::wstring focus;
    if (keepSelection) {
        names = selectedNames();
        focus = focusedName();
    }
    // The edit box knows a row, not a file: close it before rows move, or Enter renames whatever lands there. This
    // keeps the typed name, as Enter does: only Esc drops it.
    if (renaming()) ListView_CancelEditLabel(lv_);
    // Rebuild view_ before any ListView call: those can ask for a row's text at once.
    change();
    view_.clear();
    total_ = 0;
    ItemFilter filter(filter_);
    for (int i = 0; i < int(items_.size()); ++i) {
        if (!showHidden_ && (items_[i].attrs & FILE_ATTRIBUTE_HIDDEN)) continue;
        ++total_;
        if (filter.matches(items_[i])) view_.push_back(i);
    }
    // A drop's lit row is a row, not a file: the next move over the list works it out again (dropFolder).
    overRow_ = -1;
    dropFolder_.reset();
    dropLit_ = false;
    ListView_SetItemState(lv_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(lv_, int(view_.size()), LVSICF_NOSCROLL);
    InvalidateRect(lv_, nullptr, FALSE);
    select(names, focus);
    // select() left the focus on a row; the old scroll position may be past the end.
    ensureVisible(focused());
}

// ---------------------------------------------------------------- what is shown

bool FileList::opensHere(const std::wstring& name) const {
    bool link = extensionOf(name) == L".lnk";
    return std::any_of(items_.begin(), items_.end(), [&](const Item& it) {
        return (it.isDir() || link) && samePath(it.name, name);
    });
}

// Of what the list would show: not hidden, and through the filter, as update shows them.
std::vector<std::wstring> FileList::newNames(const Listing& listing, size_t most) const {
    std::unordered_set<std::wstring_view> held;
    held.reserve(items_.size());
    for (const Item& it : items_) held.insert(it.name);
    ItemFilter filter(filter_);
    std::vector<std::wstring> fresh;
    for (const Item& it : listing.items) {
        bool shown = (showHidden_ || !(it.attrs & FILE_ATTRIBUTE_HIDDEN)) && filter.matches(it);
        if (shown && !held.contains(it.name) && fresh.size() < most) fresh.push_back(it.name);
    }
    return fresh;
}

bool FileList::sameItems(const Listing& listing) const {
    return std::ranges::equal(items_, listing.items, [](const Item& a, const Item& b) {
        return a.name == b.name && a.size == b.size && CompareFileTime(&a.modified, &b.modified) == 0 && a.attrs == b.attrs;
    });
}

std::vector<std::wstring> FileList::treeNames() const {
    std::vector<std::wstring> names;
    for (const Item& it : items_)
        if ((it.isDir() || isShortcut(it.name)) && !(it.attrs & FILE_ATTRIBUTE_HIDDEN)) names.push_back(it.name);
    std::sort(names.begin(), names.end());
    return names;
}

int FileList::iconOf(const Item& it) const {
    if (hasOwnIcon(it)) {
        auto found = ownIcons_.find(it.name);
        if (found != ownIcons_.end()) return found->second;
    }
    // The loader's answer for its type: asked here, a type's icon handler could hang the window as it draws (4.1).
    return it.icon >= 0 ? it.icon : typeIcon(it);
}

std::vector<int> FileList::selection() const {
    std::vector<int> rows;
    // None or all need no walk over the rows, a message for each: all is common (Ctrl+A).
    int selected = int(ListView_GetSelectedCount(lv_)), items = ListView_GetItemCount(lv_);
    if (selected == 0) return rows;
    if (selected == items && items <= count()) {
        rows.reserve(size_t(items));
        for (int i = 0; i < items; ++i) rows.push_back(i);
        return rows;
    }
    for (int i = ListView_GetNextItem(lv_, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(lv_, i, LVNI_SELECTED))
        if (i < count()) rows.push_back(i);
    return rows;
}

std::vector<Item> FileList::selectedItems() const {
    std::vector<Item> items;
    for (int row : selection()) items.push_back(at(row));
    return items;
}

std::vector<std::wstring> FileList::selectedNames() const {
    std::vector<std::wstring> names;
    for (int row : selection()) names.push_back(at(row).name);
    return names;
}

int FileList::focused() const {
    int row = ListView_GetNextItem(lv_, -1, LVNI_FOCUSED);
    return row < count() ? row : -1;
}

std::wstring FileList::focusedName() const {
    int row = focused();
    return row >= 0 ? at(row).name : L"";
}

// ---------------------------------------------------------------- selection and scrolling

int FileList::select(const std::vector<std::wstring>& names, const std::wstring& focus) {
    ListView_SetItemState(lv_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    int found = -1;
    if (!names.empty() || !focus.empty()) {
        // A wanted name takes its own exact-case row when the listing has one, so in a case-sensitive folder (WSL
        // makes them) "readme" and "README" each take only their own, not both. A name no row matches exactly falls
        // back to case-insensitive, needed for the folder you came from when its letter case differs (go up). One pass
        // over the rows: with all of 10,000 selected (Ctrl+A, then a sort), a pass for each name is 10,000 of them.
        // Views of the names and of the items' own, which outlive the call: no copy of each name.
        std::unordered_set<std::wstring_view> wanted(names.begin(), names.end()), exact;
        std::unordered_set<std::wstring> loose;
        for (int row = 0; row < count(); ++row)
            if (wanted.count(at(row).name)) exact.insert(at(row).name);
        for (const std::wstring& n : names)
            if (!exact.count(n)) loose.insert(toLower(n));
        std::wstring focusLower = toLower(focus);
        std::vector<int> rows;
        for (int row = 0; row < count(); ++row) {
            const std::wstring& name = at(row).name;
            // Most selections have no name to match loosely, and lowering every name costs a copy each.
            if (exact.count(name) || (!loose.empty() && loose.count(toLower(name)))) rows.push_back(row);
            if (found < 0 && name == focus) found = row;                   // exact focus first
        }
        if (found < 0 && !focus.empty())                                  // then case-insensitive
            for (int row = 0; row < count() && found < 0; ++row)
                if (toLower(at(row).name) == focusLower) found = row;
        // All of them (Ctrl+A, then a sort or a filter key) in one message, not one per row and its notification.
        if (!rows.empty() && int(rows.size()) == count()) selectAll();
        else for (int row : rows) ListView_SetItemState(lv_, row, LVIS_SELECTED, LVIS_SELECTED);
    }
    focusRow(found >= 0 ? found : 0);   // something always has keyboard focus, so arrow keys work right away
    return found;
}

int FileList::focusRow(int row) {
    if (row < 0 || row >= count()) return -1;
    ListView_SetItemState(lv_, -1, 0, LVIS_FOCUSED);
    ListView_SetItemState(lv_, row, LVIS_FOCUSED, LVIS_FOCUSED);
    ListView_SetSelectionMark(lv_, row);
    return row;
}

void FileList::selectAll() {
    ListView_SetItemState(lv_, -1, LVIS_SELECTED, LVIS_SELECTED);
}

int FileList::topRow() const {
    if (!icons_) return ListView_GetTopIndex(lv_);
    POINT origin{};
    ListView_GetOrigin(lv_, &origin);
    return origin.y;
}

void FileList::scrollToRow(int row) {
    if (row < 0 || count() == 0) return;
    if (icons_) {
        ListView_Scroll(lv_, 0, row - topRow());
        return;
    }
    RECT r{};
    if (!ListView_GetItemRect(lv_, 0, &r, LVIR_BOUNDS)) return;
    ListView_Scroll(lv_, 0, (row - topRow()) * (r.bottom - r.top));
}

void FileList::ensureVisible(int row) {
    if (row >= 0 && row < count()) ListView_EnsureVisible(lv_, row, FALSE);
}

void FileList::showIcons(bool icons) {
    // Windows' own large list, asked for once: an icon has the same number in it as in the small one the rows use.
    IImageList* large = nullptr;
    if (icons && !ListView_GetImageList(lv_, LVSIL_NORMAL) &&
        SUCCEEDED(SHGetImageList(SHIL_EXTRALARGE, __uuidof(IImageList), reinterpret_cast<void**>(&large))))
        ListView_SetImageList(lv_, reinterpret_cast<HIMAGELIST>(large), LVSIL_NORMAL);
    if (icons == icons_) return;
    std::vector<int> widths = columnWidths();   // the details' (columnWidths)
    icons_ = icons;
    ListView_SetView(lv_, icons ? LV_VIEW_ICON : LV_VIEW_DETAILS);
    setColumnWidths(widths);
    ensureVisible(focused());
}

// ---------------------------------------------------------------- renaming and columns

void FileList::rename(int row) {
    if (row < 0 || row >= count() || dir_.empty()) return;
    SetFocus(lv_);
    ListView_EditLabel(lv_, row);
}

bool FileList::renaming() const { return ListView_GetEditControl(lv_) != nullptr; }

void FileList::dropRename() {
    if (HWND box = ListView_GetEditControl(lv_)) SendMessageW(box, WM_KEYDOWN, VK_ESCAPE, 0);
}

// In icons the list gives no widths: the details' are kept for them, and given back when they show (showIcons).
std::vector<int> FileList::columnWidths() const {
    if (icons_) return widths_;
    std::vector<int> w;
    for (int i = 0; i < kColumnCount; ++i) w.push_back(ListView_GetColumnWidth(lv_, i));
    return w;
}

void FileList::setColumnWidths(const std::vector<int>& widths) {
    if (icons_) widths_ = widths;
    else
        for (int i = 0; i < kColumnCount && i < int(widths.size()); ++i) ListView_SetColumnWidth(lv_, i, widths[i]);
}

// Windows makes a row as tall as the font needs, or as the list's small icons and a pixel more. The rows' icons are
// drawn by drawRow, from Windows' own list: the list's is an empty one, there only to make the rows taller.
void FileList::spaceRows(int air) {
    ListView_SetImageList(lv_, systemImageList(), LVSIL_SMALL);   // first Windows' own height, for this font
    int height = HIWORD(ListView_GetItemSpacing(lv_, TRUE)) + air, cx = 0, cy = 0;
    ImageList_GetIconSize(systemImageList(), &cx, &cy);
    HIMAGELIST spacer = ImageList_Create(cx, height - 1, ILC_COLOR32, 0, 1);
    ListView_SetImageList(lv_, spacer ? spacer : systemImageList(), LVSIL_SMALL);   // none made: Windows' height
    if (spacer_) ImageList_Destroy(spacer_);
    spacer_ = spacer;
}

void FileList::showSortArrow() {
    HWND header = ListView_GetHeader(lv_);
    for (int i = 0; i < kColumnCount; ++i) {
        HDITEMW hd{};
        hd.mask = HDI_FORMAT;
        Header_GetItem(header, i, &hd);
        hd.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == int(key_)) hd.fmt |= asc_ ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &hd);
    }
}

void FileList::setColors(const Colors& colors) {
    colors_ = colors;
    InvalidateRect(lv_, nullptr, FALSE);
    InvalidateRect(ListView_GetHeader(lv_), nullptr, FALSE);
}

// ---------------------------------------------------------------- drops

int FileList::rowAt(POINT screenPt) const {
    LVHITTESTINFO hit{};
    hit.pt = screenPt;
    ScreenToClient(lv_, &hit.pt);
    RECT r{};
    if (HWND header = ListView_GetHeader(lv_); header && IsWindowVisible(header) && GetWindowRect(header, &r)) {
        POINT below{r.left, r.bottom};
        ScreenToClient(lv_, &below);
        if (hit.pt.y < below.y) return -1;
    }
    int row = ListView_HitTest(lv_, &hit);
    return row < count() ? row : -1;
}

std::optional<std::wstring> FileList::dropFolder(const POINT* screenPt, const std::vector<std::wstring>& dragged) {
    int row = screenPt && !dir_.empty() ? rowAt(*screenPt) : -1;   // This PC's drives take none
    if (row != overRow_) {   // a new row: what it takes is worked out once, as the tree does for a node
        int lit = litRow();
        overRow_ = row;
        dropFolder_.reset();
        if (row >= 0 && at(row).isDir()) dropFolder_ = pathAt(row);
        else if (row >= 0 && isShortcut(at(row).name)) dropFolder_ = dropFolderOf(pathAt(row), true);
        dropLit_ = dropFolder_ && !dropBack(*dropFolder_, dragged);
        for (int r : {lit, litRow()})
            if (r >= 0) ListView_RedrawItems(lv_, r, r);
        UpdateWindow(lv_);
    }
    return dropFolder_;
}

// ---------------------------------------------------------------- drawing

// The rows are drawn here, not by Windows, whose own drawing laid out each cell's text with DrawText: most of a painted
// page. As Windows draws them: its theme's part for a selected, hot or lit row, its icons, "…" where a text is cut.
void FileList::drawRow(const NMLVCUSTOMDRAW& cd) {
    int row = int(cd.nmcd.dwItemSpec);
    const Item& it = at(row);
    HDC dc = cd.nmcd.hdc;
    UINT state = cd.nmcd.uItemState;
    bool marked = ListView_GetItemState(lv_, row, LVIS_SELECTED) || row == litRow(), hot = state & CDIS_HOT;
    bool focused = GetFocus() == lv_;
    if (firstRow_ < 0) {   // the first row of a paint: its place and its cells', asked of the list once (cells_)
        firstRow_ = row;
        ListView_GetItemRect(lv_, row, &firstBounds_, LVIR_BOUNDS);
        ListView_GetSubItemRect(lv_, row, 0, LVIR_ICON, &cells_[0]);
        for (int col = 0; col < kColumnCount; ++col) ListView_GetSubItemRect(lv_, row, col, LVIR_LABEL, &cells_[col + 1]);
        for (RECT& cell : cells_) OffsetRect(&cell, -firstBounds_.left, -firstBounds_.top);
        readFont(dc);   // the rows' font: the list sets it for each, the same for all of a paint
    }
    RECT bounds = firstBounds_;   // rows are one height apart
    OffsetRect(&bounds, 0, (row - firstRow_) * (firstBounds_.bottom - firstBounds_.top));
    int look = marked ? (hot ? LISS_HOTSELECTED : focused ? LISS_SELECTED : LISS_SELECTEDNOTFOCUS) : hot ? LISS_HOT : 0;
    bool plain = look && !drawThemePart(lv_, L"ListView", dc, LVP_LISTITEM, look, bounds);   // none: high contrast
    // There Windows' classic colours: the highlight while the list has the focus, else the buttons' (a selection kept
    // in sight, LVS_SHOWSELALWAYS).
    int fill = focused ? COLOR_HIGHLIGHT : COLOR_BTNFACE;
    if (plain && marked) FillRect(dc, &bounds, GetSysColorBrush(fill));
    auto cellAt = [&](int i) {
        RECT r = cells_[i];
        OffsetRect(&r, bounds.left, bounds.top);
        return r;
    };
    RECT icon = cellAt(0);
    int cx = 0, cy = 0;
    ImageList_GetIconSize(systemImageList(), &cx, &cy);
    ImageList_Draw(systemImageList(), iconOf(it), dc, icon.left + (icon.right - icon.left - cx) / 2,
                   icon.top + (icon.bottom - icon.top - cy) / 2, ILD_TRANSPARENT);
    if (hasOwnIcon(it)) wantIcon(it.name);   // a drawn row asks for its own icon, as Windows' request for it did
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, !plain || !marked ? paintText_
                     : GetSysColor(focused ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT));
    int border = paintBorder_, edge = paintEdge_;
    for (int col = 0; col < kColumnCount; ++col) {
        if (col == 1 && colors_.muted != CLR_NONE && !(plain && marked)) SetTextColor(dc, colors_.muted);
        RECT r = cellAt(col + 1);
        r.left += col ? edge + border : border;
        r.right -= col ? edge + 2 * border : edge;
        if (r.right <= r.left) continue;   // a column too narrow for any text, as Windows draws it
        std::wstring text = col == 0 ? it.shown()
                            : col == 1 ? formatTime(it.modified)
                            : col == 2 ? it.typeText()
                            : it.isDir() ? L"" : formatSize(it.size);
        // DrawText lays a text out, and cuts it with "…": done for every cell, that was most of Windows' cost. Here a
        // text that fits, with no character that needs shaping (from U+0300 on: combining marks, scripts written right
        // to left...), goes straight to ExtTextOut, its kerned pairs (the font's, found by readFont) spaced by
        // GetCharacterPlacement as DrawText would. Any other is DrawText's, as Windows draws it. Such a text's width is
        // its characters' advances added up, as GetTextExtentExPoint adds them, without that call into the kernel
        // for each cell: a third of drawing a page.
        bool simple = std::all_of(text.begin(), text.end(), [](wchar_t c) { return c < 0x300; });
        SIZE size{0, font_.height};
        bool fits = true;
        if (simple) {
            for (wchar_t c : text) size.cx += advances_[c];
            fits = size.cx <= r.right - r.left;
        } else {
            int fit = 0;
            GetTextExtentExPointW(dc, text.c_str(), int(text.size()), r.right - r.left, &fit, nullptr, &size);
            fits = fit == int(text.size());
        }
        if (fits && simple) {
            std::vector<int> advances;
            if (kerned(text)) {
                advances.resize(text.size());
                GCP_RESULTSW gcp{};
                gcp.lStructSize = sizeof gcp;
                gcp.lpDx = advances.data();
                gcp.nGlyphs = UINT(text.size());
                size.cx = LOWORD(GetCharacterPlacementW(dc, text.c_str(), int(text.size()), 0, &gcp, GCP_USEKERNING));
            }
            int x = col == 3 ? r.right - size.cx : r.left;   // sizes at the right, so their digits line up
            ExtTextOutW(dc, x, r.top + (r.bottom - r.top - size.cy) / 2, ETO_CLIPPED, &r, text.c_str(), UINT(text.size()),
                        advances.empty() ? nullptr : advances.data());
        } else {
            DrawTextW(dc, text.c_str(), int(text.size()), &r,
                      DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | (fits ? 0 : DT_END_ELLIPSIS) | (col == 3 ? DT_RIGHT : 0));
        }
    }
    // The focus frame only while keyboard cues show (Windows hides them until a key is pressed), a pixel inside the row.
    bool focusFrame = (state & CDIS_FOCUS) && (state & CDIS_SHOWKEYBOARDCUES);
    if (focusFrame) {
        RECT frame = bounds;
        InflateRect(&frame, -1, -1);
        DrawFocusRect(dc, &frame);
    }
    // A pale line under it, so the eye can follow it across the columns (5.2): not under a selected, hot, lit or framed
    // row, which its own look marks. Rows that aren't there get none.
    if (colors_.line != CLR_NONE && !look && !focusFrame) {
        RECT line{bounds.left, bounds.bottom - 1, bounds.right, bounds.bottom};
        SetDCBrushColor(dc, colors_.line);
        FillRect(dc, &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
}

// The font's advances and pairs are read once for each font the rows are drawn in, told apart by handle, height and
// average width.
void FileList::readFont(HDC dc) {
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    Font now{GetCurrentObject(dc, OBJ_FONT), tm.tmHeight, tm.tmAveCharWidth};
    if (now.handle == font_.handle && now.height == font_.height && now.average == font_.average) return;
    font_ = now;
    advances_.assign(0x300, 0);
    GetCharWidth32W(dc, 0, 0x2FF, advances_.data());
    std::vector<KERNINGPAIR> pairs(GetKerningPairsW(dc, 0, nullptr));
    if (!pairs.empty()) pairs.resize(GetKerningPairsW(dc, DWORD(pairs.size()), pairs.data()));
    kerns_.clear();
    for (const KERNINGPAIR& p : pairs)
        if (p.iKernAmount) kerns_.push_back(uint32_t(p.wFirst) << 16 | p.wSecond);
    std::sort(kerns_.begin(), kerns_.end());
}

bool FileList::kerned(const std::wstring& text) const {
    for (size_t i = 1; i < text.size(); ++i)
        if (std::binary_search(kerns_.begin(), kerns_.end(), uint32_t(text[i - 1]) << 16 | text[i])) return true;
    return false;
}

// ---------------------------------------------------------------- notifications

bool FileList::onNotify(NMHDR* nm, LRESULT* result) {
    switch (nm->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& lvi = reinterpret_cast<NMLVDISPINFOW*>(nm)->item;
        if (lvi.iItem < 0 || lvi.iItem >= count()) return true;
        const Item& it = at(lvi.iItem);
        if ((lvi.mask & LVIF_TEXT) && lvi.pszText && lvi.cchTextMax > 0) {
            std::wstring text;
            switch (lvi.iSubItem) {
            case 0: text = it.shown(); break;
            case 1: text = formatTime(it.modified); break;
            case 2: text = it.typeText(); break;
            case 3: if (!it.isDir()) text = formatSize(it.size); break;
            }
            lstrcpynW(lvi.pszText, text.c_str(), lvi.cchTextMax);
        }
        if (lvi.mask & LVIF_IMAGE) {   // not stored in the item: a file's own icon may come later
            lvi.iImage = iconOf(it);
            if (hasOwnIcon(it)) wantIcon(it.name);
        }
        // The drop highlight, the one state kept here (the callback mask): a virtual list keeps no other.
        if (lvi.mask & LVIF_STATE) lvi.state = lvi.iItem == litRow() ? LVIS_DROPHILITED : 0;
        return true;
    }
    case LVN_COLUMNCLICK: {
        auto key = SortKey(reinterpret_cast<NMLISTVIEW*>(nm)->iSubItem);
        // Names and types read best A-Z; dates and sizes newest/largest first.
        bool asc = key == key_ ? !asc_ : (key == SortKey::Name || key == SortKey::Type);
        setSort(key, asc);
        return true;
    }
    case LVN_BEGINLABELEDITW: {
        int row = reinterpret_cast<NMLVDISPINFOW*>(nm)->item.iItem;
        if (dir_.empty() || row < 0 || row >= count()) {
            *result = TRUE;   // drives cannot be renamed here
            return true;
        }
        // Select the name without its extension, like Explorer.
        const Item& it = at(row);
        size_t dot = it.isDir() ? std::wstring::npos : it.name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0)
            PostMessageW(ListView_GetEditControl(lv_), EM_SETSEL, 0, LPARAM(dot));
        *result = FALSE;
        return true;
    }
    case NM_CUSTOMDRAW: {   // each row drawn here, all of it (drawRow); icons as Windows draws them
        auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(nm);
        *result = CDRF_DODEFAULT;
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT && !icons_) {
            *result = CDRF_NOTIFYITEMDRAW;
            firstRow_ = -1;   // the rows and columns may have moved since the last paint
            // Windows' own margins round a cell's text, as measured against its drawing at 100% and 150% (the same
            // pixels at both): two of the system's borders and two of its edges, in drawRow's sums.
            UINT dpi = GetDpiForWindow(lv_);
            paintBorder_ = 2 * GetSystemMetricsForDpi(SM_CXBORDER, dpi);
            paintEdge_ = 2 * GetSystemMetricsForDpi(SM_CXEDGE, dpi);
            paintText_ = ListView_GetTextColor(lv_);
        }
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && !windowsDraws && int(cd->nmcd.dwItemSpec) < count()) {
            drawRow(*cd);
            *result = CDRF_SKIPDEFAULT;
        }
        return true;
    }
    case LVN_ODFINDITEMW:
        *result = -1;   // typing goes to the filter box instead
        return true;
    }
    return false;
}
